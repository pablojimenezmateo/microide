#include "TestRunner.h"
#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "project/NotesLibrary.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"
#include "workspace/services/NotesService.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NotesService;
using microide::workspace::DescribeNoteNameRefusal;
using microide::workspace::NotesFolderRowId;
using microide::workspace::TreeContextTargetKind;
using ActionId = microide::workspace::WorkspaceShell::ActionId;
using Access = microide::workspace::WorkspaceShell::TestAccess;

void WriteNoteAged(const std::filesystem::path& note, std::chrono::minutes age) {
  WriteFile(note, "x");
  std::filesystem::last_write_time(note, std::filesystem::file_time_type::clock::now() - age);
}

std::filesystem::path NotesFolder(std::string_view folder) { return notes::FolderPath(notes::NotesRoot(), folder); }

struct NotesPlaceFixture {
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  FlowFixture flow{"main.c", "int main;\n", [](const std::filesystem::path&) {
                     WriteNoteAged(NotesFolder("Work") / "plan.md", std::chrono::minutes(1));
                     WriteNoteAged(NotesFolder("Work") / "alpha.md", std::chrono::minutes(2));
                     WriteNoteAged(NotesFolder("General") / "ideas.md", std::chrono::minutes(1));
                   }};

  NotesPlaceFixture() {
    Access::Notes(flow.shell).Expand("Work");
    Access::Notes(flow.shell).Expand("General");
  }

  std::filesystem::path ProjectFolder() { return NotesFolder("Work"); }
  std::filesystem::path GeneralFolder() { return NotesFolder("General"); }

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

void TestNewNoteWithNoRowSelectedLandsAtTheRoot() {
  NotesPlaceFixture fixture;
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NewNote, {}), "New Note runs");
  Expect(Access::PromptSurfaceVisible(fixture.flow.shell) && Access::PromptSurfaceTitle(fixture.flow.shell) == "New Note",
         "New Note asks for a name");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in Notes.", "the prompt names the root");
  fixture.Name("draft");
  Expect(!Access::PromptSurfaceVisible(fixture.flow.shell), "Enter closes the prompt");
  Expect(std::filesystem::exists(NotesFolder("") / "draft.md"), "the note is created at the root");
  Expect(fixture.ActiveTabPath() == NotesFolder("") / "draft.md", "and opens");
  fixture.ShowPlace();
  Expect(fixture.Rows() == std::vector<std::string>{"General", "  ideas", "Work", "  plan", "  alpha", "draft"},
         "listed first among the root's notes");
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
             std::vector<std::string>{"General", "  ideas2", "  ideas", "Work", "  plan", "  alpha"},
         "and is listed first in its folder");
}

void TestNewNoteFromAFolderRowLandsInThatFolder() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("Work");
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NewNote, {}), "New Note runs");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in Work.", "the prompt names the folder");
  fixture.Name("draft");
  Expect(std::filesystem::exists(NotesFolder("Work") / "draft.md"), "the note is created in the selected folder");
  Expect(!std::filesystem::exists(NotesFolder("") / "draft.md"), "and not at the root");
}

void TestNewFolderInsideTheSelectedFolder() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("Work");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-new-folder"), "New Folder runs");
  Expect(Access::PromptSurfaceVisible(fixture.flow.shell) &&
             Access::PromptSurfaceTitle(fixture.flow.shell) == "New Folder" &&
             Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in Work.",
         "it asks for a name, in the selected folder");
  fixture.Name("Clients");
  Expect(std::filesystem::is_directory(NotesFolder("Work/Clients")), "Work/Clients exists");
  Expect(fixture.Rows() == std::vector<std::string>{"General", "  ideas", "Work", "  Clients", "  plan", "  alpha"},
         "Work is expanded with the new folder first: " + [&] {
           std::string all;
           for (const std::string& row : fixture.Rows()) {
             all += row + "|";
           }
           return all;
         }());
  Expect(fixture.SelectedRow() == "Clients", "and Clients is selected");
  fixture.Select("ideas");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-new-folder"), "New Folder runs from a note");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in General.", "beside the selected note");
  Access::SetPromptSurfaceInput(fixture.flow.shell, "attachments");
  (void)fixture.Key(SDLK_RETURN);
  fixture.Settle();
  Expect(Access::PromptSurfaceVisible(fixture.flow.shell) &&
             std::string(microide::workspace::ShownPromptRefusal(Access::CurrentPromptSurface(fixture.flow.shell))) ==
                 DescribeNoteNameRefusal(notes::NameRefusal::Reserved, "attachments", true),
         "the reserved name is refused in the prompt");
}

void TestF2RenamesASelectedFolder() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("Work");
  fixture.FocusPlace();
  (void)fixture.Key(SDLK_F2);
  Expect(Access::PromptSurfaceTitle(fixture.flow.shell) == "Rename Folder" &&
             Access::PromptSurfaceInput(fixture.flow.shell) == "Work",
         "F2 on a folder asks for its new name");
  fixture.Name("Job");
  Expect(std::filesystem::exists(NotesFolder("Job") / "plan.md") && !std::filesystem::exists(NotesFolder("Work")),
         "the folder is renamed with its notes");
  Expect(fixture.Rows() == std::vector<std::string>{"General", "  ideas", "Job", "  plan", "  alpha"},
         "stays expanded under its new name");
  Expect(fixture.SelectedRow() == "Job", "and stays selected");
}

void TestMoveToFolderPicksTheDestination() {
  NotesPlaceFixture fixture;
  std::filesystem::create_directories(NotesFolder("Work/Clients"));
  fixture.ShowPlace();
  fixture.Select("ideas");
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::MoveNote, {}), "Move to Folder runs");
  fixture.Settle();
  const workspace::QuickPickState& pick = Access::QuickPick(fixture.flow.shell);
  std::vector<std::string> offered;
  for (const workspace::QuickPickItem& item : pick.matches) {
    offered.push_back(item.primary_label);
  }
  std::ranges::sort(offered);
  Expect(offered == std::vector<std::string>{"Notes", "Work", "Work › Clients"},
         "the pick offers the root and every folder but the note's own");
  (void)DispatchEvents(fixture.flow.shell, {TextInputEvent("clie")});
  (void)fixture.Key(SDLK_RETURN);
  fixture.Settle();
  Expect(std::filesystem::exists(NotesFolder("Work/Clients") / "ideas.md") &&
             !std::filesystem::exists(NotesFolder("General") / "ideas.md"),
         "the picked folder receives the note");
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
      {"a\\b", notes::NameRefusal::Backslash},
      {std::string("a\tb"), notes::NameRefusal::ControlCharacter},
      {"alpha", notes::NameRefusal::DuplicateNote},
  };
  for (const auto& refused : cases) {
    Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NewNote, {}), "New Note runs");
    Access::SetPromptSurfaceInput(fixture.flow.shell, refused.name);
    (void)fixture.Key(SDLK_RETURN);
    fixture.Settle();
    Expect(Access::PromptSurfaceVisible(fixture.flow.shell), "a refused name keeps the prompt open: " + refused.name);
    const std::string shown(microide::workspace::ShownPromptRefusal(Access::CurrentPromptSurface(fixture.flow.shell)));
    Expect(shown == DescribeNoteNameRefusal(refused.refusal, refused.name, false), "and the prompt says why: " + shown);
    (void)fixture.Key(SDLK_ESCAPE);
  }
  Expect(fixture.Rows() == std::vector<std::string>{"General", "  ideas", "Work", "  plan", "  alpha"},
         "no refused name created a note");
}

void TestF2RenamesTheSelectedNoteAndKeepsItSelected() {
  NotesPlaceFixture fixture;
  std::filesystem::last_write_time(fixture.ProjectFolder() / "alpha.md",
                                   std::filesystem::last_write_time(fixture.ProjectFolder() / "plan.md"));
  fixture.ShowPlace();
  Expect(fixture.Rows() == std::vector<std::string>{"General", "  ideas", "Work", "  alpha", "  plan"},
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
  Expect(fixture.Rows() == std::vector<std::string>{"General", "  ideas", "Work", "  plan", "  roadmap"},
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
  Expect(fixture.Rows() == std::vector<std::string>{"General", "  ideas", "Work", "  alpha"}, "its row is removed");
  Expect(fixture.SelectedRow() == "alpha", "and the next row is selected");
  const auto& toasts = Access::ActiveNotifications(fixture.flow.shell);
  Expect(toasts.size() == 1 && toasts.front().tone == workspace::NotificationService::Tone::Info &&
             toasts.front().message == "Moved \u201cplan\u201d to the trash" && toasts.front().actions.size() == 1 &&
             toasts.front().actions.front().label == "Undo" &&
             toasts.front().actions.front().id == ActionId::UndoNoteDelete,
         "one toast says where the note went and offers Undo");
}

void TestDeletingTheOpenNoteKeepsTheKeyboardInTheList() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.ProjectFolder() / "plan.md"), "plan opens");
  fixture.Settle();
  Access::OnFramePresented(fixture.flow.shell);
  Expect(fixture.SelectedRow() == "plan", "its row is selected");
  fixture.FocusPlace();
  (void)fixture.Key(SDLK_DELETE);
  fixture.Settle();
  Expect(!std::filesystem::exists(fixture.ProjectFolder() / "plan.md"), "the open note is deleted");
  Expect(fixture.ActiveTabPath().filename() == "main.c", "its tab closes");
  Expect(Access::CurrentProjectState(fixture.flow.shell).surface.focus == workspace::FocusTarget::Sidebar,
         "and the keyboard stays in the list");
  Expect(fixture.SelectedRow() == "alpha", "on the next row");
  (void)fixture.Key(SDLK_DELETE);
  fixture.Settle();
  Expect(!std::filesystem::exists(fixture.ProjectFolder() / "alpha.md"), "so a second Delete deletes the next note");
}

void TestRenameDeleteAndMoveTakeANoteOrAFolder() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("General");
  Expect(Access::IsActionEnabled(fixture.flow.shell, ActionId::RenameNote) &&
             Access::IsActionEnabled(fixture.flow.shell, ActionId::DeleteNote) &&
             Access::IsActionEnabled(fixture.flow.shell, ActionId::MoveNote),
         "a folder can be renamed, deleted and moved");
  Expect(Access::IsActionEnabled(fixture.flow.shell, ActionId::NewNote) &&
             Access::IsActionEnabled(fixture.flow.shell, ActionId::NewNoteFolder),
         "and a note or a folder can be created in it");
  fixture.Select("ideas");
  Expect(Access::IsActionEnabled(fixture.flow.shell, ActionId::RenameNote) &&
             Access::IsActionEnabled(fixture.flow.shell, ActionId::DeleteNote) &&
             Access::IsActionEnabled(fixture.flow.shell, ActionId::MoveNote),
         "so can a note");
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
  std::vector<std::string> keyed;
  for (const workspace::MenuItemSpec& item : workspace::WorkspaceTreeContextMenuItems(TreeContextTargetKind::NoteRow)) {
    if (!item.separator && !item.accelerator.empty()) {
      keyed.push_back(std::string(item.label) + " " + std::string(item.accelerator));
    }
  }
  Expect(keyed == std::vector<std::string>{"Rename… F2", "Delete Delete"},
         "the note's menu shows the keys of Rename and Delete, as Keyboard Shortcuts lists them");
  Expect(Access::ExecuteActionFromMenu(fixture.flow.shell, ActionId::RenameNote), "Rename runs from the menu");
  Expect(Access::PromptSurfaceInput(fixture.flow.shell) == "ideas", "on the clicked note");
  (void)fixture.Key(SDLK_ESCAPE);
  const std::size_t general = fixture.RowOf("General");
  (void)fixture.RightClick(rows[general]);
  Expect(Access::TreeContextMenuTarget(fixture.flow.shell) == TreeContextTargetKind::NotesFolder,
         "a right click on a folder opens the folder's menu");
  Expect(Access::ExecuteActionFromMenu(fixture.flow.shell, ActionId::NewNote), "New Note runs from the menu");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in General.", "in the clicked folder");
  (void)fixture.Key(SDLK_ESCAPE);
  (void)fixture.RightClick(rows[general]);
  Expect(Access::ExecuteActionFromMenu(fixture.flow.shell, ActionId::RenameNote), "Rename runs from its menu");
  Expect(Access::PromptSurfaceTitle(fixture.flow.shell) == "Rename Folder" &&
             Access::PromptSurfaceInput(fixture.flow.shell) == "General",
         "on the clicked folder");
}

void OpenThePlusMenu(NotesPlaceFixture& fixture) {
  (void)fixture.flow.Click(Access::PanelHeaderOverflowRect(fixture.flow.shell));
  Expect(Access::ActiveMenuId(fixture.flow.shell) == workspace::MenuId::PanelHeaderOverflow &&
             Access::VisiblePopupMenuLabels(fixture.flow.shell, workspace::MenuId::PanelHeaderOverflow) ==
                 std::vector<std::string>{"New Note\u2026", "New Folder\u2026"},
         "+ opens a menu with New Note and New Folder");
}

void TestTheHeadersOnlyButtonIsAPlus() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  const workspace::PanelHeader header = Access::SidebarPanelHeader(fixture.flow.shell);
  Expect(header.toolbar.placed.empty() && header.toolbar.overflow_button.w > 0.0f, "the header has one button");
  Expect(header.toolbar.menu_button.glyph == workspace::ToolbarGlyph::Plus &&
             header.toolbar.menu_button.tooltip == "New Note or Folder",
         "it is a plus that says what it makes");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "sidebar-show tree"), "Files shows");
  Expect(Access::SidebarPanelHeader(fixture.flow.shell).toolbar.menu_button.glyph == workspace::ToolbarGlyph::Ellipsis,
         "the other places keep their \u22ef");
}

void TestThePlusCreatesAtTheRootWhateverIsSelected() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("Work");
  OpenThePlusMenu(fixture);
  const std::optional<SDL_FRect> item =
      Access::PopupMenuItemRect(fixture.flow.shell, workspace::MenuId::PanelHeaderOverflow, "New Folder\u2026");
  Expect(item.has_value(), "New Folder is on screen");
  (void)fixture.flow.Click(*item);
  Expect(Access::PromptSurfaceTitle(fixture.flow.shell) == "New Folder" &&
             Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in Notes.",
         "New Folder asks for a name at the root, with Work selected: " +
             Access::PromptSurfaceTitle(fixture.flow.shell) + ", " + Access::PromptSurfaceMessage(fixture.flow.shell));
  fixture.Name("Home");
  Expect(std::filesystem::is_directory(NotesFolder("Home")), "the folder is made at the root");
  Expect(!std::filesystem::exists(NotesFolder("Work/Home")), "and not in the selected one");
}

void TestTheEmptyAreaCreatesAtTheRoot() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("Work");
  const SDL_FRect last = Access::PreparedSidebarListRowRects(fixture.flow.shell).back();
  const SDL_FRect below{last.x, last.y + last.h * 2.0f, last.w, last.h};
  (void)fixture.RightClick(below);
  Expect(Access::TreeContextMenuTarget(fixture.flow.shell) == TreeContextTargetKind::NotesBackground,
         "a right click below the rows opens the place's own menu");
  Expect(Access::OpenContextMenuLabels(fixture.flow.shell) ==
             std::vector<std::string>{"New Note\u2026", "New Folder\u2026"},
         "with New Note and New Folder");
  (void)fixture.flow.Click(Access::TreeContextMenuVisibleItems(fixture.flow.shell).back().rect);
  Expect(Access::PromptSurfaceTitle(fixture.flow.shell) == "New Folder" &&
             Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in Notes.",
         "New Folder asks for a name at the root, with Work selected: " +
             Access::PromptSurfaceTitle(fixture.flow.shell) + ", " + Access::PromptSurfaceMessage(fixture.flow.shell));
  fixture.Name("Home");
  Expect(std::filesystem::is_directory(NotesFolder("Home")), "the folder is made at the root");
}

void TestTheCommandsTakeAFolder() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("Work");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-new /"), "New Note at the root");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in Notes.", "the root is named /");
  (void)fixture.Key(SDLK_ESCAPE);
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-new-folder General"), "New Folder in General");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in General.", "a folder is named by its path");
  (void)fixture.Key(SDLK_ESCAPE);
  Expect(!Access::ExecuteCommandLine(fixture.flow.shell, "notes-new ../outside"), "a path outside the notes is refused");
  const std::string feedback(Access::CommandFeedbackText(fixture.flow.shell));
  Expect(feedback.find("../outside is not a valid folder name") != std::string::npos, "and says why: " + feedback);
}


void TestANoteTabIsTitledByItsNameAndQualifiedByItsFolder() {
  NotesPlaceFixture fixture;
  WriteNoteAged(fixture.GeneralFolder() / "plan.md", std::chrono::minutes(3));
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.ProjectFolder() / "alpha.md"), "a project note opens");
  fixture.Settle();
  Expect(Access::TabDisplayTitle(fixture.flow.shell, 1) == "alpha", "a note's tab reads its name, without .md");
  WriteFile(fixture.ProjectFolder() / "attachments" / "empty.txt", "");
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.ProjectFolder() / "attachments" / "empty.txt"),
         "a file kept beside the notes opens");
  fixture.Settle();
  Expect(Access::TabDisplayTitle(fixture.flow.shell, 2) == "empty.txt",
         "a file in the notes that is not a note keeps its extension: " + Access::TabDisplayTitle(fixture.flow.shell, 2));
  Access::CloseTab(fixture.flow.shell, 2);
  Expect(Access::BreadcrumbLabel(fixture.flow.shell) == "Notes \u203a Work \u203a alpha",
         "its breadcrumb names the place, the folder and the note: " + Access::BreadcrumbLabel(fixture.flow.shell));
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.ProjectFolder() / "plan.md"), "Work's plan opens");
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.GeneralFolder() / "plan.md"), "General's plan opens");
  fixture.Settle();
  Expect(Access::TabDisplayTitle(fixture.flow.shell, 2) == "plan \u2014 Work" &&
             Access::TabDisplayTitle(fixture.flow.shell, 3) == "plan \u2014 General",
         "two notes of one name are told apart by their folders: " + Access::TabDisplayTitle(fixture.flow.shell, 2) +
             ", " + Access::TabDisplayTitle(fixture.flow.shell, 3));
  Expect(Access::BreadcrumbLabel(fixture.flow.shell) == "Notes \u203a General \u203a plan",
         "General's breadcrumb: " + Access::BreadcrumbLabel(fixture.flow.shell));
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::ToggleMarkdownView, {}), "the note's reading view opens");
  fixture.Settle();
  Expect(Access::BreadcrumbLabel(fixture.flow.shell) == "Notes \u203a General \u203a plan",
         "the reading view's breadcrumb agrees with its note's: " + Access::BreadcrumbLabel(fixture.flow.shell));
  const auto& group = Access::CurrentProjectState(fixture.flow.shell).focused_group();
  Expect(Access::TabDisplayTitle(fixture.flow.shell, group.active_tab_index).starts_with("plan"),
         "and so does its tab: " + Access::TabDisplayTitle(fixture.flow.shell, group.active_tab_index));
  WriteFile(NotesFolder("") / "plan.md", "root");
  WriteFile(NotesFolder("Work/Clients") / "acme.md", "nested");
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, NotesFolder("") / "plan.md"), "a root note named plan opens");
  fixture.Settle();
  const std::size_t root_tab = Access::CurrentProjectState(fixture.flow.shell).focused_group().active_tab_index;
  Expect(Access::TabDisplayTitle(fixture.flow.shell, root_tab) == "plan \u2014 Notes",
         "a root note is told apart by Notes: " + Access::TabDisplayTitle(fixture.flow.shell, root_tab));
  Expect(Access::BreadcrumbLabel(fixture.flow.shell) == "Notes \u203a plan", "and its breadcrumb skips no folder");
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, NotesFolder("Work/Clients") / "acme.md"), "a nested note opens");
  fixture.Settle();
  Expect(Access::BreadcrumbLabel(fixture.flow.shell) == "Notes \u203a Work \u203a Clients \u203a acme",
         "a nested note's breadcrumb names every folder: " + Access::BreadcrumbLabel(fixture.flow.shell));
}

void TestANoteWrapsItsWordsWhateverTheEditorsSetting() {
  NotesPlaceFixture fixture;
  Expect(Access::SetSettingValue(fixture.flow.shell, "editor.wrap", "off"), "the editor does not wrap");
  Expect(!Access::ActiveEditor(fixture.flow.shell).soft_wrap(), "a project file does not wrap");
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.ProjectFolder() / "plan.md"), "a note opens");
  fixture.Settle();
  Expect(Access::ActiveEditor(fixture.flow.shell).soft_wrap(), "a note wraps its words");
  Expect(Access::MenuItemCheckedByLabel(fixture.flow.shell, workspace::WorkspaceShell::MenuId::View, "Word Wrap") == std::optional<bool>(true),
         "and View > Word Wrap says so");
  Expect(Access::ExecuteMenuAction(fixture.flow.shell, ActionId::Wrap), "Word Wrap toggles");
  Expect(!Access::ActiveEditor(fixture.flow.shell).soft_wrap(), "the note's tab stops wrapping");
  Expect(!Access::SoftWrapEnabled(fixture.flow.shell), "and the editor's setting is untouched");
  Expect(Access::SetSettingValue(fixture.flow.shell, "editor.font_size", "15"), "another editor setting changes");
  Expect(!Access::ActiveEditor(fixture.flow.shell).soft_wrap(), "and the tab keeps its own choice");
  Expect(Access::ExecuteMenuAction(fixture.flow.shell, ActionId::Wrap), "Word Wrap toggles back");
  Expect(Access::ActiveEditor(fixture.flow.shell).soft_wrap(), "the note wraps again");
  Access::OpenFile(fixture.flow.shell, fixture.flow.root / "main.c");
  Expect(!Access::ActiveEditor(fixture.flow.shell).soft_wrap(), "while the project file still does not");
}

void TestAClickOnANoteLeavesTheKeyboardInThePlace() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.FocusPlace();
  const std::vector<SDL_FRect> rows = Access::PreparedSidebarListRowRects(fixture.flow.shell);
  const std::size_t plan = fixture.RowOf("plan");
  Expect(plan < rows.size(), "the note's row is painted");
  (void)fixture.flow.Click(rows[plan]);
  fixture.Settle();
  Expect(fixture.ActiveTabPath() == fixture.ProjectFolder() / "plan.md", "a click opens the note");
  Expect(Access::CurrentProjectState(fixture.flow.shell).surface.focus == workspace::FocusTarget::Sidebar,
         "and the keyboard stays in the Notes place, as a click in Files leaves it");
  (void)fixture.Key(SDLK_F2);
  Expect(Access::PromptSurfaceTitle(fixture.flow.shell) == "Rename Note" &&
             Access::PromptSurfaceInput(fixture.flow.shell) == "plan",
         "so F2 renames the clicked note");
  (void)fixture.Key(SDLK_ESCAPE);
  fixture.Select("ideas");
  fixture.FocusPlace();
  (void)fixture.Key(SDLK_RETURN);
  fixture.Settle();
  Expect(fixture.ActiveTabPath() == fixture.GeneralFolder() / "ideas.md" &&
             Access::CurrentProjectState(fixture.flow.shell).surface.focus == workspace::FocusTarget::Editor,
         "Enter opens the note and gives the editor the keyboard");
}

void TestEveryPlaceHasAViewMenuRowAndAPaletteEntry() {
  NotesPlaceFixture fixture;
  using workspace::WorkspaceShell;
  std::vector<std::string> rows;
  for (const workspace::MenuItemSpec& place : workspace::WorkspacePlaceMenuItems()) {
    rows.push_back(std::string(place.label) + (place.accelerator.empty() ? "" : " " + std::string(place.accelerator)));
  }
  Expect(rows == std::vector<std::string>{"Files Ctrl+Shift+E", "Search", "Changes Ctrl+Shift+G", "Outline Ctrl+Alt+O",
                                          "Problems Ctrl+Shift+M", "Tests", "Notes Ctrl+Alt+N"},
         "the View menu lists every place in rail order, with its chord where it has one");
  std::size_t changes_rows = 0;
  for (const workspace::MenuSpec& menu : workspace::WorkspaceMenuSpecs()) {
    for (const workspace::MenuItemSpec& item : menu.items) {
      changes_rows += !item.separator && item.action == ActionId::SidebarShow && item.arg_count == 1 &&
                      item.args[0] == "git";
    }
  }
  Expect(changes_rows == 1, "one command has one menu row: Changes is shown from View only");
  const auto view_id = [&fixture] { return Access::CurrentProjectState(fixture.flow.shell).sidebar.view_id; };
  (void)DispatchEvents(fixture.flow.shell,
                       {KeyDownEvent(SDLK_N, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_ALT))});
  fixture.Settle();
  Expect(view_id() == "notes", "Ctrl+Alt+N shows the Notes place: " + view_id());
  Expect(Access::MenuItemCheckedByLabel(fixture.flow.shell, WorkspaceShell::MenuId::View, "Notes") ==
                 std::optional<bool>(true) &&
             Access::MenuItemCheckedByLabel(fixture.flow.shell, WorkspaceShell::MenuId::View, "Files") ==
                 std::optional<bool>(false),
         "the row of the place shown is checked, and only that one");
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::OpenCommandPalette, {}), "the palette opens");
  const auto& palette = Access::CurrentProjectState(fixture.flow.shell).overlay.workflow.command_palette.items;
  Expect(std::none_of(palette.begin(), palette.end(),
                      [](const auto& item) { return item.primary_label.find("Source Control") != std::string::npos; }),
         "the palette names the Changes place only as Changes");
  (void)DispatchEvents(fixture.flow.shell, {TextInputEvent("problems")});
  (void)DispatchEvents(fixture.flow.shell, {KeyDownEvent(SDLK_RETURN)});
  fixture.Settle();
  Expect(view_id() == "problems", "the palette shows a place picked by its name: " + view_id());
}

void TestTheListSelectsTheOpenNotesRow() {
  NotesPlaceFixture fixture;
  fixture.ShowPlace();
  fixture.Select("General");
  const auto present = [&fixture] {
    fixture.Settle();
    Access::OnFramePresented(fixture.flow.shell);
  };
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.GeneralFolder() / "ideas.md"), "ideas opens");
  present();
  Expect(fixture.SelectedRow() == "ideas", "opening a note selects its row: " + fixture.SelectedRow());
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.ProjectFolder() / "alpha.md"), "alpha opens");
  present();
  Expect(fixture.SelectedRow() == "alpha", "so does a switch to its tab: " + fixture.SelectedRow());
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NewNote, {}), "New Note runs");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in Work.",
         "and targets the open note's folder");
  fixture.Name("draft");
  present();
  Expect(fixture.SelectedRow() == "draft", "a new note's row is selected: " + fixture.SelectedRow());
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "sidebar-show tree"), "Files shows");
  present();
  Access::OpenFile(fixture.flow.shell, fixture.GeneralFolder() / "ideas.md");
  present();
  fixture.ShowPlace();
  present();
  Expect(fixture.SelectedRow() == "ideas", "showing the place selects the open note's row: " + fixture.SelectedRow());
  fixture.Select("General");
  fixture.FocusPlace();
  (void)fixture.Key(SDLK_RETURN);
  present();
  Expect(fixture.Rows() == std::vector<std::string>{"General", "Work", "  draft", "  plan", "  alpha"},
         "the user collapses the open note's folder");
  Expect(fixture.SelectedRow() == "General", "and the folder they moved to stays selected");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "sidebar-show tree"), "Files shows");
  present();
  fixture.ShowPlace();
  present();
  Expect(fixture.Rows().size() == 6 && fixture.SelectedRow() == "ideas",
         "showing the place again expands the open note's folder and selects its row: " + fixture.SelectedRow());
  fixture.Select("plan");
  present();
  Expect(fixture.SelectedRow() == "plan", "a row the user moves to stays selected: " + fixture.SelectedRow());
  Expect(Access::ExecuteAction(fixture.flow.shell, ActionId::NewNote, {}), "New Note runs");
  Expect(Access::PromptSurfaceMessage(fixture.flow.shell) == "Create in Work.", "in the selected row's folder");
}
void TestTheFolderTreesRowDamageFollowsEveryStateTransition() {
  NotesPlaceFixture fixture;
  WriteFile(NotesFolder("Work/Clients") / "acme.md", "acme\n");
  WriteFile(NotesFolder("Archive") / "old.md", "old\n");
  fixture.ShowPlace();
  fixture.Settle();
  NotesService& notes = Access::Notes(fixture.flow.shell);
  const std::vector<std::string> folders = {"Work", "Work/Clients", "General", "Archive"};
  std::mt19937 rng(7u);
  int created = 0;
  for (int step = 0; step < 60; ++step) {
    std::string op;
    fixture.FocusPlace();
    switch (rng() % 7) {
      case 0:
      case 1: {
        const bool down = rng() % 3 != 0;
        (void)fixture.Key(down ? SDLK_DOWN : SDLK_UP);
        op = down ? "Down" : "Up";
        break;
      }
      case 2: {
        const std::string folder = folders[rng() % folders.size()];
        const auto row = std::ranges::find(Access::PluginSidebarItems(fixture.flow.shell), NotesFolderRowId(folder),
                                           &plugin::PluginHost::SidebarItem::id);
        if (row != Access::PluginSidebarItems(fixture.flow.shell).end()) {
          Access::SetPluginSidebarSelectedIndex(
              fixture.flow.shell,
              static_cast<std::size_t>(std::distance(Access::PluginSidebarItems(fixture.flow.shell).begin(), row)));
          (void)fixture.Key(SDLK_RETURN);
        }
        op = "fold or unfold " + folder;
        break;
      }
      case 3: {
        const std::string folder = folders[rng() % folders.size()];
        (void)notes.CreateNote(folder, "n" + std::to_string(++created));
        op = "create a note in " + folder;
        break;
      }
      case 4: {
        const std::string folder = folders[rng() % folders.size()];
        (void)notes.CreateFolder(folder, "f" + std::to_string(++created));
        op = "create a folder in " + folder;
        break;
      }
      case 5: {
        WriteFile(NotesFolder("General") / ("outside" + std::to_string(++created) + ".md"), "x\n");
        notes.Listings().MarkStale();
        notes.Listings().Ensure();
        op = "another program writes a note in General";
        break;
      }
      default: {
        const std::filesystem::path ideas = NotesFolder("General") / "ideas.md";
        if (std::filesystem::exists(ideas)) {
          (void)notes.Rename(ideas, "thoughts");
          op = "rename ideas";
        } else {
          (void)notes.Rename(NotesFolder("General") / "thoughts.md", "ideas");
          op = "rename thoughts";
        }
        break;
      }
    }
    do {
      Access::SettleFileWrites(fixture.flow.shell);
    } while (Access::PendingFileWriteCount(fixture.flow.shell) > 0);
    (void)fixture.flow.shell.ConsumePendingRenderInvalidation();
    workspace::RenderInvalidation nothing;
    nothing.rects.push_back(SDL_FRect{0.0f, 0.0f, 1.0f, 1.0f});
    fixture.flow.ExpectFresh(nothing, "step " + std::to_string(step) + " (" + op + ")");
  }
  fixture.flow.PinCaret();
  fixture.flow.shell.Render(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
  (void)fixture.flow.shell.ConsumePendingRenderInvalidation();
  fixture.flow.PinCaret();
  (void)fixture.flow.shell.PrepareFrameOnce(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
  const workspace::RenderInvalidation again = fixture.flow.shell.ConsumePendingRenderInvalidation();
  Expect(!again.full && again.rects.empty(), "a settled frame of the folder tree derives no damage");
}

}

void RegisterNotesPlaceActionsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesPlaceActions/NewNoteWithNoRowSelectedLandsAtTheRoot", TestNewNoteWithNoRowSelectedLandsAtTheRoot);
  AddTest(tests, "NotesPlaceActions/NewFolderInsideTheSelectedFolder", TestNewFolderInsideTheSelectedFolder);
  AddTest(tests, "NotesPlaceActions/TheFolderTreesRowDamageFollowsEveryStateTransition",
          TestTheFolderTreesRowDamageFollowsEveryStateTransition);
  AddTest(tests, "NotesPlaceActions/F2RenamesASelectedFolder", TestF2RenamesASelectedFolder);
  AddTest(tests, "NotesPlaceActions/MoveToFolderPicksTheDestination", TestMoveToFolderPicksTheDestination);
  AddTest(tests, "NotesPlaceActions/NewNoteFromAGeneralRowLandsInGeneral", TestNewNoteFromAGeneralRowLandsInGeneral);
  AddTest(tests, "NotesPlaceActions/NewNoteFromAFolderRowLandsInThatFolder", TestNewNoteFromAFolderRowLandsInThatFolder);
  AddTest(tests, "NotesPlaceActions/EscapeCreatesNothing", TestEscapeCreatesNothing);
  AddTest(tests, "NotesPlaceActions/EachRefusalIsShownInThePrompt", TestEachRefusalIsShownInThePrompt);
  AddTest(tests, "NotesPlaceActions/F2RenamesTheSelectedNoteAndKeepsItSelected",
          TestF2RenamesTheSelectedNoteAndKeepsItSelected);
  AddTest(tests, "NotesPlaceActions/DeleteTrashesTheNoteAndSelectsTheNextRow",
          TestDeleteTrashesTheNoteAndSelectsTheNextRow);
  AddTest(tests, "NotesPlaceActions/DeletingTheOpenNoteKeepsTheKeyboardInTheList",
          TestDeletingTheOpenNoteKeepsTheKeyboardInTheList);
  AddTest(tests, "NotesPlaceActions/RenameDeleteAndMoveTakeANoteOrAFolder", TestRenameDeleteAndMoveTakeANoteOrAFolder);
  AddTest(tests, "NotesPlaceActions/RightClickOnANoteOffersItsActions", TestRightClickOnANoteOffersItsActions);
  AddTest(tests, "NotesPlaceActions/TheHeadersOnlyButtonIsAPlus", TestTheHeadersOnlyButtonIsAPlus);
  AddTest(tests, "NotesPlaceActions/ThePlusCreatesAtTheRootWhateverIsSelected",
          TestThePlusCreatesAtTheRootWhateverIsSelected);
  AddTest(tests, "NotesPlaceActions/TheEmptyAreaCreatesAtTheRoot", TestTheEmptyAreaCreatesAtTheRoot);
  AddTest(tests, "NotesPlaceActions/TheCommandsTakeAFolder", TestTheCommandsTakeAFolder);
  AddTest(tests, "NotesPlaceActions/ANoteTabIsTitledByItsNameAndQualifiedByItsFolder",
          TestANoteTabIsTitledByItsNameAndQualifiedByItsFolder);
  AddTest(tests, "NotesPlaceActions/ANoteWrapsItsWordsWhateverTheEditorsSetting",
          TestANoteWrapsItsWordsWhateverTheEditorsSetting);
  AddTest(tests, "NotesPlaceActions/AClickOnANoteLeavesTheKeyboardInThePlace",
          TestAClickOnANoteLeavesTheKeyboardInThePlace);
  AddTest(tests, "NotesPlaceActions/TheListSelectsTheOpenNotesRow", TestTheListSelectsTheOpenNotesRow);
  AddTest(tests, "NotesPlaceActions/EveryPlaceHasAViewMenuRowAndAPaletteEntry",
          TestEveryPlaceHasAViewMenuRowAndAPaletteEntry);
}

}
