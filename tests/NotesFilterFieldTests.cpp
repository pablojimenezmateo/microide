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
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NotesService;
using microide::workspace::TextInputSurface;
using Access = microide::workspace::WorkspaceShell::TestAccess;

struct NotesFilterFixture {
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  FlowFixture flow{"main.c", "int main;\n", [](const std::filesystem::path& root) {
                     const std::filesystem::path folder = NotesService::FolderOf(
                         notes::Scope{.kind = notes::ScopeKind::Project,
                                      .project_key = workspace::ProjectStateDirectoryName(root)});
                     WriteFile(folder / "roadmap.md", "x");
                     WriteFile(folder / "plan.md", "x");
                     WriteFile(NotesService::FolderOf(notes::Scope{}) / "ideas.md", "y");
                   }};

  NotesFilterFixture() {
    Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show notes"), "the Notes place shows");
    Access::SettleFileWrites(flow.shell);
    flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
    (void)flow.shell.ConsumePendingRenderInvalidation();
  }

  SDL_FRect Field() { return workspace::NotesFilterRect(Access::CurrentLayout(flow.shell).sidebar); }
  TextInputSurface Surface() { return Access::CurrentTextInputSurface(flow.shell); }
  std::vector<std::string> Rows() {
    std::vector<std::string> rows;
    for (const plugin::PluginHost::SidebarItem& item : Access::PluginSidebarItems(flow.shell)) {
      rows.push_back(item.label);
    }
    return rows;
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

void TestClickingTheFieldFiltersAsYouType() {
  NotesFilterFixture fixture;
  Expect(fixture.Rows().size() == 5, "both sections list every note");
  fixture.flow.ExpectFresh(fixture.flow.Click(fixture.Field()), "focusing the field");
  Expect(fixture.Surface() == TextInputSurface::NotesFilter, "a click on the field gives it the keyboard");
  fixture.flow.ExpectFresh(fixture.Type("road"), "typing in the field");
  Expect(Access::Notes(fixture.flow.shell).Filter() == "road", "the typed text filters the place");
  Expect(fixture.Rows() == std::vector<std::string>{"project", "roadmap", "General"}, "only the matching note shows");
}

void TestEscapeClearsTheFieldThenLeavesIt() {
  NotesFilterFixture fixture;
  (void)fixture.flow.Click(fixture.Field());
  (void)fixture.Type("plan");
  fixture.flow.ExpectFresh(fixture.Key(SDLK_ESCAPE), "the first Escape");
  Expect(Access::Notes(fixture.flow.shell).Filter().empty() && fixture.Rows().size() == 5,
         "the first Escape clears the filter and restores the lists");
  Expect(fixture.Surface() == TextInputSurface::NotesFilter, "and keeps the keyboard in the field");
  fixture.flow.ExpectFresh(fixture.Key(SDLK_ESCAPE), "the second Escape");
  Expect(fixture.Surface() != TextInputSurface::NotesFilter, "the second Escape leaves the field");
  Expect(Access::CurrentProjectState(fixture.flow.shell).surface.focus == workspace::FocusTarget::Sidebar,
         "for the list");
}

void TestDownLeavesTheFieldAndUpOnTheFirstRowReturns() {
  NotesFilterFixture fixture;
  (void)fixture.flow.Click(fixture.Field());
  (void)fixture.Type("road");
  fixture.flow.ExpectFresh(fixture.Key(SDLK_DOWN), "Down from the field");
  Expect(fixture.Surface() != TextInputSurface::NotesFilter, "Down moves into the list");
  Expect(Access::Notes(fixture.flow.shell).Filter() == "road", "and keeps the filter");
  Access::SetPluginSidebarSelectedIndex(fixture.flow.shell, 0);
  fixture.flow.ExpectFresh(fixture.Key(SDLK_UP), "Up on the first row");
  Expect(fixture.Surface() == TextInputSurface::NotesFilter, "Up on the first row returns to the field");
}

void TestClickingARowLeavesTheField() {
  NotesFilterFixture fixture;
  (void)fixture.flow.Click(fixture.Field());
  (void)fixture.Type("road");
  const std::vector<SDL_FRect> rows = Access::PreparedSidebarListRowRects(fixture.flow.shell);
  Expect(rows.size() > 1, "rows are shown");
  fixture.flow.ExpectFresh(fixture.flow.Click(rows[1]), "clicking a row");
  Expect(fixture.Surface() != TextInputSurface::NotesFilter, "a click on a row takes the keyboard from the field");
  (void)fixture.Type("x");
  Expect(Access::Notes(fixture.flow.shell).Filter() == "road", "so typing no longer edits the filter");
}

void TestANoteFromAnotherProjectOpensHereAndWritesToItsOwnFolder() {
  NotesFilterFixture fixture;
  const std::filesystem::path other =
      NotesService::FolderOf(notes::Scope{.kind = notes::ScopeKind::Project, .project_key = "server-1a2b"}) /
      "deploy.md";
  WriteFile(other, "steps to ship\n");
  const std::filesystem::path root = Access::CurrentProjectState(fixture.flow.shell).root;
  (void)fixture.flow.Click(fixture.Field());
  fixture.flow.ExpectFresh(fixture.Type("ship"), "typing a filter that matches another project's note");
  Expect(fixture.Rows() == std::vector<std::string>{"project", "General", "Other projects", "deploy"},
         "the other project's note is listed under its own section");
  const plugin::PluginHost::SidebarItem& row = Access::PluginSidebarItems(fixture.flow.shell)[3];
  Expect(row.detail == "server \xC2\xB7 steps to ship", "labelled with its project and the line: " + row.detail);
  Access::SetPluginSidebarSelectedIndex(fixture.flow.shell, 3);
  Expect(Access::OpenSelectedPluginSidebarItem(fixture.flow.shell), "the row opens");
  Access::SettleFileWrites(fixture.flow.shell);
  Expect(Access::CurrentProjectState(fixture.flow.shell).root == root, "the current project stays open");
  Expect(Access::ActiveEditor(fixture.flow.shell).path() == other, "the note is a tab of the current project");
  Access::ActiveEditor(fixture.flow.shell).MoveCursorTo(0, 0);
  Expect(Access::HandleTextInput(fixture.flow.shell, "first, "), "typing in the note");
  Access::MaybeAutosaveDirtyTabs(fixture.flow.shell, false);
  Access::SettleFileWrites(fixture.flow.shell);
  Expect(ReadFile(other) == "first, steps to ship\n", "the note writes to its own project's folder");
  Expect(!std::filesystem::exists(NotesService::FolderOf(*Access::Notes(fixture.flow.shell).CurrentProjectScope()) /
                                  "deploy.md"),
         "and never to the current project's");
}

void TestTheListStartsUnderTheField() {
  NotesFilterFixture fixture;
  const SDL_FRect field = fixture.Field();
  const std::vector<SDL_FRect> rows = Access::PreparedSidebarListRowRects(fixture.flow.shell);
  Expect(!rows.empty() && rows.front().y >= field.y + field.h, "the first row sits under the field");
}

}

void RegisterNotesFilterFieldTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesFilterField/ClickingTheFieldFiltersAsYouType", TestClickingTheFieldFiltersAsYouType);
  AddTest(tests, "NotesFilterField/EscapeClearsTheFieldThenLeavesIt", TestEscapeClearsTheFieldThenLeavesIt);
  AddTest(tests, "NotesFilterField/DownLeavesTheFieldAndUpOnTheFirstRowReturns",
          TestDownLeavesTheFieldAndUpOnTheFirstRowReturns);
  AddTest(tests, "NotesFilterField/TheListStartsUnderTheField", TestTheListStartsUnderTheField);
  AddTest(tests, "NotesFilterField/ClickingARowLeavesTheField", TestClickingARowLeavesTheField);
  AddTest(tests, "NotesOtherProjects/ANoteFromAnotherProjectOpensHereAndWritesToItsOwnFolder",
          TestANoteFromAnotherProjectOpensHereAndWritesToItsOwnFolder);
}

}
