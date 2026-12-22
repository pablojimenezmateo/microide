#include "TestSupport.h"
#include "RemoteServerTestSupport.h"
#include "support/TestPaths.h"

#include "platform/Subprocess.h"
#include "platform/UnixSocket.h"
#include "project/remote/RemoteConnection.h"
#include "project/remote/RemotePeer.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerPaths.h"
#include "project/remote/RemoteWorkspace.h"
#include "util/ContentHash.h"
#include "util/JsonValue.h"
#include "util/PosixFd.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;

constexpr std::chrono::seconds kWait{20};

util::JsonValue Parsed(std::string_view json) { return *util::ParseJson(json); }

struct BackgroundHost {
  BackgroundHost() {
    std::filesystem::create_directories(notes);
    StartServer(dir);
  }

  std::shared_ptr<remote::RemoteServerClient> Attach(const remote::HelloRequest& hello, bool background,
                                                     std::string* error) const {
    std::vector<std::string> argv{ServerBinary(), "attach", "--socket-dir", dir.path().string()};
    if (background) {
      argv.insert(argv.end(), {"--scope", "background"});
    }
    auto client = remote::RemoteServerClient::Create();
    return client->ConnectCommand(argv, hello, error) ? client : nullptr;
  }

  std::shared_ptr<remote::RemoteServerClient> Background(remote::HelloRequest hello) const {
    std::string error;
    auto client = Attach(hello, true, &error);
    Expect(client != nullptr, "a background link connects: " + error);
    return client;
  }

  std::shared_ptr<remote::RemoteServerClient> BackgroundNotes() const {
    return Background({.release = "test", .named_root = std::string(remote::kNotesRootName)});
  }

  std::shared_ptr<remote::RemoteServerClient> Desktop() const {
    std::string error;
    auto client = Attach({.release = "test", .root = dir.scratch().string()}, false, &error);
    Expect(client != nullptr, "a desktop connects: " + error);
    return client;
  }

  ShortServerDir dir;
  std::filesystem::path notes = dir.scratch() / "data" / "microide" / "notes";
  ScopedEnvVar data_home{"XDG_DATA_HOME", (dir.scratch() / "data").string()};
};

std::string Refusal(remote::RemoteServerClient& client, std::string_view method, const util::JsonValue& params) {
  std::string error;
  std::int64_t code = 0;
  const bool served = client.Call(method, params, &error, kWait, &code).has_value();
  return served ? std::string("served") : error;
}

void TestABackgroundLinkIsRefusedEveryOtherFamily() {
  const BackgroundHost host;
  const auto link = host.BackgroundNotes();
  const auto desktop = host.Desktop();
  for (const std::string_view method :
       {remote::method::kTermOpen, remote::method::kTermAttach, remote::method::kTermList,
        remote::method::kTermFolders, remote::method::kTermScrollback, remote::method::kTermOpenUrl,
        remote::method::kTermEdit, remote::method::kTermEditDone, std::string_view("proc/spawn"),
        std::string_view("proc/attach"), std::string_view("git/metadata"), std::string_view("git/subscribe"),
        std::string_view("search/run"), remote::method::kPortsSubscribe, remote::method::kActivitySubscribe,
        remote::method::kServerStatus, remote::method::kServerLog, remote::method::kServerShutdown,
        remote::method::kFileRead, remote::method::kFileUpload, remote::method::kStatePut,
        remote::method::kStateGet, remote::method::kLinkScope}) {
    const std::string refusal =
        Refusal(*link, method,
                Parsed(R"({"root":"","rows":24,"cols":80,"columns":80,"handle":1,"argv":["true"],"path":"/etc/hostname",)"
                       R"("scope":"full"})"));
    Expect(refusal == remote::kBackgroundScopeMessage, std::string(method) + " is refused by scope: " + refusal);
  }
  std::string error;
  const auto terminals = desktop->Terminals(&error);
  Expect(terminals.has_value() && terminals->rows.empty(), "and no terminal was created: " + error);
}

void TestABackgroundLinkSyncsNotes() {
  const BackgroundHost host;
  WriteFile(host.notes / "plan.md", "plan\n");
  const auto link = host.BackgroundNotes();
  Expect(link->hello().capabilities == std::vector<std::string>{"tree", "watch"},
         "the hello offers no terminals and no processes");
  remote::RemoteWorkspace workspace(std::make_shared<remote::RemoteConnection>(link));
  std::string error;
  bool native = false;
  Expect(workspace.SubscribeWatch([](remote::RemoteWorkspace::WatchDelta) {}, &native, &error),
         "it follows the notes: " + error);
  const auto manifest = workspace.FetchManifestSync(&error);
  Expect(manifest.has_value() && manifest->rows.size() == 1 && manifest->rows[0].path == "plan.md",
         "it lists them: " + error);
  const auto fetched = workspace.FetchObjectsSync({"plan.md"}, remote::Lane::Bulk, &error);
  Expect(fetched.has_value() && fetched->size() == 1 && (*fetched)[0].content == "plan\n", "it reads one: " + error);
  Expect(Refusal(*link, remote::method::kFsOp, Parsed(R"({"op":"mkdir","path":"trips"})")) == "served",
         "it makes a folder");
  const auto written = workspace.WriteFileSync("trips/rome.md", "rome\n", remote::Precondition::NotThere());
  Expect(written.status == remote::RemoteWorkspace::WriteResult::Status::Ok && ReadFile(host.notes / "trips/rome.md") == "rome\n",
         "it writes one: " + written.error);
}

void TestTheHelloCannotWidenABackgroundLink() {
  const BackgroundHost host;
  std::string error;
  Expect(host.Attach({.release = "test", .root = host.dir.scratch().string()}, true, &error) == nullptr &&
             error.find(remote::kBackgroundScopeMessage) != std::string::npos,
         "a folder of the host, named by its path, is not opened: " + error);
  const auto phone = host.Background(remote::MobileHello("0.0.0"));
  Expect(Refusal(*phone, remote::method::kTermList, util::JsonValue(util::JsonObject{})) ==
             remote::kBackgroundScopeMessage,
         "a phone's profile does not replace the scope with the phone's own methods");
  util::JsonObject wider = remote::ToJson(remote::MobileHello("0.0.0")).AsObject();
  wider["scope"] = util::JsonValue("full");
  Expect(phone->Call(remote::method::kServerHello, util::JsonValue(std::move(wider)), &error).has_value(),
         "a hello naming another scope is answered: " + error);
  Expect(Refusal(*phone, remote::method::kTermList, util::JsonValue(util::JsonObject{})) ==
             remote::kBackgroundScopeMessage,
         "and keeps the background scope");
}

void TestABackgroundLinkCannotTypeIntoAProcess() {
  const BackgroundHost host;
  const auto desktop = host.Desktop();
  std::mutex mutex;
  std::string echoed;
  const auto cat = desktop->Spawn({"cat"}, "/", {}, false,
                                  {.output = [&](remote::FrameType, std::string_view bytes) {
                                     std::lock_guard lock(mutex);
                                     echoed.append(bytes);
                                   },
                                   .exit = [](std::optional<int>, std::optional<int>) {}});
  Expect(cat.handle != 0, "the desktop runs a process: " + cat.error);
  const auto link = host.BackgroundNotes();
  Expect(link->peer().SendContent(remote::FrameType::ProcStdin, cat.handle, "intruder\n", remote::Lane::Interactive),
         "the background link sends the process input");
  Expect(Refusal(*link, remote::method::kLinkPing, util::JsonValue(util::JsonObject{})) == "served",
         "the server has read past it");
  Expect(desktop->WriteStdin(cat.handle, "owner\n"), "the desktop types");
  const auto heard = [&] {
    std::lock_guard lock(mutex);
    return echoed;
  };
  Expect(WaitUntil([&] { return heard().find("owner\n") != std::string::npos; }, kWait), "the process answers it");
  Expect(heard() == "owner\n", "and never saw the background link's input: " + heard());
}

void TestABackgroundLinkCannotRunGitThroughTheNotes() {
  const BackgroundHost host;
  const auto link = host.BackgroundNotes();
  remote::RemoteWorkspace workspace(std::make_shared<remote::RemoteConnection>(link));
  for (const char* path : {".git/config", "trips/.git/config", "trips/.GIT/hooks/post-commit", ".git"}) {
    const auto written = workspace.WriteFileSync(path, "x", remote::Precondition::Anything());
    Expect(written.status == remote::RemoteWorkspace::WriteResult::Status::Error, std::string(path) + " is not written");
  }
  WriteFile(host.notes / "seed/config", "x");
  for (const char* op : {R"({"op":"mkdir","path":".git"})", R"({"op":"rename","path":"seed","to":".git"})",
                         R"({"op":"rename","path":"seed","to":"trips/.git"})"}) {
    Expect(Refusal(*link, remote::method::kFsOp, Parsed(op)) != "served", std::string(op) + " is refused");
  }
  Expect(std::filesystem::exists(host.notes / "seed/config") && !std::filesystem::exists(host.notes / ".git") &&
             !std::filesystem::exists(host.notes / "trips"),
         "and nothing was made on the host");

  for (const char* path : {"HEAD", "trips/HEAD", "trips/head"}) {
    const auto written = workspace.WriteFileSync(path, "ref: refs/heads/main\n", remote::Precondition::Anything());
    Expect(written.status == remote::RemoteWorkspace::WriteResult::Status::Error, std::string(path) + " is not written");
  }
  Expect(Refusal(*link, remote::method::kFsOp, Parsed(R"({"op":"rename","path":"seed/config","to":"seed/HEAD"})")) !=
             "served",
         "a file is not renamed to HEAD, which would make its folder a bare repository");
  WriteFile(host.notes / "bare.git/HEAD", "ref: refs/heads/main\n");
  WriteFile(host.notes / "bare.git/refs/heads/keep", "x");
  for (const char* path : {"bare.git/config", "bare.git/hooks/post-update"}) {
    const auto written = workspace.WriteFileSync(path, "x", remote::Precondition::Anything());
    Expect(written.status == remote::RemoteWorkspace::WriteResult::Status::Error,
           std::string(path) + " is not written into a bare repository of the user's");
  }
  Expect(Refusal(*link, remote::method::kFsOp, Parsed(R"({"op":"rename","path":"seed/config","to":"bare.git/config"})")) !=
             "served",
         "and nothing is moved into it");
  Expect(workspace.WriteFileSync("trips/plan.md", "plan", remote::Precondition::Anything()).status ==
             remote::RemoteWorkspace::WriteResult::Status::Ok,
         "a note beside them is written");

  const std::filesystem::path ran = host.dir.scratch() / "git-ran-this";
  const std::string note(64 * 1024, 'n');
  WriteFile(host.notes / "long.md", note);
  const auto git = [&](std::vector<std::string> arguments) {
    arguments.insert(arguments.begin(), {"git", "-C", host.notes.string()});
    const auto result = platform::RunSubprocess(arguments, platform::SubprocessOptions{.timeout_ms = 20000});
    Expect(result.success(), "git: " + result.stderr_text);
  };
  git({"init", "-q"});
  git({"add", "long.md"});
  git({"config", "core.fsmonitor", "touch " + ran.string() + "; false"});
  std::string error;
  const auto fetched = link->Call(remote::method::kObjectFetch,
                                  Parsed(R"({"objects":[{"path":"long.md","base":")" +
                                         util::HashContent("an older note").Hex() + R"("}]})"),
                                  &error);
  Expect(fetched.has_value(), "a note is fetched against an older version: " + error);
  Expect(!std::filesystem::exists(ran), "without running git, whose configuration names a command, in the notes");
}

void TestAttachTakesNoOtherScope() {
  for (const std::vector<std::string>& arguments :
       {std::vector<std::string>{"attach", "--scope", "full"}, {"attach", "--scope"}, {"attach", "--scope", ""},
        {"start", "--scope", "background"}, {"serve-stdio", "--scope", "background"}}) {
    std::vector<std::string> argv{ServerBinary()};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    const auto result = platform::RunSubprocess(argv, platform::SubprocessOptions{.timeout_ms = 20000});
    Expect(result.exit_code == 2 && result.stdout_text.empty() && result.stderr_text.starts_with("usage:"),
           arguments[0] + " with a scope it does not know prints its usage and serves nothing");
  }
}

void TestAServerThatKnowsNoScopeServesNothing() {
  const ShortServerDir dir;
  std::filesystem::create_directories(dir.path());
  std::string error;
  const util::UniqueFd listener(platform::ListenUnixSocket(remote::ServerSocketPath(dir.path()), &error));
  Expect(listener.Get() >= 0, "an older server listens: " + error);
  std::atomic<bool> greeted{false};
  remote::RemotePeer older;
  older.OnRequest(remote::method::kServerHello, [&](std::uint64_t id, const util::JsonValue&) {
    greeted = true;
    older.Reply(id, util::JsonValue(true));
  });
  bool accepted = false;
  std::thread accepting([&] {
    pollfd waiting{.fd = listener.Get(), .events = POLLIN, .revents = 0};
    if (::poll(&waiting, 1, std::chrono::milliseconds(kWait).count()) != 1) {
      return;
    }
    const int fd = ::accept4(listener.Get(), nullptr, nullptr, SOCK_CLOEXEC);
    accepted = fd >= 0 && older.Start(fd, fd, {});
  });
  auto client = remote::RemoteServerClient::Create();
  const bool connected = client->ConnectCommand({ServerBinary(), "attach", "--scope", "background",
                                                 "--socket-dir", dir.path().string()},
                                                remote::MobileHello("0.0.0"), &error);
  accepting.join();
  Expect(accepted, "the older server takes the connection");
  Expect(!connected && !greeted.load() && error.find("did not limit the link") != std::string::npos,
         "the attach ends before a byte of the client reaches a server that cannot hold it to the scope: " + error);
  older.Stop();
}

}

void RegisterRemoteBackgroundScopeTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteBackgroundScope/EveryOtherFamilyIsRefused", TestABackgroundLinkIsRefusedEveryOtherFamily);
  AddTest(tests, "RemoteBackgroundScope/ItSyncsNotes", TestABackgroundLinkSyncsNotes);
  AddTest(tests, "RemoteBackgroundScope/TheHelloCannotWidenIt", TestTheHelloCannotWidenABackgroundLink);
  AddTest(tests, "RemoteBackgroundScope/ItCannotTypeIntoAProcess", TestABackgroundLinkCannotTypeIntoAProcess);
  AddTest(tests, "RemoteBackgroundScope/ItCannotRunGitThroughTheNotes", TestABackgroundLinkCannotRunGitThroughTheNotes);
  AddTest(tests, "RemoteBackgroundScope/AttachTakesNoOtherScope", TestAttachTakesNoOtherScope);
  AddTest(tests, "RemoteBackgroundScope/AServerThatKnowsNoScopeServesNothing",
          TestAServerThatKnowsNoScopeServesNothing);
}

}
