#include "TestRunner.h"
#include "TestSupport.h"
#include "TestSupportSdl.h"
#include "TerminalSessionTestAccess.h"

#include "support/ProjectSearchWait.h"
#include "project/FileWriteService.h"
#include "project/NotesLibrary.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/services/NotesService.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"
#include "util/CrashPoint.h"
#include "util/PerformanceCounters.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::kNotesNeedAProject;
using microide::workspace::NotesService;
using microide::workspace::NotificationService;
using microide::workspace::WorkspaceShell;
using Access = microide::workspace::WorkspaceShell::TestAccess;

struct Recorder {
  std::mutex mutex;
  std::vector<std::thread::id> io_threads;
  std::vector<std::filesystem::path> listed;
  std::vector<std::filesystem::path> read;
  std::vector<std::filesystem::path> opened;
  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> renamed;
  std::vector<std::filesystem::path> closed;
  std::vector<std::filesystem::path> trashed;
  std::vector<std::string> inserted;
  std::vector<std::string> notifications;
  int listing_changes = 0;
  std::vector<std::string> selected_rows;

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
  std::vector<std::pair<std::filesystem::path, std::string>> open_texts;
  std::map<std::string, std::string, std::less<>> recent_labels;
  std::function<void(const std::filesystem::path&)> before_read;
  workspace::NotesSectionsState sections;
  std::optional<std::filesystem::path> open_note;
  bool note_still_open = true;
  const int document = 0;
  project::FileWriteService writes;
  project::FileReadService reads;
  std::optional<NotesService> service;

  ServiceFixture() { service.emplace(writes, reads, Operations(), Io()); }

  NotesService::Operations Operations() {
    return NotesService::Operations{
        .project_root = [this]() { return root; },
        .project_label = []() { return std::string("project"); },
        .sections = [this]() -> workspace::NotesSectionsState& { return sections; },
        .open_note_document = [this](const std::filesystem::path& note) -> const void* {
          return open_note == note ? &document : nullptr;
        },
        .insert_into_note =
            [this](const void* target, const std::filesystem::path& scope_folder, std::string_view text) {
              if (target != &document || !note_still_open || !open_note.has_value() ||
                  open_note->parent_path() != scope_folder) {
                return false;
              }
              record.inserted.emplace_back(text);
              return true;
            },
        .open_note_texts =
            [this](const std::function<bool(const std::filesystem::path&)>& wanted) {
              std::vector<NotesService::OpenNoteSnapshot> snapshots;
              for (const auto& [path, text] : open_texts) {
                if (wanted(path)) {
                  snapshots.push_back(
                      NotesService::OpenNoteSnapshot{.path = path, .serialize = [text]() { return text; }});
                }
              }
              return snapshots;
            },
        .recent_project_label =
            [this](std::string_view key) {
              const auto it = recent_labels.find(key);
              return it == recent_labels.end() ? std::string() : it->second;
            },
        .open_note = [this](const std::filesystem::path& note,
                            workspace::KeyboardAfterOpen) { record.opened.push_back(note); },
        .place_caret_at_end = {},
        .follow_rename = [this](const std::filesystem::path& from,
                                const std::filesystem::path& to) { record.renamed.emplace_back(from, to); },
        .close_deleted_note = [this](const std::filesystem::path& note) { record.closed.push_back(note); },
        .notify = [this](NotificationService::Request request) { record.notifications.push_back(request.message); },
        .listing_changed =
            [this](std::string_view select_row) {
              ++record.listing_changes;
              record.selected_rows.emplace_back(select_row);
            },
    };
  }

  NotesService::Io Io() {
    NotesService::Io io = NotesService::LocalIo();
    io.list_scope = [this, list = io.list_scope](const std::filesystem::path& folder) {
      record.NoteIo();
      {
        const std::lock_guard<std::mutex> lock(record.mutex);
        record.listed.push_back(folder);
      }
      return list(folder);
    };
    io.create_note = [this, create = io.create_note](const std::filesystem::path& note, std::error_code* error) {
      record.NoteIo();
      return create(note, error);
    };
    io.rename_note = [this, rename = io.rename_note](const std::filesystem::path& from,
                                                     const std::filesystem::path& to, std::error_code* error) {
      record.NoteIo();
      return rename(from, to, error);
    };
    io.move_to_trash = [this](const std::filesystem::path& path) {
      record.NoteIo();
      {
        const std::lock_guard<std::mutex> lock(record.mutex);
        record.trashed.push_back(path);
      }
      if (!trash_succeeds) {
        return platform::TrashOperationResult{.ok = false, .error_message = "the trash is full"};
      }
      std::error_code error;
      std::filesystem::remove(path, error);
      return platform::TrashOperationResult{.ok = !error};
    };
    io.store_file = [this, store = io.store_file](const std::filesystem::path& folder,
                                                  const std::filesystem::path& source, std::string_view desired,
                                                  std::error_code* error) {
      record.NoteIo();
      return store(folder, source, desired, error);
    };
    io.store_bytes = [this, store = io.store_bytes](const std::filesystem::path& folder,
                                                    std::span<const std::byte> bytes, std::string_view desired,
                                                    std::error_code* error) {
      record.NoteIo();
      return store(folder, bytes, desired, error);
    };
    io.discard_attachment = [this, discard = io.discard_attachment](const std::filesystem::path& stored) {
      record.NoteIo();
      discard(stored);
    };
    io.read_note = [this, read = io.read_note](const std::filesystem::path& note, std::string& text) {
      record.NoteIo();
      {
        const std::lock_guard<std::mutex> lock(record.mutex);
        record.read.push_back(note);
      }
      if (before_read) {
        before_read(note);
      }
      return read(note, text);
    };
    return io;
  }

  NotesService& Service() { return *service; }
  notes::Scope ProjectScope() const {
    return notes::Scope{.kind = notes::ScopeKind::Project,
                        .project_key = workspace::ProjectStateDirectoryName(root)};
  }
  std::filesystem::path FolderOf(const notes::Scope& scope) const { return NotesService::FolderOf(scope); }
  void Settle() {
    for (int round = 0; round < 3; ++round) {
      writes.Flush();
      reads.FlushPendingReads();
    }
  }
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
  Expect(fixture.Service().ActivateRow(rows[1], workspace::KeyboardAfterOpen::MovesToTheEditor) && fixture.record.opened.back() == rows[1].path,
         "activating a note's row opens it");

  fixture.root.clear();
  Expect(fixture.Service().Rows().empty(), "with no project the place lists no section");
}

std::vector<std::string> FilesIn(const std::filesystem::path& folder) {
  std::vector<std::string> names;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
    names.push_back(entry.path().filename().string());
  }
  std::ranges::sort(names);
  return names;
}

std::vector<std::string> RowLabels(const std::vector<plugin::PluginHost::SidebarItem>& rows) {
  std::vector<std::string> labels;
  for (const plugin::PluginHost::SidebarItem& row : rows) {
    labels.push_back(std::string(static_cast<std::size_t>(row.depth) * 2, ' ') + row.label);
  }
  return labels;
}

const plugin::PluginHost::SidebarItem* RowNamed(const std::vector<plugin::PluginHost::SidebarItem>& rows,
                                                std::string_view label) {
  const auto it = std::ranges::find_if(rows, [label](const auto& row) { return row.label == label; });
  return it == rows.end() ? nullptr : &*it;
}

void TestAContentMatchListsTheNoteWithItsLine() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(notes::Scope{}) / "todo.md", "# Todo\n\npay the Invoice for May\n");
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "plan.md", "ship it\n");
  (void)fixture.Service().Rows();
  fixture.Settle();
  fixture.Service().SetFilter("invoice");
  Expect(RowLabels(fixture.Service().Rows()) == std::vector<std::string>{"project", "General"},
         "content matches do not hold up the keystroke");
  fixture.Settle();
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowLabels(rows) == std::vector<std::string>{"General", "  todo"},
         "a note whose text contains the filter is listed once the scan lands, and a section with no match goes");
  Expect(RowNamed(rows, "todo")->detail == "pay the Invoice for May", "with the line that matched under its name");
}

void TestANameMatchShowsItsLineWhenTheTextMatchesToo() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "roadmap.md", "the road ahead\n");
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "road.md", "nothing here\n");
  (void)fixture.Service().Rows();
  fixture.Settle();
  fixture.Service().SetFilter("road");
  fixture.Settle();
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowNamed(rows, "roadmap") != nullptr && RowNamed(rows, "roadmap")->detail == "the road ahead",
         "a note matched by name and text shows the line");
  Expect(RowNamed(rows, "road") != nullptr && RowNamed(rows, "road")->detail.empty(),
         "a note matched by name alone shows no line");
}

void TestUnwrittenTextIsSearched() {
  ServiceFixture fixture;
  const std::filesystem::path draft = fixture.FolderOf(fixture.ProjectScope()) / "draft.md";
  WriteFile(draft, "what is on disk\n");
  fixture.open_texts.emplace_back(draft, "what is on disk\nand a typed zeppelin\n");
  (void)fixture.Service().Rows();
  fixture.Settle();
  fixture.Service().SetFilter("zeppelin");
  fixture.Settle();
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowNamed(rows, "draft") != nullptr && RowNamed(rows, "draft")->detail == "and a typed zeppelin",
         "an open note is searched in the text the editor holds, before it is written");
}

struct ReadGate {
  std::mutex mutex;
  std::condition_variable changed;
  int held = 0;
  int released = 0;

  bool open = false;

  void Hold() {
    std::unique_lock<std::mutex> lock(mutex);
    const int ticket = ++held;
    changed.notify_all();
    changed.wait(lock, [&] { return open || released >= ticket; });
  }
  void WaitForHeld(int count) {
    std::unique_lock<std::mutex> lock(mutex);
    changed.wait(lock, [&] { return held >= count; });
  }
  void Release() {
    const std::lock_guard<std::mutex> lock(mutex);
    ++released;
    changed.notify_all();
  }
  void Open() {
    const std::lock_guard<std::mutex> lock(mutex);
    open = true;
    changed.notify_all();
  }
};

void TestAStaleSearchNeverReplacesANewerOne() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "first.md", "alpha\n");
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "second.md", "beta\n");
  WriteFile(fixture.FolderOf(fixture.ProjectScope()).parent_path() / "server-1a2b" / "elsewhere.md", "alpha\n");
  (void)fixture.Service().Rows();
  fixture.Settle();
  ReadGate gate;
  fixture.before_read = [&gate](const std::filesystem::path&) { gate.Hold(); };
  fixture.Service().SetFilter("alpha");
  gate.WaitForHeld(1);
  fixture.Service().SetFilter("beta");
  gate.Release();
  gate.WaitForHeld(2);
  (void)fixture.reads.DrainCompletions();
  const std::vector<plugin::PluginHost::SidebarItem> while_held = fixture.Service().Rows();
  gate.Open();
  fixture.Settle();
  Expect(fixture.record.read.size() == 4, "the stale search stops at its first note, the newer one reads all three");
  Expect(RowNamed(while_held, "first") == nullptr && RowNamed(while_held, "Other projects") == nullptr,
         "the search for text that has since changed lists nothing, here or in another project");
  Expect(!while_held.empty(), "nor ends the newer search, so no section is dropped as unmatched");
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowNamed(rows, "second") != nullptr && RowNamed(rows, "first") == nullptr &&
             RowNamed(rows, "elsewhere") == nullptr,
         "the newer search lands");
}

void TestANewListingIsSearchedAgain() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(notes::Scope{}) / "todo.md", "milk\n");
  (void)fixture.Service().Rows();
  fixture.Settle();
  fixture.Service().SetFilter("zebra");
  fixture.Settle();
  WriteFile(fixture.FolderOf(notes::Scope{}) / "zoo.md", "a zebra\n");
  fixture.Service().SetShowing(true);
  fixture.Settle();
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowNamed(rows, "zoo") != nullptr && RowNamed(rows, "zoo")->detail == "a zebra",
         "a note that appears while filtering is searched too");
  fixture.Service().SetShowing(false);
  fixture.Settle();
}

void TestNoMatchWaitsForTheScan() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(notes::Scope{}) / "todo.md", "milk\n");
  (void)fixture.Service().Rows();
  fixture.Settle();
  fixture.Service().SetFilter("zzz");
  Expect(!fixture.Service().Rows().empty(), "while the scan runs the sections stay");
  fixture.Settle();
  Expect(fixture.Service().Rows().empty(), "once nothing matched by name or text, no section is listed");
}

std::vector<std::string> NoteRowNames(const std::vector<plugin::PluginHost::SidebarItem>& rows) {
  std::vector<std::string> names;
  for (const plugin::PluginHost::SidebarItem& row : rows) {
    if (row.depth == 1) {
      names.push_back(row.label);
    }
  }
  return names;
}

std::vector<std::string> FoundNames(const std::vector<NotesService::NoteMatch>& found) {
  std::vector<std::string> names;
  for (const NotesService::NoteMatch& match : found) {
    names.push_back(match.name);
  }
  return names;
}

void TestTheFinderFindsWhatTheFilterFindsInItsOrder() {
  ServiceFixture fixture;
  const std::filesystem::path own = fixture.FolderOf(fixture.ProjectScope());
  WriteFile(own / "invoices.md", "nothing\n");
  WriteFile(own / "plan.md", "pay the invoice\n");
  WriteFile(own / "milk.md", "milk\n");
  WriteFile(fixture.FolderOf(notes::Scope{}) / "todo.md", "Invoice for May\n");
  WriteFile(own.parent_path() / "server-1a2b" / "elsewhere.md", "an invoice\n");
  fixture.recent_labels.emplace("server-1a2b", "Server");
  (void)fixture.Service().Rows();
  fixture.Settle();
  fixture.Service().SetFilter("invoice");
  fixture.Settle();
  const std::vector<std::string> filtered = NoteRowNames(fixture.Service().Rows());
  std::optional<std::vector<NotesService::NoteMatch>> found;
  fixture.Service().FindNotes("invoice", [&found](std::vector<NotesService::NoteMatch> matches) {
    found = std::move(matches);
  });
  Expect(!found.has_value(), "the finder's search reads notes off the calling thread, so nothing is found yet");
  fixture.Settle();
  Expect(found.has_value() && FoundNames(*found) == filtered && filtered.size() == 4,
         "the finder finds the notes the filter lists, in the same order, this project's first");
  if (found.has_value() && found->size() == 4) {
    const auto plan = std::ranges::find_if(*found, [](const NotesService::NoteMatch& match) {
      return match.name == "plan";
    });
    Expect(plan != found->end() && plan->place == "project" && plan->line == "pay the invoice" &&
               plan->path == own / "plan.md",
           "a content match carries its place and its line");
    Expect((*found)[0].place == "project" && (*found)[1].place == "project" && (*found)[2].place == "General" &&
               (*found)[3].place == "Server",
           "this project's notes come first, then General's, then the other projects', each named");
  }
}

void TestAnEmptyFinderQueryListsThisProjectsAndGeneralsNotesOnly() {
  ServiceFixture fixture;
  const std::filesystem::path own = fixture.FolderOf(fixture.ProjectScope());
  WriteFile(own / "plan.md", "one\n");
  WriteFile(fixture.FolderOf(notes::Scope{}) / "todo.md", "two\n");
  WriteFile(own.parent_path() / "server-1a2b" / "elsewhere.md", "three\n");
  fixture.recent_labels.emplace("server-1a2b", "Server");
  (void)fixture.Service().Rows();
  fixture.Settle();
  std::optional<std::vector<NotesService::NoteMatch>> found;
  fixture.Service().FindNotes("", [&found](std::vector<NotesService::NoteMatch> matches) {
    found = std::move(matches);
  });
  fixture.Settle();
  Expect(found.has_value() && FoundNames(*found) == std::vector<std::string>{"plan", "todo"},
         "an empty query lists this project's notes and General's, and no other project's");
  fixture.Service().FindNotes("three", [&found](std::vector<NotesService::NoteMatch> matches) {
    found = std::move(matches);
  });
  fixture.Settle();
  Expect(found.has_value() && FoundNames(*found) == std::vector<std::string>{"elsewhere"},
         "while a query finds the other project's note");
}

void TestTheFinderAndTheFilterNeverMoveEachOther() {
  ServiceFixture fixture;
  const std::filesystem::path own = fixture.FolderOf(fixture.ProjectScope());
  WriteFile(own / "alpha.md", "first\n");
  WriteFile(own / "beta.md", "second\n");
  (void)fixture.Service().Rows();
  fixture.Settle();
  fixture.Service().SetFilter("alpha");
  fixture.Settle();
  int deliveries = 0;
  std::vector<std::string> found;
  const auto keep = [&](std::vector<NotesService::NoteMatch> matches) {
    ++deliveries;
    found = FoundNames(matches);
  };
  const int listing_changes = fixture.record.listing_changes;
  fixture.Service().FindNotes("beta", keep);
  fixture.Settle();
  Expect(found == std::vector<std::string>{"beta"}, "the finder finds by its own query");
  Expect(fixture.Service().Filter() == "alpha" &&
             NoteRowNames(fixture.Service().Rows()) == std::vector<std::string>{"alpha"} &&
             fixture.record.listing_changes == listing_changes,
         "and leaves the filter, its rows and the sidebar alone");
  fixture.Service().SetFilter("bet");
  fixture.Settle();
  Expect(deliveries == 1 && found == std::vector<std::string>{"beta"},
         "a new filter neither reruns nor changes what the finder found");
  fixture.Service().FindNotes("", keep);
  Expect(deliveries == 1, "even a query that needs no reading is delivered after the call, never inside it");
  fixture.Settle();
  std::ranges::sort(found);
  Expect(deliveries == 2 && found == std::vector<std::string>{"alpha", "beta"} && fixture.Service().Filter() == "bet",
         "an empty query finds both of this project's notes, and the filter keeps its text");
}

void TestTheFinderWaitsForTheListing() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "plan.md", "x\n");
  WriteFile(fixture.FolderOf(notes::Scope{}) / "ideas.md", "y\n");
  std::optional<std::vector<std::string>> found;
  fixture.Service().FindNotes("", [&found](std::vector<NotesService::NoteMatch> matches) {
    found = FoundNames(matches);
  });
  Expect(!found.has_value(), "before the notes are listed the finder delivers nothing");
  fixture.Settle();
  Expect(found == std::vector<std::string>{"plan", "ideas"}, "it delivers once they are");
}

void TestAnotherProjectsMatchesAreListedWithTheirProject() {
  ServiceFixture fixture;
  const std::filesystem::path projects = fixture.FolderOf(fixture.ProjectScope()).parent_path();
  WriteFile(projects / "server-1a2b" / "deploy.md", "ship it\n");
  WriteFile(projects / "server-1a2b" / "steps.md", "first deploy the api\n");
  WriteFile(projects / "server-1a2b" / "other.md", "nothing\n");
  std::filesystem::last_write_time(projects / "server-1a2b" / "steps.md",
                                   std::filesystem::file_time_type::clock::now() - std::chrono::minutes(1));
  WriteFile(projects / "web-9f9f" / "deploy notes.md", "x\n");
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "deploy.md", "here\n");
  fixture.recent_labels.emplace("server-1a2b", "Server");
  (void)fixture.Service().Rows();
  fixture.Settle();
  fixture.Service().SetFilter("deploy");
  fixture.Settle();
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowLabels(rows) == std::vector<std::string>{"project", "  deploy", "Other projects", "  deploy", "  steps",
                                                     "  deploy notes"},
         "the other projects' matches are listed after the open project's, which lists its own only in its section: " +
             [&] {
           std::string all;
           for (const std::string& label : RowLabels(rows)) {
             all += label + "|";
           }
           return all;
         }());
  Expect(rows[2].collapsible == rows[0].collapsible && rows[2].collapsed == rows[0].collapsed,
         "the Other projects header is drawn like the section header above it, so its label lines up");
  Expect(!fixture.Service().ActivateRow(rows[2], workspace::KeyboardAfterOpen::StaysInPlace),
         "and, like the others under a filter, it does not fold");
  Expect(rows[3].detail == "Server" && rows[3].path == projects / "server-1a2b" / "deploy.md",
         "a name match is labelled with its recent project's name");
  Expect(rows[4].detail == "Server \xC2\xB7 first deploy the api", "a content match adds its line: " + rows[4].detail);
  Expect(rows[5].detail == "web", "a project not among the recent ones is labelled with its key's name part");
  fixture.Service().SetFilter("");
  Expect(RowNamed(fixture.Service().Rows(), "Other projects") == nullptr, "clearing the filter hides the section");
}

void TestNoOtherProjectIsReadWithoutAFilter() {
  ServiceFixture fixture;
  const std::filesystem::path projects = fixture.FolderOf(fixture.ProjectScope()).parent_path();
  WriteFile(projects / "server-1a2b" / "deploy.md", "ship it\n");
  (void)fixture.Service().Rows();
  fixture.Settle();
  const auto read_other = [&] {
    const std::lock_guard<std::mutex> lock(fixture.record.mutex);
    return std::ranges::any_of(fixture.record.listed, [&](const std::filesystem::path& folder) {
      return folder.parent_path() == projects && folder.filename() != fixture.ProjectScope().project_key;
    });
  };
  Expect(!read_other(), "with an empty filter no other project's folder is listed");
  Expect(RowNamed(fixture.Service().Rows(), "Other projects") == nullptr, "and the section is not shown");
  fixture.Service().SetFilter("deploy");
  fixture.Settle();
  Expect(read_other(), "a filter reads them");
  {
    const std::lock_guard<std::mutex> lock(fixture.record.mutex);
    fixture.record.listed.clear();
  }
  fixture.Service().SetFilter("");
  fixture.Settle();
  Expect(!read_other(), "clearing the filter reads them no more");
}

void TestTheFilterMatchesNamesInEachSectionIgnoringCase() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "Roadmap.md", "x");
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "plan.md", "x");
  WriteFile(fixture.FolderOf(notes::Scope{}) / "road trip.md", "y");
  WriteFile(fixture.FolderOf(notes::Scope{}) / "ideas.md", "y");
  (void)fixture.Service().Rows();
  fixture.Settle();
  const int changes_before = fixture.record.listing_changes;
  fixture.Service().SetFilter("ROAD");
  Expect(fixture.record.listing_changes == changes_before + 1, "setting the filter asks for new rows");
  Expect(fixture.Service().Filter() == "ROAD", "the filter keeps the text as typed");
  Expect(RowLabels(fixture.Service().Rows()) ==
             std::vector<std::string>{"project", "  Roadmap", "General", "  road trip"},
         "each section lists the notes whose name contains the text, ignoring case");
  fixture.Service().SetFilter("plan");
  Expect(RowLabels(fixture.Service().Rows()) == std::vector<std::string>{"project", "  plan", "General"},
         "a section with no match keeps its header alone");
  fixture.Service().SetFilter("plan");
  Expect(fixture.record.listing_changes == changes_before + 2, "the same text asks for nothing");
  fixture.Service().SetFilter("");
  Expect(fixture.Service().Rows().size() == 6, "clearing the filter restores the full lists");
}

void TestTheFilterListsTheMatchesOfACollapsedSection() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(notes::Scope{}) / "road trip.md", "y");
  WriteFile(fixture.FolderOf(notes::Scope{}) / "ideas.md", "y");
  (void)fixture.Service().Rows();
  fixture.Settle();
  fixture.sections.general_collapsed = true;
  fixture.Service().SetFilter("road");
  std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowLabels(rows) == std::vector<std::string>{"project", "General", "  road trip"},
         "a collapsed section lists its matches while the filter holds text");
  Expect(!rows[1].collapsed, "and its header reads expanded");
  Expect(fixture.sections.general_collapsed, "the collapsed bit is kept");
  Expect(!fixture.Service().ToggleRow(rows[1]) && fixture.sections.general_collapsed,
         "a header does not toggle while the filter shows every match");
  fixture.Service().SetFilter("");
  Expect(RowLabels(fixture.Service().Rows()) == std::vector<std::string>{"project", "  No notes yet.", "General"},
         "clearing the filter collapses it again");
}

void TestOnlyThePlaceListsTheNotesFolders() {
  ServiceFixture fixture;
  WriteFile(fixture.FolderOf(fixture.ProjectScope()) / "plan.md", "x");
  const std::uint64_t before = util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings);
  (void)fixture.Service().CurrentProjectScope();
  fixture.Settle();
  Expect(util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings) == before,
         "a service nobody asked for rows lists nothing");
  (void)fixture.Service().Rows();
  fixture.Settle();
  Expect(util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings) == before + 2,
         "the place's first rows list the project's folder and General's, once each");
  (void)fixture.Service().Rows();
  fixture.Settle();
  Expect(util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings) == before + 2,
         "a settled place lists nothing again");
}

void TestWithNoProjectNothingTouchesAFile() {
  ServiceFixture fixture;
  fixture.root.clear();
  const std::filesystem::path general = fixture.FolderOf(notes::Scope{});
  WriteFile(general / "ideas.md", "y");
  (void)fixture.Service().Rows();
  fixture.Service().OpenQuickNote(fixture.Service().DefaultScope());
  Expect(fixture.Service().CreateNote(notes::Scope{}, "plan") == NotesService::NameRefusal::None,
         "creating is refused by a notice, not a name refusal");
  fixture.Service().OpenNote(general / "ideas.md", workspace::KeyboardAfterOpen::MovesToTheEditor);
  fixture.Settle();
  Expect(FilesIn(general) == std::vector<std::string>{"ideas.md"}, "no note is created");
  Expect(fixture.record.opened.empty(), "no note opens");
  Expect(fixture.record.listing_changes == 0, "no folder is listed");
  Expect(fixture.record.notifications ==
             std::vector<std::string>(3, std::string(kNotesNeedAProject)),
         "each one says a project is needed");
}

struct AttachFixture : ServiceFixture {
  std::filesystem::path note = FolderOf(notes::Scope{}) / "plan.md";
  std::filesystem::path attachments = FolderOf(notes::Scope{}) / "attachments";
  std::filesystem::path source = temp.path() / "desktop" / "diagram.png";

  AttachFixture() {
    WriteFile(note, "text");
    WriteFile(source, "png bytes");
    open_note = note;
  }
};

void TestAttachStoresTheFileThenLinksIt() {
  AttachFixture fixture;
  Expect(fixture.Service().Attach(fixture.note, {fixture.source}), "a file dropped on an open note is taken");
  Expect(fixture.record.inserted.empty(), "nothing is linked before the file is stored");
  fixture.Settle();
  Expect(fixture.record.AllIoOffThisThread(), "the copy runs off the calling thread");
  Expect(ReadFile(fixture.attachments / "diagram.png") == "png bytes", "the file is stored under its own name");
  Expect(ReadFile(fixture.source) == "png bytes", "and the original is untouched");
  Expect(fixture.record.inserted == std::vector<std::string>{"![diagram](attachments/diagram.png)"},
         "an image is linked by its stem once it has landed");

  WriteFile(fixture.temp.path() / "desktop" / "spec (v2).pdf", "pdf");
  (void)fixture.Service().Attach(fixture.note, {fixture.temp.path() / "desktop" / "spec (v2).pdf"});
  fixture.Settle();
  Expect(fixture.record.inserted.back() == "[spec (v2).pdf](<attachments/spec (v2).pdf>)",
         "another file is linked by its name, its destination written to resolve");
}

void TestAttachingAClashingNameKeepsBoth() {
  AttachFixture fixture;
  WriteFile(fixture.attachments / "diagram.png", "the first");
  (void)fixture.Service().Attach(fixture.note, {fixture.source});
  fixture.Settle();
  Expect(ReadFile(fixture.attachments / "diagram.png") == "the first", "the existing attachment is unchanged");
  Expect(ReadFile(fixture.attachments / "diagram-2.png") == "png bytes", "the new one takes the next free name");
  Expect(fixture.record.inserted == std::vector<std::string>{"![diagram-2](attachments/diagram-2.png)"},
         "and the link points at it");
}

void TestAttachingToANoteClosedMeanwhileStoresNothing() {
  AttachFixture fixture;
  (void)fixture.Service().Attach(fixture.note, {fixture.source});
  fixture.note_still_open = false;
  fixture.Settle();
  fixture.Settle();
  Expect(fixture.record.inserted.empty(), "nothing is linked");
  Expect(FilesIn(fixture.attachments).empty(), "and the stored file is removed");
}

void TestAttachingToANoteThatIsNotOpenIsRefused() {
  AttachFixture fixture;
  fixture.open_note.reset();
  Expect(!fixture.Service().Attach(fixture.note, {fixture.source}), "a note that is not open takes no attachment");
  Expect(!fixture.Service().Attach(fixture.temp.path() / "project" / "README.md", {fixture.source}),
         "nor does a project file");
  fixture.Settle();
  Expect(!std::filesystem::exists(fixture.attachments), "nothing is stored");
}

int FailStagedAttachment(const char* site, std::string_view) {
  return std::string_view(site) == "notes.attachment-staged" ? ENOSPC : 0;
}

void TestAFailedCopyLinksNothingAndSaysWhy() {
  AttachFixture fixture;
  util::SetCrashPointHook(&FailStagedAttachment);
  (void)fixture.Service().Attach(fixture.note, {fixture.source});
  fixture.Settle();
  util::SetCrashPointHook(nullptr);
  Expect(fixture.record.inserted.empty(), "no link is inserted");
  Expect(FilesIn(fixture.attachments).empty(), "no partial or staging file remains");
  Expect(fixture.record.notifications.size() == 1 &&
             fixture.record.notifications.front().find("diagram.png") != std::string::npos &&
             fixture.record.notifications.front().find("space") != std::string::npos,
         "one notification names the file and the reason");
}

void TestAPastedImageIsNamedForTheMoment() {
  AttachFixture fixture;
  const std::string png = "\x89PNG\r\n\x1a\nimage";
  Expect(fixture.Service().AttachPasted(fixture.note, png), "a pasted image is taken");
  fixture.Settle();
  const std::vector<std::string> stored = FilesIn(fixture.attachments);
  Expect(stored.size() == 1 && stored.front().starts_with("pasted-") && stored.front().ends_with(".png") &&
             stored.front().size() == std::string_view("pasted-20261212-140327.png").size(),
         "it is stored as pasted-<date>-<time>.png");
  Expect(!stored.empty() && ReadFile(fixture.attachments / stored.front()) == png, "with the clipboard's bytes");
  Expect(!stored.empty() && fixture.record.inserted ==
                                std::vector<std::string>{"![](attachments/" + stored.front() + ")"},
         "and linked as an image with no text");
}

void TestDeleteTrashesTheAttachmentsOnlyItLinks() {
  ServiceFixture fixture;
  const std::filesystem::path scope = fixture.FolderOf(notes::Scope{});
  WriteFile(scope / "plan.md", "![](attachments/diagram.png) ![](attachments/shared.png)");
  WriteFile(scope / "review.md", "![](attachments/shared.png)");
  WriteFile(scope / "attachments" / "diagram.png", "a");
  WriteFile(scope / "attachments" / "shared.png", "b");
  WriteFile(scope / "attachments" / "unlinked.png", "c");
  fixture.Service().DeleteNote(scope / "plan.md");
  fixture.Settle();
  Expect(fixture.record.trashed == std::vector<std::filesystem::path>{scope / "plan.md",
                                                                      scope / "attachments" / "diagram.png"},
         "the note goes to the trash first, then the attachment no other note links");
  Expect(FilesIn(scope / "attachments") == std::vector<std::string>{"shared.png", "unlinked.png"},
         "a shared attachment and one no note links stay");
}

void TestAFailedNoteTrashTakesNoAttachment() {
  ServiceFixture fixture;
  fixture.trash_succeeds = false;
  const std::filesystem::path scope = fixture.FolderOf(notes::Scope{});
  WriteFile(scope / "plan.md", "![](attachments/diagram.png)");
  WriteFile(scope / "attachments" / "diagram.png", "a");
  fixture.Service().DeleteNote(scope / "plan.md");
  fixture.Settle();
  Expect(fixture.record.trashed == std::vector<std::filesystem::path>{scope / "plan.md"},
         "after the note's trash fails no attachment is tried");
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

bool DropFileAt(WorkspaceShell& shell, const std::filesystem::path& file, SDL_FPoint at) {
  SDL_Event drop{};
  drop.type = SDL_EVENT_DROP_FILE;
  drop.drop.x = at.x;
  drop.drop.y = at.y;
  const std::string path = file.string();
  drop.drop.data = path.c_str();
  const bool handled = shell.HandleEvent(drop).handled;
  Access::SettleFileWrites(shell);
  return handled;
}

SDL_FPoint CenterOf(const SDL_FRect& rect) { return SDL_FPoint{rect.x + rect.w / 2, rect.y + rect.h / 2}; }

void TestAFileDroppedOnANoteIsAttachedAndLinked() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  (void)fixture.Notes().CreateNote(scope, "plan");
  fixture.Settle();
  const std::filesystem::path diagram = fixture.temp.path() / "elsewhere" / "diagram.png";
  WriteFile(diagram, "png bytes");
  const std::size_t tabs = Access::CurrentProjectState(*fixture.shell).focused_group().open_tabs.size();
  Expect(DropFileAt(*fixture.shell, diagram, CenterOf(Access::ActiveEditorPaneRect(*fixture.shell))),
         "the drop on the note's pane is handled");
  const std::filesystem::path stored =
      NotesService::FolderOf(scope) / notes::kAttachmentsFolder / "diagram.png";
  Expect(ReadFile(stored) == "png bytes", "the file is copied into the scope's attachments");
  Expect(Access::ActiveEditor(*fixture.shell).lines().front().find("attachments/diagram.png") != std::string::npos,
         "and a link to it is inserted into the note");
  Expect(Access::CurrentProjectState(*fixture.shell).focused_group().open_tabs.size() == tabs &&
             fixture.ActiveTab().path == NotePathIn(*fixture.shell, scope, "plan"),
         "no tab opens for the dropped file");
}

void TestAFileDroppedOnASourceFileOpensIt() {
  ShellFixture fixture;
  Expect(Access::OpenFileInNewTab(*fixture.shell, fixture.root / "main.c"), "a source file is open");
  const std::filesystem::path diagram = fixture.temp.path() / "elsewhere" / "diagram.png";
  WriteFile(diagram, "png bytes");
  Expect(DropFileAt(*fixture.shell, diagram, CenterOf(Access::ActiveEditorPaneRect(*fixture.shell))),
         "the drop is handled");
  Expect(fixture.ActiveTab().path == diagram, "the dropped file opens as before");
  Expect(!std::filesystem::exists(NotesService::FolderOf(fixture.ProjectScope()) / notes::kAttachmentsFolder),
         "and nothing is attached");
}

void TestQuickNoteNeedsAProject() {
  TemporaryDirectory temp;
  const ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  EnsureDummySdlVideoInitialized();
  WorkspaceShell shell;
  Access::SetWindowSize(shell, 1280, 720);
  (void)PressQuickNoteChord(shell);
  Expect(!std::filesystem::exists(temp.path() / "data" / "microide" / "notes"), "no note is created with no project");
  Expect(Access::CurrentProjectState(shell).focused_group().open_tabs.empty(), "and nothing opens");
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

void TestAnAttachmentLinkUndoesInOneStep() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  (void)fixture.Notes().CreateNote(scope, "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotePathIn(*fixture.shell, scope, "plan");
  const std::filesystem::path source = fixture.temp.path() / "desktop" / "diagram.png";
  WriteFile(source, "png bytes");
  editor::TextViewport& editor = Access::ActiveEditor(*fixture.shell);
  for (const char c : std::string_view("see ")) {
    editor.InsertText(std::string_view(&c, 1));
  }
  Expect(fixture.Notes().Attach(plan, {source}), "the open note takes the file");
  fixture.Settle();
  Expect(Access::ActiveEditor(*fixture.shell).lines().front() == "see ![diagram](attachments/diagram.png)",
         "the link lands at the caret, after what was typed");
  Expect(Access::ActiveEditor(*fixture.shell).Undo(), "undo applies");
  Expect(Access::ActiveEditor(*fixture.shell).lines().front() == "see ",
         "one undo removes the link and nothing typed before it");
  Expect(std::filesystem::exists(NotesService::FolderOf(scope) / "attachments" / "diagram.png"),
         "and the stored file stays");
}

void TestClosingTheNoteBeforeTheFileLandsRemovesIt() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  (void)fixture.Notes().CreateNote(scope, "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotePathIn(*fixture.shell, scope, "plan");
  const std::filesystem::path source = fixture.temp.path() / "desktop" / "diagram.png";
  WriteFile(source, "png bytes");
  Expect(fixture.Notes().Attach(plan, {source}), "the open note takes the file");
  Access::CloseTab(*fixture.shell, Access::CurrentProjectState(*fixture.shell).focused_group().active_tab_index);
  fixture.Settle();
  fixture.Settle();
  Expect(!std::filesystem::exists(NotesService::FolderOf(scope) / "attachments" / "diagram.png"),
         "the file stored for a closed note is removed");
}

void TestDeleteKeepsAnAttachmentLinkedOnlyInUnwrittenText() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  const std::filesystem::path folder = NotesService::FolderOf(scope);
  WriteFile(folder / "plan.md", "![](attachments/diagram.png) ![](attachments/orphan.png)\n");
  WriteFile(folder / "review.md", "\n");
  WriteFile(folder / "attachments" / "diagram.png", "a");
  WriteFile(folder / "attachments" / "orphan.png", "b");
  fixture.Notes().OpenNote(folder / "review.md", workspace::KeyboardAfterOpen::MovesToTheEditor);
  fixture.Settle();
  Expect(fixture.ActiveTab().path == folder / "review.md", "the other note is open");
  Access::ActiveEditor(*fixture.shell).InsertText("![](attachments/diagram.png)");
  fixture.Notes().DeleteNote(folder / "plan.md");
  fixture.Settle();
  Expect(!std::filesystem::exists(folder / "plan.md"), "the note is deleted");
  Expect(std::filesystem::exists(folder / "attachments" / "diagram.png"),
         "an attachment the open note links only in its unwritten text stays");
  Expect(!std::filesystem::exists(folder / "attachments" / "orphan.png") &&
             std::filesystem::exists(fixture.temp.path() / "data" / "Trash" / "files" / "orphan.png"),
         "the one only the deleted note linked goes to the desktop trash");
}

constexpr std::string_view kPng = "\x89PNG\r\n\x1a\nscreenshot";

void SetClipboard(WorkspaceShell& shell, std::optional<std::string> text, std::optional<std::string> png) {
  Access::SetClipboardTextReader(shell, [text]() { return text; });
  Access::SetClipboardPngReader(shell, [png]() { return png; });
}

bool AnyAttachmentUnder(const std::filesystem::path& root) {
  std::error_code error;
  for (auto it = std::filesystem::recursive_directory_iterator(root, error);
       !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
    if (it->path().filename() == "attachments") {
      return true;
    }
  }
  return false;
}

void TestPastingOnlyAnImageIntoANoteAttachesIt() {
  for (const std::optional<std::string>& no_text : {std::optional<std::string>{}, std::optional<std::string>{""}}) {
    ShellFixture fixture;
    const notes::Scope scope = fixture.ProjectScope();
    (void)fixture.Notes().CreateNote(scope, "plan");
    fixture.Settle();
    SetClipboard(*fixture.shell, no_text, std::string(kPng));
    Expect(Access::ExecutePasteClipboard(*fixture.shell), "paste runs in a note");
    fixture.Settle();
    const std::filesystem::path attachments = NotesService::FolderOf(scope) / "attachments";
    const std::vector<std::string> stored = FilesIn(attachments);
    Expect(stored.size() == 1 && stored.front().starts_with("pasted-") && ReadFile(attachments / stored.front()) == kPng,
           "the clipboard's image is stored in the scope's attachments");
    Expect(!stored.empty() &&
               Access::ActiveEditor(*fixture.shell).lines().front() == "![](attachments/" + stored.front() + ")",
           "and an image link is inserted at the caret");
  }
}

void TestPastingTextAndAnImageIntoANoteInsertsTheText() {
  ShellFixture fixture;
  const notes::Scope scope = fixture.ProjectScope();
  (void)fixture.Notes().CreateNote(scope, "plan");
  fixture.Settle();
  SetClipboard(*fixture.shell, std::string("hello"), std::string(kPng));
  Expect(Access::ExecutePasteClipboard(*fixture.shell), "paste runs in a note");
  fixture.Settle();
  Expect(Access::ActiveEditor(*fixture.shell).lines().front() == "hello", "the text is inserted");
  Expect(!std::filesystem::exists(NotesService::FolderOf(scope) / "attachments"), "and nothing is attached");
}

void TestPastingAnImageIntoAProjectFileDoesNothing() {
  ShellFixture fixture;
  Access::OpenFile(*fixture.shell, fixture.root / "main.c");
  Expect(Access::ActiveEditor(*fixture.shell).path() == fixture.root / "main.c", "a source file is open");
  SetClipboard(*fixture.shell, std::string(""), std::string(kPng));
  (void)Access::ExecutePasteClipboard(*fixture.shell);
  fixture.Settle();
  Expect(Access::ActiveEditor(*fixture.shell).lines().front() == "int main;", "nothing is inserted");
  Expect(!AnyAttachmentUnder(fixture.temp.path() / "data"), "and nothing is stored in any notes folder");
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

void TestWithNoProjectThePlaceAsksForOne() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  EnsureDummySdlVideoInitialized();
  WriteFile(NotesService::FolderOf(notes::Scope{}) / "ideas.md", "y");
  WorkspaceShell shell;
  Access::SetWindowSize(shell, 1280, 720);
  ShowNotesPlace(shell);
  Expect(PlaceRows(shell).empty(), "no section shows");
  Expect(Access::PluginSidebarPlaceholder(shell) == std::string(kNotesNeedAProject) + ".",
         "the place says to open a project");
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
    Expect(PlaceRows(shell) == std::vector<std::string>{"second", "  No notes yet.", "General", "  ideas"},
           "another project keeps its own sections open");
    Access::SaveSessionState(shell);
    Expect(Access::OpenProjectTab(shell, first, true, false), "the first project reopens");
    Access::SaveSessionState(shell);
  }
  WorkspaceShell restored;
  Access::SetWindowSize(restored, 1280, 720);
  Expect(Access::OpenProjectTab(restored, first, true, false), "the first project opens in a new session");
  ShowNotesPlace(restored);
  Expect(PlaceRows(restored) == std::vector<std::string>{"first", "  No notes yet.", "General (collapsed)"},
         "General is still collapsed in the project it was collapsed in");
  Expect(Access::OpenProjectTab(restored, second, true, false), "the second project opens in a new session");
  ShowNotesPlace(restored);
  Expect(PlaceRows(restored) == std::vector<std::string>{"second", "  No notes yet.", "General", "  ideas"},
         "and still open in the other");
}

}

void RegisterNotesServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesService/TheFinderFindsWhatTheFilterFindsInItsOrder",
          TestTheFinderFindsWhatTheFilterFindsInItsOrder);
  AddTest(tests, "NotesService/AnEmptyFinderQueryListsThisProjectsAndGeneralsNotesOnly",
          TestAnEmptyFinderQueryListsThisProjectsAndGeneralsNotesOnly);
  AddTest(tests, "NotesService/TheFinderAndTheFilterNeverMoveEachOther", TestTheFinderAndTheFilterNeverMoveEachOther);
  AddTest(tests, "NotesService/TheFinderWaitsForTheListing", TestTheFinderWaitsForTheListing);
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
  AddTest(tests, "NotesService/WithNoProjectNothingTouchesAFile", TestWithNoProjectNothingTouchesAFile);
  AddTest(tests, "NotesService/OnlyThePlaceListsTheNotesFolders", TestOnlyThePlaceListsTheNotesFolders);
  AddTest(tests, "NotesFilter/TheFilterMatchesNamesInEachSectionIgnoringCase",
          TestTheFilterMatchesNamesInEachSectionIgnoringCase);
  AddTest(tests, "NotesFilter/AContentMatchListsTheNoteWithItsLine", TestAContentMatchListsTheNoteWithItsLine);
  AddTest(tests, "NotesFilter/ANameMatchShowsItsLineWhenTheTextMatchesToo",
          TestANameMatchShowsItsLineWhenTheTextMatchesToo);
  AddTest(tests, "NotesFilter/UnwrittenTextIsSearched", TestUnwrittenTextIsSearched);
  AddTest(tests, "NotesFilter/AStaleSearchNeverReplacesANewerOne", TestAStaleSearchNeverReplacesANewerOne);
  AddTest(tests, "NotesFilter/NoMatchWaitsForTheScan", TestNoMatchWaitsForTheScan);
  AddTest(tests, "NotesFilter/ANewListingIsSearchedAgain", TestANewListingIsSearchedAgain);
  AddTest(tests, "NotesOtherProjects/AnotherProjectsMatchesAreListedWithTheirProject",
          TestAnotherProjectsMatchesAreListedWithTheirProject);
  AddTest(tests, "NotesOtherProjects/NoOtherProjectIsReadWithoutAFilter", TestNoOtherProjectIsReadWithoutAFilter);
  AddTest(tests, "NotesFilter/TheFilterListsTheMatchesOfACollapsedSection",
          TestTheFilterListsTheMatchesOfACollapsedSection);
  AddTest(tests, "NotesAttach/AttachStoresTheFileThenLinksIt", TestAttachStoresTheFileThenLinksIt);
  AddTest(tests, "NotesAttach/AttachingAClashingNameKeepsBoth", TestAttachingAClashingNameKeepsBoth);
  AddTest(tests, "NotesAttach/AttachingToANoteClosedMeanwhileStoresNothing",
          TestAttachingToANoteClosedMeanwhileStoresNothing);
  AddTest(tests, "NotesAttach/AttachingToANoteThatIsNotOpenIsRefused", TestAttachingToANoteThatIsNotOpenIsRefused);
  AddTest(tests, "NotesAttach/AFailedCopyLinksNothingAndSaysWhy", TestAFailedCopyLinksNothingAndSaysWhy);
  AddTest(tests, "NotesAttach/APastedImageIsNamedForTheMoment", TestAPastedImageIsNamedForTheMoment);
  AddTest(tests, "NotesDelete/DeleteTrashesTheAttachmentsOnlyItLinks", TestDeleteTrashesTheAttachmentsOnlyItLinks);
  AddTest(tests, "NotesDelete/AFailedNoteTrashTakesNoAttachment", TestAFailedNoteTrashTakesNoAttachment);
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
  AddTest(tests, "NotesShell/QuickNoteNeedsAProject", TestQuickNoteNeedsAProject);
  AddTest(tests, "NotesShell/AFileDroppedOnANoteIsAttachedAndLinked", TestAFileDroppedOnANoteIsAttachedAndLinked);
  AddTest(tests, "NotesShell/AFileDroppedOnASourceFileOpensIt", TestAFileDroppedOnASourceFileOpensIt);
  AddTest(tests, "NotesShell/DeleteMovesTheNoteToTheTrashAndClosesItsTab",
          TestDeleteMovesTheNoteToTheTrashAndClosesItsTab);
  AddTest(tests, "NotesShell/ANoteStaysOutOfTheProjectsFiles", TestANoteStaysOutOfTheProjectsFiles);
  AddTest(tests, "NotesShell/PastingOnlyAnImageIntoANoteAttachesIt", TestPastingOnlyAnImageIntoANoteAttachesIt);
  AddTest(tests, "NotesShell/PastingTextAndAnImageIntoANoteInsertsTheText",
          TestPastingTextAndAnImageIntoANoteInsertsTheText);
  AddTest(tests, "NotesShell/PastingAnImageIntoAProjectFileDoesNothing", TestPastingAnImageIntoAProjectFileDoesNothing);
  AddTest(tests, "NotesShell/AnAttachmentLinkUndoesInOneStep", TestAnAttachmentLinkUndoesInOneStep);
  AddTest(tests, "NotesShell/ClosingTheNoteBeforeTheFileLandsRemovesIt",
          TestClosingTheNoteBeforeTheFileLandsRemovesIt);
  AddTest(tests, "NotesShell/DeleteKeepsAnAttachmentLinkedOnlyInUnwrittenText",
          TestDeleteKeepsAnAttachmentLinkedOnlyInUnwrittenText);
  AddTest(tests, "NotesShell/ANoteIsNeverBlamed", TestANoteIsNeverBlamed);
  AddTest(tests, "NotesShell/ANoteGetsNoLanguageServer", TestANoteGetsNoLanguageServer);
  AddTest(tests, "NotesPlace/ThePlaceShowsTheProjectThenGeneral", TestThePlaceShowsTheProjectThenGeneral);
  AddTest(tests, "NotesPlace/WithNoProjectThePlaceAsksForOne", TestWithNoProjectThePlaceAsksForOne);
  AddTest(tests, "NotesPlace/EnterOnASectionHeaderCollapsesIt", TestEnterOnASectionHeaderCollapsesIt);
  AddTest(tests, "NotesPlace/CollapsedSectionsArePerProjectAndComeBackWithTheSession",
          TestCollapsedSectionsArePerProjectAndComeBackWithTheSession);
}

}
