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
  workspace::RenderInvalidation Key(SDL_Keycode key) { return DispatchEvents(flow.shell, {KeyDownEvent(key)}); }
  workspace::RenderInvalidation Type(const char* text) { return DispatchEvents(flow.shell, {TextInputEvent(text)}); }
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
}

}
