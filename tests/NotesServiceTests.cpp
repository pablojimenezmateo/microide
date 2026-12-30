#include "util/InvokeIfSet.h"
#include "TestRunner.h"
#include "TestSupport.h"
#include "TestSupportSdl.h"
#include "WorkspaceShellEventHelpers.h"
#include "TerminalSessionTestAccess.h"

#include "support/CounterDelta.h"
#include "support/ProjectSearchWait.h"
#include "project/FileWriteService.h"
#include "project/NoteHistory.h"
#include "project/NotesLibrary.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/WorkspaceUiText.h"
#include "project/NoteReminderFiles.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/PromptSurfaceService.h"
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
using microide::workspace::NoteMatch;
using microide::workspace::NotesFolderRowId;
using microide::workspace::NotesSyncLine;
using microide::workspace::OpenNoteSnapshot;
using microide::workspace::kNotesRootEmptyRowId;
using microide::workspace::NotificationService;
using microide::workspace::WorkspaceShell;
using Access = microide::workspace::WorkspaceShell::TestAccess;

std::filesystem::path NotesFolder(std::string_view folder) { return notes::FolderPath(notes::NotesRoot(), folder); }

struct Recorder {
  std::mutex mutex;
  std::vector<std::thread::id> io_threads;
  std::vector<std::filesystem::path> listed;
  std::vector<std::filesystem::path> read;
  std::vector<std::filesystem::path> opened;
  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> renamed;
  std::vector<std::filesystem::path> closed;
  std::vector<std::filesystem::path> trashed;
  std::vector<std::string> file_steps;
  std::vector<std::filesystem::path> landed;
  std::vector<std::filesystem::path> reloaded;
  std::vector<std::string> inserted;
  std::vector<std::string> notifications;
  std::vector<NotificationService::Request> toasts;
  std::vector<notes::ReminderFile> reminders_of_closed;
  std::vector<notes::ReminderFile> restored_reminders;
  std::vector<project::FileWriteGate::TreeOp> sync_ops;
  std::vector<std::filesystem::path> sync_written;
  std::vector<std::filesystem::path> sync_expected;
  std::vector<std::filesystem::path> sync_settled;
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

class SeenByTheGate final : public project::FileWriteGate {
 public:
  explicit SeenByTheGate(std::function<void()> note_io) : before_write(std::move(note_io)) {}

  Result WriteText(const std::filesystem::path& path, std::string_view text, const project::WriteExpectation& expect,
                   Signature signature) override {
    before_write();
    written.push_back(path);
    return project::LocalFileWriteGate().WriteText(path, text, expect, signature);
  }
  TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override {
    return project::LocalFileWriteGate().ApplyTreeOps(ops);
  }
  void DisposeStaged(std::span<const std::filesystem::path> staged) override {
    project::LocalFileWriteGate().DisposeStaged(staged);
  }

  std::function<void()> before_write;
  std::vector<std::filesystem::path> written;
};

struct ServiceFixture {
  TemporaryDirectory temp;
  ScopedEnvVar data_home{"XDG_DATA_HOME", (temp.path() / "data").string()};
  std::filesystem::path root = temp.path() / "project";
  Recorder record;
  bool trash_succeeds = true;
  bool trash_is_the_desktops = false;
  std::vector<std::pair<std::filesystem::path, std::string>> open_texts;
  std::vector<std::pair<std::filesystem::path, std::string>> unsaved_texts;
  bool unsaved_writes_succeed = true;
  std::function<void(const std::filesystem::path&)> before_read;
  workspace::NotesTreeState tree;
  std::optional<std::filesystem::path> open_note;
  bool note_still_open = true;
  const int document = 0;
  SeenByTheGate gate{[this] { record.NoteIo(); }};
  project::FileWriteService writes;
  project::FileReadService reads;
  workspace::ProjectWorkspaceState state;
  workspace::PromptState prompts;
  workspace::PromptSurfaceService prompt_surfaces{state, prompts, {.request_frame = [] {}}};
  std::optional<NotesService> service;
  std::optional<NotesSyncLine> sync_line;
  int watch_reports = 0;

  ServiceFixture() { service.emplace(writes, reads, NotesService::Services{.prompt_surfaces = prompt_surfaces}, Operations(), Io()); }

  [[nodiscard]] std::optional<std::pair<std::string, std::string>> ShownConfirm() const {
    if (!prompts.surface_visible || prompts.surface.action != workspace::PromptSurfaceState::Action::ConfirmCommand) {
      return std::nullopt;
    }
    return std::pair{prompts.surface.detail, prompts.surface.command_name};
  }

  NotesService::Operations Operations() {
    return NotesService::Operations{
        .project_root = [this]() -> const std::filesystem::path& { return root; },
        .tree = [this]() -> workspace::NotesTreeState& { return tree; },
        .open_note_document = [this](const std::filesystem::path& note) -> const void* {
          return open_note == note ? &document : nullptr;
        },
        .insert_into_note =
            [this](const void* target, const std::filesystem::path& folder_path, std::string_view text) {
              if (target != &document || !note_still_open || !open_note.has_value() ||
                  open_note->parent_path() != folder_path) {
                return false;
              }
              record.inserted.emplace_back(text);
              return true;
            },
        .open_note_texts =
            [this](const std::function<bool(const std::filesystem::path&)>& wanted) {
              std::vector<OpenNoteSnapshot> snapshots;
              for (const auto& [path, text] : open_texts) {
                if (wanted(path)) {
                  snapshots.push_back(
                      OpenNoteSnapshot{.path = path, .serialize = [text]() { return text; }});
                }
              }
              return snapshots;
            },
        .unsaved_note_writes =
            [this](const std::function<bool(const std::filesystem::path&)>& wanted) {
              std::vector<NotesService::UnsavedNoteWrite> writes;
              for (const auto& [path, text] : unsaved_texts) {
                if (!wanted(path)) {
                  continue;
                }
                writes.push_back(NotesService::UnsavedNoteWrite{
                    .path = path,
                    .write =
                        [this, path, text](std::error_code* error) {
                          {
                            const std::lock_guard<std::mutex> lock(record.mutex);
                            record.file_steps.push_back("write " + path.filename().string());
                          }
                          if (!unsaved_writes_succeed) {
                            *error = std::make_error_code(std::errc::no_space_on_device);
                            return false;
                          }
                          WriteFile(path, text);
                          return true;
                        },
                    .land = [this, path]() { record.landed.push_back(path); }});
              }
              return writes;
            },
        .open_note = [this](const std::filesystem::path& note,
                            workspace::KeyboardAfterOpen) { record.opened.push_back(note); },
        .place_caret_at_end = {},
        .follow_rename = [this](const std::filesystem::path& from,
                                const std::filesystem::path& to) { record.renamed.emplace_back(from, to); },
        .close_deleted =
            [this](const std::filesystem::path& path) {
              record.closed.push_back(path);
              return std::exchange(record.reminders_of_closed, {});
            },
        .restore_reminders = [this](std::vector<notes::ReminderFile> reminders) {
          record.restored_reminders = std::move(reminders);
        },
        .rewrite_links = {},
        .notify =
            [this](NotificationService::Request request) {
              record.notifications.push_back(request.message);
              record.toasts.push_back(std::move(request));
            },
        .listing_changed =
            [this](std::string_view select_row) {
              ++record.listing_changes;
              record.selected_rows.emplace_back(select_row);
            },
        .reminder_mark = {},
        .reload_note = [this](const std::filesystem::path& note) { record.reloaded.push_back(note); },
        .write_gate = [this]() -> project::FileWriteGate& { return gate; },
        .sync_wrote = [this](const std::filesystem::path& path) { record.sync_written.push_back(path); },
        .sync_tree_ops =
            [this](std::vector<project::FileWriteGate::TreeOp> ops) {
              std::ranges::move(ops, std::back_inserter(record.sync_ops));
            },
        .sync_rows = {.line = [this]() { return sync_line; }},
        .sync_rescan = [this]() { ++watch_reports; },
        .sync_expect =
            [this](std::vector<std::filesystem::path> paths) {
              std::ranges::move(paths, std::back_inserter(record.sync_expected));
            },
        .mutation_ended =
            [this](std::vector<std::filesystem::path> paths) {
              std::ranges::move(paths, std::back_inserter(record.sync_settled));
            },
    };
  }

  NotesService::Io Io() {
    NotesService::Io io = NotesService::LocalIo();
    io.list_folder = [this, list = io.list_folder](const std::filesystem::path& folder) {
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
    io.rename_entry = [this, rename = io.rename_entry](const std::filesystem::path& from,
                                                       const std::filesystem::path& to, std::error_code* error) {
      record.NoteIo();
      return rename(from, to, error);
    };
    io.move_to_trash = [this, move_to_desktop_trash = io.move_to_trash](const std::filesystem::path& path) {
      record.NoteIo();
      {
        const std::lock_guard<std::mutex> lock(record.mutex);
        record.trashed.push_back(path);
        record.file_steps.push_back("trash " + path.filename().string());
      }
      if (!trash_succeeds) {
        return platform::TrashOperationResult{.ok = false, .error_message = "the trash is full"};
      }
      if (trash_is_the_desktops) {
        return move_to_desktop_trash(path);
      }
      std::error_code error;
      std::filesystem::remove_all(path, error);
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
  void Settle() {
    for (int round = 0; round < 4; ++round) {
      writes.Flush();
      reads.FlushPendingReads();
    }
  }
  std::vector<plugin::PluginHost::SidebarItem> SettledRows() {
    (void)Service().Rows();
    Settle();
    return Service().Rows();
  }
};

std::vector<std::string> NamesOf(const notes::FolderListing* listing) {
  std::vector<std::string> names;
  if (listing != nullptr) {
    for (const notes::NoteEntry& entry : listing->notes) {
      names.push_back(entry.name);
    }
  }
  return names;
}

std::vector<std::string> FolderNamesOf(const notes::FolderListing* listing) {
  std::vector<std::string> names;
  if (listing != nullptr) {
    for (const notes::FolderEntry& entry : listing->folders) {
      names.push_back(entry.name);
    }
  }
  return names;
}

std::vector<std::string> RowLabels(const std::vector<plugin::PluginHost::SidebarItem>& rows) {
  std::vector<std::string> labels;
  for (const plugin::PluginHost::SidebarItem& row : rows) {
    labels.push_back(std::string(static_cast<std::size_t>(row.depth) * 2, ' ') + row.label +
                     (row.collapsible && row.collapsed ? " (collapsed)" : ""));
  }
  return labels;
}

std::string Joined(const std::vector<std::string>& labels) {
  std::string all;
  for (const std::string& label : labels) {
    all += label + "|";
  }
  return all;
}

const plugin::PluginHost::SidebarItem* RowNamed(const std::vector<plugin::PluginHost::SidebarItem>& rows,
                                                std::string_view label) {
  const auto it = std::ranges::find_if(rows, [label](const auto& row) { return row.label == label; });
  return it == rows.end() ? nullptr : &*it;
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

void WriteAged(const std::filesystem::path& note, std::string_view text, std::chrono::minutes age) {
  WriteFile(note, std::string(text));
  std::filesystem::last_write_time(note, std::filesystem::file_time_type::clock::now() - age);
}

void TestListingRunsOnTheWriteQueueNotTheCallingThread() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("General") / "ideas.md", "x");
  WriteFile(NotesFolder("") / "notes.md", "y");
  fixture.Service().Listings().Ensure();
  Expect(fixture.Service().Listings().Listing("") == nullptr, "nothing is listed before the job lands");
  fixture.Settle();
  Expect(fixture.record.AllIoOffThisThread(), "every directory read runs off the calling thread");
  Expect(NamesOf(fixture.Service().Listings().Listing("")) == std::vector<std::string>{"notes"} &&
             FolderNamesOf(fixture.Service().Listings().Listing("")) == std::vector<std::string>{"General"},
         "the root is listed with its folders and its notes");
  Expect(fixture.Service().Listings().Listing("General") == nullptr, "a collapsed folder is not read");
  Expect(fixture.record.listing_changes == 1, "the landed listing asks for a refresh");
  fixture.Service().Listings().Ensure();
  fixture.Settle();
  Expect(fixture.record.listed.size() == 1, "a loaded listing is not read again");
}

void TestNothingIsReadBeforeTheListingIsWanted() {
  ServiceFixture fixture;
  (void)fixture.Service().Search().Filter();
  fixture.Settle();
  Expect(fixture.record.listed.empty(), "constructing the service reads nothing");
  Expect(!std::filesystem::exists(fixture.temp.path() / "data" / "microide" / "notes"), "and creates no folder");
}

void TestFoldersAndRootNotes() {
  ServiceFixture fixture;
  std::filesystem::create_directories(NotesFolder("General"));
  WriteFile(NotesFolder("Work") / "plan.md", "x");
  WriteFile(NotesFolder("") / "notes.md", "y");
  std::vector<plugin::PluginHost::SidebarItem> rows = fixture.SettledRows();
  Expect(RowLabels(rows) == std::vector<std::string>{"General (collapsed)", "Work (collapsed)", "notes"},
         "the root lists its folders, collapsed, then its notes: " + Joined(RowLabels(rows)));
  Expect(rows[1].id == NotesFolderRowId("Work") && rows[1].path == NotesFolder("Work") &&
             rows[2].path == NotesFolder("") / "notes.md" && !rows[2].collapsible,
         "a folder row names its folder, a note row its file");
  Expect(fixture.Service().ToggleRow(rows[1]), "a folder toggles");
  rows = fixture.SettledRows();
  Expect(RowLabels(rows) == std::vector<std::string>{"General (collapsed)", "Work", "  plan", "notes"},
         "expanding Work shows plan under it: " + Joined(RowLabels(rows)));
  Expect(fixture.tree.expanded.contains("Work"), "the expanded folder is kept in the project's tree state");
  Expect(fixture.Service().ActivateRow(rows[2], workspace::KeyboardAfterOpen::MovesToTheEditor) &&
             fixture.record.opened.back() == NotesFolder("Work") / "plan.md",
         "activating a note's row opens it");
  Expect(fixture.Service().ActivateRow(rows[1], workspace::KeyboardAfterOpen::StaysInPlace) &&
             !fixture.tree.expanded.contains("Work"),
         "activating a folder's row collapses it");
  fixture.root.clear();
  Expect(fixture.Service().Rows().empty(), "with no project the place lists no row");
}

void TestACollapsedFolderIsNeverRead() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("Work") / "plan.md", "x");
  WriteFile(NotesFolder("Work/deep") / "x.md", "y");
  WriteFile(NotesFolder("Other") / "z.md", "z");
  (void)fixture.SettledRows();
  Expect(fixture.record.listed == std::vector<std::filesystem::path>{NotesFolder("")},
         "only the root is read while every folder is collapsed");
  fixture.Service().Expand("Work");
  (void)fixture.SettledRows();
  Expect(fixture.record.listed == std::vector<std::filesystem::path>{NotesFolder(""), NotesFolder("Work")},
         "expanding a folder reads that folder alone, not the folders inside it");
  const std::uint64_t before = util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings);
  (void)fixture.SettledRows();
  Expect(util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings) == before,
         "a settled place lists nothing again");
}

void TestWhatAFolderHides() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("") / "plan.md", "x");
  WriteFile(NotesFolder("") / "attachments" / "a.png", "png");
  WriteFile(NotesFolder("") / ".hidden" / "y.md", "y");
  WriteFile(NotesFolder("") / "readme.txt", "t");
  WriteFile(NotesFolder("old") / "x.md", "x");
  std::vector<plugin::PluginHost::SidebarItem> rows = fixture.SettledRows();
  Expect(RowLabels(rows) == std::vector<std::string>{"old (collapsed)", "plan"},
         "the folder old and the note plan, nothing else: " + Joined(RowLabels(rows)));
  (void)fixture.Service().ToggleRow(rows[0]);
  rows = fixture.SettledRows();
  Expect(RowLabels(rows) == std::vector<std::string>{"old", "  x", "plan"}, "old expanded lists x");
}

void TestEditingANoteMovesItUp() {
  ServiceFixture fixture;
  WriteAged(NotesFolder("") / "a.md", "a", std::chrono::minutes(1));
  WriteAged(NotesFolder("") / "b.md", "b", std::chrono::minutes(2));
  WriteAged(NotesFolder("") / "c.md", "c", std::chrono::minutes(3));
  Expect(RowLabels(fixture.SettledRows()) == std::vector<std::string>{"a", "b", "c"}, "newest first");
  WriteFile(NotesFolder("") / "c.md", "c edited");
  fixture.Service().Listings().MarkStale();
  Expect(RowLabels(fixture.SettledRows()) == std::vector<std::string>{"c", "a", "b"},
         "the note just written moves to the top");
}

void TestNoNotesAtAllSaysSo() {
  ServiceFixture fixture;
  std::vector<plugin::PluginHost::SidebarItem> rows = fixture.SettledRows();
  Expect(rows.size() == 1 && rows[0].empty_state && rows[0].label == "No notes yet." &&
             rows[0].id == kNotesRootEmptyRowId && rows[0].path == NotesFolder(""),
         "an empty notes folder shows one line saying so, at the root");
  std::filesystem::create_directories(NotesFolder("Empty"));
  fixture.Service().Expand("Empty");
  fixture.Service().Listings().MarkStale();
  rows = fixture.SettledRows();
  Expect(RowLabels(rows) == std::vector<std::string>{"Empty", "  No notes yet."} && rows[1].empty_state &&
             rows[1].path == NotesFolder("Empty"),
         "an expanded empty folder shows the line under it, aimed at that folder: " + Joined(RowLabels(rows)));
}

void TestCreateRefusesBadNamesAndOpensANewNote() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("General") / "ideas.md", "x");
  (void)fixture.SettledRows();
  Expect(fixture.Service().CreateNote("", "../outside") != notes::NameRefusal::None, "a path is refused");
  Expect(fixture.Service().CreateNote("", "") == notes::NameRefusal::Empty, "an empty name is refused");
  Expect(fixture.Service().CreateNote("", "General") == notes::NameRefusal::DuplicateFolder,
         "a note named like a folder beside it is refused");
  fixture.Settle();
  Expect(fixture.record.opened.empty() && !std::filesystem::exists(fixture.temp.path() / "data" / "outside.md"),
         "a refused name writes nothing");

  Expect(fixture.Service().CreateNote("", "plan") == notes::NameRefusal::None, "a fresh name is accepted");
  fixture.Settle();
  const std::filesystem::path note = NotesFolder("") / "plan.md";
  Expect(std::filesystem::is_regular_file(note), "the note is created at the root");
  Expect(fixture.record.opened == std::vector<std::filesystem::path>{note}, "and opened");
  Expect(NamesOf(fixture.Service().Listings().Listing("")) == std::vector<std::string>{"plan"},
         "and listed without waiting for a directory read");
  Expect(fixture.record.selected_rows.back() == note.string(), "its row is selected");
  Expect(fixture.Service().CreateNote("", "plan") == notes::NameRefusal::DuplicateNote,
         "a listed name is refused as a duplicate");

  Expect(fixture.Service().CreateNote("General", "ideas2") == notes::NameRefusal::None, "a note in a folder");
  fixture.Settle();
  Expect(std::filesystem::is_regular_file(NotesFolder("General") / "ideas2.md"), "is created in that folder");
  Expect(fixture.tree.expanded.contains("General"), "and its folder is expanded so it shows");
}

void TestCreatingANoteThatAppearedMeanwhileSaysSo() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("General") / "plan.md", "theirs");
  (void)fixture.Service().CreateNote("General", "plan");
  fixture.Settle();
  Expect(ReadFile(NotesFolder("General") / "plan.md") == "theirs", "an existing note is never replaced");
  Expect(fixture.record.notifications.size() == 1 &&
             fixture.record.notifications.front().find("already exists") != std::string::npos,
         "one notification says it exists");
  Expect(fixture.record.opened.empty(), "nothing opens");
}

void TestAFolderInsideAFolder() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("Work") / "plan.md", "x");
  (void)fixture.SettledRows();
  Expect(fixture.Service().CreateFolder("Work", "Clients") == notes::NameRefusal::None, "the name is accepted");
  fixture.Settle();
  Expect(std::filesystem::is_directory(NotesFolder("Work/Clients")), "Work/Clients exists");
  Expect(fixture.tree.expanded.contains("Work"), "Work is expanded");
  Expect(fixture.record.selected_rows.back() == NotesFolderRowId("Work/Clients"), "and Clients is selected");
  const std::vector<std::string> rows = RowLabels(fixture.SettledRows());
  Expect(rows == std::vector<std::string>{"Work", "  Clients (collapsed)", "  plan"},
         "the new folder is listed before the notes: " + Joined(rows));
  Expect(fixture.Service().CreateFolder("Work", "Clients") == notes::NameRefusal::DuplicateFolder,
         "a taken folder name is refused");
  Expect(fixture.Service().CreateFolder("Work", "plan") == notes::NameRefusal::DuplicateNote,
         "a folder named like a note beside it is refused");
  Expect(fixture.Service().CreateFolder("", "attachments") == notes::NameRefusal::Reserved,
         "a folder cannot be named attachments");
  Expect(fixture.Service().CreateFolder("", ".sync") == notes::NameRefusal::LeadingDot, "nor start with a dot");
}

void TestQuickNoteCreatesOnceAndOpensEveryTime() {
  ServiceFixture fixture;
  fixture.Service().OpenQuickNote();
  fixture.Settle();
  const std::filesystem::path note = NotesFolder("") / "notes.md";
  Expect(std::filesystem::is_regular_file(note), "the quick note is created at the root on first use");
  WriteFile(note, "kept");
  fixture.Service().OpenQuickNote();
  fixture.Settle();
  Expect(ReadFile(note) == "kept", "a second use keeps its text");
  Expect(fixture.record.opened == std::vector<std::filesystem::path>{note, note}, "it opens both times");
  Expect(fixture.record.notifications.empty(), "an existing quick note is not an error");
}

void TestRenameHoldsTheNoteUntilTheFileMoved() {
  ServiceFixture fixture;
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
  const std::filesystem::path roadmap = NotesFolder("") / "roadmap.md";
  WriteFile(plan, "text");
  WriteFile(NotesFolder("") / "taken.md", "other");
  (void)fixture.SettledRows();
  Expect(fixture.Service().Rename(plan, "taken") == notes::NameRefusal::DuplicateNote,
         "renaming onto another note is refused");
  Expect(fixture.Service().Rename(plan, "plan") == notes::NameRefusal::None, "the same name is a no-op");
  Expect(!fixture.Service().MutationInFlight(plan), "and holds nothing");

  Expect(fixture.Service().Rename(plan, "roadmap") == notes::NameRefusal::None, "a free name is accepted");
  Expect(fixture.Service().MutationInFlight(plan) && fixture.Service().MutationInFlight(roadmap),
         "both paths are held while the rename is queued");
  fixture.Settle();
  Expect(!fixture.Service().MutationInFlight(plan) && !fixture.Service().MutationInFlight(roadmap),
         "and released when it lands");
  Expect(!std::filesystem::exists(plan) && ReadFile(roadmap) == "text", "the file moved with its bytes");
  Expect(fixture.record.renamed == std::vector<std::pair<std::filesystem::path, std::filesystem::path>>{{plan, roadmap}},
         "open tabs follow the rename");
  const std::vector<std::string> names = NamesOf(fixture.Service().Listings().Listing(""));
  Expect(std::ranges::find(names, "roadmap") != names.end() && std::ranges::find(names, "plan") == names.end(),
         "the listing shows the new name");
}

void TestRenamingAFolderCarriesItsNotesAndItsExpansion() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("Work") / "plan.md", "x");
  WriteFile(NotesFolder("Work/sub") / "deep.md", "y");
  WriteFile(NotesFolder("") / "Job.md", "a note");
  fixture.Service().Expand("Work/sub");
  (void)fixture.SettledRows();
  Expect(fixture.Service().Rename(NotesFolder("Work"), "Job") == notes::NameRefusal::DuplicateNote,
         "a folder named like a note beside it is refused");
  Expect(fixture.Service().Rename(NotesFolder("Work"), "attachments") == notes::NameRefusal::Reserved,
         "and the reserved name");
  Expect(fixture.Service().Rename(NotesFolder("Work"), "Office") == notes::NameRefusal::None, "a free name");
  Expect(fixture.Service().MutationInFlight(NotesFolder("Work") / "plan.md"),
         "every note under the folder is held while it moves");
  fixture.Settle();
  Expect(ReadFile(NotesFolder("Office") / "plan.md") == "x" && ReadFile(NotesFolder("Office/sub") / "deep.md") == "y" &&
             !std::filesystem::exists(NotesFolder("Work")),
         "the folder moved with everything in it");
  Expect(fixture.record.renamed ==
             std::vector<std::pair<std::filesystem::path, std::filesystem::path>>{
                 {NotesFolder("Work"), NotesFolder("Office")}},
         "open tabs under it follow");
  Expect(fixture.tree.expanded == std::set<std::string, std::less<>>{"Office", "Office/sub"},
         "what was expanded stays expanded under the new name");
  Expect(fixture.record.selected_rows.back() == NotesFolderRowId("Office"), "the folder stays selected");
  const std::vector<std::string> rows = RowLabels(fixture.SettledRows());
  Expect(rows == std::vector<std::string>{"Office", "  sub", "    deep", "  plan", "Job"}, Joined(rows));
}

void TestAFolderRenamedWhileItIsListedAgainIsStillListed() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("Work") / "plan.md", "x");
  fixture.Service().Expand("Work");
  (void)fixture.SettledRows();
  Expect(fixture.Service().Rename(NotesFolder("Work"), "Office") == notes::NameRefusal::None, "a free name");
  fixture.Service().Listings().MarkStale();
  fixture.Service().Listings().Ensure();
  fixture.Settle();
  WriteFile(NotesFolder("Office") / "later.md", "y");
  fixture.Service().Listings().MarkStale();
  (void)fixture.SettledRows();
  Expect(NamesOf(fixture.Service().Listings().Listing("Office")).size() == 2,
         "a listing asked for under the old name does not keep the renamed folder from being read again");
}

void TestDeleteClosesTheTabsOnlyAfterTheTrashSucceeds() {
  ServiceFixture fixture;
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
  WriteFile(plan, "text");
  (void)fixture.SettledRows();
  fixture.Service().DeleteNote(plan);
  Expect(fixture.Service().MutationInFlight(plan), "the note is held while its delete is queued");
  Expect(fixture.record.closed.empty(), "no tab closes before the trash answers");
  fixture.Settle();
  Expect(!std::filesystem::exists(plan), "the note is gone");
  Expect(fixture.record.closed == std::vector<std::filesystem::path>{plan}, "its tabs close");
  Expect(NamesOf(fixture.Service().Listings().Listing("")).empty(), "and it leaves the listing");
  Expect(!fixture.Service().MutationInFlight(plan), "nothing is held afterwards");
}

struct DeletedPlan {
  ServiceFixture fixture;
  std::filesystem::path plan = NotesFolder("Work") / "plan.md";
  std::filesystem::path sketch = notes::AttachmentsFolder(NotesFolder("Work")) / "sketch.png";
  notes::ReminderFile reminder{.note = "Work/plan.md", .record = {.due = 5'000'000'000, .changed = 100}};

  DeletedPlan() {
    fixture.trash_is_the_desktops = true;
    WriteFile(plan, "the plan ![](attachments/sketch.png)\n");
    WriteFile(sketch, "png bytes");
    fixture.Service().Expand("Work");
    (void)fixture.SettledRows();
    fixture.record.reminders_of_closed = {reminder};
    fixture.Service().DeleteNote(plan);
    fixture.Settle();
    Expect(!std::filesystem::exists(plan) && !std::filesystem::exists(sketch), "the note and its attachment are deleted");
  }

  [[nodiscard]] const NotificationService::Request& Toast() const { return fixture.record.toasts.back(); }
  void Undo() {
    const NotificationService::Request offered = Toast();
    fixture.record.sync_ops.clear();
    fixture.record.sync_written.clear();
    fixture.Service().DeleteUndo().Undo(offered.actions.front().args.front());
    fixture.Settle();
  }
};

void TestADeletedNoteOffersUndoWhichPutsItBack() {
  DeletedPlan deleted;
  const NotificationService::Request offered = deleted.Toast();
  Expect(offered.message == "Moved “plan” to the trash" && offered.key == workspace::kNoteDeletedNotificationKey &&
             offered.actions.size() == 1 && offered.actions[0].label == "Undo" &&
             offered.actions[0].id == workspace::ActionId::UndoNoteDelete && offered.actions[0].args.size() == 1,
         "the toast of a delete offers Undo: " + offered.message);
  deleted.Undo();
  ServiceFixture& fixture = deleted.fixture;
  Expect(ReadFile(deleted.plan) == "the plan ![](attachments/sketch.png)\n" && ReadFile(deleted.sketch) == "png bytes",
         "Undo puts the note and its attachment back");
  Expect(fixture.record.AllIoOffThisThread(), "off the shell thread");
  Expect(fixture.record.sync_ops.empty() &&
             fixture.record.sync_written == std::vector<std::filesystem::path>{deleted.plan, deleted.sketch},
         "sync hears of two ordinary writes");
  Expect(std::ranges::count(fixture.record.sync_expected, deleted.plan) == 2 &&
             std::ranges::count(fixture.record.sync_settled, deleted.plan) == 2,
         "which it was told to expect, and that they are settled");
  Expect(fixture.record.restored_reminders.size() == 1 && fixture.record.restored_reminders[0].note == "Work/plan.md" &&
             fixture.record.restored_reminders[0].record == deleted.reminder.record,
         "the reminder the delete removed is put back");
  Expect(NamesOf(fixture.Service().Listings().Listing("Work")) == std::vector<std::string>{"plan"} &&
             fixture.record.selected_rows.back() == deleted.plan.string(),
         "the note is listed again and selected");
  Expect(deleted.Toast().message == "Put back “plan”" && deleted.Toast().actions.empty() &&
             deleted.Toast().key == workspace::kNoteDeletedNotificationKey,
         "the same toast says so and offers nothing more: " + deleted.Toast().message);

  fixture.Service().DeleteUndo().Undo(offered.actions.front().args.front());
  fixture.Settle();
  Expect(deleted.Toast().message == "That delete can no longer be undone here. Look in the trash." &&
             ReadFile(deleted.plan) == "the plan ![](attachments/sketch.png)\n",
         "an offer is good for one undo: " + deleted.Toast().message);
}

void TestUndoIsRefusedWhenTheNameIsTakenOrTheTrashWasEmptied() {
  {
    DeletedPlan deleted;
    WriteFile(deleted.plan, "written since\n");
    deleted.Undo();
    Expect(deleted.Toast().message == "Could not put back “plan”: that name is taken again" &&
               deleted.Toast().tone == NotificationService::Tone::Warning &&
               ReadFile(deleted.plan) == "written since\n" && !std::filesystem::exists(deleted.sketch),
           "a note written under the name since is left alone: " + deleted.Toast().message);
    Expect(deleted.fixture.record.sync_written.empty() && deleted.fixture.record.restored_reminders.empty() &&
               std::ranges::count(deleted.fixture.record.sync_settled, deleted.plan) == 2,
           "sync hears of no write, and that nothing more is expected");
  }
  {
    DeletedPlan deleted;
    std::filesystem::remove_all(deleted.fixture.temp.path() / "data" / "Trash");
    deleted.Undo();
    Expect(deleted.Toast().message == "Could not put back “plan”: it is no longer in the trash" &&
               !std::filesystem::exists(deleted.plan),
           "a note emptied from the trash cannot come back: " + deleted.Toast().message);
  }
}

void TestTheNextDeleteEndsTheOfferOfTheOneBefore() {
  DeletedPlan deleted;
  const NotificationService::Request first = deleted.Toast();
  const std::filesystem::path other = NotesFolder("Work") / "other.md";
  WriteFile(other, "other\n");
  deleted.fixture.Service().DeleteNote(other);
  deleted.fixture.Settle();
  Expect(deleted.Toast().message == "Moved “other” to the trash" && deleted.Toast().key == first.key,
         "the second delete takes the toast of the first");
  deleted.fixture.Service().DeleteUndo().Undo(first.actions.front().args.front());
  deleted.fixture.Settle();
  Expect(!std::filesystem::exists(deleted.plan) && !std::filesystem::exists(other) &&
             deleted.Toast().message == "That delete can no longer be undone here. Look in the trash.",
         "the first delete can no longer be undone: " + deleted.Toast().message);
}

void TestADeletedFolderOffersUndoWhichPutsEverythingBack() {
  ServiceFixture fixture;
  fixture.trash_is_the_desktops = true;
  const std::filesystem::path work = NotesFolder("Work");
  WriteFile(work / "plan.md", "the plan\n");
  WriteFile(work / "Old" / "ideas.md", "ideas\n");
  WriteFile(notes::AttachmentsFolder(work) / "sketch.png", "png bytes");
  (void)fixture.SettledRows();
  fixture.Service().DeleteFolder(work, true);
  fixture.Settle();
  const NotificationService::Request offered = fixture.record.toasts.back();
  Expect(!std::filesystem::exists(work) && offered.message == "Moved the folder “Work” to the trash" &&
             offered.actions.size() == 1 && offered.actions[0].label == "Undo",
         "the toast of a folder delete offers Undo: " + offered.message);
  fixture.record.sync_ops.clear();
  fixture.Service().DeleteUndo().Undo(offered.actions.front().args.front());
  fixture.Settle();
  Expect(ReadFile(work / "plan.md") == "the plan\n" && ReadFile(work / "Old" / "ideas.md") == "ideas\n" &&
             ReadFile(notes::AttachmentsFolder(work) / "sketch.png") == "png bytes",
         "Undo puts the folder back with its notes, folders and attachments");
  using TreeOp = project::FileWriteGate::TreeOp;
  Expect(fixture.record.sync_written.size() == 3 && !fixture.record.sync_ops.empty() &&
             fixture.record.sync_ops.front().kind == TreeOp::Kind::CreateDirectory &&
             fixture.record.sync_ops.front().path == work,
         "sync hears of the folder and of every file in it");
  const std::vector<std::string> rows = RowLabels(fixture.SettledRows());
  Expect(rows.size() == 1 && rows[0].starts_with("Work") && fixture.record.toasts.back().message == "Put back the folder “Work”",
         "the folder is listed again: " + Joined(rows));
}

void TestAFailedTrashKeepsTheNoteAndSaysWhy() {
  ServiceFixture fixture;
  fixture.trash_succeeds = false;
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
  WriteFile(plan, "text");
  (void)fixture.SettledRows();
  fixture.Service().DeleteNote(plan);
  fixture.Settle();
  Expect(ReadFile(plan) == "text", "the note stays on disk");
  Expect(fixture.record.closed.empty(), "its tabs stay open");
  Expect(NamesOf(fixture.Service().Listings().Listing("")) == std::vector<std::string>{"plan"}, "and it stays listed");
  Expect(fixture.record.notifications.size() == 1 &&
             fixture.record.notifications.front().find("the trash is full") != std::string::npos,
         "one notification gives the reason");
}

void TestDeleteWritesTheOpenTabsTextBeforeTheTrash() {
  ServiceFixture fixture;
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
  const std::filesystem::path other = NotesFolder("") / "other.md";
  WriteFile(plan, "saved");
  WriteFile(other, "other saved");
  fixture.unsaved_texts = {{plan, "typed"}, {other, "other typed"}};
  (void)fixture.SettledRows();
  fixture.Service().DeleteNote(plan);
  fixture.Settle();
  Expect(fixture.record.file_steps == std::vector<std::string>{"write plan.md", "trash plan.md"},
         "only the deleted note's unsaved text is written, and before the trash");
  Expect(fixture.record.landed == std::vector<std::filesystem::path>{plan}, "and the write lands in its tab");
  Expect(ReadFile(other) == "other saved", "another open note is left to its own save");
}

void TestANoteWhoseTextCannotBeWrittenIsNotTrashed() {
  ServiceFixture fixture;
  fixture.unsaved_writes_succeed = false;
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
  WriteFile(plan, "saved");
  fixture.unsaved_texts = {{plan, "typed"}};
  (void)fixture.SettledRows();
  fixture.Service().DeleteNote(plan);
  fixture.Settle();
  Expect(fixture.record.trashed.empty() && ReadFile(plan) == "saved", "nothing goes to the trash");
  Expect(fixture.record.closed.empty(), "the tab stays open");
  Expect(fixture.record.landed == std::vector<std::filesystem::path>{plan}, "with the failed write landed in it");
  Expect(NamesOf(fixture.Service().Listings().Listing("")) == std::vector<std::string>{"plan"}, "the note stays listed");
  Expect(fixture.record.notifications.size() == 1 &&
             fixture.record.notifications.front().find("unsaved text of \u201cplan\u201d could not be written") !=
                 std::string::npos,
         "and one notification says why: " +
             (fixture.record.notifications.empty() ? std::string() : fixture.record.notifications.front()));
  Expect(!fixture.Service().MutationInFlight(plan), "nothing is held afterwards");
}

void TestAFolderWithAnUnwritableOpenNoteIsNotTrashed() {
  ServiceFixture fixture;
  const std::filesystem::path deep = NotesFolder("Work/sub") / "deep.md";
  const std::filesystem::path outside = NotesFolder("") / "kept.md";
  WriteFile(deep, "saved");
  WriteFile(outside, "kept saved");
  fixture.unsaved_texts = {{deep, "typed"}, {outside, "kept typed"}};
  (void)fixture.SettledRows();
  fixture.Service().DeleteFolder(NotesFolder("Work"), true);
  fixture.Settle();
  Expect(fixture.record.file_steps == std::vector<std::string>{"write deep.md", "trash Work"},
         "a note anywhere under the folder is written first, and one outside it is not");
  fixture.record.file_steps.clear();
  fixture.record.landed.clear();
  WriteFile(deep, "saved");
  fixture.unsaved_writes_succeed = false;
  fixture.trash_succeeds = true;
  fixture.Service().DeleteFolder(NotesFolder("Work"), true);
  fixture.Settle();
  Expect(fixture.record.file_steps == std::vector<std::string>{"write deep.md"} && ReadFile(deep) == "saved",
         "a write that fails trashes nothing");
  Expect(fixture.record.landed == std::vector<std::filesystem::path>{deep}, "the failed write lands in its tab");
  Expect(!fixture.record.notifications.empty() &&
             fixture.record.notifications.back().find("Could not move the folder \u201cWork\u201d to the trash: "
                                                      "the unsaved text of \u201cdeep\u201d") != std::string::npos,
         "and the folder's notification says why");
}

void TestDeletingAFolderWithNotesAsksOnce() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("Work") / "a.md", "a");
  WriteFile(NotesFolder("Work/sub") / "b.md", "b");
  fixture.Service().Expand("Work");
  (void)fixture.SettledRows();
  fixture.Service().DeleteFolder(NotesFolder("Work"), false);
  fixture.Settle();
  Expect(fixture.ShownConfirm() ==
             std::optional<std::pair<std::string, std::string>>{
                 {"Move the folder \u201cWork\u201d and its 2 notes to the trash?", "notes-delete Work"}},
         "a folder holding notes asks once, naming how many");
  Expect(fixture.record.trashed.empty() && std::filesystem::exists(NotesFolder("Work") / "a.md"),
         "and nothing moves before the answer");
  fixture.Service().DeleteFolder(NotesFolder("Work"), true);
  fixture.Settle();
  Expect(fixture.record.trashed == std::vector<std::filesystem::path>{NotesFolder("Work")},
         "the confirmed delete moves the folder to the trash in one piece");
  Expect(fixture.record.closed == std::vector<std::filesystem::path>{NotesFolder("Work")},
         "and closes the tabs under it");
  Expect(RowLabels(fixture.SettledRows()) == std::vector<std::string>{"No notes yet."} &&
             !fixture.tree.expanded.contains("Work"),
         "its rows and its expansion go");
}

void TestDeletingAnEmptyFolderActsAtOnce() {
  ServiceFixture fixture;
  std::filesystem::create_directories(NotesFolder("Empty") / "attachments");
  (void)fixture.SettledRows();
  fixture.Service().DeleteFolder(NotesFolder("Empty"), false);
  fixture.Settle();
  Expect(!fixture.ShownConfirm().has_value(), "a folder with no note is not asked about");
  Expect(fixture.record.trashed == std::vector<std::filesystem::path>{NotesFolder("Empty")}, "and is trashed at once");
}

void TestMovingANoteKeepsItsTextAndItsAttachment() {
  ServiceFixture fixture;
  const std::filesystem::path acme = NotesFolder("General") / "acme.md";
  WriteFile(acme, "![](attachments/logo.png)\n");
  WriteFile(NotesFolder("General") / "attachments" / "logo.png", "png");
  std::filesystem::create_directories(NotesFolder("Work/Clients"));
  (void)fixture.SettledRows();
  fixture.Service().Move(acme, "Work/Clients");
  Expect(fixture.Service().MutationInFlight(acme), "the note is held while it moves");
  fixture.Settle();
  const std::filesystem::path moved = NotesFolder("Work/Clients") / "acme.md";
  Expect(ReadFile(moved) == "![](attachments/logo.png)\n" && !std::filesystem::exists(acme),
         "Work/Clients/acme.md exists with the same text, and General/acme.md does not");
  Expect(ReadFile(NotesFolder("Work/Clients") / "attachments" / "logo.png") == "png" &&
             !std::filesystem::exists(NotesFolder("General") / "attachments" / "logo.png"),
         "the attachment only it used moved with it");
  Expect(fixture.record.renamed == std::vector<std::pair<std::filesystem::path, std::filesystem::path>>{{acme, moved}},
         "open tabs are re-pointed");
  Expect(fixture.tree.expanded.contains("Work") && fixture.tree.expanded.contains("Work/Clients") &&
             fixture.record.selected_rows.back() == moved.string(),
         "and the moved note shows, selected");
}

void TestARenamedOrMovedNoteKeepsItsHistory() {
  ServiceFixture fixture;
  const std::filesystem::path root = notes::NotesRoot();
  WriteFile(NotesFolder("General") / "plan.md", "now");
  std::filesystem::create_directories(NotesFolder("Archive"));
  Expect(notes::KeepVersion(root, "General/plan.md", "before the pull", std::chrono::system_clock::now()),
         "the note has a version a sync replaced");
  (void)fixture.SettledRows();
  Expect(fixture.Service().Rename(NotesFolder("General") / "plan.md", "roadmap") == notes::NameRefusal::None,
         "the note is renamed");
  fixture.Settle();
  Expect(notes::ListVersions(root, "General/roadmap.md").size() == 1 &&
             notes::ListVersions(root, "General/plan.md").empty(),
         "its version follows the new name");
  fixture.Service().Move(NotesFolder("General") / "roadmap.md", "Archive");
  fixture.Settle();
  Expect(notes::ListVersions(root, "Archive/roadmap.md").size() == 1, "and a move to another folder");
  fixture.Service().Move(NotesFolder("Archive"), "General");
  fixture.Settle();
  Expect(std::filesystem::exists(NotesFolder("General/Archive") / "roadmap.md") &&
             notes::ListVersions(root, "General/Archive/roadmap.md").size() == 1,
         "and a move of the folder it is in");
  Expect(fixture.Service().Rename(NotesFolder("General/Archive"), "Old") == notes::NameRefusal::None,
         "the folder is renamed");
  fixture.Settle();
  Expect(notes::ListVersions(root, "General/Old/roadmap.md").size() == 1, "and a rename of that folder");
}

void TestAKeptVersionRestoresAsACopyOrReplacesTheNoteKeepingItsText() {
  ServiceFixture fixture;
  const std::filesystem::path root = notes::NotesRoot();
  const std::filesystem::path plan = NotesFolder("General") / "plan.md";
  WriteFile(plan, "now\n");
  const auto at = [](int second) { return std::chrono::system_clock::time_point{std::chrono::seconds{1'700'000'000 + second}}; };
  Expect(notes::KeepVersion(root, "General/plan.md", "before\n", at(1)), "the note has a kept version");
  const std::filesystem::path version = notes::ListVersions(root, "General/plan.md").front().file;
  Expect(workspace::NoteVersions::NoteOf(version) == plan, "the version names its note");
  (void)fixture.SettledRows();

  fixture.Service().Versions().RestoreFrom(version, workspace::NoteVersions::Restore::AsCopy);
  fixture.Settle();
  fixture.Service().Versions().RestoreFrom(version, workspace::NoteVersions::Restore::AsCopy);
  fixture.Settle();
  const std::filesystem::path copy = NotesFolder("General") / "plan (restored).md";
  const std::filesystem::path second = NotesFolder("General") / "plan (restored 2).md";
  Expect(ReadFile(copy) == "before\n" && ReadFile(second) == "before\n" && ReadFile(plan) == "now\n",
         "each restore is a new note beside it with the kept text, and the note is untouched");
  Expect(fixture.record.opened == std::vector<std::filesystem::path>{copy, second}, "and each copy opens");

  fixture.Service().Versions().RestoreFrom(version, workspace::NoteVersions::Restore::Replace);
  fixture.Settle();
  Expect(ReadFile(plan) == "before\n", "the note now holds the kept text");
  const std::vector<notes::NoteVersion> kept = notes::ListVersions(root, "General/plan.md");
  Expect(kept.size() == 2 && ReadFile(kept.front().file) == "now\n",
         "the text it replaced is kept first, newest: " + std::to_string(kept.size()));
  Expect(fixture.record.reloaded == std::vector<std::filesystem::path>{plan}, "and its open tab reloads");
  Expect(std::ranges::find(fixture.gate.written, copy) != fixture.gate.written.end() &&
             fixture.gate.written.back() == plan,
         "every restore is written through the gate that sync shares");

  fixture.Service().Versions().RestoreFrom(plan, workspace::NoteVersions::Restore::Replace);
  fixture.Settle();
  Expect(ReadFile(plan) == "before\n" && !fixture.record.notifications.empty() &&
             fixture.record.notifications.back().starts_with("There is no kept version"),
         "a path that is no kept version restores nothing and says so");
}

void TestARestoreLeavesANoteThatChangedMeanwhileAlone() {
  ServiceFixture fixture;
  const std::filesystem::path root = notes::NotesRoot();
  const std::filesystem::path plan = NotesFolder("General") / "plan.md";
  WriteFile(plan, "now\n");
  const std::chrono::system_clock::time_point earlier{std::chrono::seconds{1'700'000'000}};
  Expect(notes::KeepVersion(root, "General/plan.md", "before\n", earlier),
         "the note has a kept version");
  const std::filesystem::path version = notes::ListVersions(root, "General/plan.md").front().file;
  (void)fixture.SettledRows();
  fixture.gate.before_write = [&plan] { WriteFile(plan, "synced meanwhile\n"); };

  fixture.Service().Versions().RestoreFrom(version, workspace::NoteVersions::Restore::Replace);
  fixture.Settle();
  Expect(ReadFile(plan) == "synced meanwhile\n", "text that is in no kept version is not replaced: " + ReadFile(plan));
  Expect(fixture.record.reloaded.empty() && !fixture.record.notifications.empty() &&
             fixture.record.notifications.back().find("changed on disk") != std::string::npos,
         "and a notice says why the restore did not happen");
}

void TestAMoveOntoATakenNameIsRefused() {
  ServiceFixture fixture;
  const std::filesystem::path acme = NotesFolder("General") / "acme.md";
  WriteFile(acme, "mine");
  WriteFile(NotesFolder("Work") / "acme.md", "theirs");
  fixture.Service().Move(acme, "Work");
  fixture.Settle();
  Expect(ReadFile(acme) == "mine" && ReadFile(NotesFolder("Work") / "acme.md") == "theirs", "nothing moves");
  Expect(fixture.record.notifications ==
             std::vector<std::string>{"Work already has a note named \u201c" + std::string("acme") + "\u201d."},
         "and the reason names the existing note");
  Expect(fixture.record.renamed.empty(), "no tab is re-pointed");
}

void TestAFolderMovesButNeverIntoItself() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("Work/Clients") / "acme.md", "x");
  WriteFile(NotesFolder("Archive") / "old.md", "y");
  fixture.Service().Move(NotesFolder("Work"), "Work/Clients");
  fixture.Service().Move(NotesFolder("Work"), "Work");
  fixture.Settle();
  Expect(fixture.record.notifications == std::vector<std::string>(2, "A folder cannot be moved into itself."),
         "a folder moved into itself or a folder inside it is refused with the reason");
  fixture.Service().Move(NotesFolder("Work"), "Archive");
  fixture.Settle();
  Expect(ReadFile(NotesFolder("Archive/Work/Clients") / "acme.md") == "x" && !std::filesystem::exists(NotesFolder("Work")),
         "into another folder it moves with everything in it");
  Expect(fixture.record.renamed == std::vector<std::pair<std::filesystem::path, std::filesystem::path>>{
                                       {NotesFolder("Work"), NotesFolder("Archive/Work")}},
         "and the tabs under it follow");
}

void TestTheMovePickOffersEveryOtherFolder() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("General") / "acme.md", "x");
  std::filesystem::create_directories(NotesFolder("Work/Clients"));
  std::optional<std::vector<NotesService::FolderPick>> picks;
  const auto keep = [&picks](std::vector<NotesService::FolderPick> delivered) { picks = std::move(delivered); };
  const auto folders = [&picks] {
    std::vector<std::string> listed;
    for (const NotesService::FolderPick& pick : picks.value_or(std::vector<NotesService::FolderPick>{})) {
      listed.push_back(pick.folder + "=" + pick.label);
    }
    std::ranges::sort(listed);
    return listed;
  };
  fixture.Service().ListMoveDestinations(NotesFolder("General") / "acme.md", keep);
  Expect(!picks.has_value(), "the folders are read off the calling thread");
  fixture.Settle();
  Expect(folders() == std::vector<std::string>{"=Notes", "Work/Clients=Work \u203a Clients", "Work=Work"},
         "a note can go to the root or any folder but its own: " + Joined(folders()));
  fixture.Service().ListMoveDestinations(NotesFolder("Work"), keep);
  fixture.Settle();
  Expect(folders() == std::vector<std::string>{"General=General"},
         "a folder can go anywhere but where it is or inside itself: " + Joined(folders()));
}

void TestWithNoProjectNothingTouchesAFile() {
  ServiceFixture fixture;
  fixture.root.clear();
  WriteFile(NotesFolder("General") / "ideas.md", "y");
  (void)fixture.Service().Rows();
  fixture.Service().OpenQuickNote();
  Expect(fixture.Service().CreateNote("General", "plan") == notes::NameRefusal::None,
         "creating is refused by a notice, not a name refusal");
  fixture.Service().OpenNote(NotesFolder("General") / "ideas.md", workspace::KeyboardAfterOpen::MovesToTheEditor);
  fixture.Settle();
  Expect(FilesIn(NotesFolder("General")) == std::vector<std::string>{"ideas.md"} &&
             !std::filesystem::exists(NotesFolder("") / "notes.md"),
         "no note is created");
  Expect(fixture.record.opened.empty(), "no note opens");
  Expect(fixture.record.listing_changes == 0 && fixture.record.listed.empty(), "no folder is listed");
  Expect(fixture.record.notifications == std::vector<std::string>(3, std::string(kNotesNeedAProject)),
         "each one says a project is needed");
}

void TestFoldersOfTheOldLayoutAreListedAsTheyAre() {
  ServiceFixture fixture;
  const std::string key = "taskflow-16cda35a3934521a";
  WriteFile(NotesFolder("general") / "ideas.md", "ideas\n");
  WriteFile(NotesFolder("projects/" + key) / "plan.md", "plan\n");
  const std::vector<std::string> rows = RowLabels(fixture.SettledRows());
  Expect(rows == std::vector<std::string>{"general (collapsed)", "projects (collapsed)"},
         "general and projects are listed as the folders they are: " + Joined(rows));
  Expect(ReadFile(NotesFolder("general") / "ideas.md") == "ideas\n" &&
             ReadFile(NotesFolder("projects/" + key) / "plan.md") == "plan\n" && fixture.record.renamed.empty() &&
             fixture.record.notifications.empty(),
         "nothing is moved, renamed or announced");
}

void TestTheFilterMatchesNamesInEveryFolderIgnoringCase() {
  ServiceFixture fixture;
  WriteAged(NotesFolder("Work") / "Roadmap.md", "x", std::chrono::minutes(1));
  WriteAged(NotesFolder("Work") / "plan.md", "x", std::chrono::minutes(2));
  WriteAged(NotesFolder("General") / "road trip.md", "y", std::chrono::minutes(1));
  WriteAged(NotesFolder("General") / "ideas.md", "y", std::chrono::minutes(2));
  WriteAged(NotesFolder("") / "roads.md", "z", std::chrono::minutes(3));
  fixture.Service().Expand("General");
  (void)fixture.SettledRows();
  const int changes_before = fixture.record.listing_changes;
  fixture.Service().Search().SetFilter("ROAD");
  Expect(fixture.record.listing_changes == changes_before + 1, "setting the filter asks for new rows");
  Expect(fixture.Service().Search().Filter() == "ROAD", "the filter keeps the text as typed");
  fixture.Settle();
  const std::vector<std::string> rows = RowLabels(fixture.Service().Rows());
  Expect(rows == std::vector<std::string>{"General", "  road trip", "Work", "  Roadmap", "roads"},
         "every folder lists the notes whose name contains the text, ignoring case, each under its folder: " +
             Joined(rows));
  fixture.Service().Search().SetFilter("ROAD");
  Expect(fixture.record.listing_changes == changes_before + 2, "the same text asks for nothing");
  fixture.Service().Search().SetFilter("");
  Expect(RowLabels(fixture.Service().Rows()) ==
             std::vector<std::string>{"General", "  road trip", "  ideas", "Work (collapsed)", "roads"},
         "clearing the filter lists the tree as it was");
}

void TestANameMatchInACollapsedFolder() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("Work") / "roadmap.md", "x");
  WriteFile(NotesFolder("Work") / "plan.md", "x");
  WriteFile(NotesFolder("General") / "ideas.md", "y");
  (void)fixture.SettledRows();
  fixture.Service().Search().SetFilter("road");
  fixture.Settle();
  std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowLabels(rows) == std::vector<std::string>{"Work", "  roadmap"},
         "Work is listed expanded with roadmap under it, and no other folder: " + Joined(RowLabels(rows)));
  Expect(!fixture.Service().ToggleRow(rows[0]) && fixture.tree.expanded.empty(),
         "a folder does not fold while the filter shows every match, and nothing is expanded for it");
  fixture.Service().Search().SetFilter("");
  Expect(RowLabels(fixture.Service().Rows()) == std::vector<std::string>{"General (collapsed)", "Work (collapsed)"},
         "clearing the filter collapses it again");
}

void TestAContentMatchListsTheNoteWithItsLine() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("General") / "todo.md", "# Todo\n\npay the Invoice for May\n");
  WriteFile(NotesFolder("Work") / "plan.md", "ship it\n");
  (void)fixture.SettledRows();
  fixture.Service().Search().SetFilter("invoice");
  Expect(RowLabels(fixture.Service().Rows()) == std::vector<std::string>{"General", "Work"},
         "while the search runs the folders that were listed stay");
  fixture.Settle();
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowLabels(rows) == std::vector<std::string>{"General", "  todo"},
         "General lists todo once the search lands, and a folder with no match goes: " + Joined(RowLabels(rows)));
  Expect(RowNamed(rows, "todo")->detail == "pay the Invoice for May", "with the line that matched under its name");
}

void TestANameMatchShowsItsLineWhenTheTextMatchesToo() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("") / "roadmap.md", "the road ahead\n");
  WriteFile(NotesFolder("") / "road.md", "nothing here\n");
  (void)fixture.SettledRows();
  fixture.Service().Search().SetFilter("road");
  fixture.Settle();
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowNamed(rows, "roadmap") != nullptr && RowNamed(rows, "roadmap")->detail == "the road ahead",
         "a note matched by name and text shows the line");
  Expect(RowNamed(rows, "road") != nullptr && RowNamed(rows, "road")->detail.empty(),
         "a note matched by name alone shows no line");
}

void TestUnwrittenTextIsSearched() {
  ServiceFixture fixture;
  const std::filesystem::path draft = NotesFolder("Work") / "draft.md";
  WriteFile(draft, "what is on disk\n");
  fixture.open_texts.emplace_back(draft, "what is on disk\nand a typed zeppelin\n");
  (void)fixture.SettledRows();
  fixture.Service().Search().SetFilter("zeppelin");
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
  WriteAged(NotesFolder("") / "first.md", "alpha\n", std::chrono::minutes(1));
  WriteAged(NotesFolder("") / "second.md", "beta\n", std::chrono::minutes(2));
  WriteAged(NotesFolder("Deep") / "elsewhere.md", "alpha\n", std::chrono::minutes(3));
  (void)fixture.SettledRows();
  ReadGate gate;
  fixture.before_read = [&gate](const std::filesystem::path&) { gate.Hold(); };
  fixture.Service().Search().SetFilter("alpha");
  gate.WaitForHeld(1);
  fixture.Service().Search().SetFilter("beta");
  gate.Release();
  gate.WaitForHeld(2);
  (void)fixture.reads.DrainCompletions();
  const std::vector<plugin::PluginHost::SidebarItem> while_held = fixture.Service().Rows();
  gate.Open();
  fixture.Settle();
  Expect(fixture.record.read.size() == 4, "the stale search stops at its first note, the newer one reads all three");
  Expect(RowNamed(while_held, "first") == nullptr && RowNamed(while_held, "elsewhere") == nullptr,
         "the search for text that has since changed lists nothing");
  Expect(RowNamed(while_held, "Deep") != nullptr, "and the folders that were listed stay while the newer one runs");
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowNamed(rows, "second") != nullptr && RowNamed(rows, "first") == nullptr &&
             RowNamed(rows, "elsewhere") == nullptr,
         "the newer search lands");
}

void TestANewListingIsSearchedAgain() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("General") / "todo.md", "milk\n");
  (void)fixture.SettledRows();
  fixture.Service().Search().SetFilter("zebra");
  fixture.Settle();
  WriteFile(NotesFolder("General") / "zoo.md", "a zebra\n");
  fixture.Service().Listings().SetShowing(true);
  fixture.Settle();
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.Service().Rows();
  Expect(RowNamed(rows, "zoo") != nullptr && RowNamed(rows, "zoo")->detail == "a zebra",
         "a note that appears while filtering is searched too");
  fixture.Service().Listings().SetShowing(false);
  fixture.Settle();
}

void TestNoMatchWaitsForTheScan() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("General") / "todo.md", "milk\n");
  (void)fixture.SettledRows();
  fixture.Service().Search().SetFilter("zzz");
  Expect(!fixture.Service().Rows().empty(), "while the scan runs the listed folders stay");
  fixture.Settle();
  Expect(fixture.Service().Rows().empty(), "once nothing matched by name or text, no folder is listed");
}

std::vector<std::string> FoundNames(const std::vector<NoteMatch>& found) {
  std::vector<std::string> names;
  for (const NoteMatch& match : found) {
    names.push_back(match.name);
  }
  return names;
}

std::vector<std::string> NoteRowNames(const std::vector<plugin::PluginHost::SidebarItem>& rows) {
  std::vector<std::string> names;
  for (const plugin::PluginHost::SidebarItem& row : rows) {
    if (!row.collapsible) {
      names.push_back(row.label);
    }
  }
  return names;
}

void TestTheFinderFindsWhatTheFilterFindsInItsOrder() {
  ServiceFixture fixture;
  WriteAged(NotesFolder("Work") / "invoices.md", "nothing\n", std::chrono::minutes(1));
  WriteAged(NotesFolder("Work") / "plan.md", "pay the invoice\n", std::chrono::minutes(2));
  WriteAged(NotesFolder("Work") / "milk.md", "milk\n", std::chrono::minutes(3));
  WriteAged(NotesFolder("General") / "todo.md", "Invoice for May\n", std::chrono::minutes(1));
  WriteAged(NotesFolder("Work/Clients") / "acme.md", "an invoice\n", std::chrono::minutes(1));
  WriteAged(NotesFolder("") / "invoice log.md", "x\n", std::chrono::minutes(1));
  (void)fixture.SettledRows();
  fixture.Service().Search().SetFilter("invoice");
  fixture.Settle();
  const std::vector<std::string> filtered = NoteRowNames(fixture.Service().Rows());
  std::optional<std::vector<NoteMatch>> found;
  fixture.Service().Search().Find("invoice", [&found](std::vector<NoteMatch> matches) {
    found = std::move(matches);
  });
  Expect(!found.has_value(), "the finder's search reads notes off the calling thread, so nothing is found yet");
  fixture.Settle();
  Expect(found.has_value() && FoundNames(*found) == filtered && filtered.size() == 5,
         "the finder finds the notes the filter lists, in the same order: " + Joined(filtered));
  if (found.has_value() && found->size() == 5) {
    const auto plan = std::ranges::find_if(*found, [](const NoteMatch& match) {
      return match.name == "plan";
    });
    Expect(plan != found->end() && plan->place == "Work" && plan->line == "pay the invoice" &&
               plan->path == NotesFolder("Work") / "plan.md",
           "a content match carries its folder and its line");
    const auto acme = std::ranges::find_if(*found, [](const NoteMatch& match) {
      return match.name == "acme";
    });
    Expect(acme != found->end() && acme->place == "Work \u203a Clients", "a nested folder reads as its path");
    Expect(found->back().place == "Notes", "a root note's place is Notes");
  }
}

void TestAnEmptyFinderQueryListsTheMostRecentNotes() {
  ServiceFixture fixture;
  WriteAged(NotesFolder("Work") / "plan.md", "one\n", std::chrono::minutes(2));
  WriteAged(NotesFolder("General") / "todo.md", "two\n", std::chrono::minutes(1));
  WriteAged(NotesFolder("Archive/2025") / "old.md", "three\n", std::chrono::minutes(30));
  (void)fixture.SettledRows();
  std::optional<std::vector<NoteMatch>> found;
  fixture.Service().Search().Find("", [&found](std::vector<NoteMatch> matches) {
    found = std::move(matches);
  });
  fixture.Settle();
  Expect(found.has_value() && FoundNames(*found) == std::vector<std::string>{"todo", "plan", "old"},
         "an empty query lists the notes of every folder, most recently modified first");
}

void TestTheFinderAndTheFilterNeverMoveEachOther() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("") / "alpha.md", "first\n");
  WriteFile(NotesFolder("") / "beta.md", "second\n");
  (void)fixture.SettledRows();
  fixture.Service().Search().SetFilter("alpha");
  fixture.Settle();
  int deliveries = 0;
  std::vector<std::string> found;
  const auto keep = [&](std::vector<NoteMatch> matches) {
    ++deliveries;
    found = FoundNames(matches);
  };
  const int listing_changes = fixture.record.listing_changes;
  fixture.Service().Search().Find("beta", keep);
  fixture.Settle();
  Expect(found == std::vector<std::string>{"beta"}, "the finder finds by its own query");
  Expect(fixture.Service().Search().Filter() == "alpha" &&
             NoteRowNames(fixture.Service().Rows()) == std::vector<std::string>{"alpha"} &&
             fixture.record.listing_changes == listing_changes,
         "and leaves the filter, its rows and the sidebar alone");
  fixture.Service().Search().SetFilter("bet");
  fixture.Settle();
  Expect(deliveries == 1 && found == std::vector<std::string>{"beta"},
         "a new filter neither reruns nor changes what the finder found");
  fixture.Service().Search().Find("", keep);
  Expect(deliveries == 1, "a query is delivered after the call, never inside it");
  fixture.Settle();
  std::ranges::sort(found);
  Expect(deliveries == 2 && found == std::vector<std::string>{"alpha", "beta"} && fixture.Service().Search().Filter() == "bet",
         "an empty query finds both notes, and the filter keeps its text");
}

void TestOnlyThePlaceListsTheNotesFolders() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("Work") / "plan.md", "x");
  const std::uint64_t before = util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings);
  (void)fixture.Service().Search().Filter();
  fixture.Settle();
  Expect(util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings) == before,
         "a service nobody asked for rows lists nothing");
  (void)fixture.SettledRows();
  Expect(util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings) == before + 1,
         "the place's first rows list the root alone, once");
}

using SyncStatus = plugin::PluginHost::SidebarItem::Status;

bool WaitForTheWatch(ServiceFixture& fixture, const std::function<bool()>& reported) {
  return WaitUntil(
      [&] {
        fixture.Settle();
        return reported();
      },
      std::chrono::seconds(5), std::chrono::milliseconds(10));
}

void SettlesTheOwedListingWhenTheLineLeavesSyncing(SyncStatus settled, std::string_view line) {
  ServiceFixture fixture;
  WriteFile(NotesFolder("General") / "plan.md", "plan");
  fixture.sync_line = NotesSyncLine{.text = "Syncing", .status = SyncStatus::Working};
  fixture.Service().Listings().SetShowing(true);
  Expect(RowNamed(fixture.SettledRows(), "General") != nullptr, "the place lists the root");
  fixture.Service().Expand("General");
  Expect(RowNamed(fixture.SettledRows(), "plan") != nullptr, "and an expanded folder at once, sync or not");
  const CounterDelta listings(util::PerfCounterId::NotesFolderListings);
  WriteFile(NotesFolder("General") / "pulled.md", "from the hub");
  fixture.Service().Listings().MarkStale();
  Expect(WaitForTheWatch(fixture, [&] { return fixture.watch_reports > 0; }), "the watch reports the pulled note");
  Expect(listings() == 0 && RowNamed(fixture.SettledRows(), "pulled") == nullptr,
         "while the sync works, a watch report and a pulled batch list nothing");
  Expect(fixture.Service().CreateNote("General", "typed") == notes::NameRefusal::None, "the user makes a note");
  fixture.Settle();
  Expect(RowNamed(fixture.Service().Rows(), "typed") != nullptr, "and it shows at once");
  Expect(fixture.Service().Rename(NotesFolder("General") / "plan.md", "roadmap") == notes::NameRefusal::None,
         "the user renames a note");
  fixture.Settle();
  const std::vector<plugin::PluginHost::SidebarItem> renamed = fixture.Service().Rows();
  Expect(RowNamed(renamed, "roadmap") != nullptr && RowNamed(renamed, "plan") == nullptr,
         "and the new name shows at once");
  Expect(listings() == 0, "neither user action lists a folder");
  const int reports_while_syncing = fixture.watch_reports;
  fixture.sync_line = NotesSyncLine{.text = std::string(line), .status = settled};
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.SettledRows();
  Expect(RowNamed(rows, "pulled") != nullptr && RowNamed(rows, "typed") != nullptr &&
             RowNamed(rows, "roadmap") != nullptr,
         "once the line reads " + std::string(line) + ", the place lists once and shows the pulled note");
  const int reports_in_flight = fixture.watch_reports - reports_while_syncing;
  Expect(reports_in_flight <= 1 && listings() == 2 * (1 + static_cast<std::uint64_t>(reports_in_flight)),
         "one listing of each shown folder, and one more only for the watch report of the user's own rename that "
         "the settle's re-arm let through: " +
             std::to_string(listings()) + " listings, " + std::to_string(reports_in_flight) + " late reports");
  const std::uint64_t listed_once_settled = listings();
  (void)fixture.SettledRows();
  Expect(listings() == listed_once_settled, "and nothing more is owed");
  fixture.Service().Listings().SetShowing(false);
  fixture.Settle();
}

void TestAListingOwedWhileTheSyncWorksIsPaidWhenItEnds() {
  SettlesTheOwedListingWhenTheLineLeavesSyncing(SyncStatus::Done, "Synced");
}

void TestAListingOwedWhileTheSyncWorksIsPaidWhenItStopsOrGoesOffline() {
  SettlesTheOwedListingWhenTheLineLeavesSyncing(SyncStatus::Error, "Stopped");
  SettlesTheOwedListingWhenTheLineLeavesSyncing(SyncStatus::Idle, "Offline");
}

void TestMarksDuringAListingListOnceMoreNotOncePerMark() {
  ServiceFixture fixture;
  WriteFile(NotesFolder("") / "plan.md", "plan");
  Expect(RowNamed(fixture.SettledRows(), "plan") != nullptr && fixture.Service().Listings().WatchedFolders().empty(),
         "the place lists the root, unwatched so only the marks ask for listings");
  const CounterDelta listings(util::PerfCounterId::NotesFolderListings);
  for (int batch = 0; batch < 5; ++batch) {
    WriteFile(NotesFolder("") / ("pulled" + std::to_string(batch) + ".md"), "from the hub");
    fixture.Service().Listings().MarkStale();
    (void)fixture.Service().Rows();
  }
  const std::vector<plugin::PluginHost::SidebarItem> rows = fixture.SettledRows();
  Expect(RowNamed(rows, "pulled0") != nullptr && RowNamed(rows, "pulled4") != nullptr,
         "the place shows every note written before the last mark");
  Expect(listings() == 2, "a burst of marks during one listing lists once more, not once per mark: " +
                              std::to_string(listings()));
}

struct AttachFixture : ServiceFixture {
  std::filesystem::path note = NotesFolder("General") / "plan.md";
  std::filesystem::path attachments = NotesFolder("General") / "attachments";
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
  Expect(ReadFile(fixture.attachments / "diagram.png") == "png bytes",
         "the file is stored under its own name, beside the notes of its folder");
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
  const std::filesystem::path folder = NotesFolder("General");
  WriteFile(folder / "plan.md", "![](attachments/diagram.png) ![](attachments/shared.png)");
  WriteFile(folder / "review.md", "![](attachments/shared.png)");
  WriteFile(folder / "attachments" / "diagram.png", "a");
  WriteFile(folder / "attachments" / "shared.png", "b");
  WriteFile(folder / "attachments" / "unlinked.png", "c");
  fixture.Service().DeleteNote(folder / "plan.md");
  fixture.Settle();
  Expect(fixture.record.trashed == std::vector<std::filesystem::path>{folder / "plan.md",
                                                                      folder / "attachments" / "diagram.png"},
         "the note goes to the trash first, then the attachment no other note links");
  Expect(FilesIn(folder / "attachments") == std::vector<std::string>{"shared.png", "unlinked.png"},
         "a shared attachment and one no note links stay");
}

void TestAFailedNoteTrashTakesNoAttachment() {
  ServiceFixture fixture;
  fixture.trash_succeeds = false;
  const std::filesystem::path folder = NotesFolder("General");
  WriteFile(folder / "plan.md", "![](attachments/diagram.png)");
  WriteFile(folder / "attachments" / "diagram.png", "a");
  fixture.Service().DeleteNote(folder / "plan.md");
  fixture.Settle();
  Expect(fixture.record.trashed == std::vector<std::filesystem::path>{folder / "plan.md"},
         "after the note's trash fails no attachment is tried");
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
  void Settle() { Access::SettleFileWrites(*shell); }
  const workspace::TabEntry& ActiveTab() {
    const auto& group = Access::CurrentProjectState(*shell).focused_group();
    return group.open_tabs[group.active_tab_index];
  }
  bool HasTab(const std::filesystem::path& path) {
    const auto& tabs = Access::CurrentProjectState(*shell).focused_group().open_tabs;
    return std::ranges::any_of(tabs, [&path](const workspace::TabEntry& tab) { return tab.path == path; });
  }
};

void TestTheToastOfADeleteOffersUndoAndItActs() {
  ShellFixture fixture;
  WorkspaceShell& shell = *fixture.shell;
  const std::filesystem::path plan = NotesFolder("Work") / "plan.md";
  const std::filesystem::path sketch = NotesFolder("Work") / "attachments" / "sketch.png";
  WriteFile(plan, "the plan ![](attachments/sketch.png)\n");
  WriteFile(sketch, "png bytes");
  fixture.Notes().OpenNote(plan, workspace::KeyboardAfterOpen::MovesToTheEditor);
  fixture.Settle();
  workspace::NoteReminderService& reminders = Access::NoteReminders(shell);
  const std::int64_t due = reminders.Now() + 86'400;
  Expect(reminders.Set(plan, {.due = due}), "the note has a reminder");
  fixture.Settle();
  const std::filesystem::path reminder_file = notes::NotesRoot() / notes::ReminderFilePath("Work/plan.md");
  Expect(fixture.HasTab(plan) && std::filesystem::exists(reminder_file), "the note is open and its reminder is stored");

  fixture.Notes().DeleteNote(plan);
  fixture.Settle();
  Expect(!std::filesystem::exists(plan) && !std::filesystem::exists(sketch) && !fixture.HasTab(plan) &&
             reminders.Find(plan) == nullptr && !std::filesystem::exists(reminder_file),
         "the delete takes the note, its attachment, its tab and its reminder");
  const auto toasts = [&]() -> const std::vector<NotificationService::Notification>& {
    return Access::ActiveNotifications(shell);
  };
  Expect(toasts().size() == 1 && toasts()[0].key == workspace::kNoteDeletedNotificationKey &&
             toasts()[0].message == "Moved “plan” to the trash" && toasts()[0].actions.size() == 1 &&
             toasts()[0].actions[0].label == "Undo",
         "one toast says so and offers Undo");

  const SDL_FRect undo = Access::NotificationButtonRect(shell, 0, 0);
  Expect(undo.w > 0.0f && SendMouseDown(shell, undo.x + undo.w * 0.5f, undo.y + undo.h * 0.5f, SDL_BUTTON_LEFT),
         "a click on Undo is handled");
  fixture.Settle();
  Expect(ReadFile(plan) == "the plan ![](attachments/sketch.png)\n" && ReadFile(sketch) == "png bytes",
         "the note and its attachment are back");
  const workspace::NoteReminderService::Reminder* back = reminders.Find(plan);
  const std::optional<notes::ReminderRecord> stored = notes::ReadReminderFile(reminder_file);
  Expect(back != nullptr && back->due == due && stored.has_value() && stored->due == due,
         "with its reminder, in the table and on disk");
  Expect(toasts().size() == 1 && toasts()[0].message == "Put back “plan”" && toasts()[0].actions.empty(),
         "and the toast says so with nothing more to undo");
  Expect(!fixture.HasTab(plan), "the tab the delete closed stays closed");
}

void TestANoteOpensInTheFocusedGroup() {
  ShellFixture fixture;
  Expect(fixture.Notes().CreateNote("Work", "plan") == notes::NameRefusal::None, "the name is accepted");
  fixture.Settle();
  const std::filesystem::path note = NotesFolder("Work") / "plan.md";
  Expect(note == fixture.temp.path() / "data" / "microide" / "notes" / "Work" / "plan.md",
         "a note lives in its folder under the one notes folder");
  Expect(std::filesystem::is_regular_file(note), "the note is created");
  Expect(fixture.ActiveTab().kind == workspace::TabEntry::Kind::Editor && fixture.ActiveTab().path == note,
         "and open as the focused group's active editor tab");
  Expect(Access::CurrentProjectState(*fixture.shell).surface.focus == workspace::FocusTarget::Editor,
         "with the editor focused");
  Expect(Access::CurrentProjectState(*fixture.shell).root == fixture.root, "the project stays current");
  Expect(!std::filesystem::exists(fixture.root / "plan.md"), "nothing is written into the project");
}

void TestTheSameNotesInEveryProject() {
  ShellFixture fixture;
  WriteFile(NotesFolder("Work") / "plan.md", "x");
  const std::filesystem::path other = fixture.temp.path() / "other";
  WriteFile(other / "main.c", "int main;\n");
  Expect(Access::OpenProjectTab(*fixture.shell, other, false, false), "another project opens");
  fixture.Notes().OpenNote(NotesFolder("Work") / "plan.md", workspace::KeyboardAfterOpen::MovesToTheEditor);
  fixture.Settle();
  Expect(fixture.ActiveTab().path == NotesFolder("Work") / "plan.md",
         "the same note opens in any project, from the same file");
}

void TestANoteTabComesBackWithTheSession() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  ScopedEnvVar state_home("XDG_STATE_HOME", (temp.path() / "state").string());
  ScopedEnvVar config_home("XDG_CONFIG_HOME", (temp.path() / "config").string());
  const std::filesystem::path root = temp.path() / "project";
  WriteFile(root / "main.c", "int main;\n");
  EnsureDummySdlVideoInitialized();
  const std::filesystem::path note = NotesFolder("Work") / "plan.md";
  {
    WorkspaceShell shell;
    Expect(Access::OpenProjectTab(shell, root, true, false), "the project opens");
    (void)Access::Notes(shell).CreateNote("Work", "plan");
    Access::SettleFileWrites(shell);
    Access::SaveSessionState(shell);
  }
  WorkspaceShell restored;
  Expect(Access::OpenProjectTab(restored, root, true, false), "the project reopens");
  const auto& tabs = Access::CurrentProjectState(restored).focused_group().open_tabs;
  Expect(std::ranges::any_of(tabs, [&note](const workspace::TabEntry& tab) { return tab.path == note; }),
         "the note's tab comes back with the session");
}

void TestATabOfAnOldLayoutNoteRestoresWhereItWas() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  ScopedEnvVar state_home("XDG_STATE_HOME", (temp.path() / "state").string());
  ScopedEnvVar config_home("XDG_CONFIG_HOME", (temp.path() / "config").string());
  const std::filesystem::path root = temp.path() / "taskflow";
  WriteFile(root / "main.c", "int main;\n");
  EnsureDummySdlVideoInitialized();
  const std::string key = workspace::ProjectStateDirectoryName(root);
  const std::filesystem::path old_note = NotesFolder("") / "projects" / key / "plan.md";
  {
    WorkspaceShell shell;
    Expect(Access::OpenProjectTab(shell, root, true, false), "the project opens");
    WriteFile(old_note, "the plan\n");
    Access::OpenFile(shell, old_note);
    Expect(Access::ActiveEditor(shell).path() == old_note, "a project note of the old layout is open");
    Access::SaveSessionState(shell);
  }
  WorkspaceShell restored;
  Expect(Access::OpenProjectTab(restored, root, true, false), "the project reopens after the upgrade");
  Expect(ReadFile(old_note) == "the plan\n", "the note stays where it was");
  const auto& tabs = Access::CurrentProjectState(restored).focused_group().open_tabs;
  Expect(std::ranges::any_of(tabs, [&old_note](const workspace::TabEntry& tab) { return tab.path == old_note; }),
         "and the restored tab shows it there");
}

void TestRenameStraightAfterTypingKeepsTheText() {
  ShellFixture fixture;
  (void)fixture.Notes().CreateNote("", "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
  const std::filesystem::path roadmap = NotesFolder("") / "roadmap.md";
  Access::ActiveEditor(*fixture.shell).InsertText("typed just now");
  Expect(fixture.Notes().Rename(plan, "roadmap") == notes::NameRefusal::None, "the rename is accepted");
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

void TestRenamingAFolderWithAnOpenNote() {
  ShellFixture fixture;
  WriteFile(NotesFolder("Work") / "plan.md", "draft\n");
  fixture.Notes().OpenNote(NotesFolder("Work") / "plan.md", workspace::KeyboardAfterOpen::MovesToTheEditor);
  fixture.Settle();
  Access::ActiveEditor(*fixture.shell).InsertText("edited ");
  Expect(fixture.Notes().Rename(NotesFolder("Work"), "Job") == notes::NameRefusal::None, "the rename is accepted");
  fixture.Settle();
  const std::filesystem::path moved = NotesFolder("Job") / "plan.md";
  Expect(fixture.ActiveTab().path == moved, "the open note's tab follows its folder");
  Expect(Access::ActiveEditor(*fixture.shell).lines().front() == "edited draft", "and keeps the edits it held");
  Expect(Access::BreadcrumbLabel(*fixture.shell) == "Notes \u203a Job \u203a plan",
         "the breadcrumb reads the new folder: " + Access::BreadcrumbLabel(*fixture.shell));
  Expect(ReadFile(moved) == "edited draft\n" && !std::filesystem::exists(NotesFolder("Work")),
         "Job/plan.md holds the edits and Work is gone");
}

void TestDeletingAFolderWithNotes() {
  ShellFixture fixture;
  for (int index = 0; index < 12; ++index) {
    WriteFile(NotesFolder("Work") / ("note " + std::to_string(index) + ".md"), "x");
  }
  fixture.Notes().OpenNote(NotesFolder("Work") / "note 3.md", workspace::KeyboardAfterOpen::MovesToTheEditor);
  fixture.Settle();
  Expect(fixture.HasTab(NotesFolder("Work") / "note 3.md"), "a note of the folder is open");
  fixture.Notes().DeleteFolder(NotesFolder("Work"), false);
  fixture.Settle();
  Expect(Access::PromptSurfaceVisible(*fixture.shell) &&
             Access::PromptSurfaceMessage(*fixture.shell).find("12 notes") != std::string::npos,
         "the delete asks once, naming how many notes: " + Access::PromptSurfaceMessage(*fixture.shell));
  Expect(std::filesystem::exists(NotesFolder("Work") / "note 3.md"), "nothing moves before the answer");
  Access::ConfirmPromptSurface(*fixture.shell);
  fixture.Settle();
  Expect(!std::filesystem::exists(NotesFolder("Work")), "the folder leaves the notes");
  Expect(FilesIn(fixture.temp.path() / "data" / "Trash" / "files" / "Work").size() == 12,
         "into the desktop trash with its 12 notes");
  Expect(!fixture.HasTab(NotesFolder("Work") / "note 3.md"), "and the tabs of its notes close");
}

void TestMovingANoteKeepsItsTab() {
  ShellFixture fixture;
  const std::filesystem::path acme = NotesFolder("General") / "acme.md";
  WriteFile(acme, "client notes\n");
  std::filesystem::create_directories(NotesFolder("Work/Clients"));
  fixture.Notes().OpenNote(acme, workspace::KeyboardAfterOpen::MovesToTheEditor);
  fixture.Settle();
  Access::ActiveEditor(*fixture.shell).InsertText("more ");
  Expect(Access::ExecuteCommandLine(*fixture.shell, "notes-move Work/Clients General/acme.md"),
         "notes-move runs on the named note");
  fixture.Settle();
  const std::filesystem::path moved = NotesFolder("Work/Clients") / "acme.md";
  Expect(std::filesystem::exists(moved) && !std::filesystem::exists(acme),
         "Work/Clients/acme.md exists and General/acme.md does not");
  Expect(fixture.ActiveTab().path == moved, "the open tab follows the note");
  Expect(Access::ActiveEditor(*fixture.shell).lines().front() == "more client notes",
         "and shows the same text, unwritten edits included");
}

void TestANoteIsNotWrittenWhileItsRenameIsInFlight() {
  ShellFixture fixture;
  (void)fixture.Notes().CreateNote("", "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
  const std::filesystem::path roadmap = NotesFolder("") / "roadmap.md";
  Access::ActiveEditor(*fixture.shell).InsertText("typed just now");
  Expect(fixture.Notes().Rename(plan, "roadmap") == notes::NameRefusal::None, "the rename is accepted");
  Expect(fixture.Notes().MutationInFlight(plan), "the rename is in flight");
  const auto& group = Access::CurrentProjectState(*fixture.shell).focused_group();
  Expect(!Access::SaveTab(*fixture.shell, group.active_tab_index), "an explicit save waits for the rename");
  Access::MaybeAutosaveDirtyTabs(*fixture.shell, false);
  fixture.Settle();
  Expect(ReadFile(roadmap) == "typed just now" && !std::filesystem::exists(plan),
         "the text is written once the rename is over, under the new name alone");
  Expect(!Access::ActiveEditor(*fixture.shell).dirty(), "and nothing waits to be written");
}

void TestLeavingAProjectWhileItsNoteIsRenamedWritesTheNote() {
  ShellFixture fixture;
  (void)fixture.Notes().CreateNote("", "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
  Access::ActiveEditor(*fixture.shell).InsertText("typed just now");
  Expect(fixture.Notes().Rename(plan, "roadmap") == notes::NameRefusal::None, "the rename is accepted");
  const std::filesystem::path other = fixture.temp.path() / "other-project";
  std::filesystem::create_directories(other);
  Expect(Access::OpenProjectTab(*fixture.shell, other, false, false), "another project opens over it");
  Expect(ReadFile(NotesFolder("") / "roadmap.md") == "typed just now" && !std::filesystem::exists(plan),
         "the text left behind is written under the new name");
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

void TestTheQuickNoteChordCreatesTheRootQuickNote() {
  ShellFixture fixture;
  const std::filesystem::path quick = NotesFolder("") / "notes.md";
  Expect(PressQuickNoteChord(*fixture.shell), "Ctrl+Shift+B is handled");
  Expect(std::filesystem::is_regular_file(quick) && ReadFile(quick).empty(), "the root quick note is created empty");
  Expect(fixture.ActiveTab().path == quick, "and open");
  ExpectCaretAtTheEnd(*fixture.shell, "first use");
  Access::ActiveEditor(*fixture.shell).InsertText("todo");
  Access::MaybeAutosaveDirtyTabs(*fixture.shell, false);
  fixture.Settle();
  Expect(ReadFile(quick) == "todo", "typing goes into it");
}

void TestTheQuickNoteChordFocusesAnOpenQuickNote() {
  ShellFixture fixture;
  const std::filesystem::path quick = NotesFolder("") / "notes.md";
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
  (void)fixture.Notes().CreateNote("Work", "plan");
  fixture.Settle();
  const std::filesystem::path diagram = fixture.temp.path() / "elsewhere" / "diagram.png";
  WriteFile(diagram, "png bytes");
  const std::size_t tabs = Access::CurrentProjectState(*fixture.shell).focused_group().open_tabs.size();
  Expect(DropFileAt(*fixture.shell, diagram, CenterOf(Access::ActiveEditorPaneRect(*fixture.shell))),
         "the drop on the note's pane is handled");
  Expect(ReadFile(NotesFolder("Work") / notes::kAttachmentsFolder / "diagram.png") == "png bytes",
         "the file is copied into the attachments of the note's folder");
  Expect(Access::ActiveEditor(*fixture.shell).lines().front().find("attachments/diagram.png") != std::string::npos,
         "and a link to it is inserted into the note");
  Expect(Access::CurrentProjectState(*fixture.shell).focused_group().open_tabs.size() == tabs &&
             fixture.ActiveTab().path == NotesFolder("Work") / "plan.md",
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
  Expect(!std::filesystem::exists(NotesFolder("")), "and nothing is attached");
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
  const std::filesystem::path quick = NotesFolder("") / "notes.md";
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
  (void)fixture.Notes().CreateNote("", "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
  Expect(fixture.ActiveTab().path == plan, "the note is open");
  fixture.Notes().DeleteNote(plan);
  fixture.Settle();
  Expect(!std::filesystem::exists(plan), "the note leaves its folder");
  Expect(std::filesystem::exists(fixture.temp.path() / "data" / "Trash" / "files" / "plan.md"),
         "into the desktop trash");
  Expect(!fixture.HasTab(plan), "and its tab closes without a prompt");
}

void TypeInto(editor::TextViewport& editor, std::string_view text) {
  for (const char c : text) {
    editor.InsertText(std::string_view(&c, 1));
  }
}

void TestDeleteTrashesTheTextItsOpenTabShows() {
  ShellFixture fixture;
  (void)fixture.Notes().CreateNote("", "draft");
  fixture.Settle();
  const std::filesystem::path draft = NotesFolder("") / "draft.md";
  TypeInto(Access::ActiveEditor(*fixture.shell), "typed before the delete");
  Expect(ReadFile(draft).empty(), "the typed text is not saved yet");
  fixture.Notes().DeleteNote(draft);
  fixture.Settle();
  const std::filesystem::path trashed = fixture.temp.path() / "data" / "Trash" / "files" / "draft.md";
  Expect(!std::filesystem::exists(draft) && std::filesystem::exists(trashed), "the note goes to the trash");
  Expect(ReadFile(trashed) == "typed before the delete", "holding the text its tab showed: " + ReadFile(trashed));
  Expect(!fixture.HasTab(draft), "and its tab closes without a prompt");
}

void TestDeletingAFolderTrashesTheTextOfEveryOpenNoteUnderIt() {
  ShellFixture fixture;
  (void)fixture.Notes().CreateFolder("", "Alpha");
  fixture.Settle();
  (void)fixture.Notes().CreateFolder("Alpha", "sub");
  fixture.Settle();
  (void)fixture.Notes().CreateNote("Alpha", "draft");
  fixture.Settle();
  TypeInto(Access::ActiveEditor(*fixture.shell), "outer text");
  (void)fixture.Notes().CreateNote("Alpha/sub", "deep");
  fixture.Settle();
  TypeInto(Access::ActiveEditor(*fixture.shell), "inner text");
  (void)fixture.Notes().CreateNote("", "kept");
  fixture.Settle();
  TypeInto(Access::ActiveEditor(*fixture.shell), "outside");
  Expect(ReadFile(NotesFolder("Alpha") / "draft.md").empty() && ReadFile(NotesFolder("Alpha/sub") / "deep.md").empty(),
         "nothing typed is saved yet");
  fixture.Notes().DeleteFolder(NotesFolder("Alpha"), true);
  fixture.Settle();
  const std::filesystem::path trashed = fixture.temp.path() / "data" / "Trash" / "files" / "Alpha";
  Expect(!std::filesystem::exists(NotesFolder("Alpha")) && std::filesystem::is_directory(trashed),
         "the folder goes to the trash");
  Expect(ReadFile(trashed / "draft.md") == "outer text", "a note in it holds what its tab showed");
  Expect(ReadFile(trashed / "sub" / "deep.md") == "inner text", "and so does a note nested deeper");
  Expect(ReadFile(NotesFolder("") / "kept.md").empty(), "a note outside the folder is left to its own save");
  Expect(!fixture.HasTab(NotesFolder("Alpha") / "draft.md") && !fixture.HasTab(NotesFolder("Alpha/sub") / "deep.md"),
         "and the tabs under it close");
}

void TestAnAttachmentLinkUndoesInOneStep() {
  ShellFixture fixture;
  (void)fixture.Notes().CreateNote("", "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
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
  Expect(std::filesystem::exists(NotesFolder("") / "attachments" / "diagram.png"), "and the stored file stays");
}

void TestClosingTheNoteBeforeTheFileLandsRemovesIt() {
  ShellFixture fixture;
  (void)fixture.Notes().CreateNote("", "plan");
  fixture.Settle();
  const std::filesystem::path plan = NotesFolder("") / "plan.md";
  const std::filesystem::path source = fixture.temp.path() / "desktop" / "diagram.png";
  WriteFile(source, "png bytes");
  Expect(fixture.Notes().Attach(plan, {source}), "the open note takes the file");
  Access::CloseTab(*fixture.shell, Access::CurrentProjectState(*fixture.shell).focused_group().active_tab_index);
  fixture.Settle();
  fixture.Settle();
  Expect(!std::filesystem::exists(NotesFolder("") / "attachments" / "diagram.png"),
         "the file stored for a closed note is removed");
}

void TestDeleteKeepsAnAttachmentLinkedOnlyInUnwrittenText() {
  ShellFixture fixture;
  const std::filesystem::path folder = NotesFolder("General");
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
    (void)fixture.Notes().CreateNote("Work", "plan");
    fixture.Settle();
    SetClipboard(*fixture.shell, no_text, std::string(kPng));
    Expect(Access::ExecutePasteClipboard(*fixture.shell), "paste runs in a note");
    fixture.Settle();
    const std::filesystem::path attachments = NotesFolder("Work") / "attachments";
    const std::vector<std::string> stored = FilesIn(attachments);
    Expect(stored.size() == 1 && stored.front().starts_with("pasted-") && ReadFile(attachments / stored.front()) == kPng,
           "the clipboard's image is stored in the attachments of the note's folder");
    Expect(!stored.empty() &&
               Access::ActiveEditor(*fixture.shell).lines().front() == "![](attachments/" + stored.front() + ")",
           "and an image link is inserted at the caret");
  }
}

void TestPastingTextAndAnImageIntoANoteInsertsTheText() {
  ShellFixture fixture;
  (void)fixture.Notes().CreateNote("", "plan");
  fixture.Settle();
  SetClipboard(*fixture.shell, std::string("hello"), std::string(kPng));
  Expect(Access::ExecutePasteClipboard(*fixture.shell), "paste runs in a note");
  fixture.Settle();
  Expect(Access::ActiveEditor(*fixture.shell).lines().front() == "hello", "the text is inserted");
  Expect(!std::filesystem::exists(NotesFolder("") / "attachments"), "and nothing is attached");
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
  (void)fixture.Notes().CreateNote("", "plan");
  (void)fixture.Notes().CreateNote("General", "ideas");
  fixture.Settle();
  Expect(!WaitForFileIndexSize(*fixture.shell, 2, std::chrono::milliseconds(300)),
         "no note joins the project's file index, so Files, Quick Open and search never list it");
}

void TestANoteIsNeverBlamed() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "home";
  ScopedEnvVar data_home("XDG_DATA_HOME", (root / "data").string());
  EnsureDummySdlVideoInitialized();
  const std::filesystem::path source = root / "src" / "main.cpp";
  const std::filesystem::path note = NotesFolder("General") / "tracked.md";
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
  (void)Access::Notes(shell).CreateNote("Work", "plan");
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

std::vector<std::string> PlaceRows(WorkspaceShell& shell) { return RowLabels(Access::PluginSidebarItems(shell)); }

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

void ToggleWithEnter(WorkspaceShell& shell, std::string_view folder) {
  Access::SetPluginSidebarSelectedIndex(shell, RowIndex(shell, NotesFolderRowId(folder)));
  Expect(Access::OpenSelectedPluginSidebarItem(shell), "Enter on a folder is handled");
  Access::SettleFileWrites(shell);
}

void TestThePlaceShowsFoldersAndRootNotes() {
  ShellFixture fixture;
  WriteFile(NotesFolder("General") / "ideas.md", "y");
  WriteFile(NotesFolder("Work") / "plan.md", "x");
  WriteFile(NotesFolder("") / "notes.md", "z");
  ShowNotesPlace(*fixture.shell);
  Expect(PlaceRows(*fixture.shell) == std::vector<std::string>{"General (collapsed)", "Work (collapsed)", "notes"},
         "the folders, then the root's notes: " + Joined(PlaceRows(*fixture.shell)));
}

void TestWithNoProjectThePlaceAsksForOne() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  EnsureDummySdlVideoInitialized();
  WriteFile(NotesFolder("General") / "ideas.md", "y");
  WorkspaceShell shell;
  Access::SetWindowSize(shell, 1280, 720);
  ShowNotesPlace(shell);
  Expect(PlaceRows(shell).empty(), "no row shows");
  Expect(Access::PluginSidebarPlaceholder(shell) == std::string(kNotesNeedAProject) + ".",
         "the place says to open a project");
}

void TestEnterOnAFolderTogglesIt() {
  ShellFixture fixture;
  WriteFile(NotesFolder("General") / "ideas.md", "y");
  WriteFile(NotesFolder("Work") / "plan.md", "x");
  ShowNotesPlace(*fixture.shell);
  ToggleWithEnter(*fixture.shell, "Work");
  Expect(PlaceRows(*fixture.shell) == std::vector<std::string>{"General (collapsed)", "Work", "  plan"},
         "Enter expands the folder: " + Joined(PlaceRows(*fixture.shell)));
  ToggleWithEnter(*fixture.shell, "General");
  Expect(PlaceRows(*fixture.shell) == std::vector<std::string>{"General", "  ideas", "Work", "  plan"},
         "folders expand independently");
  ToggleWithEnter(*fixture.shell, "Work");
  Expect(PlaceRows(*fixture.shell) == std::vector<std::string>{"General", "  ideas", "Work (collapsed)"},
         "Enter again collapses it");
}

void TestExpandedFoldersArePerProjectAndComeBackWithTheSession() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  ScopedEnvVar state_home("XDG_STATE_HOME", (temp.path() / "state").string());
  ScopedEnvVar config_home("XDG_CONFIG_HOME", (temp.path() / "config").string());
  const std::filesystem::path first = temp.path() / "first";
  const std::filesystem::path second = temp.path() / "second";
  WriteFile(first / "main.c", "int main;\n");
  WriteFile(second / "main.c", "int main;\n");
  WriteFile(NotesFolder("Work") / "plan.md", "y");
  EnsureDummySdlVideoInitialized();
  {
    WorkspaceShell shell;
    Access::SetWindowSize(shell, 1280, 720);
    Expect(Access::OpenProjectTab(shell, first, true, false), "the first project opens");
    ShowNotesPlace(shell);
    ToggleWithEnter(shell, "Work");
    Expect(Access::OpenProjectTab(shell, second, true, false), "the second project opens");
    ShowNotesPlace(shell);
    Expect(PlaceRows(shell) == std::vector<std::string>{"Work (collapsed)"},
           "a folder never expanded in another project starts collapsed there");
    Access::SaveSessionState(shell);
    Expect(Access::OpenProjectTab(shell, first, true, false), "the first project reopens");
    Access::SaveSessionState(shell);
  }
  WorkspaceShell restored;
  Access::SetWindowSize(restored, 1280, 720);
  Expect(Access::OpenProjectTab(restored, first, true, false), "the first project opens in a new session");
  ShowNotesPlace(restored);
  Expect(PlaceRows(restored) == std::vector<std::string>{"Work", "  plan"},
         "Work is still expanded in the project it was expanded in: " + Joined(PlaceRows(restored)));
  Expect(Access::OpenProjectTab(restored, second, true, false), "the second project opens in a new session");
  ShowNotesPlace(restored);
  Expect(PlaceRows(restored) == std::vector<std::string>{"Work (collapsed)"}, "and still collapsed in the other");
}

}

void RegisterNotesServiceTests(std::vector<TestCase>& tests) {
  const std::pair<const char*, void (*)()> cases[] = {
      {"NotesService/ListingRunsOnTheWriteQueueNotTheCallingThread", TestListingRunsOnTheWriteQueueNotTheCallingThread},
      {"NotesService/NothingIsReadBeforeTheListingIsWanted", TestNothingIsReadBeforeTheListingIsWanted},
      {"NotesService/FoldersAndRootNotes", TestFoldersAndRootNotes},
      {"NotesService/ACollapsedFolderIsNeverRead", TestACollapsedFolderIsNeverRead},
      {"NotesService/WhatAFolderHides", TestWhatAFolderHides},
      {"NotesService/EditingANoteMovesItUp", TestEditingANoteMovesItUp},
      {"NotesService/NoNotesAtAllSaysSo", TestNoNotesAtAllSaysSo},
      {"NotesService/CreateRefusesBadNamesAndOpensANewNote", TestCreateRefusesBadNamesAndOpensANewNote},
      {"NotesService/CreatingANoteThatAppearedMeanwhileSaysSo", TestCreatingANoteThatAppearedMeanwhileSaysSo},
      {"NotesService/AFolderInsideAFolder", TestAFolderInsideAFolder},
      {"NotesService/QuickNoteCreatesOnceAndOpensEveryTime", TestQuickNoteCreatesOnceAndOpensEveryTime},
      {"NotesService/RenameHoldsTheNoteUntilTheFileMoved", TestRenameHoldsTheNoteUntilTheFileMoved},
      {"NotesService/RenamingAFolderCarriesItsNotesAndItsExpansion",
       TestRenamingAFolderCarriesItsNotesAndItsExpansion},
      {"NotesService/AFolderRenamedWhileItIsListedAgainIsStillListed",
       TestAFolderRenamedWhileItIsListedAgainIsStillListed},
      {"NotesService/DeleteClosesTheTabsOnlyAfterTheTrashSucceeds", TestDeleteClosesTheTabsOnlyAfterTheTrashSucceeds},
      {"NotesService/ADeletedNoteOffersUndoWhichPutsItBack", TestADeletedNoteOffersUndoWhichPutsItBack},
      {"NotesShell/TheToastOfADeleteOffersUndoAndItActs", TestTheToastOfADeleteOffersUndoAndItActs},
      {"NotesService/UndoIsRefusedWhenTheNameIsTakenOrTheTrashWasEmptied",
       TestUndoIsRefusedWhenTheNameIsTakenOrTheTrashWasEmptied},
      {"NotesService/TheNextDeleteEndsTheOfferOfTheOneBefore", TestTheNextDeleteEndsTheOfferOfTheOneBefore},
      {"NotesService/ADeletedFolderOffersUndoWhichPutsEverythingBack",
       TestADeletedFolderOffersUndoWhichPutsEverythingBack},
      {"NotesService/AFailedTrashKeepsTheNoteAndSaysWhy", TestAFailedTrashKeepsTheNoteAndSaysWhy},
      {"NotesService/DeletingAFolderWithNotesAsksOnce", TestDeletingAFolderWithNotesAsksOnce},
      {"NotesService/DeleteWritesTheOpenTabsTextBeforeTheTrash", TestDeleteWritesTheOpenTabsTextBeforeTheTrash},
      {"NotesService/ANoteWhoseTextCannotBeWrittenIsNotTrashed", TestANoteWhoseTextCannotBeWrittenIsNotTrashed},
      {"NotesService/AFolderWithAnUnwritableOpenNoteIsNotTrashed", TestAFolderWithAnUnwritableOpenNoteIsNotTrashed},
      {"NotesService/ARestoreLeavesANoteThatChangedMeanwhileAlone",
       TestARestoreLeavesANoteThatChangedMeanwhileAlone},
      {"NotesService/DeletingAnEmptyFolderActsAtOnce", TestDeletingAnEmptyFolderActsAtOnce},
      {"NotesService/MovingANoteKeepsItsTextAndItsAttachment", TestMovingANoteKeepsItsTextAndItsAttachment},
      {"NotesService/AMoveOntoATakenNameIsRefused", TestAMoveOntoATakenNameIsRefused},
      {"NotesService/AFolderMovesButNeverIntoItself", TestAFolderMovesButNeverIntoItself},
      {"NotesService/TheMovePickOffersEveryOtherFolder", TestTheMovePickOffersEveryOtherFolder},
      {"NotesService/WithNoProjectNothingTouchesAFile", TestWithNoProjectNothingTouchesAFile},
      {"NotesService/OnlyThePlaceListsTheNotesFolders", TestOnlyThePlaceListsTheNotesFolders},
      {"NotesService/AListingOwedWhileTheSyncWorksIsPaidWhenItEnds", TestAListingOwedWhileTheSyncWorksIsPaidWhenItEnds},
      {"NotesService/AListingOwedWhileTheSyncWorksIsPaidWhenItStopsOrGoesOffline",
       TestAListingOwedWhileTheSyncWorksIsPaidWhenItStopsOrGoesOffline},
      {"NotesService/MarksDuringAListingListOnceMoreNotOncePerMark", TestMarksDuringAListingListOnceMoreNotOncePerMark},
      {"NotesService/ARenamedOrMovedNoteKeepsItsHistory", TestARenamedOrMovedNoteKeepsItsHistory},
      {"NotesService/AKeptVersionRestoresAsACopyOrReplacesTheNoteKeepingItsText",
       TestAKeptVersionRestoresAsACopyOrReplacesTheNoteKeepingItsText},
      {"NotesService/TheFinderFindsWhatTheFilterFindsInItsOrder", TestTheFinderFindsWhatTheFilterFindsInItsOrder},
      {"NotesService/AnEmptyFinderQueryListsTheMostRecentNotes", TestAnEmptyFinderQueryListsTheMostRecentNotes},
      {"NotesService/TheFinderAndTheFilterNeverMoveEachOther", TestTheFinderAndTheFilterNeverMoveEachOther},
      {"NotesService/FoldersOfTheOldLayoutAreListedAsTheyAre", TestFoldersOfTheOldLayoutAreListedAsTheyAre},
      {"NotesFilter/TheFilterMatchesNamesInEveryFolderIgnoringCase",
       TestTheFilterMatchesNamesInEveryFolderIgnoringCase},
      {"NotesFilter/ANameMatchInACollapsedFolder", TestANameMatchInACollapsedFolder},
      {"NotesFilter/AContentMatchListsTheNoteWithItsLine", TestAContentMatchListsTheNoteWithItsLine},
      {"NotesFilter/ANameMatchShowsItsLineWhenTheTextMatchesToo", TestANameMatchShowsItsLineWhenTheTextMatchesToo},
      {"NotesFilter/UnwrittenTextIsSearched", TestUnwrittenTextIsSearched},
      {"NotesFilter/AStaleSearchNeverReplacesANewerOne", TestAStaleSearchNeverReplacesANewerOne},
      {"NotesFilter/NoMatchWaitsForTheScan", TestNoMatchWaitsForTheScan},
      {"NotesFilter/ANewListingIsSearchedAgain", TestANewListingIsSearchedAgain},
      {"NotesAttach/AttachStoresTheFileThenLinksIt", TestAttachStoresTheFileThenLinksIt},
      {"NotesAttach/AttachingAClashingNameKeepsBoth", TestAttachingAClashingNameKeepsBoth},
      {"NotesAttach/AttachingToANoteClosedMeanwhileStoresNothing", TestAttachingToANoteClosedMeanwhileStoresNothing},
      {"NotesAttach/AttachingToANoteThatIsNotOpenIsRefused", TestAttachingToANoteThatIsNotOpenIsRefused},
      {"NotesAttach/AFailedCopyLinksNothingAndSaysWhy", TestAFailedCopyLinksNothingAndSaysWhy},
      {"NotesAttach/APastedImageIsNamedForTheMoment", TestAPastedImageIsNamedForTheMoment},
      {"NotesDelete/DeleteTrashesTheAttachmentsOnlyItLinks", TestDeleteTrashesTheAttachmentsOnlyItLinks},
      {"NotesDelete/AFailedNoteTrashTakesNoAttachment", TestAFailedNoteTrashTakesNoAttachment},
      {"NotesShell/ANoteOpensInTheFocusedGroup", TestANoteOpensInTheFocusedGroup},
      {"NotesShell/TheSameNotesInEveryProject", TestTheSameNotesInEveryProject},
      {"NotesShell/ANoteTabComesBackWithTheSession", TestANoteTabComesBackWithTheSession},
      {"NotesShell/ATabOfAnOldLayoutNoteRestoresWhereItWas", TestATabOfAnOldLayoutNoteRestoresWhereItWas},
      {"NotesShell/RenameStraightAfterTypingKeepsTheText", TestRenameStraightAfterTypingKeepsTheText},
      {"NotesShell/RenamingAFolderWithAnOpenNote", TestRenamingAFolderWithAnOpenNote},
      {"NotesShell/DeletingAFolderWithNotes", TestDeletingAFolderWithNotes},
      {"NotesShell/MovingANoteKeepsItsTab", TestMovingANoteKeepsItsTab},
      {"NotesShell/ANoteIsNotWrittenWhileItsRenameIsInFlight", TestANoteIsNotWrittenWhileItsRenameIsInFlight},
      {"NotesShell/LeavingAProjectWhileItsNoteIsRenamedWritesTheNote",
       TestLeavingAProjectWhileItsNoteIsRenamedWritesTheNote},
      {"NotesShell/TheQuickNoteChordCreatesTheRootQuickNote", TestTheQuickNoteChordCreatesTheRootQuickNote},
      {"NotesShell/TheQuickNoteChordFocusesAnOpenQuickNote", TestTheQuickNoteChordFocusesAnOpenQuickNote},
      {"NotesShell/TheQuickNoteChordReachesPastATerminal", TestTheQuickNoteChordReachesPastATerminal},
      {"NotesShell/QuickNoteNeedsAProject", TestQuickNoteNeedsAProject},
      {"NotesShell/AFileDroppedOnANoteIsAttachedAndLinked", TestAFileDroppedOnANoteIsAttachedAndLinked},
      {"NotesShell/AFileDroppedOnASourceFileOpensIt", TestAFileDroppedOnASourceFileOpensIt},
      {"NotesShell/DeleteMovesTheNoteToTheTrashAndClosesItsTab", TestDeleteMovesTheNoteToTheTrashAndClosesItsTab},
      {"NotesShell/DeleteTrashesTheTextItsOpenTabShows", TestDeleteTrashesTheTextItsOpenTabShows},
      {"NotesShell/DeletingAFolderTrashesTheTextOfEveryOpenNoteUnderIt",
       TestDeletingAFolderTrashesTheTextOfEveryOpenNoteUnderIt},
      {"NotesShell/ANoteStaysOutOfTheProjectsFiles", TestANoteStaysOutOfTheProjectsFiles},
      {"NotesShell/PastingOnlyAnImageIntoANoteAttachesIt", TestPastingOnlyAnImageIntoANoteAttachesIt},
      {"NotesShell/PastingTextAndAnImageIntoANoteInsertsTheText", TestPastingTextAndAnImageIntoANoteInsertsTheText},
      {"NotesShell/PastingAnImageIntoAProjectFileDoesNothing", TestPastingAnImageIntoAProjectFileDoesNothing},
      {"NotesShell/AnAttachmentLinkUndoesInOneStep", TestAnAttachmentLinkUndoesInOneStep},
      {"NotesShell/ClosingTheNoteBeforeTheFileLandsRemovesIt", TestClosingTheNoteBeforeTheFileLandsRemovesIt},
      {"NotesShell/DeleteKeepsAnAttachmentLinkedOnlyInUnwrittenText",
       TestDeleteKeepsAnAttachmentLinkedOnlyInUnwrittenText},
      {"NotesShell/ANoteIsNeverBlamed", TestANoteIsNeverBlamed},
      {"NotesShell/ANoteGetsNoLanguageServer", TestANoteGetsNoLanguageServer},
      {"NotesPlace/ThePlaceShowsFoldersAndRootNotes", TestThePlaceShowsFoldersAndRootNotes},
      {"NotesPlace/WithNoProjectThePlaceAsksForOne", TestWithNoProjectThePlaceAsksForOne},
      {"NotesPlace/EnterOnAFolderTogglesIt", TestEnterOnAFolderTogglesIt},
      {"NotesPlace/ExpandedFoldersArePerProjectAndComeBackWithTheSession",
       TestExpandedFoldersArePerProjectAndComeBackWithTheSession},
  };
  for (const auto& [name, run] : cases) {
    AddTest(tests, name, run);
  }
}

}
