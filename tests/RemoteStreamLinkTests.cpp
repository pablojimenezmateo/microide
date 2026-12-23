#include "TestSupport.h"
#include "RemoteServerTestSupport.h"
#include "RemoteStreamLinkTestSupport.h"
#include "support/LocalStreamHost.h"
#include "support/SocketPair.h"

#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteStreamLink.h"
#include "support/TestPaths.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace microide::tests {
namespace {

namespace fs = std::filesystem;
namespace remote = project::remote;
using remote::RemoteStreamLink;
using State = RemoteStreamLink::State;

using Host = LocalStreamHost;

util::UniqueFd Duplicate(int fd) { return util::UniqueFd(::fcntl(fd, F_DUPFD_CLOEXEC, 0)); }

bool IsShutDown(int fd) {
  pollfd watched{.fd = fd, .events = POLLIN | POLLRDHUP, .revents = 0};
  return ::poll(&watched, 1, 0) == 1 && (watched.revents & (POLLHUP | POLLRDHUP)) != 0;
}

struct HostThatNeverAnswers {
  std::mutex mutex;
  std::condition_variable changed;
  bool entered = false;

  RemoteStreamLink::Config Config() {
    return RemoteStreamLink::Config{
        .opener = [this](std::string_view,
                         const std::shared_ptr<remote::StreamCancel>& cancel) -> remote::StreamOpened {
          const SocketPair silent = MakeSocketPair();
          const remote::StreamCancel::Registration registration =
              cancel->ShutDownOnCancel(Duplicate(silent.near.Get()));
          {
            std::lock_guard lock(mutex);
            entered = true;
            changed.notify_all();
          }
          pollfd watched{.fd = silent.near.Get(), .events = POLLIN, .revents = 0};
          (void)::poll(&watched, 1, 60000);
          return remote::StreamRefusal{.lasting = false, .message = "no answer"};
        },
        .hello = remote::HelloRequest{.release = "test", .root = {}, .settings = {}},
        .min_backoff = std::chrono::milliseconds(20),
        .max_backoff = std::chrono::milliseconds(40)};
  }

  bool WaitUntilTrying() {
    std::unique_lock lock(mutex);
    return changed.wait_for(lock, std::chrono::seconds(10), [this] { return entered; });
  }
};

void TestStoppingEndsAnAttemptInFlight() {
  HostThatNeverAnswers host;
  LinkStateLog log;
  RemoteStreamLink link(host.Config(), log.Listener());
  link.Connect();
  Expect(host.WaitUntilTrying(), "the attempt is under way");
  const auto stopped_at = std::chrono::steady_clock::now();
  link.Stop();
  Expect(WaitForLinkState(log, State::Stopped), [&] { return "the link stops:\n" + log.Describe(); });
  const auto took = std::chrono::steady_clock::now() - stopped_at;
  Expect(took < kCancelBound, "without waiting for the host: " + Millis(took));
  Expect(log.States() == std::vector<State>{State::Connecting, State::Stopped},
         [&] { return "and the ended attempt is not reported as a failure:\n" + log.Describe(); });
}

void TestClosingEndsAnAttemptInFlight() {
  HostThatNeverAnswers host;
  LinkStateLog log;
  std::optional<RemoteStreamLink> link(std::in_place, host.Config(), log.Listener());
  link->Connect();
  Expect(host.WaitUntilTrying(), "the attempt is under way");
  const auto closed_at = std::chrono::steady_clock::now();
  link.reset();
  const auto took = std::chrono::steady_clock::now() - closed_at;
  Expect(took < kCancelBound, "closing the link does not wait for the host: " + Millis(took));
}

void TestACancelShutsDownOnlyTheSocketStillRegistered() {
  const SocketPair released = MakeSocketPair();
  const auto first = std::make_shared<remote::StreamCancel>();
  {
    const remote::StreamCancel::Registration registration = first->ShutDownOnCancel(Duplicate(released.near.Get()));
  }
  first->Cancel();
  Expect(!IsShutDown(released.near.Get()), "a released socket is never shut down");

  const SocketPair older = MakeSocketPair();
  const SocketPair newer = MakeSocketPair();
  const auto second = std::make_shared<remote::StreamCancel>();
  std::optional<remote::StreamCancel::Registration> old_registration(
      second->ShutDownOnCancel(Duplicate(older.near.Get())));
  const remote::StreamCancel::Registration new_registration = second->ShutDownOnCancel(Duplicate(newer.near.Get()));
  old_registration.reset();
  second->Cancel();
  Expect(!IsShutDown(older.near.Get()) && IsShutDown(newer.near.Get()),
         "releasing an older registration keeps the newer socket");

  const SocketPair late = MakeSocketPair();
  const remote::StreamCancel::Registration after = second->ShutDownOnCancel(Duplicate(late.near.Get()));
  Expect(IsShutDown(late.near.Get()), "a socket registered after the cancel is shut down at once");
}

void TestAnUnreachableHostIsRetriedUntilItAnswers() {
  Host host;
  host.InstallServer();
  host.refusals_left = 2;
  LinkStateLog log;
  RemoteStreamLink link(host.Config(), log.Listener());
  const auto terminals = std::make_shared<ReattachLog>();
  link.connection()->Track(terminals, link.connection()->client());
  link.Connect();
  Expect(WaitForLinkState(log, State::Ready),
         [&] { return "the link is ready once the host answers:\n" + log.Describe(); });
  Expect(log.States() == std::vector<State>{State::Connecting, State::Offline, State::Connecting, State::Offline,
                                            State::Connecting, State::Ready},
         "it says it is offline between the tries");
  Expect(log.Message(1) == "Network is unreachable", "with why: " + log.Message(1));
  Expect(log.RetryIn(1) == std::chrono::milliseconds(20) && log.RetryIn(3) == std::chrono::milliseconds(40) &&
             log.RetryIn(5) == std::chrono::milliseconds(0),
         "and when it tries again, backing off");
  Expect(host.opens == 3, "and tries again until the host answers");
  Expect(terminals->clients().size() == 1 && Answers(terminals->clients().front()),
         "its terminals are given the client that answered");
}

void TestADroppedLinkReattachesItsTerminals() {
  Host host;
  host.InstallServer();
  LinkStateLog log;
  RemoteStreamLink link(host.Config(), log.Listener());
  const auto terminals = std::make_shared<ReattachLog>();
  link.connection()->Track(terminals, link.connection()->client());
  link.Connect();
  Expect(WaitForLinkState(log, State::Ready), [&] { return "the link is ready:\n" + log.Describe(); });
  ::kill(-host.last_pid, SIGKILL);
  Expect(WaitUntil([&] { return terminals->clients().size() == 2; }, std::chrono::seconds(20),
                   std::chrono::milliseconds(5)),
         "the link opens again after its stream drops");
  const auto clients = terminals->clients();
  Expect(clients[1] != nullptr && clients[1] != clients[0] && Answers(clients[1]),
         "and its terminals are given the new client, which answers");
  Expect(log.Count(State::Reconnecting) == 1 && link.status().state == State::Ready,
         "saying it was reconnecting, not connecting for the first time");
  Expect(log.Message(log.States().size() - 2) == "the peer closed the connection",
         [&] { return "and why:\n" + log.Describe(); });
  Expect(host.opens == 2, "one new stream for one drop");
}

void TestWhatRetryingCannotFixIsNotRetried() {
  Host host;
  host.InstallServer();
  host.refusals_left = 1;
  host.lasting = true;
  {
    LinkStateLog log;
    RemoteStreamLink link(host.Config(), log.Listener());
    link.Connect();
    Expect(WaitForLinkState(log, State::Refused),
           [&] { return "a refused key or host key stops the link:\n" + log.Describe(); });
    link.Connect();
    Expect(WaitForLinkState(log, State::Ready),
           [&] { return "until it is asked to, once the user has acted:\n" + log.Describe(); });
    Expect(host.opens == 2 && log.Count(State::Connecting) == 2, "without having tried again on its own");
  }
  {
    auto config = host.Config();
    config.hello.protocol = remote::kProtocolVersion + 1000;
    config.hello.min_protocol = config.hello.protocol;
    LinkStateLog log;
    RemoteStreamLink link(std::move(config), log.Listener());
    host.opens = 0;
    link.Connect();
    Expect(WaitForLinkState(log, State::Incompatible),
           [&] { return "a server outside the window is reported:\n" + log.Describe(); });
    Expect(link.status().message.find("refused this microide") != std::string::npos,
           "with the server's refusal: " + link.status().message);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Expect(host.opens == 1, "and not tried again");
  }
  {
    fs::remove(host.fake.home / ".local/share/microide/server/microide-server");
    LinkStateLog log;
    RemoteStreamLink link(host.Config(), log.Listener());
    host.opens = 0;
    link.Connect();
    Expect(WaitForLinkState(log, State::NoServer),
           [&] { return "a host with no server is reported as having none:\n" + log.Describe(); });
    Expect(link.status().message.find("from microide on a PC") != std::string::npos,
           "with what to do: " + link.status().message);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Expect(host.opens == 1, "and not tried again");
  }
}

void TestStoppingDetachesAndClosingDoesNotWaitOutTheBackoff() {
  Host host;
  host.InstallServer();
  {
    LinkStateLog log;
    RemoteStreamLink link(host.Config(), log.Listener());
    const auto terminals = std::make_shared<ReattachLog>();
    link.connection()->Track(terminals, link.connection()->client());
    link.Connect();
    Expect(WaitForLinkState(log, State::Ready), [&] { return "the link is ready:\n" + log.Describe(); });
    const pid_t attach = host.last_pid;
    link.Stop();
    Expect(WaitUntil([&] { return !server_fixture_detail::ProcessIsAlive(attach); }, std::chrono::seconds(5),
                     std::chrono::milliseconds(5)),
           "stopping the link ends the attach on the host, though a terminal still holds the client");
    Expect(WaitForLinkState(log, State::Stopped),
           [&] { return "a stopped link says so:\n" + log.Describe(); });
    Expect(terminals->clients().size() == 2 && terminals->clients().back() == nullptr,
           "and its terminals are detached");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    Expect(host.opens == 1, "and it does not reconnect");
  }
  host.refusals_left = 1000;
  host.opens = 0;
  const auto started = std::chrono::steady_clock::now();
  {
    LinkStateLog log;
    RemoteStreamLink link(host.Config(std::chrono::hours(1)), log.Listener());
    link.Connect();
    Expect(WaitUntil([&] { return host.opens >= 4; }, std::chrono::seconds(20), std::chrono::milliseconds(5)),
           "a link to an unreachable host keeps backing off");
  }
  Expect(std::chrono::steady_clock::now() - started < std::chrono::seconds(5),
         "and closing it does not wait for the next try");
}

}

void RegisterRemoteStreamLinkTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteStreamLink/StoppingEndsAnAttemptInFlight", TestStoppingEndsAnAttemptInFlight);
  AddTest(tests, "RemoteStreamLink/ClosingEndsAnAttemptInFlight", TestClosingEndsAnAttemptInFlight);
  AddTest(tests, "RemoteStreamLink/ACancelShutsDownOnlyTheSocketStillRegistered",
          TestACancelShutsDownOnlyTheSocketStillRegistered);
  AddTest(tests, "RemoteStreamLink/AnUnreachableHostIsRetriedUntilItAnswers",
          TestAnUnreachableHostIsRetriedUntilItAnswers);
  AddTest(tests, "RemoteStreamLink/ADroppedLinkReattachesItsTerminals", TestADroppedLinkReattachesItsTerminals);
  AddTest(tests, "RemoteStreamLink/WhatRetryingCannotFixIsNotRetried", TestWhatRetryingCannotFixIsNotRetried);
  AddTest(tests, "RemoteStreamLink/StoppingDetachesAndClosingDoesNotWaitOutTheBackoff",
          TestStoppingDetachesAndClosingDoesNotWaitOutTheBackoff);
}

}
