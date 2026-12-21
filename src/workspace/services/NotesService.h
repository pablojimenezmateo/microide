#pragma once

#include <atomic>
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
#include <map>
#include <vector>

#include "platform/Trash.h"
#include "plugin/PluginHost.h"
#include "project/FileReadService.h"
#include "project/FileWriteService.h"
#include "project/NotesLibrary.h"
#include "workspace/services/NotificationService.h"
#include "workspace/state/WorkspaceMenuState.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

class NotesService {
 public:
  using Scope = project::notes::Scope;
  using NoteEntry = project::notes::NoteEntry;
  using NameRefusal = project::notes::NameRefusal;

  struct Io {
    std::function<std::vector<NoteEntry>(const std::filesystem::path& scope_folder)> list_scope;
    std::function<bool(const std::filesystem::path& note, std::error_code* error)> create_note;
    std::function<bool(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code* error)>
        rename_note;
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
    std::function<std::vector<std::string>(const std::filesystem::path& scope_folder,
                                           const std::filesystem::path& deleted_note,
                                           std::span<const project::notes::OpenNoteText> open_notes)>
        orphaned_attachments;
    std::function<std::vector<std::string>(const std::filesystem::path& projects_folder)> list_project_keys;
    std::function<bool(const std::filesystem::path& note, std::string& text)> read_note;
  };
  [[nodiscard]] static Io LocalIo();

  struct OpenNoteSnapshot {
    std::filesystem::path path;
    std::function<std::string()> serialize;
  };

  struct ReminderMark {
    plugin::PluginHost::SidebarItem::Mark mark = plugin::PluginHost::SidebarItem::Mark::None;
    std::string label;
  };

  struct Operations {
    std::function<std::filesystem::path()> project_root;
    std::function<std::string()> project_label;
    std::function<NotesSectionsState&()> sections;
    std::function<const void*(const std::filesystem::path& note)> open_note_document;
    std::function<bool(const void* document, const std::filesystem::path& scope_folder, std::string_view text)>
        insert_into_note;
    std::function<std::vector<OpenNoteSnapshot>(const std::function<bool(const std::filesystem::path& note)>& wanted)>
        open_note_texts;
    std::function<std::string(std::string_view project_key)> recent_project_label;
    std::function<void(const std::filesystem::path& note, KeyboardAfterOpen keyboard)> open_note;
    std::function<void(const std::filesystem::path& note)> place_caret_at_end;
    std::function<void(const std::filesystem::path& from, const std::filesystem::path& to)> follow_rename;
    std::function<void(const std::filesystem::path& note)> close_deleted_note;
    std::function<void(NotificationService::Request request)> notify;
    std::function<void(std::string_view select_row)> listing_changed;
    std::function<std::optional<ReminderMark>(const std::filesystem::path& note)> reminder_mark;
  };

  static constexpr std::string_view kProjectSectionId = "notes:project";
  static constexpr std::string_view kGeneralSectionId = "notes:general";
  static constexpr std::string_view kOtherProjectsSectionId = "notes:others";

  NotesService(project::FileWriteService& writes, project::FileReadService& reads, Operations operations,
               Io io = LocalIo());

  ~NotesService();
  NotesService(const NotesService&) = delete;
  NotesService& operator=(const NotesService&) = delete;

  struct Target {
    TreeContextTargetKind kind = TreeContextTargetKind::None;
    std::filesystem::path path;
  };
  [[nodiscard]] static std::optional<TreeContextTargetKind> TargetKindOf(const plugin::PluginHost::SidebarItem& row);
  [[nodiscard]] static std::string NoMatchSentence(std::string_view filter);
  [[nodiscard]] static Target TargetOf(const SidebarState& sidebar, const TreeContextMenuState& menu);
  [[nodiscard]] static std::string DescribeRefusal(NameRefusal refusal, std::string_view name);

  struct NoteLabel {
    std::string section;
    std::string name;
  };
  [[nodiscard]] std::string SectionLabel(const Scope& scope) const;
  [[nodiscard]] std::optional<NoteLabel> LabelOf(const std::filesystem::path& note) const;

  [[nodiscard]] std::optional<Scope> CurrentProjectScope() const;
  [[nodiscard]] Scope DefaultScope() const;
  [[nodiscard]] Scope ScopeFor(const std::filesystem::path& target) const;
  [[nodiscard]] static std::filesystem::path FolderOf(const Scope& scope);

  void EnsureListing();
  void MarkListingStale();
  void SetShowing(bool showing);
  void WindowFocusGained();
  [[nodiscard]] bool WatchesNatively() const { return watches_natively_; }
  [[nodiscard]] std::vector<std::filesystem::path> WatchedFolders() const;
  [[nodiscard]] const std::vector<NoteEntry>* Listing(const Scope& scope) const;

  NameRefusal CreateNote(const Scope& scope, std::string_view name);
  void OpenNote(const std::filesystem::path& note, KeyboardAfterOpen keyboard);
  void OpenQuickNote(const Scope& scope);
  NameRefusal RenameNote(const std::filesystem::path& note, std::string_view new_name);
  void DeleteNote(const std::filesystem::path& note);
  bool Attach(const std::filesystem::path& note, std::vector<std::filesystem::path> sources);
  bool AttachPasted(const std::filesystem::path& note, std::string png);
  [[nodiscard]] bool MutationInFlight(const std::filesystem::path& note) const;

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
  struct ScopeListing {
    std::optional<Scope> scope;
    std::vector<NoteEntry> notes;
    std::uint64_t generation = 0;
    bool loaded = false;
    bool loading = false;
  };

  ScopeListing& ListingFor(const Scope& scope);
  const ScopeListing* FindListing(const Scope& scope) const;
  void SyncProjectListing();
  void Load(ScopeListing& listing);
  struct SearchHit {
    std::filesystem::path path;
    std::string name;
    std::string project_key;
    std::string project_label;
    std::optional<std::string> line;
  };
  using MatchingLines = std::map<std::string, std::string, std::less<>>;
  struct SearchResults {
    MatchingLines project_lines;
    MatchingLines general_lines;
    std::vector<SearchHit> others;
  };
  struct NoteSearch {
    std::string query;
    std::shared_ptr<std::atomic<std::uint64_t>> current = std::make_shared<std::atomic<std::uint64_t>>(0);
    bool complete = true;
    SearchResults results;
  };
  struct SearchInputs;
  void StartSearch(NoteSearch& search);
  [[nodiscard]] static SearchResults RunSearch(const SearchInputs& inputs);
  void ApplySearch(NoteSearch& search, SearchResults results);
  void RestartSearches();
  void ForEachMatch(const ScopeListing& listing, const NoteSearch& search,
                    const std::function<void(const NoteEntry&, const std::string* line)>& emit) const;
  [[nodiscard]] std::vector<NoteMatch> FoundNotes() const;
  void DeliverFoundNotes();
  struct Watch;
  void ArmWatch();
  void Rescan();
  void Dispatch(std::function<std::function<void()>()> job);
  bool StillCurrent(const Scope& scope) const;
  bool RefuseWithoutAProject();
  void RecordCreated(const Scope& scope, std::string name);
  void Notify(NotificationService::Tone tone, std::string message);
  struct StoredAttachment {
    std::string name;
    project::notes::AttachmentOrigin origin;
  };
  using StoreJob = std::function<std::vector<StoredAttachment>(const std::filesystem::path& attachments,
                                                               std::vector<std::string>& failures)>;
  bool DispatchAttach(const std::filesystem::path& note, StoreJob store);
  void AppendSection(std::vector<plugin::PluginHost::SidebarItem>& rows, const ScopeListing& listing,
                     std::string_view id, std::string label, bool collapsed) const;
  void AppendOtherProjects(std::vector<plugin::PluginHost::SidebarItem>& rows) const;

  project::FileWriteService& writes_;
  project::FileReadService& reads_;
  Operations operations_;
  Io io_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  ScopeListing general_;
  ScopeListing project_;
  std::vector<std::filesystem::path> in_flight_;
  NoteSearch filter_;
  NoteSearch finder_;
  std::function<void(std::vector<NoteMatch>)> finder_deliver_;
  bool showing_ = false;
  bool watches_natively_ = false;
  std::shared_ptr<Watch> watch_;
};

}
