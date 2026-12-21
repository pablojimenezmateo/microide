#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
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
#include "workspace/CompareInput.h"
#include "workspace/persistence/NotesLayoutMigration.h"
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
    std::function<NotesLayoutMigration::Result(const std::filesystem::path& notes_root)> migrate_legacy_layout;
  };
  [[nodiscard]] static Io LocalIo();

  struct OpenNoteSnapshot {
    std::filesystem::path path;
    std::function<std::string()> serialize;
  };

  struct UnsavedNoteWrite {
    std::filesystem::path path;
    std::function<bool(std::error_code* error)> write;
    std::function<void()> land;
  };

  struct SyncLine {
    std::string text;
    plugin::PluginHost::SidebarItem::Status status = plugin::PluginHost::SidebarItem::Status::None;
  };

  struct ReminderMark {
    plugin::PluginHost::SidebarItem::Mark mark = plugin::PluginHost::SidebarItem::Mark::None;
    std::string label;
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
    std::function<void(const std::filesystem::path& path)> close_deleted;
    std::function<void(const std::filesystem::path& note,
                       std::span<const std::pair<std::string, std::string>> renamed_attachments)>
        rewrite_links;
    std::function<void(NotificationService::Request request)> notify;
    std::function<void(std::string_view select_row)> listing_changed;
    std::function<std::optional<ReminderMark>(const std::filesystem::path& note)> reminder_mark;
    std::function<void(const std::vector<project::notes::LegacyFolderMove>& moves)> legacy_layout_moved;
    std::function<void(const std::filesystem::path& path)> sync_wrote;
    std::function<void(std::vector<project::FileWriteGate::TreeOp> ops)> sync_tree_ops;
    std::function<std::optional<SyncLine>()> sync_line;
    std::function<void()> sync_now;
    std::function<void()> sync_rescan;
    std::function<void(std::vector<std::filesystem::path> paths)> sync_expect;
    std::function<void(std::vector<std::filesystem::path> paths)> sync_settle;
  };

  static constexpr std::string_view kRootEmptyRowId = "notes:empty";
  static constexpr std::string_view kSyncRowId = "notes:sync";
  static constexpr std::string_view kFolderRowIdPrefix = "notes-folder:";
  static constexpr std::string_view kRootFolderArgument = "/";

  struct Services {
    PromptSurfaceService& prompt_surfaces;
  };

  NotesService(project::FileWriteService& writes, project::FileReadService& reads, Services services,
               Operations operations, Io io = LocalIo());

  ~NotesService();
  NotesService(const NotesService&) = delete;
  NotesService& operator=(const NotesService&) = delete;

  struct Target {
    TreeContextTargetKind kind = TreeContextTargetKind::None;
    std::filesystem::path path;
    bool empty_row = false;
  };
  [[nodiscard]] static std::optional<TreeContextTargetKind> TargetKindOf(const plugin::PluginHost::SidebarItem& row);
  [[nodiscard]] static std::string NoMatchSentence(std::string_view filter);
  [[nodiscard]] static Target TargetOf(const SidebarState& sidebar, const TreeContextMenuState& menu);
  [[nodiscard]] static std::string DescribeRefusal(NameRefusal refusal, std::string_view name, bool folder);
  [[nodiscard]] static std::string FolderRowId(std::string_view folder);
  [[nodiscard]] static std::optional<NotificationService::Request> LegacyLayoutNotice(
      const NotesLayoutMigration::Result& result);

  struct NoteLabel {
    std::vector<std::string> folders;
    std::string name;
    [[nodiscard]] std::string_view Place() const;
  };
  [[nodiscard]] static std::optional<NoteLabel> LabelOf(const std::filesystem::path& note);
  [[nodiscard]] static std::string FolderDisplay(std::string_view folder);

  [[nodiscard]] static const std::filesystem::path& Root();
  [[nodiscard]] static std::string FolderForNew(const Target& target);
  [[nodiscard]] static bool MovableTarget(const Target& target);
  [[nodiscard]] static std::optional<std::string> FolderOfPath(const std::filesystem::path& folder_path);

  void EnsureListing();
  void MarkListingStale();
  void SetShowing(bool showing);
  void WindowFocusGained();
  [[nodiscard]] bool WatchesNatively() const { return watches_natively_; }
  [[nodiscard]] std::vector<std::filesystem::path> WatchedFolders() const;
  [[nodiscard]] const FolderListing* Listing(std::string_view folder) const;
  [[nodiscard]] bool Expanded(std::string_view folder) const;
  void Expand(std::string_view folder);
  bool RevealNote(const std::filesystem::path& note);

  NameRefusal CreateNote(std::string_view folder, std::string_view name);
  NameRefusal CreateFolder(std::string_view parent, std::string_view name);
  [[nodiscard]] static std::string NamePromptDetail(PromptSurfaceState::Action action,
                                                   const std::filesystem::path& path);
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

  struct VersionPick {
    std::filesystem::path version;
    std::string label;
  };
  struct VersionTexts {
    CompareInput replaced;
    CompareInput current;
  };
  void ListHistory(const std::filesystem::path& note, std::function<void(std::vector<VersionPick>)> deliver);
  [[nodiscard]] static std::optional<std::filesystem::path> VersionNote(const std::filesystem::path& version);
  void ReadVersion(const std::filesystem::path& version, std::function<void(std::optional<VersionTexts>)> deliver);

  void SetFilter(std::string query);
  [[nodiscard]] const std::string& Filter() const { return filter_.query; }
  struct NoteMatch {
    std::filesystem::path path;
    std::string name;
    std::string place;
    std::string line;
  };
  void FindNotes(std::string query, std::function<void(std::vector<NoteMatch>)> deliver);
  [[nodiscard]] std::vector<plugin::PluginHost::SidebarItem> Rows();
  bool ActivateRow(const plugin::PluginHost::SidebarItem& row, KeyboardAfterOpen keyboard);
  bool ToggleRow(const plugin::PluginHost::SidebarItem& row);

 private:
  struct FolderState {
    FolderListing listing;
    std::uint64_t generation = 0;
    bool loaded = false;
    bool stale = false;
    bool loading = false;
  };
  struct Match {
    std::string folder;
    std::string name;
    std::filesystem::file_time_type modified;
    std::optional<std::string> line;
  };
  struct NoteSearch {
    std::string query;
    std::shared_ptr<std::atomic<std::uint64_t>> current = std::make_shared<std::atomic<std::uint64_t>>(0);
    bool complete = true;
    bool recent = false;
    std::vector<Match> results;
  };
  struct TreeEntry {
    bool folder = false;
    std::string path;
    const Match* match = nullptr;
    int depth = 0;
  };
  struct SearchInputs;

  [[nodiscard]] bool HasProject() const;
  [[nodiscard]] NotesTreeState* TreeState() const;
  void Load(const std::string& folder);
  void MigrateLegacyLayoutIfListed(const FolderListing& root_listing);
  void FinishLegacyLayout(const NotesLayoutMigration::Result& result);
  void ArmWatch();
  void ArmWatchIfChanged();
  [[nodiscard]] std::vector<std::filesystem::path> FoldersToWatch() const;
  void Rescan();
  void Dispatch(std::function<std::function<void()>()> job);
  bool RefuseWithoutAProject();
  void Changed(std::string_view select_row = {});
  void Notify(NotificationService::Tone tone, std::string message);
  void SyncWrote(const std::filesystem::path& path) const;
  void SyncTreeOps(std::vector<project::FileWriteGate::TreeOp> ops) const;
  void SyncMovedNote(const project::notes::NoteMove& moved) const;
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
  void RecordCreatedNote(const std::string& folder, std::string name);
  void RecordCreatedFolder(const std::string& parent, std::string name);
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

  void StartSearch(NoteSearch& search);
  [[nodiscard]] static std::vector<Match> RunSearch(const SearchInputs& inputs);
  void ApplySearch(NoteSearch& search, std::vector<Match> results);
  void RestartSearches();
  [[nodiscard]] std::vector<Match> ProvisionalMatches() const;
  [[nodiscard]] std::set<std::string, std::less<>> ListedFolders() const;
  [[nodiscard]] static std::vector<TreeEntry> OrderAsTree(const std::vector<Match>& matches,
                                                          const std::set<std::string, std::less<>>& kept_folders);
  [[nodiscard]] std::vector<NoteMatch> FoundNotes() const;
  void DeliverFoundNotes();
  void AppendFolderRows(std::vector<plugin::PluginHost::SidebarItem>& rows, const std::string& folder,
                        int depth) const;
  [[nodiscard]] plugin::PluginHost::SidebarItem FolderRow(const std::string& folder, int depth,
                                                          bool collapsed) const;
  [[nodiscard]] plugin::PluginHost::SidebarItem NoteRow(const std::string& folder, const std::string& name,
                                                        const std::string* line, int depth) const;
  void AppendFilteredRows(std::vector<plugin::PluginHost::SidebarItem>& rows);

  struct StoredAttachment {
    std::string name;
    project::notes::AttachmentOrigin origin;
  };
  using StoreJob = std::function<std::vector<StoredAttachment>(const std::filesystem::path& attachments,
                                                               std::vector<std::string>& failures)>;
  bool DispatchAttach(const std::filesystem::path& note, StoreJob store);

  struct Watch;

  project::FileWriteService& writes_;
  project::FileReadService& reads_;
  Services services_;
  Operations operations_;
  Io io_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::map<std::string, FolderState, std::less<>> folders_;
  std::uint64_t listing_generation_ = 0;
  std::vector<std::filesystem::path> in_flight_;
  NoteSearch filter_;
  NoteSearch finder_;
  std::set<std::string, std::less<>> filter_listed_folders_;
  std::function<void(std::vector<NoteMatch>)> finder_deliver_;
  std::vector<std::filesystem::path> armed_folders_;
  bool showing_ = false;
  bool legacy_layout_checked_ = false;
  bool watches_natively_ = false;
  std::shared_ptr<Watch> watch_;
};

}
