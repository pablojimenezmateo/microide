#include "TestSupport.h"

#include "workspace/FileUri.h"
#include "workspace/lsp/WorkspaceLspClient.h"
#include "workspace/lsp/WorkspaceLspManager.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace microide::tests {
namespace {

using microide::workspace::LspClient;
using microide::workspace::WorkspaceShell;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;

constexpr std::string_view kGatedServer = R"py(import json
import os
import sys

gate = os.open(sys.argv[1], os.O_RDONLY)
log = open(sys.argv[2], "a", buffering=1)
providers = {
    "textDocument/semanticTokens/full": ("semanticTokensProvider", {"legend": {"tokenTypes": ["type"], "tokenModifiers": []}, "full": True}, {"data": []}),
    "textDocument/inlayHint": ("inlayHintProvider", True, []),
    "textDocument/codeLens": ("codeLensProvider", {}, []),
}
offered = [method for method in providers if providers[method][0] in sys.argv[3:]]

def read_message():
    length = 0
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line == b"\r\n":
            break
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":", 1)[1])
    return json.loads(sys.stdin.buffer.read(length))

def send(message):
    data = json.dumps(message).encode()
    sys.stdout.buffer.write(b"Content-Length: %d\r\n\r\n" % len(data) + data)
    sys.stdout.buffer.flush()

def answer(message, result):
    send({"jsonrpc": "2.0", "id": message["id"], "result": result})

def progress(token, kind, title):
    send({"jsonrpc": "2.0", "method": "$/progress",
          "params": {"token": token, "value": {"kind": kind, "title": title}}})

opened = 0
published = [{"range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 5}},
              "message": "cannot find name", "severity": 1, "code": 2304, "source": "ts",
              "data": {"fix": [1, "import"]}}]

while True:
    message = read_message()
    if message is None or message["method"] == "exit":
        break
    method = message["method"]
    if method == "initialize":
        os.read(gate, 1)
        capabilities = {providers[m][0]: providers[m][1] for m in offered}
        capabilities["textDocumentSync"] = 1
        if "saves with text" in sys.argv[3:]:
            capabilities["textDocumentSync"] = {"openClose": True, "change": 1, "save": {"includeText": True}}
        answer(message, {"capabilities": capabilities})
        continue
    if method == "workspace/symbol" and message["params"]["query"] == "crash":
        os._exit(1)
    document = message.get("params") or {}
    log.write(method + " " + document.get("textDocument", {}).get("uri", "") + "\n")
    if method == "textDocument/didSave" and "text" in document:
        log.write("saved " + json.dumps(document["text"]) + " " + document["textDocument"]["uri"] + "\n")
    if method == "textDocument/didOpen" and "two tasks" in sys.argv[3:]:
        opened += 1
        if opened == 1:
            progress("index", "begin", "Indexing")
            progress(7, "begin", "Checking")
            progress("index", "end", "")
        else:
            progress(7, "end", "")
    if method == "textDocument/didOpen" and "diagnostics" in sys.argv[3:]:
        send({"jsonrpc": "2.0", "method": "textDocument/publishDiagnostics",
              "params": {"uri": document["textDocument"]["uri"], "diagnostics": published}})
    if method == "textDocument/codeAction":
        answer(message, [{"title": "same" if document["context"]["diagnostics"] == published
                          else json.dumps(document["context"]["diagnostics"])}])
    elif "id" in message:
        answer(message, providers[method][2] if method in providers else [])
)py";

const std::vector<std::string> kOverlayMethods = {"textDocument/semanticTokens/full", "textDocument/inlayHint",
                                                  "textDocument/codeLens"};

class GatedServer {
 public:
  explicit GatedServer(const std::filesystem::path& folder)
      : script_(folder / "server.py"), gate_(folder / "gate"), log_(folder / "log") {
    WriteFile(script_, std::string(kGatedServer));
    WriteFile(log_, "");
    Expect(::mkfifo(gate_.c_str(), 0600) == 0, "the gate exists");
    gate_fd_ = ::open(gate_.c_str(), O_RDWR | O_CLOEXEC);
    Expect(gate_fd_ >= 0, "the gate opens");
  }
  ~GatedServer() { ::close(gate_fd_); }
  GatedServer(const GatedServer&) = delete;
  GatedServer& operator=(const GatedServer&) = delete;

  std::vector<std::string> Command(const std::vector<std::string>& providers) const {
    std::vector<std::string> command = {"python3", script_.string(), gate_.string(), log_.string()};
    command.insert(command.end(), providers.begin(), providers.end());
    return command;
  }

  void AnswerInitialize() const { Expect(::write(gate_fd_, "x", 1) == 1, "the gate takes one pass"); }

  std::size_t Received(const std::string& method, const std::filesystem::path& file) const {
    const std::string wanted = method + " " + workspace::FileUriForPath(file);
    std::ifstream log(log_);
    std::size_t count = 0;
    for (std::string line; std::getline(log, line);) {
      count += line == wanted ? 1 : 0;
    }
    return count;
  }

 private:
  std::filesystem::path script_;
  std::filesystem::path gate_;
  std::filesystem::path log_;
  int gate_fd_ = -1;
};

struct PythonProject {
  TemporaryDirectory folder;
  std::filesystem::path root = folder.path() / "proj";
  std::filesystem::path first = root / "first.py";
  std::filesystem::path second = root / "second.py";
  GatedServer server{folder.path()};
  WorkspaceShell shell;

  explicit PythonProject(const std::vector<std::string>& providers) {
    WriteFile(first, "first = 1\n");
    WriteFile(second, "second = 2\n");
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), "the project opens");
    Manager().RegisterServer({"python"}, platform::SharedLocalProcessLauncher(), server.Command(providers),
                             workspace::FileUriForPath(root), root.string(), false);
  }

  workspace::LspManager& Manager() { return WorkspaceShellTestAccess::LspManagerForTesting(shell); }

  template <typename Predicate>
  bool Pump(Predicate&& ready) {
    return WaitUntil([&ready] { return ready(); }, std::chrono::seconds(20), std::chrono::milliseconds(1),
                     [this] { WorkspaceShellTestAccess::ConsumeLspCallbacks(shell); });
  }

  bool ServerIsReady() {
    LspClient* const client = Manager().FindStartedServer("python");
    return client != nullptr && client->IsInitialized();
  }

  void LetEverythingSentArrive() {
    for (int round = 0; round < 2; ++round) {
      bool answered = false;
      Manager().FindStartedServer("python")->RequestWorkspaceSymbolAsync(
          "sync", [&answered](const auto&) { answered = true; });
      Expect(Pump([&answered] { return answered; }), "the server answers after what it was sent before");
      WorkspaceShellTestAccess::OnFramePresented(shell);
    }
  }

  void ExpectOverlaysAskedOnce(const std::filesystem::path& file, std::size_t times, const std::string& when) {
    for (const std::string& method : kOverlayMethods) {
      const std::size_t received = server.Received(method, file);
      Expect(received == times, when + ": " + method + " for " + file.filename().string() + " came " +
                                    std::to_string(received) + " times, not " + std::to_string(times));
    }
  }
};

const std::vector<std::string> kAllProviders = {"semanticTokensProvider", "inlayHintProvider", "codeLensProvider"};

void TestFilesOpenedBeforeTheServerIsReadyGetTheirOverlays() {
  PythonProject project(kAllProviders);
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.first), "the first file opens");
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.second), "the second file opens");
  WorkspaceShellTestAccess::OnFramePresented(project.shell);
  Expect(!project.ServerIsReady(), "the server has not answered initialize");

  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the server becomes ready");
  project.LetEverythingSentArrive();
  for (const std::filesystem::path& file : {project.first, project.second}) {
    Expect(project.server.Received("textDocument/didOpen", file) == 1, "the server is told of the file once");
    project.ExpectOverlaysAskedOnce(file, 1, "after initialize");
  }
}

void TestAServerSeenReadyHasPostedWhatWaitedForIt() {
  PythonProject project(kAllProviders);
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.first), "the file opens");
  WorkspaceShellTestAccess::OnFramePresented(project.shell);
  const LspClient* const client = project.Manager().FindStartedServer("python");
  Expect(client != nullptr && client->PendingRequestCount() == 0, "nothing is under way before initialize");

  project.server.AnswerInitialize();
  Expect(WaitUntil([&] { return project.ServerIsReady(); }, std::chrono::seconds(20), std::chrono::milliseconds(0)),
         "the server becomes ready");
  Expect(client->PendingRequestCount() == 1, "the overlays of the waiting file are posted when the server is ready");
  project.LetEverythingSentArrive();
  project.ExpectOverlaysAskedOnce(project.first, 1, "after initialize");
}

void TestARestartedServerGetsTheShownFileAndItsOverlays() {
  PythonProject project(kAllProviders);
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.first), "the file opens");
  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the server becomes ready");
  project.LetEverythingSentArrive();

  LspClient* const crashing = project.Manager().FindStartedServer("python");
  crashing->RequestWorkspaceSymbolAsync("crash", [](const auto&) {});
  Expect(project.Pump([&] { return project.Manager().FindStartedServer("python") == nullptr; }),
         "the server is gone");
  Expect(project.Pump([&] {
           WorkspaceShellTestAccess::OnFramePresented(project.shell);
           return project.Manager().FindStartedServer("python") != nullptr;
         }),
         "a new server starts for the shown file");
  WorkspaceShellTestAccess::OnFramePresented(project.shell);

  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the new server becomes ready");
  project.LetEverythingSentArrive();
  Expect(project.server.Received("textDocument/didOpen", project.first) == 2, "each server is told of the file once");
  project.ExpectOverlaysAskedOnce(project.first, 2, "after the restart");
}

void TestAServerIsNotAskedForOverlaysItDoesNotOffer() {
  PythonProject project({"inlayHintProvider"});
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.first), "the file opens");
  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the server becomes ready");
  project.LetEverythingSentArrive();
  Expect(project.server.Received("textDocument/inlayHint", project.first) == 1, "the offered overlay is asked for");
  Expect(project.server.Received("textDocument/semanticTokens/full", project.first) == 0 &&
             project.server.Received("textDocument/codeLens", project.first) == 0,
         "the others are not");
}

void TestARefusedDidOpenIsSentWithALaterFrame() {
  TemporaryDirectory folder;
  const std::filesystem::path root = folder.path() / "proj";
  const std::filesystem::path file = root / "main.py";
  WriteFile(file, "value = 1\n");
  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), "the project opens");
  auto stub = std::make_unique<LspClient>();
  LspClient* const client = stub.get();
  client->EnableTestStubMode();
  client->SetMaxQueuedBytesForTesting(0);
  WorkspaceShellTestAccess::LspManagerForTesting(shell).InstallTestClientForTesting("python", std::move(stub));
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, file), "the file opens");
  WorkspaceShellTestAccess::OnFramePresented(shell);
  const std::string uri = workspace::FileUriForPath(file);
  Expect(!client->HasOpenDocument(uri), "a full queue refuses the file");

  client->SetMaxQueuedBytesForTesting(1 << 20);
  WorkspaceShellTestAccess::OnFramePresented(shell);
  Expect(client->HasOpenDocument(uri), "the server is told of the file once its queue has room");
}

void TestAQuickFixRequestReturnsTheDiagnosticAsTheServerSentIt() {
  PythonProject project({"diagnostics"});
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.first), "the file opens");
  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the server becomes ready");
  project.LetEverythingSentArrive();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(project.shell, "code-actions"), "the code actions are asked for");
  const auto& items = WorkspaceShellTestAccess::CodeActionSession(project.shell).items;
  Expect(project.Pump([&items] { return !items.empty(); }), "the server answers");
  Expect(items.front().title == "same",
         "the server finds its code, source and data in the diagnostic again, got " + items.front().title);
}

void SwitchSetting(WorkspaceShell& shell, std::string_view id, bool on) {
  Expect(WorkspaceShellTestAccess::SetSettingValue(shell, id, on ? "true" : "false"), "the setting is written");
  WorkspaceShellTestAccess::ApplyLiveSettings(shell);
}

void TestTheMasterSwitchBringsTheServerBack() {
  PythonProject project(kAllProviders);
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.first), "the file opens");
  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the server becomes ready");
  project.LetEverythingSentArrive();

  SwitchSetting(project.shell, "lsp.enabled", false);
  Expect(project.Manager().FindStartedServer("python") == nullptr, "switching off stops the server");
  WorkspaceShellTestAccess::OnFramePresented(project.shell);
  Expect(project.Manager().FindStartedServer("python") == nullptr, "a frame does not start it again");

  SwitchSetting(project.shell, "lsp.enabled", true);
  WorkspaceShellTestAccess::OnFramePresented(project.shell);
  Expect(project.Manager().FindStartedServer("python") != nullptr, "switching on starts it for the shown file");
  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the new server becomes ready");
  project.LetEverythingSentArrive();
  Expect(project.server.Received("textDocument/didOpen", project.first) == 2, "each server is told of the file once");
  project.ExpectOverlaysAskedOnce(project.first, 2, "after switching on");
}

void TestAnOverlaySwitchedOnAgainReachesEveryOpenFile() {
  PythonProject project(kAllProviders);
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.first), "the first file opens");
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.second), "the second file opens");
  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the server becomes ready");
  project.LetEverythingSentArrive();

  for (const std::string_view id :
       {"lsp.semantic_tokens.enabled", "editor.inlay_hints.enabled", "lsp.code_lens.enabled"}) {
    SwitchSetting(project.shell, id, false);
    SwitchSetting(project.shell, id, true);
  }
  project.LetEverythingSentArrive();
  project.ExpectOverlaysAskedOnce(project.second, 2, "in the shown file");
  project.ExpectOverlaysAskedOnce(project.first, 2, "in the file behind it");
}

void TestAProjectInTheBackgroundFollowsASwitch() {
  TemporaryDirectory folder;
  const std::filesystem::path file = folder.path() / "one" / "main.py";
  WriteFile(file, "value = 1\n");
  WriteFile(folder.path() / "two" / "other.py", "other = 2\n");
  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, folder.path() / "one", false, false), "one opens");
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, file), "the file opens");
  editor::PluginDecorationData hints;
  hints.inline_texts.push_back({.line = 0, .anchor_column = 5, .text = ": int"});
  WorkspaceShellTestAccess::PublishPluginDecorationsForTest(shell, "lsp:inlay", file, std::move(hints));
  const auto has_hint = [&] {
    const auto* const presentation =
        WorkspaceShellTestAccess::CurrentProjectState(shell).plugin_presentation_if_present();
    const auto* const shown = presentation == nullptr ? nullptr : presentation->decorations.FindByPath(file);
    return shown != nullptr && !shown->inline_texts.empty();
  };

  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, folder.path() / "two", false, false), "two opens");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0), "back to one");
  WorkspaceShellTestAccess::ApplyLiveSettings(shell);
  Expect(has_hint(), "a visit to another project keeps the hint");

  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 1), "to two");
  SwitchSetting(shell, "editor.inlay_hints.enabled", false);
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0), "back to one");
  WorkspaceShellTestAccess::ApplyLiveSettings(shell);
  Expect(!has_hint(), "hints switched off elsewhere are gone here too");
}

void TestAServerIsBusyUntilItsLastTaskEnds() {
  using State = LspClient::ReadinessSnapshot::State;
  PythonProject project({"two tasks"});
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.first), "the first file opens");
  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the server becomes ready");
  project.LetEverythingSentArrive();
  const LspClient::ReadinessSnapshot busy = project.Manager().FindStartedServer("python")->GetReadinessSnapshot();
  Expect(busy.state == State::Indexing && busy.message == "Checking",
         "one of two tasks ended, and the other still runs: " + busy.message);

  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.second), "the second file opens");
  project.LetEverythingSentArrive();
  Expect(project.Manager().FindStartedServer("python")->GetReadinessSnapshot().state == State::Ready,
         "the server is ready when both have ended");
}

void TestSavingEveryFileTellsTheServerOfEach() {
  PythonProject project({"ready"});
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.first), "the first file opens");
  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the server becomes ready");
  WorkspaceShellTestAccess::ActiveEditor(project.shell).InsertText("# ");
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.second), "the second file opens");
  WorkspaceShellTestAccess::ActiveEditor(project.shell).InsertText("# ");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(project.shell, "save-all"), "both are saved");
  project.LetEverythingSentArrive();
  Expect(project.server.Received("textDocument/didSave", project.second) == 1, "the server hears of the one in front");
  Expect(project.server.Received("textDocument/didSave", project.first) == 1, "and of the one behind it");
}

void TestAServerThatAsksForTheTextOfASaveGetsIt() {
  PythonProject project({"saves with text"});
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(project.shell, project.first), "the file opens");
  project.server.AnswerInitialize();
  Expect(project.Pump([&] { return project.ServerIsReady(); }), "the server becomes ready");
  project.LetEverythingSentArrive();
  WorkspaceShellTestAccess::ActiveEditor(project.shell).InsertText("# ");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(project.shell, "save"), "the file is saved");
  project.LetEverythingSentArrive();
  Expect(project.server.Received("textDocument/didSave", project.first) == 1, "the server is told of the save");
  Expect(project.server.Received(R"(saved "# first = 1\n")", project.first) == 1, "with the text it asked for");
}

void TestAPluginToggledInAnotherProjectChangesTheServersOfThisOne() {
#if MICROIDE_HAS_LUA_PLUGINS
  TemporaryDirectory folder;
  const std::filesystem::path config_home = folder.path() / "config";
  WritePluginInit(config_home / "microide" / "plugins", "pylsp", R"lua(local ide = require("microide")
return ide.plugin({
  id = "pylsp",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.lsp.add({ id = "pylsp.server", language_id = "python", command = { "cat" } })
  end
})
)lua");
  WriteFile(folder.path() / "one" / "main.py", "value = 1\n");
  WriteFile(folder.path() / "two" / "other.py", "other = 2\n");
  ScopedPluginConfigHomeEnv scoped_config_home(config_home);
  WorkspaceShell shell;
  const auto knows_the_server = [&] {
    return WorkspaceShellTestAccess::LspManagerForTesting(shell).HasServer("python");
  };
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, folder.path() / "one", false, false), "one opens");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, folder.path() / "two", false, false), "two opens");
  Expect(knows_the_server(), "the plugin serves two");
  WorkspaceShellTestAccess::TogglePluginEnabled(shell, "pylsp");
  Expect(!knows_the_server(), "a plugin switched off serves two no more");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0), "back to one");
  Expect(!knows_the_server(), "nor one, which was in the background");

  WorkspaceShellTestAccess::TogglePluginEnabled(shell, "pylsp");
  Expect(knows_the_server(), "switched on again, it serves one");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 1), "to two");
  Expect(knows_the_server(), "and two");
#endif
}

void TestEachProjectsServersAreConfinedToItsOwnFolder() {
#if MICROIDE_HAS_LUA_PLUGINS
  TemporaryDirectory folder;
  const std::filesystem::path config_home = folder.path() / "config";
  WritePluginInit(config_home / "microide" / "plugins", "tools", R"lua(local ide = require("microide")
return ide.plugin({
  id = "tools",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.lsp.add({ id = "tools.server", language_id = "python", command = { "cat" } })
    ctx.debug.add({ id = "tools.adapter", type = "tools", command = { "cat" } })
  end
})
)lua");
  const std::vector<std::filesystem::path> projects = {folder.path() / "one", folder.path() / "two"};
  ScopedPluginConfigHomeEnv scoped_config_home(config_home);
  WorkspaceShell shell;
  const auto expect_own_folder_only = [&](std::size_t shown, const std::string& when) {
    const platform::SubprocessSandbox* const server =
        WorkspaceShellTestAccess::LspManagerForTesting(shell).ServerSandboxForTesting("python");
    const platform::SubprocessSandbox* const adapter =
        WorkspaceShellTestAccess::DapManagerForTesting(shell).AdapterSandboxForTesting("tools");
    for (const platform::SubprocessSandbox* const sandbox : {server, adapter}) {
      const std::string what = std::string(sandbox == server ? "the server " : "the debug adapter ") + when;
      Expect(sandbox != nullptr && sandbox->enabled, what + " is registered with a sandbox");
      for (const auto& roots : {sandbox->read_roots, sandbox->write_roots}) {
        Expect(std::ranges::count(roots, projects[shown]) == 1, what + " reaches its own project once");
        Expect(std::ranges::count(roots, projects[1 - shown]) == 0, what + " never reaches the other project");
      }
    }
  };
  for (const std::filesystem::path& project : projects) {
    WriteFile(project / "main.py", "value = 1\n");
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project, false, false), "the project opens");
  }
  expect_own_folder_only(1, "of a project just opened");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0), "back to the first project");
  expect_own_folder_only(0, "of a project shown again");

  WorkspaceShellTestAccess::TogglePluginEnabled(shell, "tools");
  WorkspaceShellTestAccess::TogglePluginEnabled(shell, "tools");
  expect_own_folder_only(0, "of a plugin switched on again");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 1), "to the second project");
  expect_own_folder_only(1, "of a plugin switched on again in the other project");
#endif
}

void TestAnEagerServerStaysOffWithTheMasterSwitch() {
#if MICROIDE_HAS_LUA_PLUGINS
  TemporaryDirectory folder;
  const std::filesystem::path config_home = folder.path() / "config";
  WritePluginInit(config_home / "microide" / "plugins", "eager", R"lua(local ide = require("microide")
return ide.plugin({
  id = "eager",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.lsp.add({ id = "eager.server", language_id = "python", command = { "cat" }, eager_start = true })
  end
})
)lua");
  WriteFile(folder.path() / "one" / "main.py", "value = 1\n");
  WriteFile(folder.path() / "two" / "other.py", "other = 2\n");
  ScopedPluginConfigHomeEnv scoped_config_home(config_home);
  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, folder.path() / "one", false, false), "one opens");
  Expect(WorkspaceShellTestAccess::LspManagerForTesting(shell).FindStartedServer("python") != nullptr,
         "an eager server starts with its project");

  SwitchSetting(shell, "lsp.enabled", false);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, folder.path() / "two", false, false), "two opens");
  Expect(WorkspaceShellTestAccess::LspManagerForTesting(shell).HasServer("python"), "the server is known in two");
  Expect(WorkspaceShellTestAccess::LspManagerForTesting(shell).FindStartedServer("python") == nullptr,
         "no server starts while language servers are off");
#endif
}

}

void RegisterLspServerReadinessTests(std::vector<TestCase>& tests) {
  AddTest(tests, "LspServerReadiness/FilesOpenedBeforeTheServerIsReadyGetTheirOverlays",
          TestFilesOpenedBeforeTheServerIsReadyGetTheirOverlays);
  AddTest(tests, "LspServerReadiness/AServerSeenReadyHasPostedWhatWaitedForIt",
          TestAServerSeenReadyHasPostedWhatWaitedForIt);
  AddTest(tests, "LspServerReadiness/ARestartedServerGetsTheShownFileAndItsOverlays",
          TestARestartedServerGetsTheShownFileAndItsOverlays);
  AddTest(tests, "LspServerReadiness/AServerIsNotAskedForOverlaysItDoesNotOffer",
          TestAServerIsNotAskedForOverlaysItDoesNotOffer);
  AddTest(tests, "LspServerReadiness/ARefusedDidOpenIsSentWithALaterFrame",
          TestARefusedDidOpenIsSentWithALaterFrame);
  AddTest(tests, "LspServerReadiness/AQuickFixRequestReturnsTheDiagnosticAsTheServerSentIt",
          TestAQuickFixRequestReturnsTheDiagnosticAsTheServerSentIt);
  AddTest(tests, "LspServerReadiness/TheMasterSwitchBringsTheServerBack", TestTheMasterSwitchBringsTheServerBack);
  AddTest(tests, "LspServerReadiness/AnOverlaySwitchedOnAgainReachesEveryOpenFile",
          TestAnOverlaySwitchedOnAgainReachesEveryOpenFile);
  AddTest(tests, "LspServerReadiness/AProjectInTheBackgroundFollowsASwitch",
          TestAProjectInTheBackgroundFollowsASwitch);
  AddTest(tests, "LspServerReadiness/AServerIsBusyUntilItsLastTaskEnds", TestAServerIsBusyUntilItsLastTaskEnds);
  AddTest(tests, "LspServerReadiness/SavingEveryFileTellsTheServerOfEach",
          TestSavingEveryFileTellsTheServerOfEach);
  AddTest(tests, "LspServerReadiness/AServerThatAsksForTheTextOfASaveGetsIt",
          TestAServerThatAsksForTheTextOfASaveGetsIt);
  AddTest(tests, "LspServerReadiness/EachProjectsServersAreConfinedToItsOwnFolder",
          TestEachProjectsServersAreConfinedToItsOwnFolder);
  AddTest(tests, "LspServerReadiness/APluginToggledInAnotherProjectChangesTheServersOfThisOne",
          TestAPluginToggledInAnotherProjectChangesTheServersOfThisOne);
  AddTest(tests, "LspServerReadiness/AnEagerServerStaysOffWithTheMasterSwitch",
          TestAnEagerServerStaysOffWithTheMasterSwitch);
}

}
