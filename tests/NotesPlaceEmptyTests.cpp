#include "TestRunner.h"
#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "project/NotesLibrary.h"
#include "workspace/SidebarMetrics.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/services/NotesService.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NotesService;
using ActionId = microide::workspace::WorkspaceShell::ActionId;
using Access = microide::workspace::WorkspaceShell::TestAccess;

std::filesystem::path NotesFolder(std::string_view folder) { return notes::FolderPath(notes::NotesRoot(), folder); }

struct NotesEmptyFixture {
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  FlowFixture flow{"main.c", "int main;\n", [](const std::filesystem::path&) {
                     WriteFile(NotesFolder("General") / "ideas.md", "y");
                     std::filesystem::create_directories(NotesFolder("Empty"));
                   }};

  NotesEmptyFixture() {
    Access::Notes(flow.shell).Expand("Empty");
    Access::Notes(flow.shell).Expand("General");
    Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show notes"), "the Notes place shows");
    Settle();
  }

  void Settle() {
    Access::SettleFileWrites(flow.shell);
    flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
    (void)flow.shell.ConsumePendingRenderInvalidation();
  }
  std::vector<std::string> Rows() {
    std::vector<std::string> rows;
    for (const plugin::PluginHost::SidebarItem& item : Access::PluginSidebarItems(flow.shell)) {
      rows.push_back(std::string(static_cast<std::size_t>(item.depth) * 2, ' ') + item.label);
    }
    return rows;
  }
  SDL_FRect RowRect(std::size_t index) {
    const std::vector<SDL_FRect> rects = Access::PreparedSidebarListRowRects(flow.shell);
    Expect(index < rects.size(), "the row is painted");
    return index < rects.size() ? rects[index] : SDL_FRect{};
  }
  workspace::RenderInvalidation Key(SDL_Keycode key) { return Settled(DispatchEvents(flow.shell, {KeyDownEvent(key)})); }
  workspace::RenderInvalidation Type(const char* text) {
    return Settled(DispatchEvents(flow.shell, {TextInputEvent(text)}));
  }
  workspace::RenderInvalidation Settled(workspace::RenderInvalidation redraw) {
    Access::FlushPendingFileReads(flow.shell);
    redraw.Merge(flow.shell.ConsumePendingRenderInvalidation());
    return redraw;
  }
};

void TestAnEmptyFolderSaysSoInOneLineWithNewNote() {
  NotesEmptyFixture fixture;
  Expect(fixture.Rows() == std::vector<std::string>{"Empty", "  No notes yet.", "General", "  ideas"},
         "an expanded empty folder shows one line under it");
  const auto painted = Access::PaintedEmptyRows(fixture.flow.shell);
  Expect(painted.size() == 1 && painted[0].sentence == "No notes yet." && painted[0].action == "New Note",
         "painted as the shared empty-state row with the New Note action");
  const SDL_FRect action = painted[0].action_rect;
  const SDL_FRect row = fixture.RowRect(1);
  fixture.flow.ExpectFresh(
      DispatchEvents(fixture.flow.shell, {MouseMotionEvent(row.x + 2.0f, action.y + action.h * 0.5f)}),
      "entering the empty row");
  fixture.flow.ExpectFresh(
      DispatchEvents(fixture.flow.shell, {MouseMotionEvent(action.x + action.w * 0.5f, action.y + action.h * 0.5f)}),
      "hovering New Note");
  fixture.flow.ExpectFresh(DispatchEvents(fixture.flow.shell, {MouseMotionEvent(action.x + action.w * 0.5f, 2.0f)}),
                           "leaving New Note");
}

void TestClickingTheEmptyRowCreatesInItsFolder() {
  NotesEmptyFixture fixture;
  Access::SetPluginSidebarSelectedIndex(fixture.flow.shell, 3);
  const auto painted = Access::PaintedEmptyRows(fixture.flow.shell);
  Expect(painted.size() == 1, "one empty row is painted");
  fixture.flow.ExpectFresh(fixture.flow.Click(painted[0].action_rect), "clicking New Note in the empty row");
  Expect(Access::PromptSurfaceVisible(fixture.flow.shell) &&
             Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in Empty.",
         "the empty row's New Note creates in its own folder, not the selected row's");
  (void)fixture.Type("first");
  (void)fixture.Key(SDLK_RETURN);
  fixture.Settle();
  Expect(std::filesystem::exists(NotesFolder("Empty") / "first.md"), "the note lands in that folder");
  Expect(fixture.Rows() == std::vector<std::string>{"Empty", "  first", "General", "  ideas"},
         "and replaces the empty line");
}

void TestEnterOnTheEmptyRowCreatesAndItIsNoNote() {
  NotesEmptyFixture fixture;
  Access::SetPluginSidebarSelectedIndex(fixture.flow.shell, 1);
  Expect(!Access::IsActionEnabled(fixture.flow.shell, ActionId::RenameNote) &&
             !Access::IsActionEnabled(fixture.flow.shell, ActionId::DeleteNote),
         "the empty line can be neither renamed nor deleted");
  Access::CurrentProjectState(fixture.flow.shell).surface.focus = workspace::FocusTarget::Sidebar;
  (void)fixture.Key(SDLK_RETURN);
  Expect(Access::PromptSurfaceVisible(fixture.flow.shell) &&
             Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in Empty.",
         "Enter on the empty line asks for a new note in its folder");
  Expect(Access::CurrentProjectState(fixture.flow.shell).focused_group().open_tabs.size() == 1,
         "and opens nothing");
}

void TestAFilterMatchingNothingShowsOneLineWithoutAction() {
  NotesEmptyFixture fixture;
  (void)fixture.flow.Click(workspace::NotesFilterRect(Access::CurrentLayout(fixture.flow.shell).sidebar));
  fixture.flow.ExpectFresh(fixture.Type("zzz"), "typing a filter that matches nothing");
  Expect(fixture.Rows().empty(), "no folder is listed");
  const auto painted = Access::PaintedEmptyRows(fixture.flow.shell);
  Expect(painted.size() == 1 && painted[0].sentence == "No notes match \xE2\x80\x9Czzz\xE2\x80\x9D." &&
             painted[0].action.empty(),
         "one line says no notes match, with no action");
  fixture.flow.ExpectFresh(fixture.Key(SDLK_ESCAPE), "clearing the filter");
  Expect(fixture.Rows() == std::vector<std::string>{"Empty", "  No notes yet.", "General", "  ideas"},
         "clearing the filter restores the tree");
}

void TestAFilterMatchingOneFolderListsOnlyThatFolder() {
  NotesEmptyFixture fixture;
  (void)fixture.flow.Click(workspace::NotesFilterRect(Access::CurrentLayout(fixture.flow.shell).sidebar));
  (void)fixture.Type("ide");
  Expect(fixture.Rows() == std::vector<std::string>{"General", "  ideas"},
         "a filter lists the matching folder only, without the empty one or its line");
}

void TestNoNotesAtAllSaysSoAndCreatesAtTheRoot() {
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  FlowFixture flow{"main.c", "int main;\n"};
  Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show notes"), "the Notes place shows");
  Access::SettleFileWrites(flow.shell);
  flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
  const auto painted = Access::PaintedEmptyRows(flow.shell);
  Expect(painted.size() == 1 && painted[0].sentence == "No notes yet." && painted[0].action == "New Note",
         "an empty notes folder shows one line saying so, with New Note");
  (void)flow.Click(painted[0].action_rect);
  Expect(Access::PromptSurfaceVisible(flow.shell) && Access::PromptSurfaceMessage(flow.shell) == "Create in Notes.",
         "which creates at the root: " + Access::PromptSurfaceMessage(flow.shell));
}

}

void RegisterNotesPlaceEmptyTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesPlaceEmpty/AnEmptyFolderSaysSoInOneLineWithNewNote",
          TestAnEmptyFolderSaysSoInOneLineWithNewNote);
  AddTest(tests, "NotesPlaceEmpty/ClickingTheEmptyRowCreatesInItsFolder", TestClickingTheEmptyRowCreatesInItsFolder);
  AddTest(tests, "NotesPlaceEmpty/NoNotesAtAllSaysSoAndCreatesAtTheRoot", TestNoNotesAtAllSaysSoAndCreatesAtTheRoot);
  AddTest(tests, "NotesPlaceEmpty/EnterOnTheEmptyRowCreatesAndItIsNoNote", TestEnterOnTheEmptyRowCreatesAndItIsNoNote);
  AddTest(tests, "NotesPlaceEmpty/AFilterMatchingNothingShowsOneLineWithoutAction",
          TestAFilterMatchingNothingShowsOneLineWithoutAction);
  AddTest(tests, "NotesPlaceEmpty/AFilterMatchingOneFolderListsOnlyThatFolder",
          TestAFilterMatchingOneFolderListsOnlyThatFolder);
}

}
