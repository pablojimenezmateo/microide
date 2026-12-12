#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "platform/Trash.h"
#include "plugin/PluginHost.h"
#include "project/FileWriteService.h"
#include "project/NotesLibrary.h"
#include "workspace/services/NotificationService.h"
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
  };
  [[nodiscard]] static Io LocalIo();

  struct Operations {
    std::function<std::filesystem::path()> project_root;
    std::function<std::string()> project_label;
    std::function<NotesSectionsState&()> sections;
    std::function<void(const std::filesystem::path& note)> open_note;
    std::function<void(const std::filesystem::path& note)> place_caret_at_end;
    std::function<void(const std::filesystem::path& from, const std::filesystem::path& to)> follow_rename;
    std::function<void(const std::filesystem::path& note)> close_deleted_note;
    std::function<void(NotificationService::Request request)> notify;
    std::function<void()> listing_changed;
  };

  static constexpr std::string_view kProjectSectionId = "notes:project";
  static constexpr std::string_view kGeneralSectionId = "notes:general";

  NotesService(project::FileWriteService& writes, Operations operations, Io io = LocalIo());

  NotesService(const NotesService&) = delete;
  NotesService& operator=(const NotesService&) = delete;

  [[nodiscard]] std::optional<Scope> CurrentProjectScope() const;
  [[nodiscard]] Scope DefaultScope() const;
  [[nodiscard]] static std::filesystem::path FolderOf(const Scope& scope);

  void EnsureListing();
  void MarkListingStale();
  [[nodiscard]] const std::vector<NoteEntry>* Listing(const Scope& scope) const;

  NameRefusal CreateNote(const Scope& scope, std::string_view name);
  void OpenNote(const std::filesystem::path& note);
  void OpenQuickNote(const Scope& scope);
  NameRefusal RenameNote(const std::filesystem::path& note, std::string_view new_name);
  void DeleteNote(const std::filesystem::path& note);
  [[nodiscard]] bool MutationInFlight(const std::filesystem::path& note) const;

  [[nodiscard]] std::vector<plugin::PluginHost::SidebarItem> Rows();
  bool ActivateRow(const plugin::PluginHost::SidebarItem& row);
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
  void Dispatch(std::function<std::function<void()>()> job);
  bool StillCurrent(const Scope& scope) const;
  void RecordCreated(const Scope& scope, std::string name);
  void Notify(NotificationService::Tone tone, std::string message);
  void AppendSection(std::vector<plugin::PluginHost::SidebarItem>& rows, const ScopeListing& listing,
                     std::string_view id, std::string label, bool collapsed) const;

  project::FileWriteService& writes_;
  Operations operations_;
  Io io_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  ScopeListing general_;
  ScopeListing project_;
  std::vector<std::filesystem::path> in_flight_;
  bool listing_wanted_ = false;
};

}
