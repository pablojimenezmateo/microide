#include "TestRunner.h"
#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "project/NotesLibrary.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/services/NotesService.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NotesService;
using microide::workspace::TreeContextTargetKind;
using ActionId = microide::workspace::WorkspaceShell::ActionId;
using Access = microide::workspace::WorkspaceShell::TestAccess;

void WriteNoteAged(const std::filesystem::path& note, std::chrono::minutes age) {
  WriteFile(note, "x");
  std::filesystem::last_write_time(note, std::filesystem::file_time_type::clock::now() - age);
}

std::filesystem::path ProjectFolderOf(const std::filesystem::path& root) {
  return NotesService::FolderOf(notes::Scope{.kind = notes::ScopeKind::Project,
                                             .project_key = workspace::ProjectStateDirectoryName(root)});
}

struct NotesPlaceFixture {
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  FlowFixture flow{"main.c", "int main;\n", [](const std::filesystem::path& root) {
                     WriteNoteAged(ProjectFolderOf(root) / "plan.md", std::chrono::minutes(1));
                     WriteNoteAged(ProjectFolderOf(root) / "alpha.md", std::chrono::minutes(2));
                     WriteNoteAged(NotesService::FolderOf(notes::Scope{}) / "ideas.md", std::chrono::minutes(1));
                   }};

  std::filesystem::path ProjectFolder() { return ProjectFolderOf(flow.root); }
  std::filesystem::path GeneralFolder() { return NotesService::FolderOf(notes::Scope{}); }

  void ShowPlace() {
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
  std::size_t RowOf(std::string_view label) {
    const auto& items = Access::PluginSidebarItems(flow.shell);
    for (std::size_t index = 0; index < items.size(); ++index) {
      if (items[index].label == label) {
        return index;
      }
    }
    Expect(false, "the row " + std::string(label) + " is shown");
    return 0;
  }
  void Select(std::string_view label) { Access::SetPluginSidebarSelectedIndex(flow.shell, RowOf(label)); }
  std::string SelectedRow() {
    const auto& items = Access::PluginSidebarItems(flow.shell);
    const std::size_t index = Access::PluginSidebarSelectedIndex(flow.shell);
    return index < items.size() ? items[index].label : std::string();
  }
  void FocusPlace() { Access::CurrentProjectState(flow.shell).surface.focus = workspace::FocusTarget::Sidebar; }
  workspace::RenderInvalidation Key(SDL_Keycode key) { return DispatchEvents(flow.shell, {KeyDownEvent(key)}); }
  workspace::RenderInvalidation Type(const char* text) { return DispatchEvents(flow.shell, {TextInputEvent(text)}); }
  void Name(const char* name) {
    (void)Type(name);
    (void)Key(SDLK_RETURN);
    Settle();
  }
  workspace::RenderInvalidation RightClick(const SDL_FRect& rect) {
    const float x = rect.x + rect.w * 0.5f;
    const float y = rect.y + rect.h * 0.5f;
    SDL_Event down = MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y);
    SDL_Event up = MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, x, y);
    down.button.button = SDL_BUTTON_RIGHT;
    up.button.button = SDL_BUTTON_RIGHT;
    return DispatchEvents(flow.shell, {MouseMotionEvent(x, y), down, up});
  }
  std::filesystem::path ActiveTabPath() {
    const auto& group = Access::CurrentProjectState(flow.shell).focused_group();
    return group.open_tabs[group.active_tab_index].path;
  }
};

void TestNewNoteWithNoRowSelectedLandsInTheProject() {
  NotesPlaceFixture fixture;
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NewNote, {}), "New Note runs");
  Expect(Access::PromptSurfaceVisible(fixture.flow.shell) && Access::PromptSurfaceTitle(fixture.flow.shell) == "New Note",
         "New Note asks for a name");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in project.", "the prompt names the project");
  fixture.Name("draft");
  Expect(!Access::PromptSurfaceVisible(fixture.flow.shell), "Enter closes the prompt");
  Expect(std::filesystem::exists(fixture.ProjectFolder() / "draft.md"), "the note is created in the project's scope");
  Expect(fixture.ActiveTabPath() == fixture.ProjectFolder() / "draft.md", "and opens");
}

void TestNewNoteFromAGeneralRowLandsInGeneral() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("ideas");
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NewNote, {}), "New Note runs");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in General.", "the prompt names General");
  fixture.Name("ideas2");
  Expect(std::filesystem::exists(fixture.GeneralFolder() / "ideas2.md"), "the note is created in General");
  Expect(fixture.Rows() ==
             std::vector<std::string>{"project", "  plan", "  alpha", "General", "  ideas2", "  ideas"},
         "and is listed first in its section");
}

void TestNewNoteFromAProjectRowLandsInTheProject() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("alpha");
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NewNote, {}), "New Note runs");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in project.", "the prompt names the project");
  fixture.Name("draft");
  Expect(std::filesystem::exists(fixture.ProjectFolder() / "draft.md"), "the note is created in the project's scope");
  Expect(!std::filesystem::exists(fixture.GeneralFolder() / "draft.md"), "and not in General");
}

void TestEscapeCreatesNothing() {
  NotesPlaceFixture fixture;
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NewNote, {}), "New Note runs");
  (void)fixture.Type("draft");
  (void)fixture.Key(SDLK_ESCAPE);
  fixture.Settle();
  Expect(!Access::PromptSurfaceVisible(fixture.flow.shell), "Escape closes the prompt");
  Expect(!std::filesystem::exists(fixture.ProjectFolder() / "draft.md"), "and creates nothing");
}

void TestEachRefusalIsShownInThePrompt() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("plan");
  const struct {
    std::string name;
    notes::NameRefusal refusal;
  } cases[] = {
      {"", notes::NameRefusal::Empty},
      {".hidden", notes::NameRefusal::LeadingDot},
      {"a/b", notes::NameRefusal::Slash},
      {std::string("a\tb"), notes::NameRefusal::ControlCharacter},
      {"alpha", notes::NameRefusal::Duplicate},
  };
  for (const auto& refused : cases) {
    Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NewNote, {}), "New Note runs");
    Access::SetPromptSurfaceInput(fixture.flow.shell, refused.name);
    (void)fixture.Key(SDLK_RETURN);
    fixture.Settle();
    Expect(Access::PromptSurfaceVisible(fixture.flow.shell), "a refused name keeps the prompt open: " + refused.name);
    const std::string shown(microide::workspace::ShownPromptRefusal(Access::CurrentPromptSurface(fixture.flow.shell)));
    Expect(shown == NotesService::DescribeRefusal(refused.refusal, refused.name), "and the prompt says why: " + shown);
    (void)fixture.Key(SDLK_ESCAPE);
  }
  Expect(fixture.Rows() == std::vector<std::string>{"project", "  plan", "  alpha", "General", "  ideas"},
         "no refused name created a note");
}

void TestF2RenamesTheSelectedNoteAndKeepsItSelected() {
  NotesPlaceFixture fixture;
  std::filesystem::last_write_time(fixture.ProjectFolder() / "alpha.md",
                                   std::filesystem::last_write_time(fixture.ProjectFolder() / "plan.md"));
  fixture.ShowPlace();
  Expect(fixture.Rows() == std::vector<std::string>{"project", "  alpha", "  plan", "General", "  ideas"},
         "notes written at the same time list by name");
  fixture.Select("alpha");
  fixture.FocusPlace();
  (void)fixture.Key(SDLK_F2);
  Expect(Access::PromptSurfaceTitle(fixture.flow.shell) == "Rename Note", "F2 asks for the note's new name");
  Expect(Access::PromptSurfaceInput(fixture.flow.shell) == "alpha", "with its current name prefilled");
  const auto selection = Access::PromptSurfaceInputSelection(fixture.flow.shell);
  Expect(selection.has_value() && selection->first == 0 && selection->second == 5, "and selected");
  fixture.Name("roadmap");
  Expect(std::filesystem::exists(fixture.ProjectFolder() / "roadmap.md") &&
             !std::filesystem::exists(fixture.ProjectFolder() / "alpha.md"),
         "the note is renamed on disk");
  Expect(fixture.Rows() == std::vector<std::string>{"project", "  plan", "  roadmap", "General", "  ideas"},
         "the row reads the new name, in its new place");
  Expect(fixture.SelectedRow() == "roadmap", "and stays selected");
}

void TestDeleteTrashesTheNoteAndSelectsTheNextRow() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("plan");
  fixture.FocusPlace();
  (void)fixture.Key(SDLK_DELETE);
  fixture.Settle();
  Expect(!Access::PromptSurfaceVisible(fixture.flow.shell), "Delete acts without asking");
  Expect(!std::filesystem::exists(fixture.ProjectFolder() / "plan.md"), "the note leaves its folder");
  Expect(std::filesystem::exists(fixture.data.path() / "Trash" / "files" / "plan.md"), "for the desktop trash");
  Expect(fixture.Rows() == std::vector<std::string>{"project", "  alpha", "General", "  ideas"}, "its row is removed");
  Expect(fixture.SelectedRow() == "alpha", "and the next row is selected");
}

void TestRenameAndDeleteNeedANoteRow() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("General");
  Expect(!Access::IsActionEnabled(fixture.flow.shell, ActionId::RenameNote) &&
             !Access::IsActionEnabled(fixture.flow.shell, ActionId::DeleteNote),
         "a section header can be neither renamed nor deleted");
  Expect(Access::IsActionEnabled(fixture.flow.shell, ActionId::NewNote), "but a note can be created in it");
  fixture.Select("ideas");
  Expect(Access::IsActionEnabled(fixture.flow.shell, ActionId::RenameNote) &&
             Access::IsActionEnabled(fixture.flow.shell, ActionId::DeleteNote),
         "a note's row can be renamed and deleted");
}

void TestRightClickOnANoteOffersItsActions() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  const std::vector<SDL_FRect> rows = Access::PreparedSidebarListRowRects(fixture.flow.shell);
  const std::size_t ideas = fixture.RowOf("ideas");
  Expect(ideas < rows.size(), "the note's row is painted");
  (void)fixture.RightClick(rows[ideas]);
  Expect(Access::TreeContextMenuTarget(fixture.flow.shell) == TreeContextTargetKind::NoteRow &&
             Access::TreeContextMenuPath(fixture.flow.shell) == fixture.GeneralFolder() / "ideas.md",
         "a right click on a note opens the note's menu");
  Expect(Access::ExecuteActionFromMenu(fixture.flow.shell, ActionId::RenameNote), "Rename runs from the menu");
  Expect(Access::PromptSurfaceInput(fixture.flow.shell) == "ideas", "on the clicked note");
  (void)fixture.Key(SDLK_ESCAPE);
  const std::size_t general = fixture.RowOf("General");
  (void)fixture.RightClick(rows[general]);
  Expect(Access::TreeContextMenuTarget(fixture.flow.shell) == TreeContextTargetKind::NotesSection,
         "a right click on a header opens the section's menu");
  Expect(Access::ExecuteActionFromMenu(fixture.flow.shell, ActionId::NewNote), "New Note runs from the menu");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in General.", "in the clicked section");
}

void TestTheHeaderOffersNewNote() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  const SDL_FRect item = Access::PanelHeaderItemRect(fixture.flow.shell, ActionId::NewNote);
  Expect(item.w > 0.0f && item.h > 0.0f, "the Notes place's header shows New Note");
  (void)fixture.flow.Click(item);
  Expect(Access::PromptSurfaceVisible(fixture.flow.shell) && Access::PromptSurfaceTitle(fixture.flow.shell) == "New Note",
         "and it asks for the note's name");
}

}

void RegisterNotesPlaceActionsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesPlaceActions/NewNoteWithNoRowSelectedLandsInTheProject",
          TestNewNoteWithNoRowSelectedLandsInTheProject);
  AddTest(tests, "NotesPlaceActions/NewNoteFromAGeneralRowLandsInGeneral", TestNewNoteFromAGeneralRowLandsInGeneral);
  AddTest(tests, "NotesPlaceActions/NewNoteFromAProjectRowLandsInTheProject",
          TestNewNoteFromAProjectRowLandsInTheProject);
  AddTest(tests, "NotesPlaceActions/EscapeCreatesNothing", TestEscapeCreatesNothing);
  AddTest(tests, "NotesPlaceActions/EachRefusalIsShownInThePrompt", TestEachRefusalIsShownInThePrompt);
  AddTest(tests, "NotesPlaceActions/F2RenamesTheSelectedNoteAndKeepsItSelected",
          TestF2RenamesTheSelectedNoteAndKeepsItSelected);
  AddTest(tests, "NotesPlaceActions/DeleteTrashesTheNoteAndSelectsTheNextRow",
          TestDeleteTrashesTheNoteAndSelectsTheNextRow);
  AddTest(tests, "NotesPlaceActions/RenameAndDeleteNeedANoteRow", TestRenameAndDeleteNeedANoteRow);
  AddTest(tests, "NotesPlaceActions/RightClickOnANoteOffersItsActions", TestRightClickOnANoteOffersItsActions);
  AddTest(tests, "NotesPlaceActions/TheHeaderOffersNewNote", TestTheHeaderOffersNewNote);
}

}
