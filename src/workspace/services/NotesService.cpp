#include "workspace/services/NotesService.h"

#include <algorithm>
#include <iterator>
#include <span>
#include <utility>

#include "util/DurableFile.h"
#include "util/PathMatch.h"
#include "util/TextFileIO.h"
#include "workspace/WorkspaceProjectPresentation.h"

namespace microide::workspace {

namespace notes = project::notes;

namespace {

constexpr std::string_view kGeneralSectionLabel = "General";

std::string Quoted(std::string_view name) {
  std::string text = "“";
  text.append(name);
  text.append("”");
  return text;
}

std::string NoteNameOf(const std::filesystem::path& note) { return note.stem().string(); }

}

NotesService::Io NotesService::LocalIo() {
  return Io{
      .list_scope = [](const std::filesystem::path& folder) { return notes::ListScope(folder); },
      .create_note = [](const std::filesystem::path& note,
                        std::error_code* error) { return notes::CreateNoteExclusive(note, error); },
      .rename_note = [](const std::filesystem::path& from, const std::filesystem::path& to,
                        std::error_code* error) { return util::RenameNoReplace(from, to, error); },
      .move_to_trash = [](const std::filesystem::path& path) { return notes::TrashNote(path); },
  };
}

NotesService::NotesService(project::FileWriteService& writes, Operations operations, Io io)
    : writes_(writes), operations_(std::move(operations)), io_(std::move(io)) {
  general_.scope = Scope{};
}

std::optional<NotesService::Scope> NotesService::CurrentProjectScope() const {
  const std::filesystem::path root = operations_.project_root ? operations_.project_root() : std::filesystem::path{};
  if (root.empty()) {
    return std::nullopt;
  }
  return Scope{.kind = notes::ScopeKind::Project, .project_key = ProjectStateDirectoryName(root)};
}

NotesService::Scope NotesService::DefaultScope() const { return CurrentProjectScope().value_or(Scope{}); }

std::filesystem::path NotesService::FolderOf(const Scope& scope) {
  return notes::ScopeFolder(notes::NotesRoot(), scope);
}

void NotesService::SyncProjectListing() {
  const std::optional<Scope> current = CurrentProjectScope();
  if (project_.scope == current) {
    return;
  }
  const std::uint64_t generation = project_.generation + 1;
  project_ = ScopeListing{.scope = current, .generation = generation};
}

void NotesService::EnsureListing() {
  listing_wanted_ = true;
  SyncProjectListing();
  for (ScopeListing* listing : {&project_, &general_}) {
    if (listing->scope.has_value() && !listing->loaded && !listing->loading) {
      Load(*listing);
    }
  }
}

void NotesService::MarkListingStale() {
  for (ScopeListing* listing : {&project_, &general_}) {
    ++listing->generation;
    listing->loaded = false;
    listing->loading = false;
  }
}

const std::vector<NotesService::NoteEntry>* NotesService::Listing(const Scope& scope) const {
  const ScopeListing* listing = FindListing(scope);
  return listing != nullptr && listing->loaded ? &listing->notes : nullptr;
}

const NotesService::ScopeListing* NotesService::FindListing(const Scope& scope) const {
  if (general_.scope == scope) {
    return &general_;
  }
  if (project_.scope == scope) {
    return &project_;
  }
  return nullptr;
}

NotesService::ScopeListing& NotesService::ListingFor(const Scope& scope) {
  return scope.kind == notes::ScopeKind::General ? general_ : project_;
}

void NotesService::Load(ScopeListing& listing) {
  listing.loading = true;
  const Scope scope = *listing.scope;
  const std::uint64_t generation = listing.generation;
  Dispatch([this, list = io_.list_scope, folder = FolderOf(scope), scope, generation]() {
    std::vector<NoteEntry> found = folder.empty() ? std::vector<NoteEntry>{} : list(folder);
    return [this, scope, generation, found = std::move(found)]() mutable {
      ScopeListing& target = ListingFor(scope);
      if (target.scope != scope || target.generation != generation) {
        return;
      }
      target.notes = std::move(found);
      target.loaded = true;
      target.loading = false;
      if (operations_.listing_changed) {
        operations_.listing_changed();
      }
    };
  });
}

void NotesService::Dispatch(std::function<std::function<void()>()> job) {
  writes_.Begin([job = std::move(job), alive = std::weak_ptr<int>(alive_)]() -> project::FileWriteService::Continuation {
    std::function<void()> apply = job();
    return [alive, apply = std::move(apply)]() {
      if (alive.lock() != nullptr && apply) {
        apply();
      }
    };
  });
}

bool NotesService::StillCurrent(const Scope& scope) const {
  return scope.kind == notes::ScopeKind::General || CurrentProjectScope() == scope;
}

void NotesService::RecordCreated(const Scope& scope, std::string name) {
  ScopeListing& listing = ListingFor(scope);
  if (listing.scope != scope || !listing.loaded) {
    return;
  }
  std::erase_if(listing.notes, [&name](const NoteEntry& entry) { return entry.name == name; });
  listing.notes.insert(listing.notes.begin(),
                       NoteEntry{.name = std::move(name), .modified = std::filesystem::file_time_type::clock::now()});
  if (operations_.listing_changed) {
    operations_.listing_changed();
  }
}

void NotesService::Notify(NotificationService::Tone tone, std::string message) {
  if (operations_.notify) {
    operations_.notify(NotificationService::Request{.tone = tone, .message = std::move(message)});
  }
}

NotesService::NameRefusal NotesService::CreateNote(const Scope& scope, std::string_view name) {
  const std::vector<NoteEntry>* listing = Listing(scope);
  const NameRefusal refusal =
      notes::ValidateNoteName(name, listing != nullptr ? std::span<const NoteEntry>(*listing) : std::span<const NoteEntry>{});
  if (refusal != NameRefusal::None) {
    return refusal;
  }
  const std::filesystem::path folder = FolderOf(scope);
  if (folder.empty()) {
    Notify(NotificationService::Tone::Error, "Notes need a data directory: set XDG_DATA_HOME or HOME");
    return NameRefusal::None;
  }
  const std::filesystem::path note = notes::NotePath(folder, name);
  Dispatch([this, create = io_.create_note, note, scope, name = std::string(name)]() {
    std::error_code error;
    const bool created = create(note, &error);
    return [this, created, error, note, scope, name]() {
      if (!created) {
        Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning : NotificationService::Tone::Error,
               error == std::errc::file_exists ? "A note named " + Quoted(name) + " already exists"
                                               : "Could not create the note " + Quoted(name) + ": " +
                                                     util::DescribeWriteError(error));
        return;
      }
      RecordCreated(scope, name);
      if (StillCurrent(scope) && operations_.open_note) {
        operations_.open_note(note);
      }
    };
  });
  return NameRefusal::None;
}

void NotesService::OpenNote(const std::filesystem::path& note) {
  if (operations_.open_note) {
    operations_.open_note(note);
  }
}

void NotesService::OpenQuickNote(const Scope& scope) {
  const std::filesystem::path folder = FolderOf(scope);
  if (folder.empty()) {
    Notify(NotificationService::Tone::Error, "Notes need a data directory: set XDG_DATA_HOME or HOME");
    return;
  }
  const std::filesystem::path note = notes::NotePath(folder, notes::kQuickNoteName);
  Dispatch([this, create = io_.create_note, note, scope]() {
    std::error_code error;
    const bool created = create(note, &error);
    return [this, created, error, note, scope]() {
      if (!created && error != std::errc::file_exists) {
        Notify(NotificationService::Tone::Error,
               "Could not create the note " + Quoted(notes::kQuickNoteName) + ": " + util::DescribeWriteError(error));
        return;
      }
      if (created) {
        RecordCreated(scope, std::string(notes::kQuickNoteName));
      }
      if (!StillCurrent(scope)) {
        return;
      }
      if (operations_.open_note) {
        operations_.open_note(note);
      }
      if (operations_.place_caret_at_end) {
        operations_.place_caret_at_end(note);
      }
    };
  });
}

NotesService::NameRefusal NotesService::RenameNote(const std::filesystem::path& note, std::string_view new_name) {
  const std::optional<Scope> scope = notes::ScopeOf(note);
  const std::string old_name = NoteNameOf(note);
  if (!scope.has_value() || new_name == old_name) {
    return NameRefusal::None;
  }
  std::vector<NoteEntry> others;
  if (const std::vector<NoteEntry>* listing = Listing(*scope)) {
    std::ranges::copy_if(*listing, std::back_inserter(others),
                         [&old_name](const NoteEntry& entry) { return entry.name != old_name; });
  }
  const NameRefusal refusal = notes::ValidateNoteName(new_name, others);
  if (refusal != NameRefusal::None) {
    return refusal;
  }
  const std::filesystem::path target = notes::NotePath(note.parent_path(), new_name);
  in_flight_.push_back(note);
  in_flight_.push_back(target);
  Dispatch([this, rename = io_.rename_note, note, target, scope = *scope, old_name, name = std::string(new_name)]() {
    std::error_code error;
    const bool renamed = rename(note, target, &error);
    return [this, renamed, error, note, target, scope, old_name, name]() {
      std::erase(in_flight_, note);
      std::erase(in_flight_, target);
      if (!renamed) {
        Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning : NotificationService::Tone::Error,
               error == std::errc::file_exists ? "A note named " + Quoted(name) + " already exists"
                                               : "Could not rename the note " + Quoted(old_name) + ": " +
                                                     util::DescribeWriteError(error));
        return;
      }
      ScopeListing& listing = ListingFor(scope);
      if (listing.scope == scope) {
        for (NoteEntry& entry : listing.notes) {
          if (entry.name == old_name) {
            entry.name = name;
          }
        }
      }
      if (operations_.follow_rename) {
        operations_.follow_rename(note, target);
      }
      if (operations_.listing_changed) {
        operations_.listing_changed();
      }
    };
  });
  return NameRefusal::None;
}

void NotesService::DeleteNote(const std::filesystem::path& note) {
  const std::optional<Scope> scope = notes::ScopeOf(note);
  if (!scope.has_value()) {
    return;
  }
  in_flight_.push_back(note);
  Dispatch([this, trash = io_.move_to_trash, note, scope = *scope]() {
    platform::TrashOperationResult result = trash(note);
    return [this, result = std::move(result), note, scope]() {
      std::erase(in_flight_, note);
      const std::string name = NoteNameOf(note);
      if (!result.ok) {
        Notify(NotificationService::Tone::Error,
               "Could not move the note " + Quoted(name) + " to the trash: " + result.error_message);
        return;
      }
      ScopeListing& listing = ListingFor(scope);
      if (listing.scope == scope) {
        std::erase_if(listing.notes, [&name](const NoteEntry& entry) { return entry.name == name; });
      }
      if (operations_.close_deleted_note) {
        operations_.close_deleted_note(note);
      }
      if (operations_.listing_changed) {
        operations_.listing_changed();
      }
    };
  });
}

bool NotesService::MutationInFlight(const std::filesystem::path& note) const {
  return std::ranges::any_of(in_flight_, [&note](const std::filesystem::path& path) {
    return util::SameAsNormalizedPath(path, note);
  });
}

void NotesService::AppendSection(std::vector<plugin::PluginHost::SidebarItem>& rows, const ScopeListing& listing,
                                 std::string_view id, std::string label, bool collapsed) const {
  rows.push_back(plugin::PluginHost::SidebarItem{
      .label = std::move(label), .id = std::string(id), .depth = 0, .collapsible = true, .collapsed = collapsed});
  if (collapsed || !listing.scope.has_value()) {
    return;
  }
  const std::filesystem::path folder = FolderOf(*listing.scope);
  for (const NoteEntry& entry : listing.notes) {
    std::filesystem::path note = notes::NotePath(folder, entry.name);
    std::string row_id = note.string();
    rows.push_back(plugin::PluginHost::SidebarItem{
        .label = entry.name, .path = std::move(note), .id = std::move(row_id), .depth = 1});
  }
}

std::vector<plugin::PluginHost::SidebarItem> NotesService::Rows() {
  EnsureListing();
  std::vector<plugin::PluginHost::SidebarItem> rows;
  const NotesSectionsState& sections = operations_.sections();
  if (project_.scope.has_value()) {
    AppendSection(rows, project_, kProjectSectionId, operations_.project_label ? operations_.project_label() : "",
                  sections.project_collapsed);
  }
  AppendSection(rows, general_, kGeneralSectionId, std::string(kGeneralSectionLabel), sections.general_collapsed);
  return rows;
}

bool NotesService::ActivateRow(const plugin::PluginHost::SidebarItem& row) {
  if (row.depth == 0) {
    if (!ToggleRow(row)) {
      return false;
    }
    if (operations_.listing_changed) {
      operations_.listing_changed();
    }
    return true;
  }
  if (row.path.empty()) {
    return false;
  }
  OpenNote(row.path);
  return true;
}

bool NotesService::ToggleRow(const plugin::PluginHost::SidebarItem& row) {
  NotesSectionsState& sections = operations_.sections();
  bool* collapsed = row.id == kProjectSectionId   ? &sections.project_collapsed
                    : row.id == kGeneralSectionId ? &sections.general_collapsed
                                                  : nullptr;
  if (collapsed == nullptr) {
    return false;
  }
  *collapsed = !*collapsed;
  return true;
}

}
