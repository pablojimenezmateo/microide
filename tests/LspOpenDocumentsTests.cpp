#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"

#include "util/JsonValue.h"
#include "workspace/FileUri.h"
#include "workspace/lsp/WorkspaceLspClient.h"
#include "workspace/lsp/WorkspaceLspManager.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::WorkspaceShell;
using Access = WorkspaceShell::TestAccess;
using Content = microide::workspace::TabEntry::EditorTabState::Content;

class MarkdownServerProject {
 public:
  MarkdownServerProject() {
    WritePluginInit(config_home_ / "microide" / "plugins", "mdlsp",
                    R"(local ide = require("microide")
return ide.plugin({
  id = "mdlsp",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.lsp.add({ id = "md.server", language_id = "markdown", command = { "md-lsp-server" } })
    ctx.commands.add("md.edit_first", function()
      ctx.editor.apply_edits({ path = "first.md",
        edits = { { start_line = 1, start_col = 1, end_line = 1, end_col = 1, text = "x" } } })
    end)
  end
})
)");
  }

  std::filesystem::path Write(const std::string& name, const std::string& text) const {
    WriteFile(root_ / name, text);
    return root_ / name;
  }

  const std::filesystem::path& root() const { return root_; }

  void Open() { Expect(Access::OpenProjectTab(shell, root_, false, false), "the project opens"); }

  workspace::LspClient& StartServer() {
    auto stub = std::make_unique<workspace::LspClient>();
    workspace::LspClient& server = *stub;
    server.EnableTestStubMode();
    Expect(Access::LspManagerForTesting(shell).InstallTestClientIntoExistingForTesting("markdown", std::move(stub)),
           "the stand-in server starts");
    return server;
  }

 private:
  TemporaryDirectory temp_dir_;
  std::filesystem::path config_home_ = temp_dir_.path() / "config";
  std::filesystem::path root_ = temp_dir_.path() / "proj";
  ScopedPluginConfigHomeEnv scoped_config_home_{config_home_};

 public:
  WorkspaceShell shell;
};

void TestTheTabInFrontIsOpenedOnTheServerAfterItsFrame() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  MarkdownServerProject project;
  const std::string first = workspace::FileUriForPath(project.Write("first.md", "one\n"));
  const std::string second = workspace::FileUriForPath(project.Write("second.md", "two\n"));
  const std::string third = workspace::FileUriForPath(project.Write("third.md", "three\n"));
  project.Open();
  for (const char* name : {"first.md", "second.md", "third.md"}) {
    Access::OpenFile(project.shell, project.root() / name);
  }
  workspace::LspClient& server = project.StartServer();

  Access::ActivateTab(project.shell, 1);
  Expect(!server.HasOpenDocument(second), "switching tabs does not wait for the server");
  Access::OnFramePresented(project.shell);
  Expect(server.HasOpenDocument(second), "the tab that was switched to is opened after its frame");
  Expect(!server.HasOpenDocument(first) && !server.HasOpenDocument(third), "and only that one");

  Access::CloseTab(project.shell, 1);
  Access::OnFramePresented(project.shell);
  Expect(!server.HasOpenDocument(second), "the closed tab is closed on the server");
  Expect(server.HasOpenDocument(third), "the tab that a close brought to the front is opened too");
}

void TestAPluginsEditOfABackgroundTabReachesTheServer() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  MarkdownServerProject project;
  const std::string first = workspace::FileUriForPath(project.Write("first.md", "one\n"));
  project.Write("second.md", "two\n");
  project.Open();
  workspace::LspClient& server = project.StartServer();
  for (const char* name : {"first.md", "second.md"}) {
    Access::OpenFile(project.shell, project.root() / name);
    Access::OnFramePresented(project.shell);
  }
  const std::optional<int> before = server.TrackedDocumentVersion(first);
  Expect(before.has_value(), "both files are open on the server");
  Expect(Access::ExecuteCommandLine(project.shell, "md.edit_first"), "the plugin edits the file behind");
  Expect(server.TrackedDocumentVersion(first) == *before + 1, "and the server is told its new text");
}

void TestAFileIsOpenedOnTheServerOnlyOnceItIsLoaded() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  MarkdownServerProject project;
  std::string text;
  while (text.size() < 5u * 1024 * 1024) {
    text += "a line of a file that is read off the shell thread\n";
  }
  const std::filesystem::path big = project.Write("big.md", text);
  const std::string uri = workspace::FileUriForPath(big);
  project.Open();
  workspace::LspClient& server = project.StartServer();
  server.SetTestDocumentHighlightHandler(
      [](std::string, workspace::LspClient::Position, workspace::LspClient::DocumentHighlightCallback) {});

  Access::OpenFile(project.shell, big);
  Expect(Access::ActiveTabContentState(project.shell) == Content::Loading, "the file is still loading");
  Access::OnFramePresented(project.shell);
  Expect(!server.HasOpenDocument(uri), "the empty tab of a loading file is not told to the server");

  Access::FlushPendingFileReads(project.shell);
  Expect(Access::ActiveTabContentState(project.shell) == Content::Ready, "the file is loaded");
  Access::OnFramePresented(project.shell);
  Expect(server.HasOpenDocument(uri), "the loaded file is");
}

void TestHighlightsTurnedOnAgainAreAskedForAgain() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  MarkdownServerProject project;
  const std::filesystem::path file = project.Write("words.md", "word word\n");
  project.Open();
  workspace::LspClient& server = project.StartServer();
  std::vector<workspace::LspClient::DocumentHighlightCallback> asked;
  server.SetTestDocumentHighlightHandler(
      [&asked](std::string, workspace::LspClient::Position, workspace::LspClient::DocumentHighlightCallback answer) {
        asked.push_back(std::move(answer));
      });
  Access::OpenFile(project.shell, file);
  Access::FlushPendingFileReads(project.shell);
  const auto present = [&project] {
    Access::OnFramePresented(project.shell);
    Access::ConsumeLspCallbacks(project.shell);
  };
  Expect(SendKeyDown(project.shell, SDLK_RIGHT, SDL_KMOD_NONE), "the caret moves into the word");
  present();
  Expect(asked.size() == 1, "the word under the caret is asked for once");

  Expect(Access::SetSettingValue(project.shell, "lsp.document_highlight.enabled", "false"), "highlights go off");
  asked.front()(std::vector<workspace::LspClient::DocumentHighlight>{
      {.range = {.start = {.line = 0, .character = 0}, .end = {.line = 0, .character = 4}}, .kind = 1}});
  present();
  Expect(asked.size() == 1, "nothing is asked while they are off");

  Expect(Access::SetSettingValue(project.shell, "lsp.document_highlight.enabled", "true"), "highlights go on");
  present();
  Expect(asked.size() == 2, "the same word is asked for again, not left as the answer that came while they were off");
}

void TestAServerEditOfAFileOpenInADiffChangesItsBufferOnly() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  for (const bool diff_in_front : {true, false}) {
    MarkdownServerProject project;
    const std::filesystem::path open = project.Write("open.md", "aaa\n");
    const std::filesystem::path diffed = project.Write("diffed.md", "aaa\n");
    InitializeGitRepo(project.root());
    CommitAll(project.root(), "fixture", "fixture");
    WriteFile(diffed, "aaa\nmore\n");
    project.Open();
    workspace::LspClient& server = project.StartServer();
    Access::OpenFile(project.shell, open);
    (void)Access::ExecuteCommandLine(project.shell, "completion");
    Access::ConsumeLspCallbacks(project.shell);
    Expect(server.HasApplyEditHandler(), "the server may send edits");
    Expect(Access::OpenWorkingTreeComparison(project.shell, diffed, "HEAD", "HEAD"), "the diff opens");
    const editor::TextViewport& buffer = Access::ActiveCompare(project.shell).right_viewport;
    if (!diff_in_front) {
      Access::ActivateTab(project.shell, 0);
    }

    std::optional<util::JsonValue> params = util::ParseJson(
        "{\"edit\":{\"changes\":{\"" + workspace::FileUriForPath(diffed) +
        "\":[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,\"character\":3}},"
        "\"newText\":\"bbb\"}]}}}");
    Expect(params.has_value(), "the edit parses");
    server.SimulateServerRequestForTesting("workspace/applyEdit", std::move(*params),
                                           util::JsonValue(static_cast<std::int64_t>(1)));
    Access::ConsumeLspCallbacks(project.shell);
    Access::DrainProjectBackgroundExecutor(project.shell);

    Expect(buffer.lines()[0] == "bbb" && buffer.dirty(), "the diff's buffer takes the edit, unsaved");
    Expect(ReadFile(diffed) == "aaa\nmore\n", "and the file under it is not written as well");
  }
}

}

void RegisterLspOpenDocumentsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "LspOpenDocuments/TheTabInFrontIsOpenedOnTheServerAfterItsFrame",
          TestTheTabInFrontIsOpenedOnTheServerAfterItsFrame);
  AddTest(tests, "LspOpenDocuments/APluginsEditOfABackgroundTabReachesTheServer",
          TestAPluginsEditOfABackgroundTabReachesTheServer);
  AddTest(tests, "LspOpenDocuments/AFileIsOpenedOnTheServerOnlyOnceItIsLoaded",
          TestAFileIsOpenedOnTheServerOnlyOnceItIsLoaded);
  AddTest(tests, "LspOpenDocuments/HighlightsTurnedOnAgainAreAskedForAgain",
          TestHighlightsTurnedOnAgainAreAskedForAgain);
  AddTest(tests, "LspOpenDocuments/AServerEditOfAFileOpenInADiffChangesItsBufferOnly",
          TestAServerEditOfAFileOpenInADiffChangesItsBufferOnly);
}

}
