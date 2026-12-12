#include "TestRunner.h"
#include "TestSupport.h"
#include "TestSupportSdl.h"
#include "TerminalSessionTestAccess.h"

#include "support/ProjectSearchWait.h"
#include "project/FileWriteService.h"
#include "project/NotesLibrary.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/services/NotesService.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NotesService;
using microide::workspace::NotificationService;
using microide::workspace::WorkspaceShell;
using Access = microide::workspace::WorkspaceShell::TestAccess;

struct Recorder {
  std::mutex mutex;
  std::vector<std::thread::id> io_threads;
  std::vector<std::filesystem::path> listed;
  std::vector<std::filesystem::path> opened;
  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> renamed;
  std::vector<std::filesystem::path> closed;
  std::vector<std::string> notifications;
  int listing_changes = 0;

  void NoteIo() {
    const std::lock_guard<std::mutex> lock(mutex);
    io_threads.push_back(std::this_thread::get_id());
  }
  bool AllIoOffThisThread() {
    const std::lock_guard<std::mutex> lock(mutex);
    return !io_threads.empty() && std::ranges::none_of(io_threads, [](std::thread::id id) {
             return id == std::this_thread::get_id();
           });
  }
};

struct ServiceFixture {
  TemporaryDirectory temp;
  ScopedEnvVar data_home{"XDG_DATA_HOME", (temp.path() / "data").string()};
  std::filesystem::path root = temp.path() / "project";
  Recorder record;
  bool trash_succeeds = true;
  workspace::NotesSectionsState sections;
  project::FileWriteService writes;
  std::optional<NotesService> service;

  ServiceFixture() { service.emplace(writes, Operations(), Io()); }

  NotesService::Operations Operations() {
    return NotesService::Operations{
        .project_root = [this]() { return root; },
        .project_label = []() { return std::string("project"); },
        .sections = [this]() -> workspace::NotesSectionsState& { return sections; },
        .open_note = [this](const std::filesystem::path& note) { record.opened.push_back(note); },
        .place_caret_at_end = {},
        .follow_rename = [this](const std::filesystem::path& from,
                                const std::filesystem::path& to) { record.renamed.emplace_back(from, to); },
        .close_deleted_note = [this](const std::filesystem::path& note) { record.closed.push_back(note); },
        .notify = [this](NotificationService::Request request) { record.notifications.push_back(request.message); },
        .listing_changed = [this]() { ++record.listing_changes; },
    };
  }

  NotesService::Io Io() {
    NotesService::Io local = NotesService::LocalIo();
    return NotesService::Io{
        .list_scope =
            [this, list = local.list_scope](const std::filesystem::path& folder) {
              record.NoteIo();
              {
                const std::lock_guard<std::mutex> lock(record.mutex);
                record.listed.push_back(folder);
              }
              return list(folder);
            },
        .create_note =
            [this, create = local.create_note](const std::filesystem::path& note, std::error_code* error) {
              record.NoteIo();
              return create(note, error);
            },
        .rename_note =
            [this, rename = local.rename_note](const std::filesystem::path& from, const std::filesystem::path& to,
                                               std::error_code* error) {
              record.NoteIo();
              return rename(from, to, error);
            },
        .move_to_trash =
            [this](const std::filesystem::path& path) {
              record.NoteIo();
              if (!trash_succeeds) {
                return platform::TrashOperationResult{.ok = false, .error_message = "the trash is full"};
              }
              std::error_code error;
              std::filesystem::remove(path, error);
              return platform::TrashOperationResult{.ok = !error};
            },
    };
  }

  NotesService& Service() { return *service; }
  notes::Scope ProjectScope() const {
    return notes::Scope{.kind = notes::ScopeKind::Project,
                        .project_key = workspace::ProjectStateDirectoryName(root)};
  }
  std::filesystem::path FolderOf(const notes::Scope& scope) const { return NotesService::FolderOf(scope); }
  void Settle() { writes.Flush(); }
};

std::vector<std::string> NamesOf(const std::vector<notes::NoteEntry>* listing) {
  std::vector<std::string> names;
  if (listing != nullptr) {
    for (const notes::NoteEntry& entry : *listing) {
      names.push_back(entry.name);
    }
  }
  return names;
}

void TestListingRunsOnTheWriteQueueNotTheCallingThread() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(notes::Scope{}) / "ideas.md", "x");
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "plan.md", "y");
  fixture.Service().EnsureListing();
  Expect(fixture.Service().Listing(notes::Scope{}) == nullptr, "nothing is listed before the job lands");
  fixture.Settle();
  Expect(fixture.record.AllIoOffThisThread(), "every directory read runs off the calling thread");
  Expect(NamesOf(fixture.Service().Listing(notes::Scope{})) == std::vector<std::string>{"ideas"},
         "General is listed");
  Expect(NamesOf(fixture.Service().Listing(fixture.ProjectScope())) == std::vector<std::string>{"plan"},
         "the project's notes are listed");
  Expect(fixture.record.listing_changes == 2, "each landed listing asks for a refresh");
  fixture.Service().EnsureListing();
  fixture.Settle();
  Expect(fixture.record.listed.size() == 2, "a loaded listing is not read again");
}

void TestNothingIsReadBeforeTheListingIsWanted() {
  ServiceFixture fixture;
  (void)fixture.Service().CurrentProjectScope();
  fixture.Settle();
  Expect(fixture.record.listed.empty(), "constructing the service and asking its scope reads nothing");
  Expect(!std::filesystem::exists(fixture.temp.path() / "data" / "microide" / "notes"),
         "and creates no folder");
}

void TestACompletionForASwitchedAwayProjectIsDropped() {
  ServiceFixture fixture;
  const notes::Scope first = fixture.ProjectScope();
  WriteFile(fixture.FolderOf(first) / "first-note.md", "x");
  fixture.Service().EnsureListing();
  fixture.root = fixture.temp.path() / "other-project";
  const notes::Scope second = fixture.ProjectScope();
  WriteFile(fixture.FolderOf(second) / "second-note.md", "y");
  fixture.Service().EnsureListing();
  fixture.Settle();
  Expect(fixture.Service().Listing(first) == nullptr, "the first project's listing is dropped");
  Expect(NamesOf(fixture.Service().Listing(second)) == std::vector<std::string>{"second-note"},
         "the current project's listing applies");

  fixture.root = fixture.temp.path() / "project";
  (void)fixture.Service().CreateNote(fixture.ProjectScope(), "late");
  fixture.root = fixture.temp.path() / "other-project";
  fixture.Settle();
  Expect(std::filesystem::exists(fixture.FolderOf(first) / "late.md"), "the note is still created");
  Expect(fixture.record.opened.empty(), "but it does not open in a project it was not asked in");
}

void TestCreateRefusesBadNamesAndOpensANewNote() {
  ServiceFixture fixture;
  fixture.Service().EnsureListing();
  fixture.Settle();
  const notes::Scope general{};
  Expect(fixture.Service().CreateNote(general, "../outside") != notes::NameRefusal::None, "a path is refused");
  Expect(fixture.Service().CreateNote(general, "") == notes::NameRefusal::Empty, "an empty name is refused");
  fixture.Settle();
  Expect(fixture.record.opened.empty() && !std::filesystem::exists(fixture.temp.path() / "data" / "outside.md"),
         "a refused name writes nothing");

  Expect(fixture.Service().CreateNote(general, "ideas") == notes::NameRefusal::None, "a fresh name is accepted");
  fixture.Settle();
  const std::filesystem::path note = fixture.FolderOf(general) / "ideas.md";
  Expect(std::filesystem::is_regular_file(note), "the note is created in its scope folder");
  Expect(fixture.record.opened == std::vector<std::filesystem::path>{note}, "and opened");
  Expect(NamesOf(fixture.Service().Listing(general)) == std::vector<std::string>{"ideas"},
         "and listed without waiting for a directory read");
  Expect(fixture.Service().CreateNote(general, "ideas") == notes::NameRefusal::Duplicate,
         "a listed name is refused as a duplicate");
}

void TestCreatingANoteThatAppearedMeanwhileSaysSo() {
  ServiceFixture fixture;
  const notes::Scope general{};
  WriteFile(fixture.FolderOf(general) / "plan.md", "theirs");
  (void)fixture.Service().CreateNote(general, "plan");
  fixture.Settle();
  Expect(ReadFile(fixture.FolderOf(general) / "plan.md") == "theirs", "an existing note is never replaced");
  Expect(fixture.record.notifications.size() == 1 &&
             fixture.record.notifications.front().find("already exists") != std::string::npos,
         "one notification says it exists");
  Expect(fixture.record.opened.empty(), "nothing opens");
}

void TestQuickNoteCreatesOnceAndOpensEveryTime() {
  ServiceFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  fixture.Service().OpenQuickNote(scope);
  fixture.Settle();
  const std::filesystem::path note = fixture.FolderOf(scope) / "notes.md";
  Expect(std::filesystem::is_regular_file(note), "the quick note is created on first use");
  WriteFile(note, "kept");
  fixture.Service().OpenQuickNote(scope);
  fixture.Settle();
  Expect(ReadFile(note) == "kept", "a second use keeps its text");
  Expect(fixture.record.opened == std::vector<std::filesystem::path>{note, note}, "it opens both times");
  Expect(fixture.record.notifications.empty(), "an existing quick note is not an error");
}

void TestRenameHoldsTheNoteUntilTheFileMoved() {
  ServiceFixture fixture;
  const notes::Scope general{};
  const std::filesystem::path plan = fixture.FolderOf(general) / "plan.md";
  const std::filesystem::path roadmap = fixture.FolderOf(general) / "roadmap.md";
  WriteFile(plan, "text");
  WriteFile(fixture.FolderOf(general) / "taken.md", "other");
  fixture.Service().EnsureListing();
  fixture.Settle();
  Expect(fixture.Service().RenameNote(plan, "taken") == notes::NameRefusal::Duplicate,
         "renaming onto another note is refused");
  Expect(fixture.Service().RenameNote(plan, "plan") == notes::NameRefusal::None, "the same name is a no-op");
  Expect(!fixture.Service().MutationInFlight(plan), "and holds nothing");

  Expect(fixture.Service().RenameNote(plan, "roadmap") == notes::NameRefusal::None, "a free name is accepted");
  Expect(fixture.Service().MutationInFlight(plan) && fixture.Service().MutationInFlight(roadmap),
         "both paths are held while the rename is queued");
  fixture.Settle();
  Expect(!fixture.Service().MutationInFlight(plan) && !fixture.Service().MutationInFlight(roadmap),
         "and released when it lands");
  Expect(!std::filesystem::exists(plan) && ReadFile(roadmap) == "text", "the file moved with its bytes");
  Expect(fixture.record.renamed.size() == 1 && fixture.record.renamed.front().first == plan &&
             fixture.record.renamed.front().second == roadmap,
         "open tabs follow the rename");
  const std::vector<std::string> names = NamesOf(fixture.Service().Listing(general));
  Expect(std::ranges::find(names, "roadmap") != names.end() && std::ranges::find(names, "plan") == names.end(),
         "the listing shows the new name");
}

void TestDeleteClosesTheTabsOnlyAfterTheTrashSucceeds() {
  ServiceFixture fixture;
  const notes::Scope general{};
  const std::filesystem::path plan = fixture.FolderOf(general) / "plan.md";
  WriteFile(plan, "text");
  fixture.Service().EnsureListing();
  fixture.Settle();
  fixture.Service().DeleteNote(plan);
  Expect(fixture.Service().MutationInFlight(plan), "the note is held while its delete is queued");
  Expect(fixture.record.closed.empty(), "no tab closes before the trash answers");
  fixture.Settle();
  Expect(!std::filesystem::exists(plan), "the note is gone");
  Expect(fixture.record.closed == std::vector<std::filesystem::path>{plan}, "its tabs close");
  Expect(NamesOf(fixture.Service().Listing(general)).empty(), "and it leaves the listing");
  Expect(!fixture.Service().MutationInFlight(plan), "nothing is held afterwards");
}

void TestAFailedTrashKeepsTheNoteAndSaysWhy() {
  ServiceFixture fixture;
  fixture.trash_succeeds = false;
  const notes::Scope general{};
  const std::filesystem::path plan = fixture.FolderOf(general) / "plan.md";
  WriteFile(plan, "text");
  fixture.Service().EnsureListing();
  fixture.Settle();
  fixture.Service().DeleteNote(plan);
  fixture.Settle();
  Expect(ReadFile(plan) == "text", "the note stays on disk");
  Expect(fixture.record.closed.empty(), "its tabs stay open");
  Expect(NamesOf(fixture.Service().Listing(general)) == std::vector<std::string>{"plan"}, "and it stays listed");
  Expect(fixture.record.notifications.size() == 1 &&
             fixture.record.notifications.front().find("the trash is full") != std::string::npos,
         "one notification gives the reason");
}

void TestRowsListTheProjectThenGeneral() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "plan.md", "x");
  WriteFile(fixture.FolderOf(notes::Scope{}) / "ideas.md", "y");
  (void)fixture.Service().Rows();
  fixture.Settle();
  std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(rows.size() == 4, "two headers and two notes");
  Expect(rows[0].id == NotesService::kProjectSectionId && rows[0].label == "project" && rows[0].depth == 0 &&
             rows[0].collapsible,
         "the project's section comes first, headed by its name");
  Expect(rows[1].depth == 1 && rows[1].label == "plan" &&
             rows[1].path == fixture.FolderOf(fixture.ProjectScope()) / "plan.md",
         "its note follows at depth 1");
  Expect(rows[2].id == NotesService::kGeneralSectionId && rows[2].label == "General", "then General");
  Expect(fixture.Service().ToggleRow(rows[2]), "a header toggles");
  rows = fixture.Service().Rows();
  Expect(rows.size() == 3 && rows[2].collapsed, "a collapsed section hides its notes");
  Expect(fixture.Service().ActivateRow(rows[1]) && fixture.record.opened.back() == rows[1].path,
         "activating a note's row opens it");

  fixture.root.clear();
  rows = fixture.Service().Rows();
  Expect(!rows.empty() && rows.front().id == NotesService::kGeneralSectionId, "with no project only General shows");
}

std::filesystem::path NotePathIn(WorkspaceShell& shell, const notes::Scope& scope, std::string_view name) {
  (void)shell;
  return notes::NotePath(NotesService::FolderOf(scope), name);
}

struct ShellFixture {
  TemporaryDirectory temp;
  ScopedEnvVar data_home{"XDG_DATA_HOME", (temp.path() / "data").string()};
  std::filesystem::path root = temp.path() / "project";
  std::optional<WorkspaceShell> shell;

  ShellFixture() {
    EnsureDummySdlVideoInitialized();
    WriteFile(root / "main.c", "int main;\n");
    shell.emplace();
    Expect(Access::OpenProjectTab(*shell, root, false, false), "the project opens");
    Access::SetWindowSize(*shell, 1280, 720);
  }

  NotesService& Notes() { return Access::Notes(*shell); }
  notes::Scope ProjectScope() { return *Notes().CurrentProjectScope(); }
  void Settle() { Access::SettleFileWrites(*shell); }
  const workspace::TabEntry& ActiveTab() {
    const auto& group = Access::CurrentProjectState(*shell).focused_group();
    return group.open_tabs[group.active_tab_index];
  }
};

void TestAProjectNoteOpensInTheFocusedGroup() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  Expect(scope.project_key == workspace::ProjectStateDirectoryName(fixture.root),
         "the project's key is its state directory's name");
  Expect(fixture.Notes().CreateNote(scope, "plan") == notes::NameRefusal::None, "the name is accepted");
  fixture.Settle();
  const std::filesystem::path note = NotePathIn(*fixture.shell, scope, "plan");
  Expect(note.parent_path() == fixture.temp.path() / "data" / "microide" / "notes" / "projects" / scope.project_key,
         "a project's notes live under projects/<key>");
  Expect(std::filesystem::is_regular_file(note), "the note is created");
  Expect(fixture.ActiveTab().kind == workspace::TabEntry::Kind::Editor && fixture.ActiveTab().path == note,
         "and open as the focused group's active editor tab");
  Expect(Access::CurrentProjectState(*fixture.shell).surface.focus == workspace::FocusTarget::Editor,
         "with the editor focused");
  Expect(!std::filesystem::exists(fixture.root / "plan.md"), "nothing is written into the project");
}

void TestAGeneralNoteOpensAsATabOfTheCurrentProject() {
  ShellFixture fixture;
  (void)fixture.Notes().CreateNote(notes::Scope{}, "ideas");
  fixture.Settle();
  const std::filesystem::path note = NotePathIn(*fixture.shell, notes::Scope{}, "ideas");
  Expect(note.parent_path() == fixture.temp.path() / "data" / "microide" / "notes" / "general",
         "a General note lives under general/");
  Expect(fixture.ActiveTab().path == note, "it opens as a tab of the current project");
  Expect(Access::CurrentProjectState(*fixture.shell).root == fixture.root, "the project stays current");
}

void TestANoteTabComesBackWithTheSession() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  ScopedEnvVar state_home("XDG_STATE_HOME", (temp.path() / "state").string());
  ScopedEnvVar config_home("XDG_CONFIG_HOME", (temp.path() / "config").string());
  const std::filesystem::path root = temp.path() / "project";
  WriteFile(root / "main.c", "int main;\n");
  EnsureDummySdlVideoInitialized();
  std::filesystem::path note;
  {
    WorkspaceShell shell;
    Expect(Access::OpenProjectTab(shell, root, true, false), "the project opens");
    NotesService& service = Access::Notes(shell);
    (void)service.CreateNote(*service.CurrentProjectScope(), "plan");
    Access::SettleFileWrites(shell);
    note = notes::NotePath(NotesService::FolderOf(*service.CurrentProjectScope()), "plan");
    Access::SaveSessionState(shell);
  }
  WorkspaceShell restored;
  Expect(Access::OpenProjectTab(restored, root, true, false), "the project reopens");
  const auto& tabs = Access::CurrentProjectState(restored).focused_group().open_tabs;
  Expect(std::ranges::any_of(tabs, [&note](const workspace::TabEntry& tab) { return tab.path == note; }),
         "the note's tab comes back with the session");
}

void TestRenameStraightAfterTypingKeepsTheText() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  (void)fixture.Notes().CreateNote(scope, "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotePathIn(*fixture.shell, scope, "plan");
  const std::filesystem::path roadmap = NotePathIn(*fixture.shell, scope, "roadmap");
  Access::ActiveEditor(*fixture.shell).InsertText("typed just now");
  Expect(fixture.Notes().RenameNote(plan, "roadmap") == notes::NameRefusal::None, "the rename is accepted");
  fixture.Settle();
  Expect(!std::filesystem::exists(plan) && std::filesystem::exists(roadmap), "the file is renamed");
  Expect(fixture.ActiveTab().path == roadmap, "the tab follows the rename");
  Expect(fixture.ActiveTab().title.find("roadmap") != std::string::npos, "and takes the new title");
  Expect(Access::ActiveEditor(*fixture.shell).lines().front() == "typed just now", "the unwritten text is kept");
  const auto& group = Access::CurrentProjectState(*fixture.shell).focused_group();
  Expect(Access::SaveTab(*fixture.shell, group.active_tab_index), "the note writes");
  Access::SettleFileWrites(*fixture.shell);
  Expect(ReadFile(roadmap) == "typed just now", "the bytes land under the new name");
  Expect(!std::filesystem::exists(plan), "and the old name stays gone");
}

void TestANoteIsNotWrittenWhileItsRenameIsInFlight() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  (void)fixture.Notes().CreateNote(scope, "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotePathIn(*fixture.shell, scope, "plan");
  const std::filesystem::path roadmap = NotePathIn(*fixture.shell, scope, "roadmap");
  Access::ActiveEditor(*fixture.shell).InsertText("typed just now");
  Expect(fixture.Notes().RenameNote(plan, "roadmap") == notes::NameRefusal::None, "the rename is accepted");
  Expect(fixture.Notes().MutationInFlight(plan), "the rename is in flight");
  const auto& group = Access::CurrentProjectState(*fixture.shell).focused_group();
  Expect(!Access::SaveTab(*fixture.shell, group.active_tab_index), "an explicit save waits for the rename");
  Access::MaybeAutosaveDirtyTabs(*fixture.shell, false);
  fixture.Settle();
  Expect(!std::filesystem::exists(plan), "no write behind the rename brought the old name back");
  Expect(Access::ActiveEditor(*fixture.shell).dirty(), "the text is still waiting to be written");
  Access::MaybeAutosaveDirtyTabs(*fixture.shell, false);
  fixture.Settle();
  Expect(ReadFile(roadmap) == "typed just now" && !std::filesystem::exists(plan),
         "the next tick writes it under the new name");
}

bool PressQuickNoteChord(WorkspaceShell& shell) {
  const bool handled = Access::HandleKeyDown(shell, SDLK_B, SDL_KMOD_CTRL | SDL_KMOD_SHIFT);
  Access::SettleFileWrites(shell);
  return handled;
}

void ExpectCaretAtTheEnd(WorkspaceShell& shell, const std::string& what) {
  const auto& view = Access::ActiveEditor(shell);
  Expect(Access::FocusIsEditor(shell), what + ": the editor has the keyboard");
  Expect(view.cursor_line() + 1 == view.lines().size() && view.cursor_column() == view.lines().back().size(),
         what + ": the caret is after the last character");
}

void TestTheQuickNoteChordCreatesTheProjectsQuickNote() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  const std::filesystem::path quick = NotePathIn(*fixture.shell, scope, notes::kQuickNoteName);
  Expect(PressQuickNoteChord(*fixture.shell), "Ctrl+Shift+B is handled");
  Expect(std::filesystem::is_regular_file(quick) && ReadFile(quick).empty(), "the project's quick note is created empty");
  Expect(fixture.ActiveTab().path == quick, "and open");
  ExpectCaretAtTheEnd(*fixture.shell, "first use");
  Access::ActiveEditor(*fixture.shell).InsertText("todo");
  Access::MaybeAutosaveDirtyTabs(*fixture.shell, false);
  fixture.Settle();
  Expect(ReadFile(quick) == "todo", "typing goes into it");
}

void TestTheQuickNoteChordFocusesAnOpenQuickNote() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  const std::filesystem::path quick = NotePathIn(*fixture.shell, scope, notes::kQuickNoteName);
  WriteFile(quick, "first\nsecond");
  Expect(PressQuickNoteChord(*fixture.shell), "the chord opens the existing quick note");
  Expect(ReadFile(quick) == "first\nsecond", "without touching its text");
  Expect(Access::OpenFileInNewTab(*fixture.shell, fixture.root / "main.c"), "a source file comes to the front");
  const std::size_t tabs = Access::CurrentProjectState(*fixture.shell).focused_group().open_tabs.size();
  Expect(PressQuickNoteChord(*fixture.shell), "the chord again");
  const auto& open = Access::CurrentProjectState(*fixture.shell).focused_group().open_tabs;
  Expect(open.size() == tabs && fixture.ActiveTab().path == quick, "focuses the open tab and opens no second one");
  Expect(std::ranges::count_if(open, [&quick](const workspace::TabEntry& tab) { return tab.path == quick; }) == 1,
         "one tab holds the quick note");
  ExpectCaretAtTheEnd(*fixture.shell, "already open");
}

void TestTheQuickNoteChordReachesPastATerminal() {
  ShellFixture fixture;
  const std::filesystem::path quick = NotePathIn(*fixture.shell, fixture.ProjectScope(), notes::kQuickNoteName);
  WriteFile(quick, "kept");
  Access::EnsureTerminalTab(*fixture.shell);
  auto& session = Access::ActiveTerminalSession(*fixture.shell);
  TerminalSessionTestAccess::Reset(session, 24, 80);
  Access::SetFocusPanel(*fixture.shell);
  TerminalSessionTestAccess::ClearSentBytes(session);
  Expect(PressQuickNoteChord(*fixture.shell), "the chord is handled with a terminal focused");
  Expect(TerminalSessionTestAccess::SentBytes(session).empty(), "the terminal program receives no key");
  Expect(fixture.ActiveTab().path == quick, "the quick note opens");
  ExpectCaretAtTheEnd(*fixture.shell, "from a terminal");
}

void TestDeleteMovesTheNoteToTheTrashAndClosesItsTab() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  (void)fixture.Notes().CreateNote(scope, "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotePathIn(*fixture.shell, scope, "plan");
  Expect(fixture.ActiveTab().path == plan, "the note is open");
  fixture.Notes().DeleteNote(plan);
  fixture.Settle();
  Expect(!std::filesystem::exists(plan), "the note leaves its scope");
  Expect(std::filesystem::exists(fixture.temp.path() / "data" / "Trash" / "files" / "plan.md"),
         "into the desktop trash");
  const auto& tabs = Access::CurrentProjectState(*fixture.shell).focused_group().open_tabs;
  Expect(std::ranges::none_of(tabs, [&plan](const workspace::TabEntry& tab) { return tab.path == plan; }),
         "and its tab closes without a prompt");
}

void TestANoteStaysOutOfTheProjectsFiles() {
  ShellFixture fixture;
  Expect(WaitForFileIndexSize(*fixture.shell, 1, std::chrono::seconds(10)), "the project is indexed");
  (void)fixture.Notes().CreateNote(fixture.ProjectScope(), "plan");
  (void)fixture.Notes().CreateNote(notes::Scope{}, "ideas");
  fixture.Settle();
  Expect(!WaitForFileIndexSize(*fixture.shell, 2, std::chrono::milliseconds(300)),
         "neither note joins the project's file index, so Files, Quick Open and search never list it");
}

void TestANoteIsNeverBlamed() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "home";
  ScopedEnvVar data_home("XDG_DATA_HOME", (root / "data").string());
  EnsureDummySdlVideoInitialized();
  const std::filesystem::path source = root / "src" / "main.cpp";
  const std::filesystem::path note =
      notes::NotePath(notes::ScopeFolder(notes::NotesRoot(), notes::Scope{}), "tracked");
  WriteFile(source, "int alpha() {\n  return 1;\n}\n");
  WriteFile(note, "a note\ninside the repository\n");
  InitializeGitRepo(root);
  CommitAll(root, "Track a source and a note", "note blame fixture");

  WorkspaceShell shell;
  Access::SetProjectRoot(shell, root);
  Access::SetWindowSize(shell, 1280, 720);
  Access::OpenFile(shell, source);
  const bool source_blamed = WaitUntil(
      [&shell]() {
        Access::ApplyGitBlameResults(shell);
        const auto overlay = Access::ActiveEditorBlameOverlay(shell);
        return overlay.has_value() && !overlay->lines.empty();
      },
      std::chrono::seconds(2), std::chrono::milliseconds(10));
  Expect(source_blamed, "a tracked source file of the same repository is blamed");

  Access::OpenFile(shell, note);
  Expect(Access::ActiveEditor(shell).path() == note, "the note is open");
  Access::ApplyGitBlameResults(shell);
  Expect(!Access::ActiveEditorBlameOverlay(shell).has_value(),
         "a note committed in the project's repository still gets no blame, so no git call");
}

void TestANoteGetsNoLanguageServer() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  EnsureDummySdlVideoInitialized();
  const std::filesystem::path config_home = temp.path() / "config";
  const std::filesystem::path root = temp.path() / "project";
  const std::filesystem::path readme = root / "README.md";
  const std::filesystem::path opened_log = temp.path() / "opened.log";
  const std::filesystem::path server = temp.path() / "fake_lsp.py";
  WriteFile(readme, "# readme\n");
  WriteFile(opened_log, "");
  WriteFile(server, R"py(#!/usr/bin/env python3
import json, sys
log = open(sys.argv[1], "a")
def write(payload):
    body = json.dumps(payload).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body)
    sys.stdout.buffer.flush()
def read():
    length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        line = line.decode("utf-8").strip()
        if not line:
            break
        if line.startswith("Content-Length:"):
            length = int(line.split(":", 1)[1])
    return json.loads(sys.stdin.buffer.read(length)) if length else None
while True:
    msg = read()
    if msg is None:
        break
    method = msg.get("method")
    if method == "initialize":
        write({"jsonrpc": "2.0", "id": msg["id"], "result": {"capabilities": {"textDocumentSync": 1}}})
    elif "id" in msg:
        write({"jsonrpc": "2.0", "id": msg["id"], "result": None})
    if method and method.startswith("textDocument/"):
        log.write(method + " " + msg["params"]["textDocument"]["uri"] + "\n")
        log.flush()
)py");
  WritePluginInit(config_home / "microide" / "plugins", "notes-lsp",
                  std::string(R"lua(local ide = require("microide")
return ide.plugin({
  id = "notes-lsp",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.lsp.add({ id = "markdown", language_id = "markdown",
                  command = { "python3", ")lua") + server.generic_string() + "\", \"" +
                      opened_log.generic_string() + std::string(R"lua(" } })
  end
})
)lua"));
  ScopedPluginConfigHomeEnv config_env(config_home);

  WorkspaceShell shell;
  Expect(Access::OpenProjectTab(shell, root, false, false), "the project opens");
  Access::SetWindowSize(shell, 1280, 720);
  NotesService& service = Access::Notes(shell);
  (void)service.CreateNote(*service.CurrentProjectScope(), "plan");
  Access::SettleFileWrites(shell);
  shell.OnFramePresented();
  Access::ActiveEditor(shell).InsertText("edited");
  shell.OnFramePresented();
  Access::OpenFile(shell, readme);
  shell.OnFramePresented();
  const bool readme_opened = WaitUntil(
      [&]() { return ReadFile(opened_log).find("README.md") != std::string::npos; },
      std::chrono::seconds(5), std::chrono::milliseconds(5), [&shell]() { Access::ConsumeLspCallbacks(shell); });
  Expect(readme_opened, "the markdown server receives the project's README");
  Expect(ReadFile(opened_log).find("/microide/notes/") == std::string::npos,
         "and never a message about the note opened and edited before it");
}

std::vector<std::string> PlaceRows(WorkspaceShell& shell) {
  std::vector<std::string> rows;
  for (const plugin::PluginHost::SidebarItem& item : Access::PluginSidebarItems(shell)) {
    rows.push_back(std::string(static_cast<std::size_t>(item.depth) * 2, ' ') + item.label +
                   (item.collapsed ? " (collapsed)" : ""));
  }
  return rows;
}

void ShowNotesPlace(WorkspaceShell& shell) {
  Expect(Access::ExecuteCommandLine(shell, "sidebar-show notes"), "the Notes place shows");
  Access::SettleFileWrites(shell);
}

std::size_t RowIndex(WorkspaceShell& shell, std::string_view id) {
  const auto& items = Access::PluginSidebarItems(shell);
  const auto found = std::ranges::find_if(items, [id](const plugin::PluginHost::SidebarItem& item) { return item.id == id; });
  Expect(found != items.end(), "the row is shown");
  return static_cast<std::size_t>(found - items.begin());
}

void CollapseWithEnter(WorkspaceShell& shell, std::string_view section_id) {
  Access::SetPluginSidebarSelectedIndex(shell, RowIndex(shell, section_id));
  Expect(Access::OpenSelectedPluginSidebarItem(shell), "Enter on a section header is handled");
}

void TestThePlaceShowsTheProjectThenGeneral() {
  ShellFixture fixture;
  WriteFile(NotesService::FolderOf(fixture.ProjectScope()) / "plan.md", "x");
  WriteFile(NotesService::FolderOf(notes::Scope{}) / "ideas.md", "y");
  ShowNotesPlace(*fixture.shell);
  Expect(PlaceRows(*fixture.shell) == std::vector<std::string>{"project", "  plan", "General", "  ideas"},
         "the project's section, headed by its name, then General, each note one level in");
}

void TestWithNoProjectThePlaceShowsGeneralAlone() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  EnsureDummySdlVideoInitialized();
  WriteFile(NotesService::FolderOf(notes::Scope{}) / "ideas.md", "y");
  WorkspaceShell shell;
  Access::SetWindowSize(shell, 1280, 720);
  ShowNotesPlace(shell);
  Expect(PlaceRows(shell) == std::vector<std::string>{"General", "  ideas"}, "General alone, with its notes");
}

void TestEnterOnASectionHeaderCollapsesIt() {
  ShellFixture fixture;
  WriteFile(NotesService::FolderOf(fixture.ProjectScope()) / "plan.md", "x");
  WriteFile(NotesService::FolderOf(notes::Scope{}) / "ideas.md", "y");
  ShowNotesPlace(*fixture.shell);
  CollapseWithEnter(*fixture.shell, NotesService::kGeneralSectionId);
  Expect(PlaceRows(*fixture.shell) == std::vector<std::string>{"project", "  plan", "General (collapsed)"},
         "the collapsed section shows its header alone, at once");
  CollapseWithEnter(*fixture.shell, NotesService::kProjectSectionId);
  Expect(PlaceRows(*fixture.shell) == std::vector<std::string>{"project (collapsed)", "General (collapsed)"},
         "both sections collapse independently");
  CollapseWithEnter(*fixture.shell, NotesService::kGeneralSectionId);
  Expect(PlaceRows(*fixture.shell) == std::vector<std::string>{"project (collapsed)", "General", "  ideas"},
         "Enter again expands it");
}

void TestCollapsedSectionsArePerProjectAndComeBackWithTheSession() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  ScopedEnvVar state_home("XDG_STATE_HOME", (temp.path() / "state").string());
  ScopedEnvVar config_home("XDG_CONFIG_HOME", (temp.path() / "config").string());
  const std::filesystem::path first = temp.path() / "first";
  const std::filesystem::path second = temp.path() / "second";
  WriteFile(first / "main.c", "int main;\n");
  WriteFile(second / "main.c", "int main;\n");
  WriteFile(NotesService::FolderOf(notes::Scope{}) / "ideas.md", "y");
  EnsureDummySdlVideoInitialized();
  {
    WorkspaceShell shell;
    Access::SetWindowSize(shell, 1280, 720);
    Expect(Access::OpenProjectTab(shell, first, true, false), "the first project opens");
    ShowNotesPlace(shell);
    CollapseWithEnter(shell, NotesService::kGeneralSectionId);
    Expect(Access::OpenProjectTab(shell, second, true, false), "the second project opens");
    ShowNotesPlace(shell);
    Expect(PlaceRows(shell) == std::vector<std::string>{"second", "General", "  ideas"},
           "another project keeps its own sections open");
    Access::SaveSessionState(shell);
    Expect(Access::OpenProjectTab(shell, first, true, false), "the first project reopens");
    Access::SaveSessionState(shell);
  }
  WorkspaceShell restored;
  Access::SetWindowSize(restored, 1280, 720);
  Expect(Access::OpenProjectTab(restored, first, true, false), "the first project opens in a new session");
  ShowNotesPlace(restored);
  Expect(PlaceRows(restored) == std::vector<std::string>{"first", "General (collapsed)"},
         "General is still collapsed in the project it was collapsed in");
  Expect(Access::OpenProjectTab(restored, second, true, false), "the second project opens in a new session");
  ShowNotesPlace(restored);
  Expect(PlaceRows(restored) == std::vector<std::string>{"second", "General", "  ideas"},
         "and still open in the other");
}

}

void RegisterNotesServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesService/ListingRunsOnTheWriteQueueNotTheCallingThread",
          TestListingRunsOnTheWriteQueueNotTheCallingThread);
  AddTest(tests, "NotesService/NothingIsReadBeforeTheListingIsWanted", TestNothingIsReadBeforeTheListingIsWanted);
  AddTest(tests, "NotesService/ACompletionForASwitchedAwayProjectIsDropped",
          TestACompletionForASwitchedAwayProjectIsDropped);
  AddTest(tests, "NotesService/CreateRefusesBadNamesAndOpensANewNote", TestCreateRefusesBadNamesAndOpensANewNote);
  AddTest(tests, "NotesService/CreatingANoteThatAppearedMeanwhileSaysSo",
          TestCreatingANoteThatAppearedMeanwhileSaysSo);
  AddTest(tests, "NotesService/QuickNoteCreatesOnceAndOpensEveryTime", TestQuickNoteCreatesOnceAndOpensEveryTime);
  AddTest(tests, "NotesService/RenameHoldsTheNoteUntilTheFileMoved", TestRenameHoldsTheNoteUntilTheFileMoved);
  AddTest(tests, "NotesService/DeleteClosesTheTabsOnlyAfterTheTrashSucceeds",
          TestDeleteClosesTheTabsOnlyAfterTheTrashSucceeds);
  AddTest(tests, "NotesService/AFailedTrashKeepsTheNoteAndSaysWhy", TestAFailedTrashKeepsTheNoteAndSaysWhy);
  AddTest(tests, "NotesService/RowsListTheProjectThenGeneral", TestRowsListTheProjectThenGeneral);
  AddTest(tests, "NotesShell/AProjectNoteOpensInTheFocusedGroup", TestAProjectNoteOpensInTheFocusedGroup);
  AddTest(tests, "NotesShell/AGeneralNoteOpensAsATabOfTheCurrentProject",
          TestAGeneralNoteOpensAsATabOfTheCurrentProject);
  AddTest(tests, "NotesShell/ANoteTabComesBackWithTheSession", TestANoteTabComesBackWithTheSession);
  AddTest(tests, "NotesShell/RenameStraightAfterTypingKeepsTheText", TestRenameStraightAfterTypingKeepsTheText);
  AddTest(tests, "NotesShell/ANoteIsNotWrittenWhileItsRenameIsInFlight", TestANoteIsNotWrittenWhileItsRenameIsInFlight);
  AddTest(tests, "NotesShell/TheQuickNoteChordCreatesTheProjectsQuickNote",
          TestTheQuickNoteChordCreatesTheProjectsQuickNote);
  AddTest(tests, "NotesShell/TheQuickNoteChordFocusesAnOpenQuickNote", TestTheQuickNoteChordFocusesAnOpenQuickNote);
  AddTest(tests, "NotesShell/TheQuickNoteChordReachesPastATerminal", TestTheQuickNoteChordReachesPastATerminal);
  AddTest(tests, "NotesShell/DeleteMovesTheNoteToTheTrashAndClosesItsTab",
          TestDeleteMovesTheNoteToTheTrashAndClosesItsTab);
  AddTest(tests, "NotesShell/ANoteStaysOutOfTheProjectsFiles", TestANoteStaysOutOfTheProjectsFiles);
  AddTest(tests, "NotesShell/ANoteIsNeverBlamed", TestANoteIsNeverBlamed);
  AddTest(tests, "NotesShell/ANoteGetsNoLanguageServer", TestANoteGetsNoLanguageServer);
  AddTest(tests, "NotesPlace/ThePlaceShowsTheProjectThenGeneral", TestThePlaceShowsTheProjectThenGeneral);
  AddTest(tests, "NotesPlace/WithNoProjectThePlaceShowsGeneralAlone", TestWithNoProjectThePlaceShowsGeneralAlone);
  AddTest(tests, "NotesPlace/EnterOnASectionHeaderCollapsesIt", TestEnterOnASectionHeaderCollapsesIt);
  AddTest(tests, "NotesPlace/CollapsedSectionsArePerProjectAndComeBackWithTheSession",
          TestCollapsedSectionsArePerProjectAndComeBackWithTheSession);
}

}
