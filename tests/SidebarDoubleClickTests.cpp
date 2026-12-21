#include "TestRunner.h"
#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "support/GitSidebarWait.h"
#include "plugin/PluginHost.h"
#include "project/NotesLibrary.h"
#include "workspace/services/NotesService.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using Access = microide::workspace::WorkspaceShell::TestAccess;
using microide::workspace::FocusTarget;

FocusTarget Focus(FlowFixture& flow) { return Access::CurrentProjectState(flow.shell).surface.focus; }

SDL_FRect Row(FlowFixture& flow, std::string_view name) {
  const std::optional<SDL_FRect> rect = flow.ElementRect(name);
  Expect(rect.has_value(), std::string("the row ") + std::string(name) + " is shown");
  return rect.value_or(SDL_FRect{});
}

void Settle(FlowFixture& flow) {
  Access::SettleFileWrites(flow.shell);
  Access::FlushPendingFileReads(flow.shell);
  flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
  (void)flow.shell.ConsumePendingRenderInvalidation();
}

void TestADoubleClickOnAFileGivesTheEditorTheKeyboard() {
  FlowFixture flow{"main.c", "int main;\n", [](const std::filesystem::path& root) {
                     WriteFile(root / "other.c", "int other;\n");
                     WriteFile(root / "lib" / "deep.c", "int deep;\n");
                   }};
  Settle(flow);
  (void)flow.Click(Row(flow, "row:tree/other.c"));
  Settle(flow);
  Expect(Access::ActiveEditor(flow.shell).path().filename() == "other.c" && Focus(flow) == FocusTarget::Sidebar,
         "a click opens the file and keeps the keyboard in Files");
  (void)flow.Click(Row(flow, "row:tree/other.c"), 2);
  Settle(flow);
  Expect(Focus(flow) == FocusTarget::Editor, "the second click of a double click gives the editor the keyboard");

  (void)flow.Click(Row(flow, "row:tree/other.c"));
  Settle(flow);
  (void)flow.Click(Row(flow, "row:tree/main.c"), 2);
  Settle(flow);
  Expect(Access::ActiveEditor(flow.shell).path().filename() == "main.c" && Focus(flow) == FocusTarget::Sidebar,
         "a second click on another row is a click of its own, whatever the click count");

  (void)flow.DoubleClick(Row(flow, "row:tree/lib"));
  Settle(flow);
  Expect(Focus(flow) == FocusTarget::Sidebar, "a double click on a folder opens nothing and keeps the keyboard");
}

void TestEnterOnAFileGivesTheEditorTheKeyboard() {
  FlowFixture flow{"main.c", "int main;\n", [](const std::filesystem::path& root) {
                     WriteFile(root / "other.c", "int other;\n");
                     WriteFile(root / "lib" / "deep.c", "int deep;\n");
                   }};
  Settle(flow);
  (void)flow.Click(Row(flow, "row:tree/other.c"));
  Settle(flow);
  Expect(Focus(flow) == FocusTarget::Sidebar, "a click keeps the keyboard in Files");
  (void)DispatchEvents(flow.shell, {KeyDownEvent(SDLK_RETURN)});
  Settle(flow);
  Expect(Access::ActiveEditor(flow.shell).path().filename() == "other.c" && Focus(flow) == FocusTarget::Editor,
         "Enter on a file row opens it and gives the editor the keyboard");

  (void)flow.Click(Row(flow, "row:tree/lib"));
  Settle(flow);
  const auto lib_expanded = [&flow] { return flow.ElementRect("row:tree/deep.c").has_value(); };
  const bool before = lib_expanded();
  Expect(Focus(flow) == FocusTarget::Sidebar, "a click on a folder keeps the keyboard in Files");
  (void)DispatchEvents(flow.shell, {KeyDownEvent(SDLK_RETURN)});
  Settle(flow);
  Expect(lib_expanded() != before && Focus(flow) == FocusTarget::Sidebar,
         "Enter on a folder toggles it and keeps the keyboard in Files");
}

void TestADoubleClickOnANoteGivesTheEditorTheKeyboard() {
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  FlowFixture flow{"main.c", "int main;\n", [](const std::filesystem::path&) {
                     WriteFile(project::notes::FolderPath(project::notes::NotesRoot(), "General") / "ideas.md", "x");
                   }};
  Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show notes"), "the Notes place shows");
  Settle(flow);
  (void)flow.Click(Row(flow, "row:notes/General"));
  Settle(flow);
  (void)flow.Click(Row(flow, "row:notes/General/ideas"));
  Settle(flow);
  Expect(Access::ActiveEditor(flow.shell).path().filename() == "ideas.md" && Focus(flow) == FocusTarget::Sidebar,
         "a click opens the note and keeps the keyboard in the place");
  (void)flow.Click(Row(flow, "row:notes/General/ideas"), 2);
  Settle(flow);
  Expect(Focus(flow) == FocusTarget::Editor, "a double click gives the editor the keyboard");

  Access::CurrentProjectState(flow.shell).surface.focus = FocusTarget::Sidebar;
  (void)flow.DoubleClick(Row(flow, "row:notes/General"));
  Settle(flow);
  Expect(Focus(flow) == FocusTarget::Sidebar, "a double click on a folder opens nothing");
}

void TestADoubleClickOnAnOutlineSymbolGivesTheEditorTheKeyboard() {
  FlowFixture flow{"main.c", "int a;\nint main;\n"};
  Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show outline"), "the Outline shows");
  Access::ApplyOutlineSymbols(flow.shell, flow.file,
                              {plugin::PluginHost::DocumentSymbolNode{
                                  .name = "main", .kind = "function", .line = 2, .column = 5, .end_line = 2}});
  Settle(flow);
  (void)flow.Click(Row(flow, "row:outline/main"));
  Settle(flow);
  Expect(Access::ActiveEditor(flow.shell).cursor_line() == 1 && Focus(flow) == FocusTarget::Sidebar,
         "a click moves the caret to the symbol and keeps the keyboard in the Outline");
  (void)flow.Click(Row(flow, "row:outline/main"), 2);
  Settle(flow);
  Expect(Focus(flow) == FocusTarget::Editor, "a double click gives the editor the keyboard");
}

void TestADoubleClickOnAChangeGivesItsDiffTheKeyboard() {
  FlowFixture flow{"base.txt", "base\n", [](const std::filesystem::path& root) {
                     InitializeGitRepo(root);
                     CommitAll(root, "base", "base");
                     WriteFile(root / "base.txt", "changed\n");
                   }};
  Access::ShowGitSidebar(flow.shell);
  Expect(WaitForGitSidebarEntryCount(flow.shell, 1), "Changes lists the changed file");
  Settle(flow);
  (void)flow.Click(Row(flow, "row:git/base.txt"));
  Expect(Access::ActiveTabIsCompare(flow.shell) && Focus(flow) == FocusTarget::Sidebar,
         "a click opens the diff and keeps the keyboard in Changes");
  (void)flow.Click(Row(flow, "row:git/base.txt"), 2);
  Expect(Focus(flow) == FocusTarget::Editor, "a double click gives the diff the keyboard");
  Access::CurrentProjectState(flow.shell).surface.focus = FocusTarget::Sidebar;
  (void)DispatchEvents(flow.shell, {KeyDownEvent(SDLK_RETURN)});
  Expect(Focus(flow) == FocusTarget::Editor, "Enter on a change gives its diff the keyboard");

  workspace::ProjectWorkspaceState& state = Access::CurrentProjectState(flow.shell);
  state.panel.content = workspace::PanelContentKind::Output;
  state.panel.maximized = true;
  state.surface.focus = FocusTarget::Sidebar;
  Access::NoteLayoutInputsChanged(flow.shell);
  Settle(flow);
  (void)flow.Click(Row(flow, "row:git/base.txt"));
  Expect(Focus(flow) == FocusTarget::Editor,
         "with a maximized panel over the editor a click gives the diff the keyboard, as in Files");
}

}

void RegisterSidebarDoubleClickTests(std::vector<TestCase>& tests) {
  AddTest(tests, "SidebarDoubleClick/ADoubleClickOnAFileGivesTheEditorTheKeyboard",
          TestADoubleClickOnAFileGivesTheEditorTheKeyboard);
  AddTest(tests, "SidebarDoubleClick/EnterOnAFileGivesTheEditorTheKeyboard",
          TestEnterOnAFileGivesTheEditorTheKeyboard);
  AddTest(tests, "SidebarDoubleClick/ADoubleClickOnANoteGivesTheEditorTheKeyboard",
          TestADoubleClickOnANoteGivesTheEditorTheKeyboard);
  AddTest(tests, "SidebarDoubleClick/ADoubleClickOnAnOutlineSymbolGivesTheEditorTheKeyboard",
          TestADoubleClickOnAnOutlineSymbolGivesTheEditorTheKeyboard);
  AddTest(tests, "SidebarDoubleClick/ADoubleClickOnAChangeGivesItsDiffTheKeyboard",
          TestADoubleClickOnAChangeGivesItsDiffTheKeyboard);
}

}
