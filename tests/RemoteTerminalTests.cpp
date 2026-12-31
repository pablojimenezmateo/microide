#include "TestSupport.h"
#include "RemoteServerTestSupport.h"
#include "TerminalSessionTestAccess.h"
#include "support/HostTerminalList.h"
#include "support/DelayRelay.h"
#include "support/SocketPair.h"
#include "support/TerminalHostMirror.h"

#include "platform/UnixSocket.h"
#include "project/remote/RemoteConnection.h"
#include "project/remote/RemotePeer.h"
#include "project/remote/RemoteProcessLauncher.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerPaths.h"
#include "project/remote/RemoteTerminalChannel.h"
#include "server/TerminalTable.h"
#include "terminal/TerminalHostWire.h"
#include "terminal/TerminalSession.h"
#include "util/JsonValue.h"
#include "util/TextFileIO.h"
#include "support/TerminalScreenText.h"
#include "support/TestPaths.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;
using terminal::TerminalSession;

constexpr remote::RemotePeer::TeardownLimits kPatientTeardown{.stall = std::chrono::minutes(10),
                                                              .total = std::chrono::minutes(10)};
constexpr remote::LinkHeartbeat::Config kNoLinkDeathInATest{
    .interval_ms = std::chrono::milliseconds(kPatientTeardown.total).count()};

std::shared_ptr<remote::RemoteServerClient> Connect(const ShortServerDir& dir,
                                                    remote::RemotePeer::TeardownLimits teardown = {},
                                                    remote::LinkHeartbeat::Config heartbeat = {}) {
  auto client = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
  std::string error;
  Expect(fd >= 0 &&
             client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test"}, &error, teardown, heartbeat),
         "the client connects: " + error);
  return client;
}

std::shared_ptr<remote::RemoteServerClient> ConnectWithRoot(const ShortServerDir& dir,
                                                            const std::filesystem::path& root) {
  auto client = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
  std::string error;
  Expect(fd >= 0 && client->ConnectFds(fd, fd,
                                       remote::HelloRequest{.release = "test", .root = root.string()},
                                       &error),
         "the client connects with a workspace: " + error);
  return client;
}

std::vector<remote::ServerTerminal> ListedTerminals(const ShortServerDir& dir) {
  auto client = Connect(dir);
  std::string error;
  const std::optional<remote::ServerStatus> status = client->Status(&error);
  Expect(status.has_value() && status->terminals.has_value(), "server/status lists terminals: " + error);
  return status.has_value() && status->terminals.has_value() ? status->terminals->rows
                                                             : std::vector<remote::ServerTerminal>{};
}

bool WaitForText(const TerminalSession& session, std::string_view needle) {
  return WaitUntil([&] { return ScreenText(session).find(needle) != std::string::npos; },
                   std::chrono::seconds(15), std::chrono::milliseconds(5));
}

void TypeLine(TerminalSession& session, std::string_view text) {
  for (const char c : text) {
    TerminalSession::KeyPress press;
    press.key = TerminalSession::KeyPress::Key::Char;
    press.codepoint = static_cast<unsigned char>(c);
    (void)session.SendKeyPress(press);
  }
  TerminalSession::KeyPress enter;
  enter.key = TerminalSession::KeyPress::Key::Enter;
  (void)session.SendKeyPress(enter);
}

void TestHostTerminalRunsTheShellOnTheHost() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path host = dir.scratch() / "host" / "project";
  const std::filesystem::path mirror = dir.scratch() / "mirror" / "project";
  std::filesystem::create_directories(host);
  std::filesystem::create_directories(mirror);
  auto client = Connect(dir);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(mirror, host),
                                               {.host_paths_readable_locally = true});
  TerminalSession session;
  Expect(session.Start(launcher, mirror, {}, "sh"), "the host terminal starts");
  Expect(session.is_host_terminal(), "a remote launcher's terminal is a host terminal");

  TypeLine(session, "echo HOST-$((40+2)) \"$PWD\"");
  Expect(WaitForText(session, "HOST-42 " + host.string()), [&] { return std::string("the shell runs on the host, in the host's tree:\n" + ScreenText(session)); });

  TypeLine(session, "printf '\\033]7;file://localhost%s\\a\\033]0;from-host\\a' \"$PWD\"");
  Expect(WaitUntil([&] { return session.Title() == "from-host"; }, std::chrono::seconds(10)), [&] { return std::string("OSC 0 from the host becomes the label; got '" + session.Title() + "'"); });
  Expect(WaitUntil([&] { return session.reported_working_directory() == mirror; },
                   std::chrono::seconds(10)), [&] { return std::string("OSC 7 names the host's directory and arrives as the mirror's: " +
             session.reported_working_directory().string()); });

  session.Resize(11, 53);
  TypeLine(session, "stty size");
  Expect(WaitForText(session, "11 53"), [&] { return std::string("the host's pty took the new size:\n" + ScreenText(session)); });
  Expect(session.rows() == 11 && session.columns() == 53, "the mirror follows the host's size");

  TypeLine(session, "exit");
  Expect(WaitUntil([&] { return !session.running(); }, std::chrono::seconds(10)),
         "the shell exiting on the host ends the terminal");
  session.Stop();
}

void TestAHostTerminalAnswersColourQueriesFromTheClientsTheme() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path host = dir.scratch() / "host" / "project";
  const std::filesystem::path mirror = dir.scratch() / "mirror" / "project";
  std::filesystem::create_directories(host);
  std::filesystem::create_directories(mirror);
  auto client = Connect(dir);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(mirror, host),
                                               {.host_paths_readable_locally = true});
  TerminalSession session;
  Expect(session.Start(launcher, mirror, {}, "sh"), "the host terminal starts");
  TypeLine(session, "echo READY-$((1+1))");
  Expect(WaitForText(session, "READY-2"), "the shell runs");
  terminal::TerminalColors colors;
  colors.background = util::Rgba8{0x12, 0x34, 0x56, 0xff};
  colors.ansi[1] = util::Rgba8{0xab, 0xcd, 0xef, 0xff};
  session.SetColors(colors);
  const auto ask = [&](std::string_view query, std::string_view expected) {
    return WaitUntil(
        [&] {
          TypeLine(session, "stty -echo -icanon min 0 time 10; printf '\\033]" + std::string(query) +
                                "\\033\\\\'; r=$(dd bs=64 count=1 2>/dev/null); stty sane; echo \"GOT${r#*rgb:}\" | "
                                "tr -d '\\033\\\\'");
          return WaitUntil([&] { return ScreenText(session).find("GOT" + std::string(expected)) != std::string::npos; },
                           std::chrono::seconds(3), std::chrono::milliseconds(20));
        },
        std::chrono::seconds(20), std::chrono::milliseconds(10));
  };
  Expect(ask("11;?", "1212/3434/5656"), [&] {
    return std::string("OSC 11 on the host answers the client's background:\n" + ScreenText(session));
  });
  Expect(ask("4;1;?", "abab/cdcd/efef"), [&] {
    return std::string("OSC 4 on the host answers the client's palette:\n" + ScreenText(session));
  });
  session.Stop();
}

void TestHostTerminalCarriesProgramStatusToTheClient() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path host = dir.scratch() / "host" / "project";
  const std::filesystem::path mirror = dir.scratch() / "mirror" / "project";
  std::filesystem::create_directories(host);
  std::filesystem::create_directories(mirror);
  auto client = Connect(dir);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(mirror, host),
                                               {.host_paths_readable_locally = true});
  TerminalSession session;
  Expect(session.Start(launcher, mirror, {}, "sh"), "the host terminal starts");
  const auto states = [&] {
    std::string out;
    for (const terminal::ProgramStatusRecord& record : session.ProgramStatusSnapshot()) {
      out.append(record.id).append("=").append(terminal::ProgramStateName(record.state)).append(" ");
    }
    return out;
  };
  TypeLine(session, "printf '\\033]7501;state=blocked:kind=permission:app=qa\\007\\033]7501;state=done:id=d\\033\\\\'");
  Expect(WaitUntil([&] { return states() == "=blocked d=done "; }, std::chrono::seconds(10)),
         [&] { return "the host's records reach the client; got '" + states() + "'"; });
  const std::vector<terminal::ProgramStatusRecord> records = session.ProgramStatusSnapshot();
  Expect(records.size() == 2 && records[0].kind == terminal::ProgramBlockKind::Permission && records[0].app == "qa",
         "every field crosses the wire");
  TypeLine(session, "printf '\\033]133;A\\007'");
  Expect(WaitUntil([&] { return states() == "d=done "; }, std::chrono::seconds(10)),
         [&] { return "a prompt on the host drops the blocked record; got '" + states() + "'"; });
  TypeLine(session, "printf '\\033]7501;state=working\\007'; exit");
  Expect(WaitUntil([&] { return !session.running(); }, std::chrono::seconds(10)), "the shell exits on the host");
  Expect(WaitUntil([&] { return states() == "d=done "; }, std::chrono::seconds(10)),
         [&] { return "the shell's exit drops the working record and keeps the result; got '" + states() + "'"; });
  session.Stop();
}

void TestHostTerminalBrowserOpensOnTheClient() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path host = dir.scratch() / "host" / "project";
  const std::filesystem::path mirror = dir.scratch() / "mirror" / "project";
  std::filesystem::create_directories(host);
  std::filesystem::create_directories(mirror);
  auto client = Connect(dir);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(mirror, host),
                                               {.host_paths_readable_locally = true});
  TerminalSession session;
  Expect(session.Start(launcher, mirror, {}, "sh"), "the host terminal starts");
  TypeLine(session, "\"$BROWSER\" 'https://example.com/login?code=1&x=y'; echo OPENED=$?");
  Expect(WaitForText(session, "OPENED=0"), [&] { return "the helper reports delivery:\n" + ScreenText(session); });
  std::vector<std::string> requested;
  Await([&] { return !(requested = session.ConsumeHostRequests().open_urls).empty(); },
        "the client receives the request");
  Expect(requested == std::vector<std::string>{"https://example.com/login?code=1&x=y"},
         "exactly the URL: " + requested.front());

  TypeLine(session, "\"$BROWSER\" 'javascript:alert(1)'; echo REFUSED=$?");
  Expect(WaitForText(session, "REFUSED=1"), [&] { return "a script URL is refused:\n" + ScreenText(session); });
  TypeLine(session, "printf 'https://example.com/printed\\n'; echo PRINTED");
  Expect(WaitForText(session, "PRINTED"), "printed text arrives");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  Expect(session.ConsumeHostRequests().open_urls.empty(), "neither the refusal nor printed text opens anything");
  session.Stop();
}

bool AnswerEdit(remote::RemoteServerClient& client, std::uint64_t token, std::optional<std::string> text) {
  util::JsonObject params;
  params["token"] = util::JsonValue(static_cast<std::int64_t>(token));
  if (text.has_value()) {
    params["text"] = util::JsonValue(std::move(*text));
  }
  std::promise<bool> answered;
  client.peer().Request(remote::method::kTermEditDone, util::JsonValue(std::move(params)), remote::Lane::Interactive,
                        [&](std::optional<util::JsonValue> result, std::optional<remote::RemotePeer::RpcError>) {
                          answered.set_value(result.has_value() && (*result)["delivered"].AsBool());
                        });
  std::future<bool> future = answered.get_future();
  return future.wait_for(std::chrono::seconds(10)) == std::future_status::ready && future.get();
}

std::optional<terminal::TerminalHostEdit> WaitForEdit(TerminalSession& session) {
  std::vector<terminal::TerminalHostEdit> edits;
  (void)WaitUntil([&] { return !(edits = session.ConsumeHostRequests().edits).empty(); }, std::chrono::seconds(10),
                  std::chrono::milliseconds(5));
  return edits.empty() ? std::nullopt : std::optional(std::move(edits.front()));
}

void TestHostTerminalEditorEditsOnTheClient() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path host = dir.scratch() / "host" / "project";
  const std::filesystem::path mirror = dir.scratch() / "mirror" / "project";
  std::filesystem::create_directories(host);
  std::filesystem::create_directories(mirror);
  WriteFile(host / "COMMIT_EDITMSG", "first line\n# a comment\n");
  auto client = Connect(dir);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(mirror, host),
                                               {.host_paths_readable_locally = true});
  TerminalSession session;
  Expect(session.Start(launcher, mirror, {}, "sh"), "the host terminal starts");

  TypeLine(session, "\"$EDITOR\" +2 COMMIT_EDITMSG; echo EDITED=$?");
  std::optional<terminal::TerminalHostEdit> edit = WaitForEdit(session);
  Expect(edit.has_value(), [&] { return "the client receives the file:\n" + ScreenText(session); });
  if (!edit.has_value()) {
    session.Stop();
    return;
  }
  Expect(edit->path == (host / "COMMIT_EDITMSG").string() && edit->line == 2 &&
             edit->text == "first line\n# a comment\n",
         "its host path, line and bytes: " + edit->path + ":" + std::to_string(edit->line));
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  Expect(ScreenText(session).find("EDITED=0") == std::string::npos && ScreenText(session).find("EDITED=1") == std::string::npos,
         "and the program waits meanwhile");
  Expect(AnswerEdit(*client, edit->token, "the message\n"), "the answer reaches the program");
  Expect(WaitForText(session, "EDITED=0"), [&] { return "which then goes on:\n" + ScreenText(session); });
  Expect(util::ReadTextFile(host / "COMMIT_EDITMSG") == "the message\n", "with what was saved in the file");
  Expect(!AnswerEdit(*client, edit->token, "again\n"), "a second answer finds nothing waiting");

  TypeLine(session, "\"$EDITOR\" new.txt; echo NEW=$?");
  edit = WaitForEdit(session);
  Expect(edit.has_value() && edit->text.empty() && edit->line == 0, "a missing file arrives empty");
  Expect(edit.has_value() && AnswerEdit(*client, edit->token, std::nullopt), "closed with nothing saved");
  Expect(WaitForText(session, "NEW=0"), "the program goes on");
  Expect(!std::filesystem::exists(host / "new.txt"), "and no file was made");

  TypeLine(session, "\"$EDITOR\" COMMIT_EDITMSG");
  edit = WaitForEdit(session);
  Expect(edit.has_value(), "a third edit arrives");
  TerminalSession::KeyPress interrupt;
  interrupt.key = TerminalSession::KeyPress::Key::Char;
  interrupt.codepoint = 'c';
  interrupt.ctrl = true;
  (void)session.SendKeyPress(interrupt);
  TypeLine(session, "echo GONE-$((6*7))");
  Expect(WaitForText(session, "GONE-42"), [&] { return "Ctrl+C ends the helper:\n" + ScreenText(session); });
  Expect(edit.has_value() && WaitUntil([&] { return !AnswerEdit(*client, edit->token, "late\n"); },
                                       std::chrono::seconds(5)),
         "and its answer is told that nothing waits");
  Expect(util::ReadTextFile(host / "COMMIT_EDITMSG") == "the message\n", "the file is as the last save left it");
  session.Stop();
}

void TestRequestsOfOneTerminalMadeTogetherAllReachItsClient() {
  std::mutex mutex;
  std::vector<std::uint64_t> edits;
  std::vector<std::string> urls;
  TerminalSession client;
  client.ReattachHost(std::make_shared<RecordingChannel>());
  std::promise<void> sending;
  std::promise<void> asked;
  std::once_flag first;
  server::TerminalTable table(server::TerminalTable::Sink{
      .frame = [&](std::uint64_t, std::uint64_t, std::string_view bytes) {
        std::call_once(first, [&] {
          sending.set_value();
          asked.get_future().wait();
        });
        auto frame = terminal::DecodeTerminalHostFrame(bytes);
        std::lock_guard lock(mutex);
        if (frame->edit.has_value()) {
          edits.push_back(frame->edit->token);
        }
        if (frame->open_url.has_value()) {
          urls.push_back(*frame->open_url);
        }
        (void)client.ApplyHostFrame(std::move(*frame));
      }});
  constexpr std::uint64_t kConnection = 1;
  const auto opened = table.Open(kConnection, {.cwd = "/", .command = "", .shell = {"/bin/cat"}, .rows = 24,
                                               .columns = 80, .scrollback_lines = 100});
  Expect(opened.handle != 0, "a terminal opens: " + opened.error);
  sending.get_future().wait();
  for (const std::uint64_t token : {1, 2}) {
    Expect(table.RequestEdit(opened.handle, {.token = token, .path = "/f", .line = 0, .text = ""}) == kConnection,
           "the client is asked to edit");
  }
  Expect(table.RequestOpenUrl(opened.handle, "https://a.example") && table.RequestOpenUrl(opened.handle, "https://b.example"),
         "and to open two pages");
  Expect(table.Attach(kConnection, opened.handle, {.rows = 24, .columns = 80}, false).has_value(),
         "and the client asks for the whole screen again before any of it is sent");
  asked.set_value();
  Await([&] {
    std::lock_guard lock(mutex);
    return edits == std::vector<std::uint64_t>{1, 2} &&
           urls == std::vector<std::string>{"https://a.example", "https://b.example"};
  }, "every request reaches the client: a program waits for each edit's answer");
  const terminal::TerminalHostRequests requests = client.ConsumeHostRequests();
  Expect(requests.edits.size() == 2 && requests.edits[0].token == 1 && requests.edits[1].token == 2 &&
             requests.open_urls == urls,
         "and those that arrive between two looks of the shell are all there at the next");
}

void TestHostTerminalEditorFallsBackAndIsAbandoned() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  const std::filesystem::path bin = dir.scratch() / "bin";
  std::filesystem::create_directories(root);
  std::filesystem::create_directories(bin);
  WriteFile(bin / "sensible-editor", "#!/bin/sh\necho \"terminal-editor $*\" > \"$EDIT_MARK\"\n");
  std::filesystem::permissions(bin / "sensible-editor", std::filesystem::perms::owner_all);
  const std::string mark = (dir.scratch() / "ran").string();
  const std::string prefix = "EDIT_MARK='" + mark + "' PATH='" + bin.string() + "':$PATH ";
  const auto identity = [](const std::filesystem::path& path) { return path; };
  WriteFile(root / "note.txt", "note\n");

  auto client = Connect(dir);
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 24, 80);
  auto channel = remote::RemoteTerminalChannel::Open(
      client, terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}}, session,
      identity);
  Expect(channel != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(session, channel);
  TypeLine(session, prefix + "\"$EDITOR\" note.txt other.txt; echo TWO=$?");
  Expect(WaitForText(session, "TWO=0"), [&] { return "two files go to the terminal editor:\n" + ScreenText(session); });
  Expect(util::ReadTextFile(mark) == "terminal-editor note.txt other.txt\n", "both of them");

  TypeLine(session, "\"$EDITOR\" note.txt; echo LEFT=$?");
  const std::optional<terminal::TerminalHostEdit> edit = WaitForEdit(session);
  Expect(edit.has_value(), "an edit arrives");
  channel->Leave(terminal::HostLeave::Detach);
  TerminalSessionTestAccess::EnterHostMode(session, nullptr);

  TerminalSession again;
  TerminalSessionTestAccess::Reset(again, 24, 80);
  auto reattached = remote::RemoteTerminalChannel::Attach(client, channel->handle(), again, identity);
  Expect(reattached != nullptr, "the terminal is attached again");
  TerminalSessionTestAccess::EnterHostMode(again, reattached);
  Expect(WaitForText(again, "LEFT=1"), [&] { return "the program stopped waiting, and failed:\n" + ScreenText(again); });
  Expect(util::ReadTextFile(root / "note.txt") == "note\n", "leaving the file alone");
  Expect(edit.has_value() && !AnswerEdit(*client, edit->token, "late\n"), "its answer finds nothing waiting");
  reattached->Leave(terminal::HostLeave::EndIfLast);
  TerminalSessionTestAccess::EnterHostMode(again, nullptr);
}

void TestHostTerminalSurvivesADroppedConnection() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  const auto identity = [](const std::filesystem::path& path) { return path; };

  std::uint64_t handle = 0;
  {
    auto first = Connect(dir);
    TerminalSession session;
    TerminalSessionTestAccess::Reset(session, 24, 80);
    auto channel = remote::RemoteTerminalChannel::Open(
        first, terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}},
        session, identity);
    Expect(channel != nullptr, "the terminal opens");
    TerminalSessionTestAccess::EnterHostMode(session, channel);
    TypeLine(session, "echo before-$((1+1)); sleep 1; echo while-detached-$((2+3))");
    Expect(WaitForText(session, "before-2"), [&] { return std::string("output before the drop:\n" + ScreenText(session)); });
    handle = channel->handle();
    Expect(handle != 0, "the open was answered");
    first->peer().Fail("link dropped");
    Expect(WaitUntil([&] { return !session.running(); }, std::chrono::seconds(5)),
           "the dropped link shows as an ended session");
    Expect(ScreenText(session).find("unreachable") == std::string::npos,
           "an outage writes its line when it ends, not when it starts");
    TerminalSessionTestAccess::EnterHostMode(session, nullptr);
  }

  auto second = Connect(dir);
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 24, 80);
  auto channel = remote::RemoteTerminalChannel::Attach(second, handle, session, identity);
  Expect(channel != nullptr, "the reattach is sent");
  TerminalSessionTestAccess::EnterHostMode(session, channel);
  Expect(WaitForText(session, "before-2"), "the reattached screen has the earlier output");
  Expect(WaitForText(session, "while-detached-5"), [&] { return std::string("and what the shell printed while detached:\n" + ScreenText(session)); });
  TypeLine(session, "echo after-$((3+4))");
  Expect(WaitForText(session, "after-7"), "and it takes input again");
  const std::string text = ScreenText(session);
  Expect(text.find("before-2") == text.rfind("before-2"),
         "nothing is duplicated by the reattach:\n" + text);
  session.Stop();
}

void TestPredictionLeadsTheEchoByARoundTrip() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  const auto identity = [](const std::filesystem::path& path) { return path; };
  constexpr auto kRtt = std::chrono::milliseconds(150);

  DelayRelay relay(platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path())), kRtt);
  Expect(relay.ok(), "the relay is up");
  auto client = remote::RemoteServerClient::Create();
  const int fd = relay.TakeClientFd();
  std::string error;
  const auto hello_start = std::chrono::steady_clock::now();
  Expect(client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test"}, &error),
         "the client connects through the relay: " + error);
  Expect(std::chrono::steady_clock::now() - hello_start >= kRtt * 9 / 10,
         "the hello took a round trip: the relay delays");

  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 6, 60);
  session.SetPredictionMode(terminal::TerminalPredictionOverlay::Mode::Always);
  auto channel = remote::RemoteTerminalChannel::Open(
      client, terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}},
      session, identity);
  Expect(channel != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(session, channel);
  TypeLine(session, "PS1='rea''dy> '");
  Expect(WaitForText(session, "ready> "), [&] { return std::string("the prompt arrives:\n" + ScreenText(session)); });

  const auto type = [&](char32_t c) {
    TerminalSession::KeyPress press;
    press.key = TerminalSession::KeyPress::Key::Char;
    press.codepoint = c;
    (void)session.SendKeyPress(press);
  };
  const auto typed_at = std::chrono::steady_clock::now();
  type(U'q');
  Expect(session.PendingPredictions() == 1 && ScreenText(session).find("ready> q") != std::string::npos,
         "the keystroke is drawn in its own call, before any round trip");
  Expect(WaitUntil([&] { return session.PendingPredictions() == 0; }, std::chrono::seconds(10),
                   std::chrono::milliseconds(2)),
         "the echo confirms it");
  const auto confirmed_after = std::chrono::steady_clock::now() - typed_at;
  Expect(confirmed_after >= kRtt * 9 / 10,
         "and the confirmation took the round trip it had to (" +
             std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(confirmed_after).count()) +
             " ms)");

  relay.SetServerStalled(true);
  type(U'w');
  std::this_thread::sleep_for(kRtt * 3);
  Expect(session.PendingPredictions() == 1, "a stalled server leaves the prediction pending");
  Expect(ScreenText(session).find("ready> qw") != std::string::npos,
         "and still drawn (" + TerminalSessionTestAccess::PredictionState(session) + "):\n" +
             ScreenText(session));
  relay.SetServerStalled(false);
  Expect(WaitUntil([&] { return session.PendingPredictions() == 0; }, std::chrono::seconds(10),
                   std::chrono::milliseconds(2)),
         "it confirms once the server answers again");
  Expect(ScreenText(session).find("ready> qw") != std::string::npos, "with the same text");
  session.Stop();
  channel.reset();
}

void TestWarmReattachKeepsTheMirrorAndDuplicatesNothing() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  const auto identity = [](const std::filesystem::path& path) { return path; };

  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 6, 60);
  TerminalSessionTestAccess::SetDetachGrace(session, std::chrono::milliseconds(0));
  auto first = Connect(dir);
  auto channel = remote::RemoteTerminalChannel::Open(
      first, terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}},
      session, identity);
  Expect(channel != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(session, channel);
  TypeLine(session, "for i in $(seq 1 20); do echo early-$i; done; sleep 1; echo late-$((6*7))");
  Expect(WaitForText(session, "early-20"), [&] { return std::string("the early output arrives:\n" + ScreenText(session)); });
  const std::uint64_t handle = channel->handle();
  first->peer().Fail("link dropped");
  Expect(WaitUntil([&] { return !session.running(); }, std::chrono::seconds(5)), "the link drops");
  const auto resume = session.host_resume_point();
  Expect(resume.has_value(), "a mirrored session has a resume point");

  auto second = Connect(dir);
  auto reattached = remote::RemoteTerminalChannel::Attach(second, handle, session, identity, resume);
  Expect(reattached != nullptr, "the warm reattach is sent");
  session.ReattachHost(reattached);
  Expect(WaitForText(session, "late-42"), [&] { return std::string("what the shell printed while detached arrives:\n" +
                                              ScreenText(session)); });
  const std::string text = ScreenText(session);
  for (const char* line : {"early-1\n", "early-20", "late-42"}) {
    Expect(text.find(line) != std::string::npos && text.find(line) == text.rfind(line),
           std::string("exactly one '") + line + "':\n" + text);
  }
  Expect(text.find("[the host was unreachable for ") != std::string::npos &&
             text.find("the connection closed]") != std::string::npos,
         "the kept scrollback says where the link dropped and for how long:\n" + text);
  TypeLine(session, "echo again-$((1+1))");
  Expect(WaitForText(session, "again-2"), "and it takes input on the new connection");
  session.Stop();
  channel.reset();
}

void TestTwoClientsTakeTheSizeByClaimingItWithoutTyping() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  const auto identity = [](const std::filesystem::path& path) { return path; };

  auto first = Connect(dir);
  TerminalSession small;
  TerminalSessionTestAccess::Reset(small, 10, 40);
  auto channel_small = remote::RemoteTerminalChannel::Open(
      first, terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}}, small,
      identity);
  Expect(channel_small != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(small, channel_small);
  small.Resize(10, 40);
  Expect(WaitUntil([&] { return channel_small->handle() != 0; }, std::chrono::seconds(10)), "the open is answered");

  auto second = Connect(dir);
  TerminalSession large;
  TerminalSessionTestAccess::Reset(large, 20, 80);
  auto channel_large = remote::RemoteTerminalChannel::Attach(second, channel_small->handle(), large, identity);
  Expect(channel_large != nullptr, "the second client attaches");
  TerminalSessionTestAccess::EnterHostMode(large, channel_large);
  channel_large->ClaimSize();
  const auto at = [](const TerminalSession& session, std::size_t rows, std::size_t columns) {
    return session.rows() == rows && session.columns() == columns;
  };
  Expect(WaitUntil([&] { return at(small, 20, 80) && at(large, 20, 80); }, std::chrono::seconds(10)),
         "a claim made as it attaches takes the pty to the claimant's size, not the smaller pane's");
  channel_small->ClaimSize();
  Expect(WaitUntil([&] { return at(small, 10, 40) && at(large, 10, 40); }, std::chrono::seconds(10)),
         "the other client claims it back without a keystroke");
  channel_large->ClaimSize();
  Expect(WaitUntil([&] { return at(small, 20, 80) && at(large, 20, 80); }, std::chrono::seconds(10)),
         "and so on: the size follows the latest claim");
  TypeLine(small, "stty size");
  Expect(WaitForText(small, "10 40"), [&] {
    return std::string("typing still takes the size, as before claims existed:\n") + ScreenText(small);
  });
  small.Stop();
  large.Stop();
}

void TestAClientThatAttachesAndNeverResizesCountsTowardTheSharedSize() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  const auto identity = [](const std::filesystem::path& path) { return path; };

  auto first = Connect(dir);
  TerminalSession large;
  TerminalSessionTestAccess::Reset(large, 20, 80);
  auto channel_large = remote::RemoteTerminalChannel::Open(
      first, terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}}, large,
      identity);
  Expect(channel_large != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(large, channel_large);
  Expect(WaitUntil([&] { return channel_large->handle() != 0; }, std::chrono::seconds(10)), "the open is answered");

  auto second = Connect(dir);
  TerminalSession small;
  TerminalSessionTestAccess::Reset(small, 10, 40);
  auto channel_small = remote::RemoteTerminalChannel::Attach(second, channel_large->handle(), small, identity);
  Expect(channel_small != nullptr, "the second client attaches");
  TerminalSessionTestAccess::EnterHostMode(small, channel_small);
  Expect(WaitUntil([&] { return large.rows() == 10 && large.columns() == 40; }, std::chrono::seconds(10)),
         [&] {
           return "the attach alone counts the smaller pane, without a resize: the first client is at " +
                  std::to_string(large.rows()) + "x" + std::to_string(large.columns());
         });
  large.Stop();
  small.Stop();
}

void TestTwoClientsShareAHostTerminalAtTheSizeOfTheOneTyping() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  const auto identity = [](const std::filesystem::path& path) { return path; };

  auto first = Connect(dir);
  TerminalSession a;
  TerminalSessionTestAccess::Reset(a, 20, 80);
  auto channel_a = remote::RemoteTerminalChannel::Open(
      first, terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}},
      a, identity);
  Expect(channel_a != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(a, channel_a);
  a.Resize(20, 80);
  Expect(WaitUntil([&] { return channel_a->handle() != 0; }, std::chrono::seconds(10)), "the open is answered");
  const std::uint64_t handle = channel_a->handle();

  auto second = Connect(dir);
  TerminalSession b;
  TerminalSessionTestAccess::Reset(b, 10, 40);
  auto channel_b = remote::RemoteTerminalChannel::Attach(second, handle, b, identity);
  Expect(channel_b != nullptr, "the second client attaches");
  TerminalSessionTestAccess::EnterHostMode(b, channel_b);
  b.Resize(10, 40);
  Expect(WaitUntil([&] { return a.rows() == 10 && a.columns() == 40; }, std::chrono::seconds(10)),
         "until someone types, the pty is the smaller pane and the larger client mirrors it");

  TypeLine(a, "echo ready-$((1+1)); stty size");
  Expect(WaitForText(a, "ready-2"), [&] { return std::string("the first client sees its shell (handle " +
                                        std::to_string(channel_a->handle()) + ", " +
                                        std::to_string(channel_a->received_bytes()) + " frame bytes):\n" +
                                        ScreenText(a)); });
  Expect(WaitForText(a, "20 80") && WaitForText(b, "ready-2"),
         [&] { return std::string("typing takes the pty to the typist's pane, and both see it:\n" + ScreenText(a)); });
  Expect(WaitUntil([&] { return b.rows() == 20 && b.columns() == 80; }, std::chrono::seconds(5)),
         "the smaller client mirrors the typist's size");

  TypeLine(b, "stty size");
  Expect(WaitForText(b, "10 40") && WaitForText(a, "10 40"), [&] { return std::string("the pty follows whoever typed last:\n" + ScreenText(a)); });
  Expect(WaitUntil([&] { return a.rows() == 10 && a.columns() == 40; }, std::chrono::seconds(5)),
         "and the larger client mirrors it");
  TypeLine(a, "echo from-a-$((2+3))");
  Expect(WaitForText(b, "from-a-5"), [&] { return std::string("what one client types, the other sees:\n" + ScreenText(b)); });
  (void)a.ConsumeBell();
  (void)b.ConsumeBell();
  TypeLine(b, "printf '\\a'");
  Expect(WaitUntil([&] { return a.ConsumeBell(); }, std::chrono::seconds(5)) &&
             WaitUntil([&] { return b.ConsumeBell(); }, std::chrono::seconds(5)),
         "a bell rings for both clients, not only the first frame's");

  TerminalSessionTestAccess::EnterHostMode(b, nullptr);
  channel_b.reset();
  Expect(second->peer().Flush(std::chrono::seconds(5), std::chrono::seconds(5)), "the second client's close is sent");
  second.reset();
  Expect(WaitUntil([&] { return a.rows() == 20 && a.columns() == 80; }, std::chrono::seconds(20)),
         "the host detaches the second client and the remaining one's view is its own size again");
  TypeLine(a, "stty size");
  Expect(WaitForText(a, "20 80"), [&] { return std::string("the remaining client gets its room back:\n" + ScreenText(a)); });
  a.Stop();
}

void TestAnAttachedClientAcksTheCreditTheTerminalHas() {
  for (const std::string_view reply : {"true", "{}", R"({"credit_bytes": 0})", R"({"credit_bytes": "16384"})"}) {
    Expect(!remote::CreditFromJson(*util::ParseJson(reply)).has_value(), "no credit is read from " + std::string(reply));
  }
  constexpr std::size_t kSmallestCredit = 16 * 1024;
  ShortServerDir dir;
  StartServer(dir);
  const auto identity = [](const std::filesystem::path& path) { return path; };
  auto opener = Connect(dir);
  TerminalSession opened;
  TerminalSessionTestAccess::Reset(opened, 24, 80);
  auto opener_channel = remote::RemoteTerminalChannel::Open(
      opener, terminal::HostTerminalSource::OpenRequest{.shell = {"sh"}, .credit_bytes = kSmallestCredit}, opened,
      identity);
  Expect(opener_channel != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(opened, opener_channel);
  Expect(WaitUntil([&] { return opener_channel->handle() != 0; }, std::chrono::seconds(10)), "it is answered");

  auto client = Connect(dir);
  TerminalSession attached;
  TerminalSessionTestAccess::Reset(attached, 24, 80);
  auto channel = remote::RemoteTerminalChannel::Attach(client, opener_channel->handle(), attached, identity);
  Expect(channel != nullptr, "a second client attaches");
  TerminalSessionTestAccess::EnterHostMode(attached, channel);
  TypeLine(attached,
           "p() { i=0; while [ $i -lt 60 ]; do printf '%070d\\n' $i; i=$((i+1)); done; echo batch-$(($1+1000)); }");
  for (int batch = 0; batch < 10; ++batch) {
    TypeLine(attached, "p " + std::to_string(batch));
    Expect(WaitForText(attached, "batch-" + std::to_string(1000 + batch)),
           [&] { return "each batch arrives before the next is asked for:\n" + ScreenText(attached); });
  }
  Expect(channel->received_bytes() > kSmallestCredit,
         [&] { return "the client was sent more than one credit: " + std::to_string(channel->received_bytes()); });
  Expect(ScreenText(attached).find("not received yet") == std::string::npos, [&] {
    return "and no line was held back, since it acked in step with the terminal's credit:\n" + ScreenText(attached);
  });
}

void TestScrollingUpFetchesOlderHostHistory() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  const auto identity = [](const std::filesystem::path& path) { return path; };

  auto first = Connect(dir);
  std::uint64_t handle = 0;
  {
    TerminalSession writer;
    TerminalSessionTestAccess::Reset(writer, 10, 40);
    auto channel = remote::RemoteTerminalChannel::Open(
        first,
        terminal::HostTerminalSource::OpenRequest{
            .working_directory = root, .shell = {"sh"}, .scrollback_lines = 5000,
            .prefetch_lines = 100},
        writer, identity);
    Expect(channel != nullptr, "the terminal opens");
    TerminalSessionTestAccess::EnterHostMode(writer, channel);
    TypeLine(writer, "i=1; while [ $i -le 1500 ]; do echo row-$i; i=$((i+1)); done; echo done-$((2*2))");
    Expect(WaitForText(writer, "done-4"), [&] { return std::string("the output is written:\n" + ScreenText(writer)); });
    handle = channel->handle();
    first->peer().Fail("detach");
    TerminalSessionTestAccess::EnterHostMode(writer, nullptr);
  }

  auto second = Connect(dir);
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 10, 40);
  session.SetMaxScrollbackLines(5000);
  auto channel = remote::RemoteTerminalChannel::Attach(second, handle, session, identity);
  Expect(channel != nullptr, "the reattach is sent");
  TerminalSessionTestAccess::EnterHostMode(session, channel);
  Expect(WaitForText(session, "done-4"), "the attach shows the screen");
  const auto rows = [&]() {
    std::vector<int> numbers;
    for (const auto& line : session.SnapshotLines()) {
      std::string text;
      for (const auto& cell : line.cells) {
        text += cell.DisplayText();
      }
      if (const std::size_t at = text.find("row-"); at != std::string::npos &&
                                                     text.find("echo") == std::string::npos) {
        numbers.push_back(std::stoi(text.substr(at + 4)));
      }
    }
    return numbers;
  };
  Expect(WaitUntil([&] { return !rows().empty(); }, std::chrono::seconds(10)), [&] { return std::string("the attach mirrors the prefetched rows:\n" + ScreenText(session)); });
  const std::vector<int> prefetched = rows();
  Expect(!prefetched.empty() && prefetched.size() < 200 && prefetched.front() > 1000,
         "only the newest history was prefetched (" + std::to_string(prefetched.size()) + " rows)");
  const std::uint64_t trim_before = session.ScrollbackTrimTotal();
  for (int page = 0; page < 10; ++page) {
    const std::size_t held = session.SnapshotLines().size();
    session.RequestOlderHostHistory();
    if (!WaitUntil([&] { return session.SnapshotLines().size() > held; }, std::chrono::seconds(3))) {
      break;
    }
  }
  const std::vector<int> numbers = rows();
  bool contiguous = numbers.size() == 1500;
  for (std::size_t i = 0; contiguous && i < numbers.size(); ++i) {
    contiguous = numbers[i] == static_cast<int>(i) + 1;
  }
  Expect(contiguous, "every row, once, in order: got " + std::to_string(numbers.size()) +
                         " rows from " + std::to_string(numbers.empty() ? 0 : numbers.front()));
  Expect(session.ScrollbackTrimTotal() < trim_before, "the prepended rows took the trim total down");
  Expect(numbers.empty() || numbers.front() == 1, "paging reached the host's first line");
  session.Stop();
}

void TestServerStatusListsTerminalsAcrossRoots() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root_a = dir.scratch() / "a";
  const std::filesystem::path root_b = dir.scratch() / "b";
  std::filesystem::create_directories(root_a);
  std::filesystem::create_directories(root_b);
  const auto identity = [](const std::filesystem::path& path) { return path; };
  const auto open = [&](const std::shared_ptr<remote::RemoteServerClient>& client, TerminalSession& session,
                        const std::filesystem::path& cwd) {
    TerminalSessionTestAccess::Reset(session, 24, 80);
    auto channel = remote::RemoteTerminalChannel::Open(
        client, terminal::HostTerminalSource::OpenRequest{.root = cwd, .working_directory = cwd, .shell = {"sh"}},
        session, identity);
    Expect(channel != nullptr, "the terminal opens");
    TerminalSessionTestAccess::EnterHostMode(session, channel);
    return channel;
  };

  auto a = ConnectWithRoot(dir, root_a);
  TerminalSession attached;
  auto attached_channel = open(a, attached, root_a);
  TypeLine(attached, "printf '\\033]7;file://localhost%s\\a' \"$PWD\"; echo cwd-$((1+1))");
  Expect(WaitForText(attached, "cwd-2"), [&] { return std::string("the shell answers:\n" + ScreenText(attached)); });
  TerminalSession exited;
  auto exited_channel = open(a, exited, root_a);
  TypeLine(exited, "exit");
  Expect(WaitUntil([&] { return !exited.running(); }, std::chrono::seconds(10)), "the second shell exits");
  Expect(exited.host_status().shell_exited, "and the session knows its shell ended (not its link)");

  std::uint64_t detached_handle = 0;
  {
    auto b = ConnectWithRoot(dir, root_b);
    TerminalSession left;
    auto left_channel = open(b, left, root_b);
    TypeLine(left, "echo left-$((2+2))");
    Expect(WaitForText(left, "left-4"), "the third shell answers");
    detached_handle = left_channel->handle();
    b->peer().Fail("link dropped");
    Expect(WaitUntil([&] { return !left.running(); }, std::chrono::seconds(5)), "its link is gone");
    Expect(!left.host_status().shell_exited, "a lost link is not an exited shell");
    TerminalSessionTestAccess::EnterHostMode(left, nullptr);
  }

  std::vector<remote::ServerTerminal> rows;
  Expect(WaitUntil(
             [&] {
               rows = ListedTerminals(dir);
               const remote::ServerTerminal* row = Listed(rows, attached_channel->handle());
               const remote::ServerTerminal* gone = Listed(rows, detached_handle);
               return row != nullptr && row->cwd == root_a.string() && gone != nullptr && gone->clients == 0;
             },
             std::chrono::seconds(10)),
         "the listing catches up with the OSC 7 directory and the dropped link");
  Expect(rows.size() == 3, "three terminals listed: " + std::to_string(rows.size()));
  const remote::ServerTerminal* row = Listed(rows, attached_channel->handle());
  Expect(row != nullptr && row->root == root_a.string() && row->clients == 1 && !row->exited,
         "an attached terminal: its root, its directory, one client");
  row = Listed(rows, exited_channel->handle());
  Expect(row != nullptr && row->root == root_a.string() && row->exited,
         "an exited one is still listed (its output is kept until seen), marked exited");
  row = Listed(rows, detached_handle);
  Expect(row != nullptr && row->root == root_b.string() && row->clients == 0 && !row->exited,
         "a detached one under its own root, attached to nobody");

  std::string error;
  const std::optional<util::JsonValue> raw =
      a->Call(remote::method::kServerStatus, util::JsonValue(util::JsonObject{}), &error);
  Expect(raw.has_value(), "the raw reply: " + error);
  std::int64_t root_a_count = -1;
  for (const util::JsonValue& workspace : (*raw)["workspaces"].AsArray()) {
    if (workspace["root"].AsString() == root_a.string()) {
      root_a_count = workspace["terminals"].AsInt(-1);
    }
  }
  Expect(root_a_count == 2, "the workspace's terminal count comes from the listing: " +
                                std::to_string(root_a_count));

  const std::optional<remote::ServerTerminals> listed = a->Terminals(&error);
  Expect(listed.has_value() && listed->complete && listed->rows == ListedTerminals(dir),
         "term/list gives the rows server/status gives, by the same encoding: " + error);
  attached.Stop();
  exited.Stop();
}

void TestATerminalRowRoundTripsThroughItsOneEncoding() {
  const remote::ServerTerminal full{.handle = 7,
                                    .root = "/srv/p",
                                    .cwd = "/srv/p/sub",
                                    .command = "vim",
                                    .clients = 2,
                                    .exited = false,
                                    .pid = 4242,
                                    .scrollback_lines = 1800,
                                    .figures = {.rss_bytes = 1 << 20, .cpu_permille = 15}};
  const remote::ServerTerminal bare{.handle = 8, .root = "/srv/q", .exited = true};
  const std::optional<remote::ServerTerminals> decoded = remote::ServerTerminalsFromJson(
      *util::ParseJson(util::SerializeJson(remote::ToJson(std::vector<remote::ServerTerminal>{full, bare}))));
  Expect(decoded.has_value() && decoded->complete && decoded->rows == std::vector<remote::ServerTerminal>{full, bare},
         "every field a row carries, and every field it leaves out, comes back as it went");
  Expect(!remote::ServerTerminalsFromJson(util::JsonValue(util::JsonObject{})).has_value(),
         "a reply whose terminals are not a list is not a listing");
}

void TestServerStatusDecoderTrustsNothing() {
  const auto parse = [](std::string_view text) {
    const std::optional<util::JsonValue> json = util::ParseJson(text);
    Expect(json.has_value(), "test JSON parses");
    return remote::ServerStatusFromJson(*json);
  };
  Expect(!parse(R"({"daemon_epoch":"e1","terminals":3})").terminals.has_value(),
         "an older server's count is not a listing");
  Expect(!parse(R"({"daemon_epoch":"e1"})").terminals.has_value(), "nor is a missing key");
  Expect(parse(R"([1,2])").daemon_epoch.empty(), "a non-object reply reads as nothing reported");
  const remote::ServerStatus status = parse(R"({
    "daemon_epoch": "e1",
    "session_survival": {"kill_user_processes": true},
    "terminals": [
      {"handle": 7, "root": "/srv/p", "cwd": "/srv/p/sub", "clients": 0, "exited": false},
      {"handle": 0, "root": "/srv/p", "clients": 0},
      {"handle": -4, "root": "/srv/p", "clients": 0},
      {"handle": 9007199254740993, "root": "/srv/p", "clients": 0},
      {"handle": "8", "root": "/srv/p", "clients": 0},
      {"handle": 9, "root": 12, "clients": 0},
      {"handle": 10, "root": "/srv/p", "clients": -1},
      {"handle": 11, "root": "/srv/p"},
      {"handle": 12, "root": "", "cwd": 5, "clients": 2, "exited": "yes"},
      "not a row"
    ]})");
  Expect(status.daemon_epoch == "e1", "the epoch");
  Expect(status.session_survival.has_value() && status.session_survival->kill_user_processes,
         "the survival report");
  Expect(status.terminals.has_value() && !status.terminals->complete, "and the listing says rows were dropped, so a missing handle proves nothing");
  Expect(parse(R"({"terminals":[{"handle":7,"root":"/srv/p","clients":0}]})").terminals->complete,
         "a listing whose every row decodes is complete");
  Expect(status.terminals.has_value() && status.terminals->rows.size() == 2,
         "only the two usable rows survive: " +
             std::to_string(status.terminals.has_value() ? status.terminals->rows.size() : 0));
  if (status.terminals.has_value() && status.terminals->rows.size() == 2) {
    Expect((status.terminals->rows)[0] == remote::ServerTerminal{.handle = 7, .root = "/srv/p",
                                                            .cwd = "/srv/p/sub", .clients = 0,
                                                            .exited = false},
           "a whole row decodes as sent");
    Expect((status.terminals->rows)[1] == remote::ServerTerminal{.handle = 12, .root = "", .cwd = "",
                                                            .clients = 2, .exited = false},
           "a mistyped cwd or exited flag reads as not reported");
  }
  std::string many = R"({"terminals":[)";
  for (int i = 1; i <= 1000; ++i) {
    many += (i > 1 ? "," : "") + std::string(R"({"handle":)") + std::to_string(i) +
            R"(,"root":"/r","clients":0})";
  }
  many += "]}";
  Expect(parse(many).terminals->rows.size() == remote::kMaxListedTerminals && !parse(many).terminals->complete,
         "a flood is capped, and the capped listing is not complete");
}

void TestADetachedTerminalHoldsAnOnDemandServer() {
  ShortServerDir dir;
  std::uint64_t handle = 0;
  {
    auto client = remote::RemoteServerClient::Create();
    std::string error;
    Expect(client->ConnectCommand({ServerBinary(), "attach", "--socket-dir", dir.path().string(),
                                   "--idle-timeout-ms", "100"},
                                  remote::HelloRequest{.release = "test"}, &error),
           "an on-demand server through attach: " + error);
    TerminalSession session;
    TerminalSessionTestAccess::Reset(session, 24, 80);
    auto channel = remote::RemoteTerminalChannel::Open(
        client, terminal::HostTerminalSource::OpenRequest{.shell = {"sh"}}, session,
        [](const std::filesystem::path& path) { return path; });
    Expect(channel != nullptr, "the terminal opens");
    TerminalSessionTestAccess::EnterHostMode(session, channel);
    TypeLine(session, "sleep 1; exit");
    Expect(WaitUntil([&] { return channel->handle() != 0; }, std::chrono::seconds(10)), "it is answered");
    handle = channel->handle();
    channel->Leave(terminal::HostLeave::Detach);
    TerminalSessionTestAccess::EnterHostMode(session, nullptr);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(2000));
  std::vector<remote::ServerTerminal> rows = ListedTerminals(dir);
  Expect(Listed(rows, handle) != nullptr, "the server outlived its idle timeout and still holds the terminal");
  std::string last_seen = "never listed";
  const bool exited = WaitUntil(
             [&] {
               rows = ListedTerminals(dir);
               const remote::ServerTerminal* row = Listed(rows, handle);
               last_seen = row == nullptr ? "not listed (" + std::to_string(rows.size()) + " rows)"
                                          : "listed, clients=" + std::to_string(row->clients) +
                                                " exited=" + (row->exited ? "yes" : "no") +
                                                " command='" + row->command + "'";
               return row != nullptr && row->exited;
             },
             std::chrono::seconds(20), std::chrono::milliseconds(100));
  Expect(exited, "the shell exits while detached, and its terminal is still listed: " + last_seen);
  const remote::ServerTerminal* row = Listed(rows, handle);
  Expect(row != nullptr && row->clients == 0 && row->root.empty(),
         "exited while detached, attached to nobody, under no workspace");
}

template <typename Go>
void ExpectAQueuedCloseReachesTheHost(Go&& go, const std::string& what) {
  ShortServerDir dir;
  StartServer(dir);
  std::uint64_t handle = 0;
  {
    auto client = Connect(dir, kPatientTeardown, kNoLinkDeathInATest);
    TerminalSession session;
    TerminalSessionTestAccess::Reset(session, 24, 80);
    auto channel = remote::RemoteTerminalChannel::Open(
        client, terminal::HostTerminalSource::OpenRequest{.shell = {"sh"}}, session,
        [](const std::filesystem::path& path) { return path; });
    Expect(channel != nullptr, "the terminal opens");
    TerminalSessionTestAccess::EnterHostMode(session, channel);
    Expect(WaitUntil([&] { return channel->handle() != 0; }, std::chrono::seconds(10)), "it is answered");
    handle = channel->handle();
    constexpr int kBacklogFrames = 20000;
    util::JsonObject ack;
    ack["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
    ack["bytes"] = util::JsonValue(static_cast<std::int64_t>(0));
    const util::JsonValue params(std::move(ack));
    for (int i = 0; i < kBacklogFrames; ++i) {
      client->peer().Notify(remote::method::kTermAck, params);
    }
    channel->Leave(terminal::HostLeave::EndIfLast);
    TerminalSessionTestAccess::EnterHostMode(session, nullptr);
    go(client);
  }
  const bool closed = WaitUntil([&] { return Listed(ListedTerminals(dir), handle) == nullptr; },
                                kPatientTeardown.total, std::chrono::milliseconds(100));
  Expect(closed, what);
}

void TestAClosedTerminalIsClosedOnTheHostWhenTheClientGoesAtOnce() {
  ExpectAQueuedCloseReachesTheHost([](const std::shared_ptr<remote::RemoteServerClient>&) {},
                                   "the close queued before the client went reached the host");
}

void TestAClosedTerminalIsClosedOnTheHostWhenTheConnectionIsClosedAtOnce() {
  ExpectAQueuedCloseReachesTheHost(
      [](const std::shared_ptr<remote::RemoteServerClient>& client) {
        remote::RemoteConnection(client).Close(remote::kUserDisconnectReason);
      },
      "the close queued before the user disconnected reached the host");
}

void TestADetachThatKeepsTheConnectionReleasesTheTerminal() {
  ShortServerDir dir;
  StartServer(dir);
  auto client = Connect(dir);
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 24, 80);
  auto channel = remote::RemoteTerminalChannel::Open(
      client, terminal::HostTerminalSource::OpenRequest{.shell = {"sh"}}, session,
      [](const std::filesystem::path& path) { return path; });
  Expect(channel != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(session, channel);
  Expect(WaitUntil([&] { return channel->handle() != 0; }, std::chrono::seconds(10)), "it is answered");
  const std::uint64_t handle = channel->handle();
  {
    const std::vector<remote::ServerTerminal> rows = ListedTerminals(dir);
    const remote::ServerTerminal* row = Listed(rows, handle);
    Expect(row != nullptr && row->clients == 1, "attached: one client");
  }
  channel->Leave(terminal::HostLeave::Detach);
  TerminalSessionTestAccess::EnterHostMode(session, nullptr);
  Expect(client->connected(), "the connection stays up");
  std::vector<remote::ServerTerminal> rows;
  Expect(WaitUntil(
             [&] {
               rows = ListedTerminals(dir);
               const remote::ServerTerminal* row = Listed(rows, handle);
               return row != nullptr && row->clients == 0;
             },
             std::chrono::seconds(10), std::chrono::milliseconds(20)),
         "the host lists it with no client while the detaching connection is open");
  const remote::ServerTerminal* row = Listed(rows, handle);
  Expect(row != nullptr && !row->exited, "and the shell still runs");
}

struct SharedTerminal {
  explicit SharedTerminal(const ShortServerDir& dir) : first_client(Connect(dir)), second_client(Connect(dir)) {
    TerminalSessionTestAccess::Reset(first, 24, 80);
    TerminalSessionTestAccess::Reset(second, 24, 80);
    first_channel = remote::RemoteTerminalChannel::Open(
        first_client, terminal::HostTerminalSource::OpenRequest{.shell = {"sh"}}, first, Identity);
    Expect(first_channel != nullptr, "the terminal opens");
    TerminalSessionTestAccess::EnterHostMode(first, first_channel);
    Expect(WaitUntil([&] { return first_channel->handle() != 0; }, std::chrono::seconds(10)), "it is answered");
    handle = first_channel->handle();
    second_channel = remote::RemoteTerminalChannel::Attach(second_client, handle, second, Identity);
    Expect(second_channel != nullptr, "a second client attaches");
    TerminalSessionTestAccess::EnterHostMode(second, second_channel);
    Expect(WaitUntil(
               [&] {
                 const std::vector<remote::ServerTerminal> rows = ListedTerminals(dir);
                 const remote::ServerTerminal* row = Listed(rows, handle);
                 return row != nullptr && row->clients == 2;
               },
               std::chrono::seconds(10), std::chrono::milliseconds(20)),
           "both are attached");
  }

  static std::filesystem::path Identity(const std::filesystem::path& path) { return path; }

  std::shared_ptr<remote::RemoteServerClient> first_client;
  std::shared_ptr<remote::RemoteServerClient> second_client;
  TerminalSession first;
  TerminalSession second;
  std::shared_ptr<remote::RemoteTerminalChannel> first_channel;
  std::shared_ptr<remote::RemoteTerminalChannel> second_channel;
  std::uint64_t handle = 0;
};

bool ListedAs(const ShortServerDir& dir, std::uint64_t handle, std::size_t clients, bool exited) {
  return WaitUntil(
      [&] {
        const std::vector<remote::ServerTerminal> rows = ListedTerminals(dir);
        const remote::ServerTerminal* row = Listed(rows, handle);
        return row != nullptr && row->clients == clients && row->exited == exited;
      },
      std::chrono::seconds(10), std::chrono::milliseconds(20));
}

void TestClosingATabLeavesAShellAnotherClientWatches() {
  ShortServerDir dir;
  StartServer(dir);
  SharedTerminal shared(dir);
  shared.first_channel->Leave(terminal::HostLeave::EndIfLast);
  TerminalSessionTestAccess::EnterHostMode(shared.first, nullptr);
  Expect(ListedAs(dir, shared.handle, 1, false), "closing one client's tab detaches only that client");
  TypeLine(shared.second, "echo still-$((6*7))");
  Expect(WaitForText(shared.second, "still-42"),
         [&] { return "and the other client keeps using the shell:\n" + ScreenText(shared.second); });
  shared.second_channel->Leave(terminal::HostLeave::EndIfLast);
  TerminalSessionTestAccess::EnterHostMode(shared.second, nullptr);
  Expect(WaitUntil([&] { return Listed(ListedTerminals(dir), shared.handle) == nullptr; }, std::chrono::seconds(10),
                   std::chrono::milliseconds(20)),
         "closing the last client's tab ends it");
}

void ExpectAnEndReachesEveryClient(std::string_view typed, std::string_view shown) {
  ShortServerDir dir;
  StartServer(dir);
  SharedTerminal shared(dir);
  TypeLine(shared.first, typed);
  Expect(WaitForText(shared.first, shown), [&] { return "the shell is ready to be ended:\n" + ScreenText(shared.first); });
  shared.second_channel->Leave(terminal::HostLeave::End);
  TerminalSessionTestAccess::EnterHostMode(shared.second, nullptr);
  Expect(WaitUntil([&] { return !shared.first.running(); }, std::chrono::seconds(10)),
         [&] { return "ending it from one client ends the shell the other still shows:\n" + ScreenText(shared.first); });
  Expect(ScreenText(shared.first).find(shown) != std::string::npos,
         [&] { return "and what it printed stays on that client's screen:\n" + ScreenText(shared.first); });
  Expect(ListedAs(dir, shared.handle, 1, true), "the host keeps the ended terminal for the client still attached");
  shared.first_channel->Leave(terminal::HostLeave::EndIfLast);
  TerminalSessionTestAccess::EnterHostMode(shared.first, nullptr);
  Expect(WaitUntil([&] { return Listed(ListedTerminals(dir), shared.handle) == nullptr; }, std::chrono::seconds(10),
                   std::chrono::milliseconds(20)),
         "and drops it when that client closes its tab");
}

void TestEndingATerminalEndsItForEveryClient() {
  ExpectAnEndReachesEveryClient("echo ready-$((6*7))", "ready-42");
}

void TestEndingATerminalThatIgnoresAHangupEndsItForEveryClient() {
  ExpectAnEndReachesEveryClient("trap '' HUP; echo trapped-$((6*7)); sleep 5", "trapped-42");
}

void TestATerminalBelongsToTheRootItsOpenNames() {
  ShortServerDir dir;
  StartServer(dir);
  const auto desktop = ConnectWithRoot(dir, "/srv/desktop");
  for (const std::string root : {"/srv/named", ""}) {
    TerminalSession session;
    const auto channel = remote::RemoteTerminalChannel::Open(
        desktop, terminal::HostTerminalSource::OpenRequest{.root = root, .shell = {"sh"}}, session,
        [](const std::filesystem::path& path) { return path; });
    Expect(channel != nullptr && WaitUntil([&] { return channel->handle() != 0; }, std::chrono::seconds(10)),
           "the terminal opens");
    const std::vector<remote::ServerTerminal> rows = ListedTerminals(dir);
    const remote::ServerTerminal* row = Listed(rows, channel->handle());
    Expect(row != nullptr && row->root == root,
           "a terminal is listed under the root its open names, not under its client's: \"" + root + "\"");
  }
  const auto refused = [&](std::string_view what, util::JsonObject params) {
    std::string error;
    Expect(!desktop->Call(remote::method::kTermOpen, util::JsonValue(std::move(params)), &error).has_value() &&
               error.find("root must be an absolute path") != std::string::npos,
           std::string(what) + " is refused: " + error);
  };
  std::vector<std::string> many(remote::kMaxListedWorkspaces + 1, "/srv/app");
  const std::optional<std::vector<std::string>> folders = remote::FoldersFromJson(remote::FoldersToJson(many));
  Expect(folders.has_value() && folders->size() == remote::kMaxListedWorkspaces,
         "a host with more workspaces than a list holds answers with the first of them, not with a refused list");
  refused("an open that names no root", {});
  refused("a relative root", {{"root", util::JsonValue("srv/app")}});
  refused("a root that is not text", {{"root", util::JsonValue(std::int64_t{7})}});
  refused("a root over the length cap", {{"root", util::JsonValue("/" + std::string(4096, 'r'))}});
}

void TestADetachWithoutTheFlagIsIgnored() {
  ShortServerDir dir;
  StartServer(dir);
  SharedTerminal shared(dir);
  util::JsonObject params;
  params["handle"] = util::JsonValue(static_cast<std::int64_t>(shared.handle));
  shared.second_client->peer().Notify(remote::method::kTermDetach, util::JsonValue(std::move(params)));
  shared.second_client->peer().Notify(remote::method::kTermDetach,
                                      util::JsonValue(util::JsonObject{
                                          {"handle", util::JsonValue(static_cast<std::int64_t>(shared.handle))},
                                          {"end_if_last", util::JsonValue("yes")}}));
  std::string error;
  const std::optional<remote::ServerTerminals> after = shared.second_client->Terminals(&error);
  const remote::ServerTerminal* row = after.has_value() ? Listed(after->rows, shared.handle) : nullptr;
  Expect(row != nullptr && row->clients == 2 && !row->exited,
         "a detach that does not say whether to end the shell, or says it in a word, changes nothing: " + error);
}

void TestInputTypedBeforeTheOpenSurvivesAnImmediateDetach() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path out = dir.scratch() / "typed";
  std::filesystem::create_directories(out);
  auto client = Connect(dir);
  constexpr int kTerminals = 40;
  std::vector<std::uint64_t> handles;
  for (int i = 0; i < kTerminals; ++i) {
    TerminalSession session;
    TerminalSessionTestAccess::Reset(session, 24, 80);
    auto channel = remote::RemoteTerminalChannel::Open(
        client, terminal::HostTerminalSource::OpenRequest{.shell = {"sh"}}, session,
        [](const std::filesystem::path& path) { return path; });
    Expect(channel != nullptr, "the terminal opens");
    TerminalSessionTestAccess::EnterHostMode(session, channel);
    TypeLine(session, "touch " + (out / std::to_string(i)).string());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (channel->handle() == 0 && std::chrono::steady_clock::now() < deadline) {
    }
    Expect(channel->handle() != 0, "it is answered");
    handles.push_back(channel->handle());
    channel->Leave(terminal::HostLeave::Detach);
    TerminalSessionTestAccess::EnterHostMode(session, nullptr);
  }
  int ran = 0;
  Expect(WaitUntil(
             [&] {
               ran = 0;
               for (int i = 0; i < kTerminals; ++i) {
                 ran += std::filesystem::exists(out / std::to_string(i)) ? 1 : 0;
               }
               return ran == kTerminals;
             },
             std::chrono::seconds(20), std::chrono::milliseconds(50)), [&] { return std::string("every command typed before its open was answered ran: " + std::to_string(ran) + " of " +
             std::to_string(kTerminals)); });
  auto closer = Connect(dir);
  for (const std::uint64_t handle : handles) {
    util::JsonObject params;
    params["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
    closer->peer().Notify(remote::method::kTermClose, util::JsonValue(std::move(params)));
  }
  (void)closer->peer().Flush(std::chrono::seconds(5), std::chrono::seconds(5));
}

void TestADetachedHostTerminalIsReattachedByIdentity() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path host = dir.scratch() / "host" / "p";
  const std::filesystem::path mirror = dir.scratch() / "mirror" / "p";
  std::filesystem::create_directories(host);
  std::filesystem::create_directories(mirror);
  const remote::RemotePathMap map(mirror, host);

  terminal::HostIdentity recorded;
  {
    auto first = Connect(dir);
    const remote::RemoteProcessLauncher launcher(first, map, {.host_paths_readable_locally = true});
    TerminalSession session;
    Expect(session.Start(launcher, mirror, {}, "sh"), "the host terminal starts");
    TypeLine(session, "echo before-quit-$((6*7)); sleep 1; echo after-quit-$((7*7))");
    Expect(WaitForText(session, "before-quit-42"), [&] { return std::string("the shell answers:\n" + ScreenText(session)); });
    recorded = session.host_identity();
    Expect(!recorded.empty() && recorded.epoch == first->hello().daemon_epoch,
           "a running host terminal has an identity: its handle and its server's epoch");
    Expect(session.host_reattach() == terminal::HostReattach::None, "a plain open asked no reattach");
    session.LeaveHost(terminal::HostLeave::Detach);
    Expect(!session.running() && session.host_identity() == recorded,
           "detached: not running, the identity kept for the session to record");
  }
  {
    std::string last = "never listed";
    const bool settled = WaitUntil(
        [&] {
          const std::vector<remote::ServerTerminal> rows = ListedTerminals(dir);
          const remote::ServerTerminal* row = Listed(rows, recorded.handle);
          if (row == nullptr || row->exited) {
            last = row == nullptr ? "not listed" : "exited";
            return true;
          }
          last = "clients=" + std::to_string(row->clients);
          return row->clients == 0;
        },
        std::chrono::seconds(10));
    Expect(settled && last == "clients=0",
           "the host still runs it, attached to nobody: destroying a detached session closes "
           "nothing (" + last + ")");
  }

  auto second = Connect(dir);
  const remote::RemoteProcessLauncher launcher(second, map, {.host_paths_readable_locally = true});
  TerminalSession reopened;
  Expect(reopened.Start(launcher, mirror, {}, "sh", terminal::RecordedTerminal{recorded}) && reopened.host_pending(),
         "a recorded terminal waits for the host's listing, connected or not");
  Expect(reopened.StartPendingOnHost(launcher), "the reattach starts once the listing has it");
  Expect(WaitForText(reopened, "after-quit-49"), [&] { return std::string("the reattached screen has what the shell printed after the quit:\n" + ScreenText(reopened)); });
  Expect(ScreenText(reopened).find("before-quit-42") != std::string::npos, "and what it printed before");
  Expect(WaitUntil([&] { return reopened.host_reattach() == terminal::HostReattach::Reattached; },
                   std::chrono::seconds(5)),
         "it reports the reattach");
  Expect(reopened.host_identity() == recorded, "the same host terminal");
  Expect(ScreenText(reopened).find("\xe2\x8b\xaf reattached \xe2\x8b\xaf") != std::string::npos,
         "a rule says the history was restored:\n" + ScreenText(reopened));
  TypeLine(reopened, "echo again-$((8*8))");
  Expect(WaitForText(reopened, "again-64"), "and it takes input");

  TerminalSession restarted;
  Expect(restarted.Start(launcher, mirror, {}, "sh",
                         terminal::ListedTerminal{{.epoch = "gone", .handle = recorded.handle}}),
         "a stale-epoch start");
  Expect(restarted.host_reattach() == terminal::HostReattach::ServerRestarted,
         "reported as a restarted server");
  TypeLine(restarted, "echo fresh-$((3*3))");
  Expect(WaitForText(restarted, "fresh-9"), [&] { return std::string("a fresh shell:\n" + ScreenText(restarted)); });
  Expect(restarted.host_identity().handle != recorded.handle, "a different terminal");

  TerminalSession gone;
  Expect(gone.Start(launcher, mirror, {}, "sh",
                    terminal::ListedTerminal{{.epoch = recorded.epoch, .handle = 999'999}}),
         "a gone-handle start");
  TypeLine(gone, "echo gone-fresh-$((5*5))");
  Expect(WaitForText(gone, "gone-fresh-25"), [&] { return std::string("typed input reaches the fresh shell:\n" + ScreenText(gone)); });
  Expect(gone.host_reattach() == terminal::HostReattach::Gone, "reported as gone");
  Expect(gone.host_identity().handle != 999'999 && !gone.host_identity().empty(),
         "the identity is the new terminal's");

  reopened.Stop();
  Expect(WaitUntil([&] { return Listed(ListedTerminals(dir), recorded.handle) == nullptr; },
                   std::chrono::seconds(10)),
         "closing a reattached terminal ends it");
  restarted.Stop();
  gone.Stop();
}

void TestALiveTerminalWhoseServerRestartedEndsAndSaysWhy() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  const auto identity = [](const std::filesystem::path& path) { return path; };
  auto first = Connect(dir);
  std::string error;
  const std::optional<remote::ServerStatus> before = first->Status(&error);
  Expect(before.has_value() && before->pid.has_value(), "the server's pid is known: " + error);
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 24, 80);
  TerminalSessionTestAccess::SetDetachGrace(session, std::chrono::milliseconds(0));
  auto channel = remote::RemoteTerminalChannel::Open(
      first, terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}}, session,
      identity);
  Expect(channel != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(session, channel);
  TypeLine(session, "echo before-$((1+1))");
  Expect(WaitForText(session, "before-2"), [&] { return "the shell runs:\n" + ScreenText(session); });

  ::kill(static_cast<pid_t>(before.value_or(remote::ServerStatus{}).pid.value_or(0)), SIGKILL);
  Expect(WaitUntil([&] { return session.host_status().detached; }, std::chrono::seconds(10)),
         "the server's death drops the link");
  Expect(WaitUntil([&] {
           const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
           if (fd >= 0) {
             ::close(fd);
           }
           return fd < 0;
         }, std::chrono::seconds(10)),
         "the killed server is gone");
  StartServer(dir);
  auto second = Connect(dir);
  channel->Reattach(second);
  Expect(WaitUntil([&] { return !session.host_status().detached && session.host_status().shell_exited; },
                   std::chrono::seconds(10)),
         [&] { return "an ended shell, not a detached one:\n" + ScreenText(session); });
  const std::string ended = ScreenText(session);
  const std::size_t outage_line = ended.find("[the host was unreachable for ");
  const std::size_t ended_line = ended.find("the host's server restarted");
  Expect(ended_line != std::string::npos, [&] { return "and it says why:\n" + ended; });
  Expect(outage_line != std::string::npos && outage_line < ended_line,
         [&] { return "after the outage's own line:\n" + ended; });
  Expect(channel->identity().empty() && channel->reattach() == terminal::HostReattach::ServerRestarted,
         "it claims nothing on the new server");
  session.Stop();
}

void TestAPendingHostTerminalStartsOnceConnected() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path host = dir.scratch() / "host" / "p";
  const std::filesystem::path mirror = dir.scratch() / "mirror" / "p";
  std::filesystem::create_directories(host);
  std::filesystem::create_directories(mirror);
  auto connection = std::make_shared<remote::RemoteConnection>();
  const remote::RemoteProcessLauncher launcher(connection, remote::RemotePathMap(mirror, host),
                                               {.host_paths_readable_locally = true});
  Expect(!launcher.Ready(), "no client yet");
  TerminalSession session;
  const terminal::HostIdentity wanted{.epoch = "e", .handle = 4};
  Expect(session.Start(launcher, mirror, {}, "sh", terminal::RecordedTerminal{wanted}), "the start is accepted");
  Expect(session.host_pending() && !session.running() && !session.is_host_terminal(),
         "pending: no shell, nothing bound");
  Expect(session.host_identity() == wanted, "it names the terminal it will reattach to");
  session.SetPendingStatus("[connecting to fake\xe2\x80\xa6]");
  Expect(ScreenText(session).find("[connecting to fake") != std::string::npos,
         "its one line says what it waits for:\n" + ScreenText(session));
  TypeLine(session, "echo DROPPED");
  (void)session.StartPendingOnHost(launcher);
  Expect(session.host_pending(), "still pending while the host is not connected");

  connection->Replace(Connect(dir));
  Expect(launcher.Ready(), "connected");
  Expect(session.StartPendingOnHost(launcher), "the pending start runs");
  Expect(!session.host_pending(), "no longer pending");
  Expect(session.host_reattach() == terminal::HostReattach::ServerRestarted,
         "the identity it carried was another server's: a fresh shell");
  TypeLine(session, "echo started-$((4*4))");
  Expect(WaitForText(session, "started-16"), [&] { return std::string("the shell runs on the host:\n" + ScreenText(session)); });
  Expect(ScreenText(session).find("DROPPED") == std::string::npos, "input typed while pending was dropped");
  session.Stop();
}


void TestABlipLeavesTheTerminalAsItWas() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  const auto identity = [](const std::filesystem::path& path) { return path; };
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 24, 80);
  TerminalSessionTestAccess::SetDetachGrace(session, std::chrono::seconds(30));
  auto first = Connect(dir);
  auto channel = remote::RemoteTerminalChannel::Open(
      first,
      terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}, .host_label = "devbox"},
      session, identity);
  Expect(channel != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(session, channel);
  TypeLine(session, "echo before-$((1+1))");
  Expect(WaitForText(session, "before-2"), [&] { return "the shell runs:\n" + ScreenText(session); });

  first->peer().Fail(remote::kLinkDeadReason);
  Expect(WaitUntil([&] { return !session.running(); }, std::chrono::seconds(5)), "the link drops");
  TypeLine(session, "echo blip-$((2*3))");
  const terminal::HostOutageNews blip = session.ConsumeHostOutageNews();
  Expect(!session.host_status().detached && !blip.detached && !blip.typing_off,
         "a blip does not detach the tab or stop typing");
  channel->Reattach(Connect(dir));
  Expect(WaitForText(session, "blip-6"), [&] { return "what was typed during the blip runs:\n" + ScreenText(session); });
  Expect(ScreenText(session).find("unreachable") == std::string::npos,
         [&] { return "and a blip leaves no line:\n" + ScreenText(session); });
  session.Stop();
}

void TestAnOutageCountsFromTheHostsLastAnswer() {
  Mirror mirror(6, 60);
  TerminalSession& session = mirror.client;
  TerminalSessionTestAccess::SetDetachGrace(session, std::chrono::milliseconds(0));
  session.HostEnded(terminal::HostEnd::LinkLost, "it stopped answering",
                    std::chrono::steady_clock::now() - std::chrono::seconds(18));
  session.ReattachHost(mirror.channel);
  Expect(mirror.Sync(), "the host's screen arrives");
  const std::string text = ScreenText(session);
  Expect(text.find("[the host was unreachable for 18 s: it stopped answering]") != std::string::npos,
         "an outage found 8 s after the host's last answer is counted from that answer:\n" + text);
}

void TestALongOutageDropsTypingAndSaysSoAtItsEnd() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  const auto identity = [](const std::filesystem::path& path) { return path; };
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 24, 80);
  TerminalSessionTestAccess::SetDetachGrace(session, std::chrono::milliseconds(200));
  auto first = Connect(dir);
  auto channel = remote::RemoteTerminalChannel::Open(
      first,
      terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}, .host_label = "devbox"},
      session, identity);
  Expect(channel != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(session, channel);
  TypeLine(session, "echo before-$((1+1))");
  Expect(WaitForText(session, "before-2"), [&] { return "the shell runs:\n" + ScreenText(session); });

  first->peer().Fail(remote::kLinkDeadReason);
  Expect(WaitUntil([&] { return !session.running(); }, std::chrono::seconds(5)), "the link drops");
  TypeLine(session, "echo early-$((1+2))");
  const std::optional<std::chrono::milliseconds> delay = session.host_status().detach_in;
  Expect(delay.has_value() && *delay <= std::chrono::milliseconds(200), "the detach is due at the grace's end");
  Expect(WaitUntil([&] { return session.host_status().detached; }, std::chrono::seconds(5)),
         "an outage past the grace detaches the tab");
  Expect(!session.host_status().detach_in.has_value(), "and no wake is owed for it any more");
  Expect(session.ConsumeHostOutageNews().detached && !session.ConsumeHostOutageNews().detached,
         "the detach is seen once");
  TypeLine(session, "echo late-$((2+2))");
  const terminal::HostOutageNews typed = session.ConsumeHostOutageNews();
  Expect(typed.typing_off && typed.host == "devbox", "the first dropped key asks for the notice, naming the host");
  TypeLine(session, "echo later-$((3+3))");
  Expect(!session.ConsumeHostOutageNews().typing_off, "and only once per outage");

  channel->Reattach(Connect(dir));
  Expect(WaitUntil([&] { return session.running() && !session.host_status().detached; }, std::chrono::seconds(10)),
         "the link returns");
  TypeLine(session, "echo after-$((4+4))");
  Expect(WaitForText(session, "after-8"), [&] { return "typing works again on return:\n" + ScreenText(session); });
  const std::string text = ScreenText(session);
  for (const char* dropped : {"early-3", "late-4", "later-6"}) {
    Expect(text.find(dropped) == std::string::npos,
           std::string("typing held or made during the outage is not sent: ") + dropped + "\n" + text);
  }
  const std::string line = "[devbox was unreachable for 1 s: it stopped answering; what you typed meanwhile was not sent]";
  Expect(text.find(line) != std::string::npos && text.find(line) == text.rfind(line),
         "one line at the outage's end says how long, why, and what was lost:\n" + text);
  session.Stop();
}

constexpr std::int64_t kFakeHostCredit = 256 * 1024;

void TestATerminalLeftBeforeTheHostNamesItIsLeftTheSameWay() {
  for (const terminal::HostLeave how : {terminal::HostLeave::Detach, terminal::HostLeave::EndIfLast, terminal::HostLeave::End}) {
    for (const bool channel_kept : {true, false}) {
      std::atomic<std::uint64_t> open_request{0};
      std::mutex mutex;
      std::string told;
      SocketPair pair = MakeSocketPair();
      remote::RemotePeer server;
      server.OnRequest(remote::method::kServerHello, [&server](std::uint64_t id, const util::JsonValue&) {
        server.Reply(id, remote::ToJson(remote::HelloReply{.release = "test"}));
      });
      server.OnRequest(remote::method::kTermOpen,
                       [&open_request](std::uint64_t id, const util::JsonValue&) { open_request = id; });
      server.OnNotification(remote::method::kTermDetach, [&](std::uint64_t, const util::JsonValue& params) {
        std::lock_guard lock(mutex);
        told = (params["end_if_last"].AsBool() ? "end if last " : "detach ") + std::to_string(params["handle"].AsInt());
      });
      server.OnNotification(remote::method::kTermClose, [&](std::uint64_t, const util::JsonValue& params) {
        std::lock_guard lock(mutex);
        told = "end " + std::to_string(params["handle"].AsInt());
      });
      const int server_fd = pair.far.Release();
      Expect(server.Start(server_fd, server_fd, {}), "the fake server starts");
      auto client = remote::RemoteServerClient::Create();
      const int client_fd = pair.near.Release();
      std::string error;
      Expect(client->ConnectFds(client_fd, client_fd, remote::HelloRequest{.release = "test"}, &error),
             "connects to the fake server: " + error);
      TerminalSession session;
      auto channel = remote::RemoteTerminalChannel::Open(
          client, terminal::HostTerminalSource::OpenRequest{.shell = {"sh"}}, session,
          [](const std::filesystem::path& path) { return path; });
      Expect(channel != nullptr && WaitUntil([&] { return open_request != 0; }, std::chrono::seconds(10)),
             "the host is asked for a terminal");
      channel->Leave(how);
      if (!channel_kept) {
        channel.reset();
      }
      server.Reply(open_request, util::JsonValue(util::JsonObject{{"handle", util::JsonValue(std::int64_t{7})},
                                                                  {"credit_bytes", util::JsonValue(kFakeHostCredit)}}));
      const std::string expected = how == terminal::HostLeave::Detach      ? "detach 7"
                                   : how == terminal::HostLeave::EndIfLast ? "end if last 7"
                                                                           : "end 7";
      Await(
          [&] {
            std::lock_guard lock(mutex);
            return !told.empty();
          },
          "the host hears that the terminal was left");
      std::lock_guard lock(mutex);
      Expect(told == expected, "in the way it was left: " + told + " instead of " + expected);
    }
  }
}

void TestALinkThatDiesBeforeARecordedTerminalIsAttachedKeepsIt() {
  std::atomic<int> attaches{0};
  std::atomic<int> opens{0};
  const auto connect = [&](remote::RemotePeer& server, bool answers) {
    server.OnRequest(remote::method::kServerHello, [&server](std::uint64_t id, const util::JsonValue&) {
      server.Reply(id, remote::ToJson(remote::HelloReply{.release = "test", .daemon_epoch = "one"}));
    });
    server.OnRequest(remote::method::kTermOpen, [&](std::uint64_t, const util::JsonValue&) { ++opens; });
    server.OnRequest(remote::method::kTermAttach, [&, answers](std::uint64_t id, const util::JsonValue&) {
      ++attaches;
      if (answers) {
        server.Reply(id, util::JsonValue(util::JsonObject{{"credit_bytes", util::JsonValue(kFakeHostCredit)}}));
      } else {
        server.Fail("the link dropped");
      }
    });
    SocketPair pair = MakeSocketPair();
    const int server_fd = pair.far.Release();
    Expect(server.Start(server_fd, server_fd, {}), "the fake server starts");
    auto client = remote::RemoteServerClient::Create();
    const int client_fd = pair.near.Release();
    std::string error;
    Expect(client->ConnectFds(client_fd, client_fd, remote::HelloRequest{.release = "test"}, &error),
           "connects to the fake server: " + error);
    return client;
  };
  remote::RemotePeer first;
  remote::RemotePeer second;
  auto connection = std::make_shared<remote::RemoteConnection>(connect(first, false));
  const remote::RemoteProcessLauncher launcher(connection, remote::RemotePathMap({}, {}), {});
  TerminalSession session;
  const terminal::HostIdentity recorded{.epoch = "one", .handle = 7};
  Expect(session.Start(launcher, {}, {}, "sh", terminal::RecordedTerminal{recorded}) &&
             session.StartPendingOnHost(launcher),
         "the recorded terminal is asked for");
  Await([&] { return !session.running(); }, "the link drops before the host answers");
  Expect(session.host_identity() == recorded, "the tab still knows its terminal");
  connection->Replace(connect(second, true));
  Await([&] { return session.running(); }, "and has it back over the next link");
  Expect(opens == 0 && attaches == 2, "with no second shell started");
}

void TestAMalformedTerminalFrameDropsTheLinkWithoutHangingTheSession() {
  int fds[2];
  Expect(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0, "socketpair");
  remote::RemotePeer server;
  server.OnRequest(remote::method::kServerHello, [&server](std::uint64_t id, const util::JsonValue&) {
    server.Reply(id, remote::ToJson(remote::HelloReply{.release = "test"}));
  });
  server.OnRequest(remote::method::kTermOpen, [&server](std::uint64_t id, const util::JsonValue&) {
    util::JsonObject result;
    result["handle"] = util::JsonValue(std::int64_t{1});
    result["credit_bytes"] = util::JsonValue(kFakeHostCredit);
    server.Reply(id, util::JsonValue(std::move(result)));
    (void)server.SendContent(remote::FrameType::TermFrame, 1, std::string("\x18\x50\x00\x00"),
                             remote::Lane::Interactive);
  });
  Expect(server.Start(fds[1], fds[1], {}), "the fake server starts");
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectFds(fds[0], fds[0], remote::HelloRequest{.release = "test"}, &error),
         "connects to the fake server: " + error);
  ShortServerDir dir;
  const std::filesystem::path mirror = dir.scratch() / "mirror";
  std::filesystem::create_directories(mirror);
  const remote::RemoteProcessLauncher launcher(client, remote::RemotePathMap(mirror, "/host"),
                                               {.host_paths_readable_locally = true});
  TerminalSession session;
  Expect(session.Start(launcher, mirror, {}, "sh"), "the host terminal starts");
  Expect(WaitUntil([&] { return !client->connected(); }, std::chrono::seconds(10)),
         "a frame that does not decode ends the connection");
  auto identity = std::async(std::launch::async, [&session] { return session.host_identity(); });
  Expect(identity.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
         "and leaves the session answering the main thread");
  session.Stop();
  server.Stop();
}

void TestAResizeDuringTheAttachIsTheSizeTheHostKeeps() {
  Mirror screen(24, 80);
  screen.Write("ready");
  const std::string first_frame = screen.NextWire();

  std::mutex mutex;
  std::map<std::uint64_t, std::int64_t> host_rows;
  SocketPair pair = MakeSocketPair();
  remote::RemotePeer server;
  server.OnRequest(remote::method::kServerHello, [&server](std::uint64_t id, const util::JsonValue&) {
    server.Reply(id, remote::ToJson(remote::HelloReply{.release = "test"}));
  });
  server.OnRequest(remote::method::kTermAttach, [&](std::uint64_t id, const util::JsonValue& params) {
    (void)server.SendContent(remote::FrameType::TermFrame, static_cast<std::uint64_t>(params["handle"].AsInt()),
                             first_frame, remote::Lane::Interactive);
    server.Reply(id, util::JsonValue(util::JsonObject{{"credit_bytes", util::JsonValue(kFakeHostCredit)}}));
  });
  server.OnNotification(remote::method::kTermResize, [&](std::uint64_t, const util::JsonValue& params) {
    std::lock_guard lock(mutex);
    host_rows[static_cast<std::uint64_t>(params["handle"].AsInt())] = params["rows"].AsInt();
  });
  server.OnRequest("test/settled", [&server](std::uint64_t id, const util::JsonValue&) {
    server.Reply(id, util::JsonValue(util::JsonObject{}));
  });
  const int server_fd = pair.far.Release();
  Expect(server.Start(server_fd, server_fd, {}), "the fake server starts");
  auto client = remote::RemoteServerClient::Create();
  const int client_fd = pair.near.Release();
  std::string error;
  Expect(client->ConnectFds(client_fd, client_fd, remote::HelloRequest{.release = "test"}, &error),
         "connects to the fake server: " + error);

  constexpr std::uint64_t kAttaches = 300;
  std::size_t stale = 0;
  for (std::uint64_t handle = 1; handle <= kAttaches; ++handle) {
    TerminalSession session;
    TerminalSessionTestAccess::Reset(session, 24, 80);
    const auto channel = remote::RemoteTerminalChannel::Attach(
        client, handle, session, [](const std::filesystem::path& path) { return path; });
    Expect(channel != nullptr, "the attach is sent");
    std::int64_t rows = 24;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    do {
      rows = rows == 60 ? 25 : rows + 1;
      channel->Resize(static_cast<std::size_t>(rows), 80);
    } while (channel->received_bytes() == 0 && std::chrono::steady_clock::now() < deadline);
    Expect(channel->received_bytes() == first_frame.size(), "the frame sent before the attach's reply is shown");
    for (int round_trip = 0; round_trip < 2; ++round_trip) {
      Expect(client->Call("test/settled", util::JsonValue(util::JsonObject{}), &error).has_value(),
             "the attach and what it sent have reached the server: " + error);
    }
    {
      std::lock_guard lock(mutex);
      stale += host_rows[handle] == rows ? 0 : 1;
    }
    channel->Leave(terminal::HostLeave::EndIfLast);
    TerminalSessionTestAccess::EnterHostMode(session, nullptr);
  }
  Expect(stale == 0, "the host ends at the last size the pane had, not at one the attach decided before it; stale in " +
                         std::to_string(stale) + " of " + std::to_string(kAttaches) + " attaches");
  client.reset();
  server.Stop();
}

void TestAnEditorRequestFollowsItsTerminalToTheNextConnection() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  WriteFile(root / "note.txt", "text\n");
  const auto identity = [](const std::filesystem::path& path) { return path; };
  std::uint64_t handle = 0;
  std::uint64_t token = 0;
  {
    auto first = Connect(dir);
    TerminalSession session;
    TerminalSessionTestAccess::Reset(session, 24, 80);
    auto channel = remote::RemoteTerminalChannel::Open(
        first, terminal::HostTerminalSource::OpenRequest{.working_directory = root, .shell = {"sh"}}, session, identity);
    TerminalSessionTestAccess::EnterHostMode(session, channel);
    TypeLine(session, "\"$EDITOR\" note.txt; echo EDITED=$?");
    const auto edit = WaitForEdit(session);
    Expect(edit.has_value(), "the first connection is asked");
    token = edit.has_value() ? edit->token : 0;
    handle = channel->handle();
    first->peer().Fail("link dropped");
    TerminalSessionTestAccess::EnterHostMode(session, nullptr);
  }
  auto second = Connect(dir);
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 24, 80);
  auto channel = remote::RemoteTerminalChannel::Attach(second, handle, session, identity);
  TerminalSessionTestAccess::EnterHostMode(session, channel);
  const auto again = WaitForEdit(session);
  Expect(again.has_value() && again->token == token && again->text == "text\n",
         "the next connection is asked for the same edit");
  Expect(AnswerEdit(*second, token, "changed\n"), "and its answer reaches the program");
  Expect(WaitForText(session, "EDITED=0"), "which goes on");
  Expect(ReadFile(root / "note.txt") == "changed\n", "with the file as it was saved");
  session.Stop();
}

}

void RegisterRemoteTerminalTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteTerminal/ALinkThatDiesBeforeARecordedTerminalIsAttachedKeepsIt",
          TestALinkThatDiesBeforeARecordedTerminalIsAttachedKeepsIt);
  AddTest(tests, "RemoteTerminal/AnEditorRequestFollowsItsTerminalToTheNextConnection",
          TestAnEditorRequestFollowsItsTerminalToTheNextConnection);
  AddTest(tests, "RemoteTerminal/RequestsOfOneTerminalMadeTogetherAllReachItsClient",
          TestRequestsOfOneTerminalMadeTogetherAllReachItsClient);
  AddTest(tests, "RemoteTerminal/ServerStatusListsTerminalsAcrossRoots",
          TestServerStatusListsTerminalsAcrossRoots);
  AddTest(tests, "RemoteTerminal/ServerStatusDecoderTrustsNothing", TestServerStatusDecoderTrustsNothing);
  AddTest(tests, "RemoteTerminal/AResizeDuringTheAttachIsTheSizeTheHostKeeps",
          TestAResizeDuringTheAttachIsTheSizeTheHostKeeps);
  AddTest(tests, "RemoteTerminal/AClientThatAttachesAndNeverResizesCountsTowardTheSharedSize",
          TestAClientThatAttachesAndNeverResizesCountsTowardTheSharedSize);
  AddTest(tests, "RemoteTerminal/TwoClientsTakeTheSizeByClaimingItWithoutTyping",
          TestTwoClientsTakeTheSizeByClaimingItWithoutTyping);
  AddTest(tests, "RemoteTerminal/ATerminalRowRoundTripsThroughItsOneEncoding",
          TestATerminalRowRoundTripsThroughItsOneEncoding);
  AddTest(tests, "RemoteTerminal/ADetachedTerminalHoldsAnOnDemandServer",
          TestADetachedTerminalHoldsAnOnDemandServer);
  AddTest(tests, "RemoteTerminal/ClosingATabLeavesAShellAnotherClientWatches",
          TestClosingATabLeavesAShellAnotherClientWatches);
  AddTest(tests, "RemoteTerminal/EndingATerminalEndsItForEveryClient", TestEndingATerminalEndsItForEveryClient);
  AddTest(tests, "RemoteTerminal/EndingATerminalThatIgnoresAHangupEndsItForEveryClient",
          TestEndingATerminalThatIgnoresAHangupEndsItForEveryClient);
  AddTest(tests, "RemoteTerminal/ATerminalBelongsToTheRootItsOpenNames", TestATerminalBelongsToTheRootItsOpenNames);
  AddTest(tests, "RemoteTerminal/ATerminalLeftBeforeTheHostNamesItIsLeftTheSameWay", TestATerminalLeftBeforeTheHostNamesItIsLeftTheSameWay);
  AddTest(tests, "RemoteTerminal/ADetachWithoutTheFlagIsIgnored", TestADetachWithoutTheFlagIsIgnored);
  AddTest(tests, "RemoteTerminal/ADetachThatKeepsTheConnectionReleasesTheTerminal",
          TestADetachThatKeepsTheConnectionReleasesTheTerminal);
  AddTest(tests, "RemoteTerminal/InputTypedBeforeTheOpenSurvivesAnImmediateDetach",
          TestInputTypedBeforeTheOpenSurvivesAnImmediateDetach);
  AddTest(tests, "RemoteTerminal/AClosedTerminalIsClosedOnTheHostWhenTheClientGoesAtOnce",
          TestAClosedTerminalIsClosedOnTheHostWhenTheClientGoesAtOnce);
  AddTest(tests, "RemoteTerminal/AClosedTerminalIsClosedOnTheHostWhenTheConnectionIsClosedAtOnce",
          TestAClosedTerminalIsClosedOnTheHostWhenTheConnectionIsClosedAtOnce);
  AddTest(tests, "RemoteTerminal/ADetachedHostTerminalIsReattachedByIdentity",
          TestADetachedHostTerminalIsReattachedByIdentity);
  AddTest(tests, "RemoteTerminal/APendingHostTerminalStartsOnceConnected",
          TestAPendingHostTerminalStartsOnceConnected);
  AddTest(tests, "RemoteTerminal/HostTerminalBrowserOpensOnTheClient", TestHostTerminalBrowserOpensOnTheClient);
  AddTest(tests, "RemoteTerminal/HostTerminalEditorEditsOnTheClient", TestHostTerminalEditorEditsOnTheClient);
  AddTest(tests, "RemoteTerminal/HostTerminalEditorFallsBackAndIsAbandoned",
          TestHostTerminalEditorFallsBackAndIsAbandoned);
  AddTest(tests, "RemoteTerminal/HostTerminalRunsTheShellOnTheHost",
          TestHostTerminalRunsTheShellOnTheHost);
  AddTest(tests, "RemoteTerminal/AHostTerminalAnswersColourQueriesFromTheClientsTheme",
          TestAHostTerminalAnswersColourQueriesFromTheClientsTheme);
  AddTest(tests, "RemoteTerminal/HostTerminalCarriesProgramStatusToTheClient",
          TestHostTerminalCarriesProgramStatusToTheClient);
  AddTest(tests, "RemoteTerminal/ALiveTerminalWhoseServerRestartedEndsAndSaysWhy",
          TestALiveTerminalWhoseServerRestartedEndsAndSaysWhy);
  AddTest(tests, "RemoteTerminal/HostTerminalSurvivesADroppedConnection",
          TestHostTerminalSurvivesADroppedConnection);
  AddTest(tests, "RemoteTerminal/PredictionLeadsTheEchoByARoundTrip",
          TestPredictionLeadsTheEchoByARoundTrip);
  AddTest(tests, "RemoteTerminal/WarmReattachKeepsTheMirrorAndDuplicatesNothing",
          TestWarmReattachKeepsTheMirrorAndDuplicatesNothing);
  AddTest(tests, "RemoteTerminal/AnAttachedClientAcksTheCreditTheTerminalHas",
          TestAnAttachedClientAcksTheCreditTheTerminalHas);
  AddTest(tests, "RemoteTerminal/ScrollingUpFetchesOlderHostHistory",
          TestScrollingUpFetchesOlderHostHistory);
  AddTest(tests, "RemoteTerminal/TwoClientsShareAHostTerminalAtTheSizeOfTheOneTyping",
          TestTwoClientsShareAHostTerminalAtTheSizeOfTheOneTyping);
  AddTest(tests, "RemoteTerminal/ABlipLeavesTheTerminalAsItWas", TestABlipLeavesTheTerminalAsItWas);
  AddTest(tests, "RemoteTerminal/AnOutageCountsFromTheHostsLastAnswer", TestAnOutageCountsFromTheHostsLastAnswer);
  AddTest(tests, "RemoteTerminal/ALongOutageDropsTypingAndSaysSoAtItsEnd",
          TestALongOutageDropsTypingAndSaysSoAtItsEnd);
  AddTest(tests, "RemoteTerminal/AMalformedTerminalFrameDropsTheLinkWithoutHangingTheSession",
          TestAMalformedTerminalFrameDropsTheLinkWithoutHangingTheSession);
}

}
