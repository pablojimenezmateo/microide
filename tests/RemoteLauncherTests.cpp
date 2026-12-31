#include "TestSupport.h"

#include "platform/AsyncSubprocess.h"
#include "platform/RunCancellation.h"
#include "project/GitRepository.h"
#include "project/GitStatusRefresh.h"
#include "project/ProjectSearchService.h"
#include "project/remote/RemoteConnection.h"
#include "project/remote/RemotePathMap.h"
#include "project/remote/RemoteProcessLauncher.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "support/SocketPair.h"
#include "support/TestPaths.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <csignal>
#include <functional>
#include <future>
#include <mutex>

#include <sys/ioctl.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;

remote::HelloRequest TestHello() {
  return remote::HelloRequest{.release = "test", .root = ""};
}

struct Session {
  TemporaryDirectory temp;
  std::filesystem::path local = temp.path() / "mirror";
  std::filesystem::path host = temp.path() / "host";
  std::shared_ptr<remote::RemoteServerClient> client =
      remote::RemoteServerClient::Create();
  std::unique_ptr<remote::RemoteProcessLauncher> launcher;

  explicit Session(std::vector<std::string> command = {ServerBinary(), "serve-stdio"}) {
    std::filesystem::create_directories(local);
    std::filesystem::create_directories(host);
    std::string error;
    Expect(client->ConnectCommand(command, TestHello(), &error), "connects: " + error);
    launcher = std::make_unique<remote::RemoteProcessLauncher>(
        client, remote::RemotePathMap(local, host),
        remote::RemoteProcessLauncher::Options{.host_paths_readable_locally = true});
  }
};

void TestPathMapReRootsUnderARootWithATrailingSeparator() {
  for (const char* host_root : {"/home/me/repo", "/home/me/repo/"}) {
    for (const char* local_root : {"/mirror/tree", "/mirror/tree/"}) {
      const remote::RemotePathMap map(local_root, host_root);
      const std::string where = std::string(" (host root ") + host_root + ", local root " + local_root + ")";
      Expect(map.ToLocal("/home/me/repo/src/main.cpp") == std::optional<std::filesystem::path>("/mirror/tree/src/main.cpp"),
             "a host path keeps every component" + where);
      Expect(map.ToHost("/mirror/tree/src/main.cpp") == std::optional<std::filesystem::path>("/home/me/repo/src/main.cpp"),
             "a local path keeps every component" + where);
      Expect(!map.ToLocal("/home/me/repository/x").has_value(), "a sibling with a longer name is outside" + where);
      Expect(map.ToLocal("/home/me/repo") == std::optional<std::filesystem::path>("/mirror/tree"),
             "the root maps to the root" + where);
    }
  }
}

constexpr std::uint64_t kFakeProcess = 9;

struct FakeHost {
  remote::RemotePeer server;
  std::shared_ptr<remote::RemoteServerClient> client = remote::RemoteServerClient::Create();
  std::function<void()> on_spawn;
  std::function<void()> on_attach;
  std::function<void()> on_poke;
  std::mutex mutex;
  std::string stdin_seen;
  bool stdin_closed = false;
  bool attached = false;
  std::uint64_t stdin_taken = 0;

  explicit FakeHost(const std::string& epoch = "one") {
    server.OnRequest(remote::method::kServerHello, [this, epoch](std::uint64_t id, const util::JsonValue&) {
      server.Reply(id, remote::ToJson(remote::HelloReply{.release = "test", .daemon_epoch = epoch}));
    });
    server.OnRequest("proc/spawn", [this](std::uint64_t id, const util::JsonValue&) {
      if (on_spawn) {
        on_spawn();
      }
      server.Reply(id, util::JsonValue(util::JsonObject{
                           {"handle", util::JsonValue(static_cast<std::int64_t>(kFakeProcess))},
                           {"pid", util::JsonValue(std::int64_t{1})}}));
    });
    server.OnRequest("proc/attach", [this](std::uint64_t id, const util::JsonValue&) {
      {
        std::lock_guard lock(mutex);
        attached = true;
      }
      if (on_attach) {
        on_attach();
      }
      server.Reply(id, remote::StdinTakenJson(stdin_taken));
    });
    server.OnRequest("test/poke", [this](std::uint64_t id, const util::JsonValue&) {
      if (on_poke) {
        on_poke();
      }
      server.Reply(id, util::JsonValue(true));
    });
    server.OnContent([this](remote::FrameType, std::uint64_t, std::string bytes) {
      std::lock_guard lock(mutex);
      stdin_seen += bytes;
    });
    server.OnNotification("proc/stdin_close", [this](std::uint64_t, const util::JsonValue&) {
      std::lock_guard lock(mutex);
      stdin_closed = true;
    });
    SocketPair pair = MakeSocketPair();
    const int server_fd = pair.far.Release();
    Expect(server.Start(server_fd, server_fd, {}), "the fake host starts");
    const int client_fd = pair.near.Release();
    std::string error;
    Expect(client->ConnectFds(client_fd, client_fd, TestHello(), &error), "connects to the fake host: " + error);
  }

  void Say(std::string_view output) {
    (void)server.SendContent(remote::FrameType::ProcStdout, kFakeProcess, output);
  }

  void Poke() {
    std::string error;
    Expect(client->Call("test/poke", util::JsonValue(nullptr), &error).has_value(), "the fake host answers: " + error);
  }

  void DropLink() {
    server.Stop();
    Expect(WaitUntil([this] { return !client->connected(); }, std::chrono::seconds(30)), "the link drops");
  }

  std::string StdinSeen() {
    std::lock_guard lock(mutex);
    return stdin_seen;
  }

  bool StdinClosed() {
    std::lock_guard lock(mutex);
    return stdin_closed;
  }

  bool Attached() {
    std::lock_guard lock(mutex);
    return attached;
  }
};

struct KeptProcess {
  FakeHost before;
  std::shared_ptr<remote::RemoteConnection> connection = std::make_shared<remote::RemoteConnection>(before.client);
  remote::RemoteProcessLauncher launcher{connection, remote::RemotePathMap("/mirror", "/host"), {}};
  platform::AsyncSubprocess process;

  KeptProcess() { Expect(launcher.StartAsync(process, {"server"}, {}, {}), "the host process starts"); }

  void Type(std::string_view text) {
    Expect(process.Write(text), "the text is written");
    AwaitTyped(process.stdin_fd());
  }

  static void AwaitTyped(int stdin_fd) {
    Expect(WaitUntil(
               [stdin_fd] {
                 int unread = -1;
                 return ::ioctl(stdin_fd, FIONREAD, &unread) == 0 && unread == 0;
               },
               std::chrono::seconds(30)),
           "the text leaves the pipe");
  }
};

void TestOutputOfAProgramBeingRegisteredKeepsItsOrder() {
  FakeHost host;
  host.on_spawn = [&] { host.Say("first "); };
  host.on_poke = [&] { host.Say("second"); };
  std::mutex mutex;
  std::string seen;
  std::atomic<bool> poked{false};
  const auto spawned = host.client->Spawn({"program"}, {}, {}, false,
                                          remote::RemoteServerClient::ProcessEvents{
                                              .output =
                                                  [&](remote::FrameType, std::string_view bytes) {
                                                    if (!poked.exchange(true)) {
                                                      host.Poke();
                                                    }
                                                    std::lock_guard lock(mutex);
                                                    seen += bytes;
                                                  },
                                              .exit = {}});
  Expect(spawned.handle == kFakeProcess, "the program starts: " + spawned.error);
  const auto text = [&] {
    std::lock_guard lock(mutex);
    return seen;
  };
  Expect(WaitUntil([&] { return text().size() == 12; }, std::chrono::seconds(30)), "all of it arrives");
  Expect(text() == "first second", "in the order the host sent it: " + text());
}

void TestAProgramStartedTooLateIsEnded() {
  std::promise<void> asked;
  std::promise<void> given_up;
  std::promise<std::string> signalled;
  std::promise<void> released;
  FakeHost host;
  host.on_spawn = [&] {
    asked.set_value();
    given_up.get_future().wait();
  };
  host.server.OnNotification("proc/signal", [&](std::uint64_t, const util::JsonValue& params) {
    signalled.set_value(std::to_string(params["handle"].AsInt()) + " " + params["signal"].AsString());
    (void)host.server.Notify("proc/exit", util::JsonValue(util::JsonObject{{"signal", util::JsonValue(std::int64_t{9})}}),
                             remote::Lane::Bulk, static_cast<std::uint64_t>(params["handle"].AsInt()));
  });
  host.server.OnNotification("proc/release", [&](std::uint64_t, const util::JsonValue&) { released.set_value(); });
  const auto spawned = host.client->Spawn({"program"}, {}, {}, true, {}, std::chrono::milliseconds(0));
  Expect(spawned.handle == 0 && spawned.error.find("timed out") != std::string::npos,
         "the start is given up: " + spawned.error);
  asked.get_future().wait();
  given_up.set_value();
  Expect(signalled.get_future().get() == std::to_string(kFakeProcess) + " KILL",
         "the host is told to end the program that nobody waits for");
  released.get_future().wait();
}

void TestOutputOfAReleasedProgramIsNotKept() {
  FakeHost host;
  host.on_poke = [&] { host.Say("late"); };
  const auto first = host.client->Spawn({"program"}, {}, {}, false, {});
  host.client->Release(first.handle);
  host.Poke();
  std::atomic<std::size_t> bytes_seen{0};
  const auto second = host.client->Spawn({"program"}, {}, {}, false,
                                         remote::RemoteServerClient::ProcessEvents{
                                             .output = [&](remote::FrameType, std::string_view bytes) { bytes_seen += bytes.size(); },
                                             .exit = {}});
  Expect(first.handle == second.handle, "the fake host names both alike");
  Expect(bytes_seen == 0, "what a released program still said was dropped, not held for as long as the link lives");
}

void TestTypingTheDyingLinkSwallowedIsSentAgain() {
  KeptProcess kept;
  kept.Type("one two ");
  Await([&] { return kept.before.StdinSeen() == "one two "; }, "the text goes out");
  kept.before.DropLink();
  kept.Type("three");
  FakeHost after;
  after.stdin_taken = 4;
  kept.connection->Replace(after.client);
  Await([&] { return after.StdinSeen().size() >= 9; }, "the rest is sent over the next link");
  Expect(after.StdinSeen() == "two three", "from where the host stopped hearing it: " + after.StdinSeen());
}

void TestTypingHeldThroughAnOutageComesFirst() {
  KeptProcess kept;
  kept.before.DropLink();
  kept.Type("one ");
  FakeHost after;
  after.on_attach = [&] { kept.Type("two"); };
  kept.connection->Replace(after.client);
  Expect(WaitUntil([&] { return after.StdinSeen().size() == 7; }, std::chrono::seconds(30)), "both reach the program");
  Expect(after.StdinSeen() == "one two", "in the order they were typed: " + after.StdinSeen());
}

void TestAnInputEndedInAnOutageEndsOnTheHost() {
  KeptProcess kept;
  kept.before.DropLink();
  kept.Type("last");
  kept.process.CloseStdin();
  FakeHost after;
  kept.connection->Replace(after.client);
  Expect(WaitUntil([&] { return after.StdinClosed(); }, std::chrono::seconds(30)), "the program's input ends");
  Expect(after.StdinSeen() == "last", "after what was typed before: " + after.StdinSeen());
}

void TestAProgramOutlivesALinkThatDropsWhileItReattaches() {
  KeptProcess kept;
  kept.before.DropLink();
  FakeHost dropped;
  dropped.on_attach = [&] { dropped.server.Fail("the link dropped again"); };
  kept.connection->Replace(dropped.client);
  Expect(kept.process.IsRunning(), "a link that dropped says nothing about the program");
  FakeHost after;
  kept.connection->Replace(after.client);
  Expect(kept.process.IsRunning() && after.Attached(), "the next link attaches to it");
}

void TestAProgramIsNotReattachedToARestartedServer() {
  KeptProcess kept;
  kept.before.DropLink();
  FakeHost restarted("two");
  kept.connection->Replace(restarted.client);
  Expect(!kept.process.IsRunning(), "a restarted server has no such program");
  Expect(!restarted.Attached(), "and is not asked for one: its handles name other programs");
}

void TestWhatWasOpenedOnAReplacedClientIsReattached() {
  struct Item final : remote::Reattachable {
    std::vector<std::shared_ptr<remote::RemoteServerClient>> given;
    void Reattach(std::shared_ptr<remote::RemoteServerClient> client) override { given.push_back(std::move(client)); }
  };
  const auto before = remote::RemoteServerClient::Create();
  const auto after = remote::RemoteServerClient::Create();
  remote::RemoteConnection connection(before);
  connection.Replace(after);
  const auto late = std::make_shared<Item>();
  connection.Track(late, before);
  Expect(late->given.size() == 1 && late->given.front() == after, "it is given the client that came meanwhile");
  const auto current = std::make_shared<Item>();
  connection.Track(current, after);
  Expect(current->given.empty(), "one opened on the current client is left alone");
}

void TestALinkThatDiesAfterTheHelloIsToldOf() {
  for (int round = 0; round < 50; ++round) {
    SocketPair pair = MakeSocketPair();
    remote::RemotePeer server;
    std::atomic<bool> greeted{false};
    server.OnRequest(remote::method::kServerHello, [&](std::uint64_t id, const util::JsonValue&) {
      server.Reply(id, remote::ToJson(remote::HelloReply{.release = "test"}));
      greeted = true;
    });
    const int server_fd = pair.far.Release();
    Expect(server.Start(server_fd, server_fd, {}), "the fake host starts");
    std::thread closer([&] {
      WaitUntil([&] { return greeted.load(); }, std::chrono::seconds(30), std::chrono::milliseconds(0));
      (void)server.FlushForTeardown();
      server.Stop();
    });
    std::atomic<bool> told{false};
    const auto client = remote::RemoteServerClient::Create();
    client->SetClosedHandler([&](std::string_view) { told = true; });
    const int client_fd = pair.near.Release();
    std::string error;
    const bool connected = client->ConnectFds(client_fd, client_fd, TestHello(), &error);
    closer.join();
    Expect(!connected || WaitUntil([&] { return told.load(); }, std::chrono::seconds(10)),
           "a link that connected and died says so");
  }
}

void TestRunMapsCwdAndReportsLikeALocalRun() {
  Session session;
  const auto pwd = session.launcher->Run({"pwd"}, platform::SubprocessOptions{.cwd = session.local});
  Expect(pwd.success() && pwd.stdout_text == std::filesystem::canonical(session.host).string() + "\n",
         "the process ran in the HOST tree: " + pwd.stdout_text);
  const auto cat = session.launcher->Run(
      {"cat"}, platform::SubprocessOptions{.cwd = session.local, .stdin_text = "fed\nthrough\n"});
  Expect(cat.stdout_text == "fed\nthrough\n", "stdin reaches the process");
  const auto failing =
      session.launcher->Run({"sh", "-c", "echo err >&2; exit 4"}, platform::SubprocessOptions{});
  Expect(failing.exit_code == 4 && failing.stderr_text == "err\n", "exit code and stderr");
  const auto killed = session.launcher->Run({"sh", "-c", "kill -TERM $$"}, platform::SubprocessOptions{});
  Expect(killed.exit_code == 128 + SIGTERM, "a signal reads as 128 + signo, like a local run");
  platform::SubprocessOptions env_options;
  env_options.environment_overrides = {{"MICROIDE_SET", "yes"}, {"HOME", std::nullopt}};
  const auto env = session.launcher->Run({"sh", "-c", "echo \"$MICROIDE_SET:${HOME-unset}\""},
                                         env_options);
  Expect(env.stdout_text == "yes:unset\n", "environment overrides set and unset: " + env.stdout_text);
  const auto slow = session.launcher->Run({"sleep", "30"}, platform::SubprocessOptions{.timeout_ms = 300});
  Expect(slow.timed_out && !slow.success(), "a timeout kills it and says so");
  Expect(session.launcher->spawn_count() == 6, "one host process per Run");
}

void TestACancelledRunEndsItsHostProcess() {
  Session session;
  const std::filesystem::path pid_file = session.host / "pid";
  platform::RunCancellation cancellation;
  const auto host_pid = [&pid_file] {
    pid_t pid = 0;
    std::ifstream(pid_file) >> pid;
    return pid;
  };
  const std::jthread canceller([&] {
    Await([&] { return host_pid() > 0; }, "the host process runs");
    cancellation.Cancel();
  });
  const auto cancelled =
      session.launcher->Run({"sh", "-c", "echo $$ > pid; exec sleep 5"},
                            platform::SubprocessOptions{.cwd = session.local, .cancellation = &cancellation});
  Expect(cancelled.cancelled && !cancelled.timed_out && !cancelled.success(), "a cancelled run ends and says so");
  Await([&] { return ::kill(host_pid(), 0) != 0; }, "its host process ends too");
}

void TestStartAsyncAdoptsAHostProcess() {
  Session session;
  platform::AsyncSubprocess echo;
  Expect(session.launcher->StartAsync(echo, {"cat"}, session.local, {}), "started");
  Expect(echo.IsRunning() && echo.pid() > 0, "running with the host's pid");
  Expect(echo.Write("ping\n"), "write");
  std::string seen;
  Expect(WaitUntil([&]() {
           if (auto bytes = echo.Read(4096, 50); bytes.has_value()) seen += *bytes;
           return seen == "ping\n";
         }),
         "the echo comes back through the protocol: " + seen);
  echo.CloseStdin();
  Expect(WaitUntil([&]() { return !echo.IsRunning(); }, std::chrono::seconds(10)),
         "closing stdin ends it");
  Expect(echo.exit_code() == 0, "exit 0");

  platform::AsyncSubprocess sleeper;
  Expect(session.launcher->StartAsync(sleeper, {"sleep", "60"}, session.local, {}), "started");
  sleeper.Shutdown(1000);
  Expect(!sleeper.IsRunning() && sleeper.exit_code() == 128 + SIGTERM,
         "Shutdown terminates it: running=" + std::to_string(sleeper.IsRunning()) +
             " exit=" + std::to_string(sleeper.exit_code().value_or(-999)));
}

void TestGitMetadataComesFromTheHost() {
  Session session;
  std::filesystem::create_directories(session.host / ".git");
  WriteFile(session.host / ".git" / "HEAD", "ref: refs/heads/main\n");
  Expect(session.launcher->Availability(session.local) == project::GitAvailability::Repository,
         "the host tree is a repository though the mirror has no .git");
  Expect(session.launcher->ReadableGitDirectory(session.local) == session.host / ".git",
         "and its git directory is the host's");
  Expect(session.launcher->Availability(session.temp.path() / "elsewhere") ==
             project::GitAvailability::Unknown,
         "a path outside the project is not answered");
  Expect(session.launcher->spawn_count() == 0, "no host process was started to find out");
}

void TestGitStatusIsPushedAndNeverStaleAfterAMutation() {
  TemporaryDirectory temp;
  const std::filesystem::path local = temp.path() / "mirror";
  const std::filesystem::path host = temp.path() / "host";
  std::filesystem::create_directories(local);
  InitializeGitRepo(host);
  WriteFile(host / "a.txt", "one\n");
  CommitAll(host, "init", "pushed git status");
  WriteFile(host / "a.txt", "two\n");

  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                                remote::HelloRequest{.release = "test", .root = host.string()},
                                &error),
         "connects: " + error);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(local, host),
                                               {.host_paths_readable_locally = true});
  client->SetWatchHandler([](std::uint64_t, std::string) {});
  Expect(client->Call(remote::method::kWatchSubscribe, util::JsonValue(util::JsonObject{}), &error)
             .has_value(),
         "the watch is subscribed: " + error);
  std::atomic<int> pushes{0};
  Expect(client->SubscribeGitStatus([&](const std::string&) { ++pushes; }, &error),
         "git status is subscribed: " + error);
  const auto status_has = [&](std::string_view needle) {
    const auto current = launcher.CurrentStatus(local);
    return current.has_value() && current->output.find(needle) != std::string::npos;
  };
  Expect(WaitUntil([&] { return status_has("1 .M N... 100644 100644 100644"); },
                   std::chrono::seconds(10)),
         "the first push shows the modified file");

  const std::size_t spawns = launcher.spawn_count();
  const project::GitRepository repo(local, launcher);
  const project::GitRepositoryState state =
      project::BuildGitRepositoryStateFromStatus(repo, local, 1, 0);
  Expect(launcher.spawn_count() == spawns, "the sidebar's state was built with no host process");
  Expect(state.entries.size() == 1 && state.entries[0].path.relative_path == "a.txt",
         "from the pushed status");

  const auto added = launcher.Run({"git", "add", "a.txt"}, platform::SubprocessOptions{.cwd = local});
  Expect(added.success(), "git add ran on the host");
  const auto right_after = launcher.CurrentStatus(local);
  Expect(!right_after.has_value() || right_after->output.find("1 M. N...") != std::string::npos,
         "right after the add, the status is either unknown or staged — never the unstaged one");
  Expect(WaitUntil([&] { return status_has("1 M. N..."); }, std::chrono::seconds(10)),
         "and the push computed after it arrives");

  RequireGitCommandSuccess(host, {"commit", "-q", "-m", "on the host"}, "host-side commit");
  Expect(WaitUntil([&] {
           const auto current = launcher.CurrentStatus(local);
           return current.has_value() && current->output.find("1 M.") == std::string::npos &&
                  current->output.find("# branch.head") != std::string::npos;
         },
                   std::chrono::seconds(10)),
         "the host's own commit is noticed and pushed");
  Expect(pushes.load() >= 2, "the host's changes arrive as pushes (" + std::to_string(pushes.load()) + ")");
}

void TestHostProcessExitIsSentWhenItHappens() {
  TemporaryDirectory temp;
  const std::filesystem::path local = temp.path() / "mirror";
  const std::filesystem::path host = temp.path() / "host";
  std::filesystem::create_directories(local);
  std::filesystem::create_directories(host);
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                                remote::HelloRequest{.release = "test", .root = host.string()},
                                &error),
         "connects: " + error);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(local, host),
                                               {.host_paths_readable_locally = true});
  const auto median_ms = [&](const char* script) {
    std::vector<double> ms;
    for (int i = 0; i < 9; ++i) {
      const auto start = std::chrono::steady_clock::now();
      const auto result = launcher.Run({"/bin/sh", "-c", script}, platform::SubprocessOptions{.cwd = local});
      ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
      Expect(result.exit_code == 3, "the exit status arrives: " + std::to_string(result.exit_code));
    }
    std::sort(ms.begin(), ms.end());
    return ms[ms.size() / 2];
  };
  const double control = median_ms("exec >&- 2>&-; sleep 0; exit 3");
  const double slept = median_ms("exec >&- 2>&-; sleep 0.02; exit 3");
  if (!IsSanitizerBuild()) {
    Expect(slept - control < 40.0, "the 20 ms sleep cost " + std::to_string(slept - control) +
                                       " ms over the control (" + std::to_string(control) + " ms)");
  }
}

void TestReadOnlyGitDoesNotTriggerAStatusPush() {
  TemporaryDirectory temp;
  const std::filesystem::path local = temp.path() / "mirror";
  const std::filesystem::path host = temp.path() / "host";
  std::filesystem::create_directories(local);
  InitializeGitRepo(host);
  WriteFile(host / "a.txt", "one\n");
  CommitAll(host, "init", "read-only git");
  WriteFile(host / "a.txt", "two\n");

  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                                remote::HelloRequest{.release = "test", .root = host.string()},
                                &error),
         "connects: " + error);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(local, host),
                                               {.host_paths_readable_locally = true});
  client->SetWatchHandler([](std::uint64_t, std::string) {});
  Expect(client->Call(remote::method::kWatchSubscribe, util::JsonValue(util::JsonObject{}), &error)
             .has_value(),
         "the watch is subscribed: " + error);
  std::atomic<int> pushes{0};
  Expect(client->SubscribeGitStatus([&](const std::string&) { ++pushes; }, &error),
         "git status is subscribed: " + error);
  Expect(WaitUntil([&] { return launcher.CurrentStatus(local).has_value(); }, std::chrono::seconds(10)),
         "the first push arrives");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  const int settled = pushes.load();

  for (int round = 0; round < 6; ++round) {
    for (const std::vector<std::string>& argv :
         {std::vector<std::string>{"git", "diff", "--name-status", "-z", "HEAD"},
          std::vector<std::string>{"git", "log", "-1", "--format=%H"},
          std::vector<std::string>{"git", "--no-optional-locks", "status", "--porcelain=v2"}}) {
      Expect(launcher.Run(argv, platform::SubprocessOptions{.cwd = local}).success(),
             "read-only git ran on the host");
    }
  }
  (void)WaitUntil([&] { return pushes.load() != settled; }, std::chrono::milliseconds(1500));
  Expect(pushes.load() == settled,
         "read-only git caused no status push: " + std::to_string(pushes.load() - settled));
  Expect(client->last_git_generation() == 0, "and no exit carried a git generation");

  Expect(launcher.Run({"git", "add", "a.txt"}, platform::SubprocessOptions{.cwd = local}).success(),
         "git add ran on the host");
  Expect(client->last_git_generation() > 0, "the mutation's exit carried a generation");
  Expect(WaitUntil([&] { return pushes.load() > settled; }, std::chrono::seconds(10)),
         "and its status was pushed");
}

void TestProjectSearchRunsOnTheHostOverTheContentSet() {
  TemporaryDirectory temp;
  const std::filesystem::path local = temp.path() / "mirror";
  const std::filesystem::path host = temp.path() / "host";
  InitializeGitRepo(host);
  WriteFile(host / ".gitignore", "build/\n");
  WriteFile(host / "src/a.txt", "one needle here\n");
  WriteFile(host / "build/out.txt", "needle in an ignored file\n");
  CommitAll(host, "init", "remote search");
  WriteFile(host / "src/b.txt", "a fresh needle the mirror has not pulled\n");
  WriteFile(local / "src/a.txt", "old needle, old needle\n");

  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                                remote::HelloRequest{.release = "test", .root = host.string()},
                                &error),
         "connects: " + error);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(local, host), {});
  const auto search = [&](const project::ProjectSearchHost* search_host) {
    project::ProjectSearchService service;
    service.Start(local, "needle", {},
                  std::make_shared<const std::vector<std::string>>(std::vector<std::string>{"src/a.txt"}),
                  search_host);
    Expect(WaitUntil([&] { return service.WorkerFinished(); }, std::chrono::seconds(20)),
           "the search finishes");
    service.WaitForWorkersIdle();
    return service.TakePendingUpdate();
  };

  const project::ProjectSearchUpdate on_host = search(project::ProjectSearchHostFor(launcher));
  std::vector<std::string> files;
  for (const auto& result : on_host.results) {
    files.push_back(result.relative_path_string + ":" + std::to_string(result.line) + ":" +
                    result.preview);
  }
  std::sort(files.begin(), files.end());
  Expect(on_host.error.empty() && !on_host.searched_local_copy, "searched on the host: " + on_host.error);
  Expect(files.size() == 2 && files[0].find("src/a.txt") == 0 && files[0].find("one needle") != std::string::npos &&
             files[1].find("src/b.txt") == 0,
         "the host's bytes, every content-set file, nothing under build/: " +
             (files.empty() ? std::string("<none>") : files[0]));
  Expect(on_host.total_files == 3, "the denominator is the host's content set (.gitignore, a, b)");

  client->peer().Fail("host went away");
  const project::ProjectSearchUpdate offline = search(project::ProjectSearchHostFor(launcher));
  Expect(offline.searched_local_copy && offline.results.size() == 2 &&
             offline.results[0].preview.find("old needle") != std::string::npos,
         "offline, the local copy is searched — and labelled as such");
}

void TestOverARealSshLink() {
  const char* host = std::getenv("MICROIDE_TEST_SSH_HOST");
  if (host == nullptr || *host == '\0') {
    return;
  }
  const char* server = std::getenv("MICROIDE_TEST_SSH_SERVER");
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({"ssh", "-o", "BatchMode=yes", host, "--",
                                 server != nullptr ? server : "microide-test/microide-server",
                                 "attach"},
                                TestHello(), &error),
         "connects over ssh: " + error);
  remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap("/mirror", "/tmp"), {});
  const auto uname = launcher.Run({"uname", "-n"}, platform::SubprocessOptions{.cwd = "/mirror"});
  Expect(uname.success() && !uname.stdout_text.empty(), "a host process runs: " + uname.stderr_text);
  platform::AsyncSubprocess cat;
  Expect(launcher.StartAsync(cat, {"cat"}, "/mirror", {}) && cat.Write("over ssh\n"), "async");
  std::string seen;
  Expect(WaitUntil([&]() {
           if (auto bytes = cat.Read(4096, 50); bytes.has_value()) seen += *bytes;
           return seen == "over ssh\n";
         },
                   std::chrono::seconds(10)),
         "an adopted process echoes over the link");
  cat.Shutdown(1000);
}

void TestGitRepositoryCreatedOnTheHostIsSeen() {
  TemporaryDirectory temp;
  const std::filesystem::path local = temp.path() / "mirror";
  const std::filesystem::path host = temp.path() / "host";
  std::filesystem::create_directories(local);
  WriteFile(host / "a.txt", "one\n");

  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                                remote::HelloRequest{.release = "test", .root = host.string()}, &error),
         "connects: " + error);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(local, host), {});
  Expect(client->SubscribeGitStatus([](const std::string&) {}, &error), "git status is subscribed: " + error);
  Expect(WaitUntil([&] { return launcher.Availability(local) == project::GitAvailability::NotARepository; },
                   std::chrono::seconds(10)),
         "not a repository yet");
  InitializeGitRepo(host);
  Expect(WaitUntil([&] { return launcher.Availability(local) == project::GitAvailability::Repository; },
                   std::chrono::seconds(20)),
         "the host's git init is noticed");
}

void TestRunReturnsWhenTheLinkDrops() {
  TemporaryDirectory temp;
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                                remote::HelloRequest{.release = "test", .root = temp.path().string()}, &error),
         "connects: " + error);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap({}, {}), {});
  std::atomic<bool> returned{false};
  platform::SubprocessResult result;
  std::thread runner([&] {
    result = launcher.Run({"sleep", "30"}, platform::SubprocessOptions{.timeout_ms = 60000});
    returned = true;
  });
  Expect(WaitUntil([&] { return launcher.spawn_count() == 1; }, std::chrono::seconds(10)), "the command runs");
  client->peer().Fail("simulated link death");
  const bool prompt = WaitUntil([&] { return returned.load(); }, std::chrono::seconds(5));
  runner.join();
  Expect(prompt, "it returns when the link drops, not at its timeout");
  Expect(!result.timed_out && !result.success() &&
             result.stderr_text.find("connection to the host was lost") != std::string::npos,
         "and says why: " + result.stderr_text);
}

}

void RegisterRemoteLauncherTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteLauncher/AProgramOutlivesALinkThatDropsWhileItReattaches",
          TestAProgramOutlivesALinkThatDropsWhileItReattaches);
  AddTest(tests, "RemoteLauncher/PathMapReRootsUnderARootWithATrailingSeparator",
          TestPathMapReRootsUnderARootWithATrailingSeparator);
  AddTest(tests, "RemoteLauncher/ACancelledRunEndsItsHostProcess", TestACancelledRunEndsItsHostProcess);
  AddTest(tests, "RemoteLauncher/RunMapsCwdAndReportsLikeALocalRun",
          TestRunMapsCwdAndReportsLikeALocalRun);
  AddTest(tests, "RemoteLauncher/OutputOfAProgramBeingRegisteredKeepsItsOrder",
          TestOutputOfAProgramBeingRegisteredKeepsItsOrder);
  AddTest(tests, "RemoteLauncher/OutputOfAReleasedProgramIsNotKept", TestOutputOfAReleasedProgramIsNotKept);
  AddTest(tests, "RemoteLauncher/AProgramStartedTooLateIsEnded", TestAProgramStartedTooLateIsEnded);
  AddTest(tests, "RemoteLauncher/TypingTheDyingLinkSwallowedIsSentAgain", TestTypingTheDyingLinkSwallowedIsSentAgain);
  AddTest(tests, "RemoteLauncher/TypingHeldThroughAnOutageComesFirst", TestTypingHeldThroughAnOutageComesFirst);
  AddTest(tests, "RemoteLauncher/AnInputEndedInAnOutageEndsOnTheHost", TestAnInputEndedInAnOutageEndsOnTheHost);
  AddTest(tests, "RemoteLauncher/AProgramIsNotReattachedToARestartedServer",
          TestAProgramIsNotReattachedToARestartedServer);
  AddTest(tests, "RemoteLauncher/WhatWasOpenedOnAReplacedClientIsReattached",
          TestWhatWasOpenedOnAReplacedClientIsReattached);
  AddTest(tests, "RemoteLauncher/ALinkThatDiesAfterTheHelloIsToldOf", TestALinkThatDiesAfterTheHelloIsToldOf);
  AddTest(tests, "RemoteLauncher/StartAsyncAdoptsAHostProcess", TestStartAsyncAdoptsAHostProcess);
  AddTest(tests, "RemoteLauncher/GitMetadataComesFromTheHost", TestGitMetadataComesFromTheHost);
  AddTest(tests, "RemoteLauncher/ProjectSearchRunsOnTheHostOverTheContentSet",
          TestProjectSearchRunsOnTheHostOverTheContentSet);
  AddTest(tests, "RemoteLauncher/GitRepositoryCreatedOnTheHostIsSeen", TestGitRepositoryCreatedOnTheHostIsSeen);
  AddTest(tests, "RemoteLauncher/RunReturnsWhenTheLinkDrops", TestRunReturnsWhenTheLinkDrops);
  AddTest(tests, "RemoteLauncher/HostProcessExitIsSentWhenItHappens",
          TestHostProcessExitIsSentWhenItHappens);
  AddTest(tests, "RemoteLauncher/ReadOnlyGitDoesNotTriggerAStatusPush",
          TestReadOnlyGitDoesNotTriggerAStatusPush);
  AddTest(tests, "RemoteLauncher/GitStatusIsPushedAndNeverStaleAfterAMutation",
          TestGitStatusIsPushedAndNeverStaleAfterAMutation);
  AddTest(tests, "RemoteLauncher/OverARealSshLink", TestOverARealSshLink);
}

}
