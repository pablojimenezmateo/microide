#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "platform/Trash.h"
#include "plugin/PluginHost.h"
#include "project/FileReadService.h"
#include "project/FileWriteGate.h"
#include "project/FileWriteService.h"
#include "project/NotesLibrary.h"
#include "workspace/notes/NotesFolderListings.h"
#include "workspace/notes/NotesPlaceRows.h"
#include "workspace/notes/NotesPlaceTargets.h"
#include "workspace/notes/NotesPlaceText.h"
#include "workspace/notes/NotesSearch.h"
#include "workspace/notes/NotesSyncRows.h"
#include "workspace/notes/NoteDeleteUndo.h"
#include "workspace/notes/NoteVersions.h"
#include "workspace/services/NotificationService.h"
#include "workspace/state/WorkspaceMenuState.h"
#include "workspace/state/WorkspacePromptState.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

class PromptSurfaceService;

class NotesService {
 public:
  using NoteEntry = project::notes::NoteEntry;
  using FolderListing = project::notes::FolderListing;
  using NameRefusal = project::notes::NameRefusal;

  struct Io {
    std::function<FolderListing(const std::filesystem::path& folder_path)> list_folder;
    std::function<bool(const std::filesystem::path& note, std::error_code* error)> create_note;
    std::function<bool(const std::filesystem::path& folder_path, std::error_code* error)> create_folder;
    std::function<bool(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code* error)>
        rename_entry;
    std::function<project::notes::NoteMoveResult(const std::filesystem::path& note,
                                                 const std::filesystem::path& destination_folder,
                                                 std::span<const project::notes::OpenNoteText> open_notes)>
        move_note;
    std::function<platform::TrashOperationResult(const std::filesystem::path& path)> move_to_trash;
    std::function<std::optional<std::string>(const std::filesystem::path& attachments_folder,
                                             const std::filesystem::path& source, std::string_view desired_name,
                                             std::error_code* error)>
        store_file;
    std::function<std::optional<std::string>(const std::filesystem::path& attachments_folder,
                                             std::span<const std::byte> bytes, std::string_view desired_name,
                                             std::error_code* error)>
        store_bytes;
    std::function<void(const std::filesystem::path& stored)> discard_attachment;
    std::function<std::vector<std::string>(const std::filesystem::path& folder_path,
                                           const std::filesystem::path& deleted_note,
                                           std::span<const project::notes::OpenNoteText> open_notes)>
        orphaned_attachments;
    std::function<std::vector<project::notes::TreeNote>(const std::filesystem::path& notes_root,
                                                        const std::function<bool()>& stop)>
        list_note_tree;
    std::function<std::vector<std::string>(const std::filesystem::path& notes_root)> list_folder_tree;
    std::function<bool(const std::filesystem::path& note, std::string& text)> read_note;
  };
  [[nodiscard]] static Io LocalIo();

  struct UnsavedNoteWrite {
    std::filesystem::path path;
    std::function<bool(std::error_code* error)> write;
    std::function<void()> land;
  };

  struct Operations {
    std::function<const std::filesystem::path&()> project_root;
    std::function<NotesTreeState&()> tree;
    std::function<const void*(const std::filesystem::path& note)> open_note_document;
    std::function<bool(const void* document, const std::filesystem::path& folder_path, std::string_view text)>
        insert_into_note;
    std::function<std::vector<OpenNoteSnapshot>(const std::function<bool(const std::filesystem::path& note)>& wanted)>
        open_note_texts;
    std::function<std::vector<UnsavedNoteWrite>(
        const std::function<bool(const std::filesystem::path& note)>& wanted)>
        unsaved_note_writes;
    std::function<void(const std::filesystem::path& note, KeyboardAfterOpen keyboard)> open_note;
    std::function<void(const std::filesystem::path& note)> place_caret_at_end;
    std::function<void(const std::filesystem::path& from, const std::filesystem::path& to)> follow_rename;
    std::function<std::vector<project::notes::ReminderFile>(const std::filesystem::path& path)> close_deleted;
    std::function<void(std::vector<project::notes::ReminderFile> reminders)> restore_reminders;
    std::function<void(const std::filesystem::path& note,
                       std::span<const std::pair<std::string, std::string>> renamed_attachments)>
        rewrite_links;
    std::function<void(NotificationService::Request request)> notify;
    std::function<void(std::string_view select_row)> listing_changed;
    NoteReminderMarkOf reminder_mark;
    std::function<void(const std::filesystem::path& note)> reload_note;
    std::function<project::FileWriteGate&()> write_gate;
    std::function<void(const std::filesystem::path& path)> sync_wrote;
    std::function<void(std::vector<project::FileWriteGate::TreeOp> ops)> sync_tree_ops;
    NotesSyncRows::Operations sync_rows;
    std::function<void()> sync_rescan;
    std::function<void(std::vector<std::filesystem::path> paths)> sync_expect;
    std::function<void(std::vector<std::filesystem::path> paths)> sync_settle;
  };

  static constexpr std::string_view kRootFolderArgument = "/";

  struct Services {
    PromptSurfaceService& prompt_surfaces;
  };

  NotesService(project::FileWriteService& writes, project::FileReadService& reads, Services services,
               Operations operations, Io io = LocalIo());

  NotesService(const NotesService&) = delete;
  NotesService& operator=(const NotesService&) = delete;

  [[nodiscard]] static const std::filesystem::path& Root();
  [[nodiscard]] static std::optional<std::string> FolderOfPath(const std::filesystem::path& folder_path);

  [[nodiscard]] NotesFolderListings& Listings() { return listings_; }
  [[nodiscard]] const NotesFolderListings& Listings() const { return listings_; }
  [[nodiscard]] NotesSearch& Search() { return search_; }
  [[nodiscard]] const NotesSearch& Search() const { return search_; }
  [[nodiscard]] NotesSyncRows& SyncRows() { return sync_rows_; }
  [[nodiscard]] NoteVersions& Versions() { return versions_; }
  [[nodiscard]] NoteDeleteUndo& DeleteUndo() { return delete_undo_; }
  [[nodiscard]] bool Expanded(std::string_view folder) const;
  void Expand(std::string_view folder);
  bool RevealNote(const std::filesystem::path& note);

  NameRefusal CreateNote(std::string_view folder, std::string_view name);
  NameRefusal CreateFolder(std::string_view parent, std::string_view name);
  [[nodiscard]] std::string CommitNamePrompt(PromptSurfaceState::Action action, const std::filesystem::path& path,
                                             std::string_view name);
  void OpenNote(const std::filesystem::path& note, KeyboardAfterOpen keyboard);
  void OpenQuickNote();
  NameRefusal Rename(const std::filesystem::path& path, std::string_view new_name);
  void DeleteNote(const std::filesystem::path& note);
  void DeleteFolder(const std::filesystem::path& folder_path, bool confirmed);
  void Move(const std::filesystem::path& path, std::string_view destination_folder);
  bool Attach(const std::filesystem::path& note, std::vector<std::filesystem::path> sources);
  bool AttachPasted(const std::filesystem::path& note, std::string png);
  [[nodiscard]] bool MutationInFlight(const std::filesystem::path& note) const;

  struct FolderPick {
    std::string folder;
    std::string label;
  };
  void ListMoveDestinations(const std::filesystem::path& moving,
                            std::function<void(std::vector<FolderPick>)> deliver);


  [[nodiscard]] std::vector<plugin::PluginHost::SidebarItem> Rows();
  bool ActivateRow(const plugin::PluginHost::SidebarItem& row, KeyboardAfterOpen keyboard);
  bool ToggleRow(const plugin::PluginHost::SidebarItem& row);

 private:
  [[nodiscard]] bool HasProject() const;
  [[nodiscard]] NotesTreeState* TreeState() const;
  void Dispatch(std::function<std::function<void()>()> job);
  bool RefuseWithoutAProject();
  void Changed(std::string_view select_row = {});
  void Notify(NotificationService::Tone tone, std::string message);
  void SyncWrote(const std::filesystem::path& path) const;
  void ShowCreatedNote(const std::filesystem::path& note, const std::string& folder);
  void SyncTreeOps(std::vector<project::FileWriteGate::TreeOp> ops) const;
  void SyncChanges(project::notes::SyncedChanges changes) const;
  [[nodiscard]] std::vector<project::notes::ReminderFile> CloseDeleted(const std::filesystem::path& path) const;
  void ExpectSync(std::vector<std::filesystem::path> paths) const;

  class SyncSettle {
   public:
    SyncSettle(const NotesService& service, std::vector<std::filesystem::path> paths);
    SyncSettle(const SyncSettle&) = delete;
    SyncSettle& operator=(const SyncSettle&) = delete;
    ~SyncSettle();

   private:
    const NotesService& service_;
    std::vector<std::filesystem::path> paths_;
  };
  void ForgetFolderListings(std::string_view folder);
  void ReplaceFolderPrefix(std::string_view from, std::string_view to);
  [[nodiscard]] NameRefusal ValidateIn(std::string_view folder, std::string_view name, bool for_folder,
                                       std::string_view except) const;
  void FinishRename(const std::filesystem::path& from, const std::filesystem::path& to, bool folder);
  void MoveNote(const std::filesystem::path& note, std::string destination);
  void MoveFolder(const std::filesystem::path& folder_path, std::string destination);
  void TrashFolder(const std::filesystem::path& folder_path);
  [[nodiscard]] std::vector<OpenNoteSnapshot> OpenNotesUnder(const std::filesystem::path& folder_path) const;
  [[nodiscard]] std::vector<UnsavedNoteWrite> UnsavedWritesWithin(const std::filesystem::path& path) const;
  [[nodiscard]] static std::optional<std::string> WriteUnsaved(std::vector<UnsavedNoteWrite>& writes);
  static void Land(std::vector<UnsavedNoteWrite>& writes);

  struct StoredAttachment {
    std::string name;
    project::notes::AttachmentOrigin origin;
  };
  using StoreJob = std::function<std::vector<StoredAttachment>(const std::filesystem::path& attachments,
                                                               std::vector<std::string>& failures)>;
  bool DispatchAttach(const std::filesystem::path& note, StoreJob store);

  project::FileWriteService& writes_;
  project::FileReadService& reads_;
  Services services_;
  Operations operations_;
  Io io_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::vector<std::filesystem::path> in_flight_;
  NotesSyncRows sync_rows_;
  NotesFolderListings listings_;
  NotesSearch search_;
  NoteVersions versions_;
  NoteDeleteUndo delete_undo_;
};

}
