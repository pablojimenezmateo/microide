#include "workspace/services/NotesService.h"

#include <algorithm>
#include <atomic>
#include <ctime>
#include <iterator>
#include <span>
#include <utility>

#include "platform/FileWatcher.h"
#include "util/DurableFile.h"
#include "util/PathMatch.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"

namespace microide::workspace {

namespace notes = project::notes;

namespace {

constexpr std::string_view kGeneralSectionLabel = "General";
constexpr std::string_view kOtherProjectsSectionLabel = "Other projects";
constexpr std::string_view kNoNotesYet = "No notes yet.";
constexpr const char* kEmptySectionSuffix = ":empty";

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
      .store_file = [](const std::filesystem::path& folder, const std::filesystem::path& source,
                       std::string_view desired,
                       std::error_code* error) { return notes::StoreAttachment(folder, source, desired, error); },
      .store_bytes = [](const std::filesystem::path& folder, std::span<const std::byte> bytes,
                        std::string_view desired,
                        std::error_code* error) { return notes::StoreAttachment(folder, bytes, desired, error); },
      .discard_attachment = [](const std::filesystem::path& stored) { (void)notes::DiscardAttachment(stored); },
      .orphaned_attachments =
          [](const std::filesystem::path& folder, const std::filesystem::path& note,
             std::span<const notes::OpenNoteText> open_notes) {
            return notes::OrphanedAttachments(folder, note, open_notes);
          },
      .list_project_keys = [](const std::filesystem::path& folder) { return notes::ListProjectKeys(folder); },
      .read_note = [](const std::filesystem::path& note,
                      std::string& text) { return util::ReadFileForTextSearch(note, text); },
  };
}

struct NotesService::Watch : std::enable_shared_from_this<Watch> {
  platform::FileTreeWatcher watcher;
  std::atomic<std::uint64_t> epoch{0};
};

NotesService::NotesService(project::FileWriteService& writes, project::FileReadService& reads, Operations operations,
                           Io io)
    : writes_(writes),
      reads_(reads),
      operations_(std::move(operations)),
      io_(std::move(io)),
      watch_(std::make_shared<Watch>()) {
  general_.scope = Scope{};
  watch_->watcher.SetEntryFilter(
      [](const std::filesystem::path&, platform::PathType type) { return type != platform::PathType::Directory; });
  watch_->watcher.SetWakeCallback([this, writes = &writes_, alive = std::weak_ptr<int>(alive_)]() {
    writes->Begin([this, alive]() -> project::FileWriteService::Continuation {
      return [this, alive]() {
        if (alive.lock() != nullptr && showing_) {
          Rescan();
        }
      };
    });
  });
}

NotesService::~NotesService() {
  ++*filter_.current;
  ++*finder_.current;
  ++watch_->epoch;
  watch_->watcher.SetWakeCallback({});
  watch_->watcher.Clear();
}

void NotesService::SetShowing(bool showing) {
  if (showing == showing_) {
    return;
  }
  showing_ = showing;
  if (showing_) {
    Rescan();
    return;
  }
  watches_natively_ = false;
  const std::uint64_t epoch = ++watch_->epoch;
  writes_.Begin([watch = watch_, epoch]() -> project::FileWriteService::Continuation {
    if (watch->epoch.load() == epoch) {
      watch->watcher.Clear();
    }
    return {};
  });
}

void NotesService::WindowFocusGained() {
  if (showing_ && !watches_natively_) {
    Rescan();
  }
}

std::vector<std::filesystem::path> NotesService::WatchedFolders() const { return watch_->watcher.roots(); }

void NotesService::ArmWatch() {
  std::vector<std::filesystem::path> folders;
  for (const ScopeListing* listing : {&project_, &general_}) {
    if (listing->scope.has_value()) {
      folders.push_back(FolderOf(*listing->scope));
    }
  }
  const std::uint64_t epoch = ++watch_->epoch;
  Dispatch([this, watch = watch_, epoch, folders = std::move(folders)]() mutable -> std::function<void()> {
    if (watch->epoch.load() != epoch) {
      return {};
    }
    watch->watcher.SetRoots(std::move(folders));
    const bool native = watch->watcher.WatchesNatively();
    return [this, watch, epoch, native]() {
      if (watch->epoch.load() == epoch) {
        watches_natively_ = native;
      }
    };
  });
}

void NotesService::Rescan() {
  SyncProjectListing();
  if (!project_.scope.has_value()) {
    return;
  }
  ArmWatch();
  for (ScopeListing* listing : {&project_, &general_}) {
    ++listing->generation;
    Load(*listing);
  }
}

std::optional<NotesService::Scope> NotesService::CurrentProjectScope() const {
  const std::filesystem::path root = operations_.project_root ? operations_.project_root() : std::filesystem::path{};
  if (root.empty()) {
    return std::nullopt;
  }
  return Scope{.kind = notes::ScopeKind::Project, .project_key = ProjectStateDirectoryName(root)};
}

std::string NotesService::SectionLabel(const Scope& scope) const {
  if (scope.kind == notes::ScopeKind::General) {
    return std::string(kGeneralSectionLabel);
  }
  if (CurrentProjectScope() == scope && operations_.project_label) {
    return operations_.project_label();
  }
  std::string label = operations_.recent_project_label ? operations_.recent_project_label(scope.project_key) : "";
  return label.empty() ? notes::ProjectKeyName(scope.project_key) : label;
}

std::optional<NotesService::NoteLabel> NotesService::LabelOf(const std::filesystem::path& note) const {
  if (!notes::IsNote(note)) {
    return std::nullopt;
  }
  const std::optional<Scope> scope = notes::ScopeOf(note);
  if (!scope.has_value()) {
    return std::nullopt;
  }
  return NoteLabel{.section = SectionLabel(*scope), .name = NoteNameOf(note)};
}

NotesService::Scope NotesService::DefaultScope() const { return CurrentProjectScope().value_or(Scope{}); }

NotesService::Scope NotesService::ScopeFor(const std::filesystem::path& target) const {
  return target.empty() ? DefaultScope() : notes::ScopeOf(target).value_or(DefaultScope());
}

NotesService::Target NotesService::TargetOf(const SidebarState& sidebar, const TreeContextMenuState& menu) {
  if (menu.open) {
    const bool on_notes =
        menu.target == TreeContextTargetKind::NoteRow || menu.target == TreeContextTargetKind::NotesSection;
    return on_notes ? Target{.kind = menu.target, .path = menu.path} : Target{};
  }
  const SidebarViewSpec* view = FindBuiltinSidebarView(sidebar.view_id);
  const PluginSidebarState& place = sidebar.plugin;
  if (!sidebar.visible || view == nullptr || view->mode != SidebarMode::Notes ||
      place.selected_index >= place.items.size()) {
    return {};
  }
  const plugin::PluginHost::SidebarItem& row = place.items[place.selected_index];
  const std::optional<TreeContextTargetKind> kind = TargetKindOf(row);
  return kind.has_value() ? Target{.kind = *kind, .path = row.path} : Target{};
}

std::optional<TreeContextTargetKind> NotesService::TargetKindOf(const plugin::PluginHost::SidebarItem& row) {
  if (row.path.empty()) {
    return std::nullopt;
  }
  return row.depth == 0 || row.empty_state ? TreeContextTargetKind::NotesSection : TreeContextTargetKind::NoteRow;
}

std::string NotesService::NoMatchSentence(std::string_view filter) {
  return "No notes match " + Quoted(filter) + ".";
}

std::string NotesService::DescribeRefusal(NameRefusal refusal, std::string_view name) {
  switch (refusal) {
    case NameRefusal::None:
      return {};
    case NameRefusal::Empty:
      return "Type a name for the note.";
    case NameRefusal::LeadingDot:
      return "A note's name cannot start with a dot.";
    case NameRefusal::Slash:
      return "A note's name cannot contain a slash.";
    case NameRefusal::ControlCharacter:
      return "A note's name cannot contain a control character.";
    case NameRefusal::Duplicate:
      return "A note named " + Quoted(name) + " already exists here.";
  }
  return {};
}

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
  if (showing_) {
    ArmWatch();
  }
  RestartSearches();
}

void NotesService::EnsureListing() {
  SyncProjectListing();
  if (!project_.scope.has_value()) {
    return;
  }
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
  if (!listing.scope.has_value()) {
    return;
  }
  const Scope scope = *listing.scope;
  listing.loading = true;
  const std::uint64_t generation = listing.generation;
  Dispatch([this, list = io_.list_scope, folder = FolderOf(scope), scope, generation]() {
    std::vector<NoteEntry> found = folder.empty() ? std::vector<NoteEntry>{} : list(folder);
    return [this, scope, generation, found = std::move(found)]() mutable {
      ScopeListing& target = ListingFor(scope);
      if (target.scope != scope || target.generation != generation) {
        return;
      }
      const bool changed = !target.loaded || target.notes != found;
      target.notes = std::move(found);
      target.loaded = true;
      target.loading = false;
      if (changed) {
        RestartSearches();
      }
      if (changed && operations_.listing_changed) {
        operations_.listing_changed({});
      }
      DeliverFoundNotes();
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

bool NotesService::RefuseWithoutAProject() {
  if (CurrentProjectScope().has_value()) {
    return false;
  }
  Notify(NotificationService::Tone::Warning, std::string(kNotesNeedAProject));
  return true;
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
    operations_.listing_changed({});
  }
}

void NotesService::Notify(NotificationService::Tone tone, std::string message) {
  if (operations_.notify) {
    operations_.notify(NotificationService::Request{.tone = tone, .message = std::move(message)});
  }
}

NotesService::NameRefusal NotesService::CreateNote(const Scope& scope, std::string_view name) {
  if (RefuseWithoutAProject()) {
    return NameRefusal::None;
  }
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
      if (showing_ && !watches_natively_) {
        ArmWatch();
      }
      if (StillCurrent(scope) && operations_.open_note) {
        operations_.open_note(note, KeyboardAfterOpen::MovesToTheEditor);
      }
    };
  });
  return NameRefusal::None;
}

void NotesService::OpenNote(const std::filesystem::path& note, KeyboardAfterOpen keyboard) {
  if (!RefuseWithoutAProject() && operations_.open_note) {
    operations_.open_note(note, keyboard);
  }
}

void NotesService::OpenQuickNote(const Scope& scope) {
  if (RefuseWithoutAProject()) {
    return;
  }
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
        operations_.open_note(note, KeyboardAfterOpen::MovesToTheEditor);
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
        notes::SortNewestFirst(listing.notes);
      }
      if (operations_.follow_rename) {
        operations_.follow_rename(note, target);
      }
      if (operations_.listing_changed) {
        operations_.listing_changed(target.string());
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
  const std::filesystem::path folder = FolderOf(*scope);
  std::vector<OpenNoteSnapshot> open_notes =
      operations_.open_note_texts
          ? operations_.open_note_texts([&folder](const std::filesystem::path& open) {
              return open.parent_path().lexically_normal() == folder.lexically_normal();
            })
          : std::vector<OpenNoteSnapshot>{};
  Dispatch([this, trash = io_.move_to_trash, orphans_of = io_.orphaned_attachments, note, folder, scope = *scope,
            open_notes = std::move(open_notes)]() {
    std::vector<notes::OpenNoteText> texts;
    texts.reserve(open_notes.size());
    for (const OpenNoteSnapshot& open : open_notes) {
      texts.push_back(notes::OpenNoteText{.path = open.path, .text = open.serialize()});
    }
    const std::vector<std::string> orphans =
        orphans_of ? orphans_of(folder, note, texts) : std::vector<std::string>{};
    platform::TrashOperationResult result = trash(note);
    std::vector<std::string> kept;
    if (result.ok) {
      const std::filesystem::path attachments = notes::AttachmentsFolder(folder);
      for (const std::string& orphan : orphans) {
        if (!trash(attachments / orphan).ok) {
          kept.push_back(orphan);
        }
      }
    }
    return [this, result = std::move(result), note, scope, kept = std::move(kept)]() {
      std::erase(in_flight_, note);
      const std::string name = NoteNameOf(note);
      if (!result.ok) {
        Notify(NotificationService::Tone::Error,
               "Could not move the note " + Quoted(name) + " to the trash: " + result.error_message);
        return;
      }
      if (kept.empty()) {
        Notify(NotificationService::Tone::Info, "Moved " + Quoted(name) + " to the trash");
      } else {
        Notify(NotificationService::Tone::Warning,
               "Could not move the attachment " + Quoted(kept.front()) + " of the note " + Quoted(name) +
                   " to the trash");
      }
      ScopeListing& listing = ListingFor(scope);
      if (listing.scope == scope) {
        std::erase_if(listing.notes, [&name](const NoteEntry& entry) { return entry.name == name; });
      }
      if (operations_.close_deleted_note) {
        operations_.close_deleted_note(note);
      }
      if (operations_.listing_changed) {
        operations_.listing_changed({});
      }
    };
  });
}

bool NotesService::Attach(const std::filesystem::path& note, std::vector<std::filesystem::path> sources) {
  if (sources.empty()) {
    return false;
  }
  return DispatchAttach(note, [store = io_.store_file, sources = std::move(sources)](
                                  const std::filesystem::path& attachments, std::vector<std::string>& failures) {
    std::vector<StoredAttachment> stored;
    for (const std::filesystem::path& source : sources) {
      const std::string desired = source.filename().string();
      std::error_code error;
      std::optional<std::string> name = store(attachments, source, desired, &error);
      if (name.has_value()) {
        stored.push_back(StoredAttachment{.name = std::move(*name), .origin = notes::AttachmentOrigin::Dropped});
      } else {
        failures.push_back("Could not attach " + Quoted(desired) + ": " + util::DescribeWriteError(error));
      }
    }
    return stored;
  });
}

bool NotesService::AttachPasted(const std::filesystem::path& note, std::string png) {
  if (png.empty()) {
    return false;
  }
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  return DispatchAttach(note, [store = io_.store_bytes, png = std::move(png), desired = notes::PastedImageName(local)](
                                  const std::filesystem::path& attachments, std::vector<std::string>& failures) {
    std::error_code error;
    std::optional<std::string> name = store(attachments, std::as_bytes(std::span(png)), desired, &error);
    if (!name.has_value()) {
      failures.push_back("Could not attach the pasted image: " + util::DescribeWriteError(error));
      return std::vector<StoredAttachment>{};
    }
    return std::vector<StoredAttachment>{
        StoredAttachment{.name = std::move(*name), .origin = notes::AttachmentOrigin::Pasted}};
  });
}

bool NotesService::DispatchAttach(const std::filesystem::path& note, StoreJob store) {
  const std::optional<Scope> scope = notes::ScopeOf(note);
  if (!scope.has_value() || !operations_.open_note_document) {
    return false;
  }
  const std::filesystem::path folder = FolderOf(*scope);
  const void* document = operations_.open_note_document(note);
  if (document == nullptr) {
    return false;
  }
  Dispatch([this, store = std::move(store), discard = io_.discard_attachment, folder, document]() {
    const std::filesystem::path attachments = notes::AttachmentsFolder(folder);
    std::vector<std::string> failures;
    std::vector<StoredAttachment> stored = store(attachments, failures);
    return [this, stored = std::move(stored), failures = std::move(failures), discard, folder, document]() {
      for (const std::string& failure : failures) {
        Notify(NotificationService::Tone::Error, failure);
      }
      if (stored.empty()) {
        return;
      }
      std::string links;
      for (const StoredAttachment& attachment : stored) {
        if (!links.empty()) {
          links.push_back('\n');
        }
        links.append(notes::FormatAttachmentLink(attachment.name, attachment.origin));
      }
      if (operations_.insert_into_note && operations_.insert_into_note(document, folder, links)) {
        return;
      }
      std::vector<std::filesystem::path> orphans;
      for (const StoredAttachment& attachment : stored) {
        orphans.push_back(notes::AttachmentsFolder(folder) / attachment.name);
      }
      Dispatch([discard, orphans = std::move(orphans)]() {
        for (const std::filesystem::path& orphan : orphans) {
          discard(orphan);
        }
        return std::function<void()>{};
      });
    };
  });
  return true;
}

bool NotesService::MutationInFlight(const std::filesystem::path& note) const {
  return std::ranges::any_of(in_flight_, [&note](const std::filesystem::path& path) {
    return util::SameAsNormalizedPath(path, note);
  });
}

void NotesService::AppendSection(std::vector<plugin::PluginHost::SidebarItem>& rows, const ScopeListing& listing,
                                 std::string_view id, std::string label, bool collapsed) const {
  const std::filesystem::path folder = listing.scope.has_value() ? FolderOf(*listing.scope) : std::filesystem::path{};
  rows.push_back(plugin::PluginHost::SidebarItem{.label = std::move(label),
                                                 .path = folder,
                                                 .id = std::string(id),
                                                 .depth = 0,
                                                 .collapsible = true,
                                                 .collapsed = collapsed});
  if (collapsed || !listing.scope.has_value()) {
    return;
  }
  if (filter_.query.empty() && listing.loaded && listing.notes.empty()) {
    rows.push_back(plugin::PluginHost::SidebarItem{.label = std::string(kNoNotesYet),
                                                   .path = folder,
                                                   .id = std::string(id) + kEmptySectionSuffix,
                                                   .depth = 1,
                                                   .empty_state = true});
    return;
  }
  ForEachMatch(listing, filter_, [&](const NoteEntry& entry, const std::string* line) {
    std::filesystem::path note = notes::NotePath(folder, entry.name);
    std::string row_id = note.string();
    std::optional<ReminderMark> reminder =
        operations_.reminder_mark ? operations_.reminder_mark(note) : std::optional<ReminderMark>{};
    const bool shows_reminder = reminder.has_value() && line == nullptr && !reminder->label.empty();
    rows.push_back(plugin::PluginHost::SidebarItem{
        .label = entry.name,
        .detail = line != nullptr ? *line : shows_reminder ? std::move(reminder->label) : std::string(),
        .path = std::move(note),
        .id = std::move(row_id),
        .depth = 1,
        .detail_trailing = shows_reminder,
        .label_first = true,
        .mark = reminder.has_value() ? reminder->mark : plugin::PluginHost::SidebarItem::Mark::None});
  });
}

void NotesService::ForEachMatch(const ScopeListing& listing, const NoteSearch& search,
                                const std::function<void(const NoteEntry&, const std::string* line)>& emit) const {
  const MatchingLines& lines = &listing == &project_ ? search.results.project_lines : search.results.general_lines;
  for (const NoteEntry& entry : listing.notes) {
    if (search.query.empty()) {
      emit(entry, nullptr);
    } else if (const auto line = lines.find(entry.name); line != lines.end()) {
      emit(entry, &line->second);
    } else if (util::FindCaseInsensitiveAscii(entry.name, search.query) != std::string_view::npos) {
      emit(entry, nullptr);
    }
  }
}

void NotesService::AppendOtherProjects(std::vector<plugin::PluginHost::SidebarItem>& rows) const {
  if (filter_.query.empty() || filter_.results.others.empty()) {
    return;
  }
  rows.push_back(plugin::PluginHost::SidebarItem{.label = std::string(kOtherProjectsSectionLabel),
                                                 .id = std::string(kOtherProjectsSectionId),
                                                 .depth = 0,
                                                 .collapsible = true,
                                                 .collapsed = false});
  for (const SearchHit& hit : filter_.results.others) {
    std::string detail = hit.project_label;
    if (hit.line.has_value()) {
      detail.append(kFactSeparator).append(*hit.line);
    }
    rows.push_back(plugin::PluginHost::SidebarItem{
        .label = hit.name, .detail = std::move(detail), .path = hit.path, .id = hit.path.string(), .depth = 1});
  }
}

void NotesService::SetFilter(std::string query) {
  if (query == filter_.query) {
    return;
  }
  filter_.query = std::move(query);
  StartSearch(filter_);
  if (operations_.listing_changed) {
    operations_.listing_changed({});
  }
}

void NotesService::FindNotes(std::string query, std::function<void(std::vector<NoteMatch>)> deliver) {
  EnsureListing();
  finder_.query = std::move(query);
  finder_deliver_ = std::move(deliver);
  StartSearch(finder_);
  Dispatch([this] { return std::function<void()>([this] { DeliverFoundNotes(); }); });
}

std::vector<NotesService::NoteMatch> NotesService::FoundNotes() const {
  std::vector<NoteMatch> found;
  for (const ScopeListing* listing : {&project_, &general_}) {
    if (!listing->scope.has_value()) {
      continue;
    }
    const std::string place =
        listing == &project_ ? SectionLabel(*listing->scope) : std::string(kGeneralSectionLabel);
    const std::filesystem::path folder = FolderOf(*listing->scope);
    ForEachMatch(*listing, finder_, [&](const NoteEntry& entry, const std::string* line) {
      found.push_back(NoteMatch{.path = notes::NotePath(folder, entry.name),
                                .name = entry.name,
                                .place = place,
                                .line = line != nullptr ? *line : std::string()});
    });
  }
  if (!finder_.query.empty()) {
    for (const SearchHit& hit : finder_.results.others) {
      found.push_back(NoteMatch{
          .path = hit.path, .name = hit.name, .place = hit.project_label, .line = hit.line.value_or(std::string())});
    }
  }
  return found;
}

void NotesService::DeliverFoundNotes() {
  if (!finder_deliver_ || !finder_.complete || !project_.loaded || !general_.loaded) {
    return;
  }
  const std::function<void(std::vector<NoteMatch>)> deliver = std::exchange(finder_deliver_, {});
  deliver(FoundNotes());
}

void NotesService::RestartSearches() {
  if (!filter_.query.empty()) {
    StartSearch(filter_);
  }
  if (finder_deliver_) {
    StartSearch(finder_);
  }
}

struct NotesService::SearchInputs {
  std::string query;
  std::uint64_t generation = 0;
  std::shared_ptr<const std::atomic<std::uint64_t>> current;
  std::filesystem::path project_folder;
  std::filesystem::path general_folder;
  std::filesystem::path projects_folder;
  std::string own_key;
  std::vector<NotesService::OpenNoteSnapshot> open_notes;
  std::function<std::vector<notes::NoteEntry>(const std::filesystem::path&)> list_scope;
  std::function<std::vector<std::string>(const std::filesystem::path&)> list_project_keys;
  std::function<bool(const std::filesystem::path&, std::string&)> read_note;
};

void NotesService::StartSearch(NoteSearch& search) {
  const std::uint64_t generation = ++*search.current;
  search.results = {};
  search.complete = true;
  if (search.query.empty() || !project_.scope.has_value() || !general_.scope.has_value()) {
    return;
  }
  const Scope project_scope = *project_.scope;
  const Scope general_scope = *general_.scope;
  search.complete = false;
  auto inputs = std::make_shared<SearchInputs>(SearchInputs{
      .query = search.query,
      .generation = generation,
      .current = search.current,
      .project_folder = FolderOf(project_scope),
      .general_folder = FolderOf(general_scope),
      .projects_folder = FolderOf(project_scope).parent_path(),
      .own_key = project_scope.project_key,
      .open_notes = operations_.open_note_texts
                        ? operations_.open_note_texts([](const std::filesystem::path& note) {
                            return notes::IsNote(note);
                          })
                        : std::vector<OpenNoteSnapshot>{},
      .list_scope = io_.list_scope,
      .list_project_keys = io_.list_project_keys,
      .read_note = io_.read_note,
  });
  auto results = std::make_shared<SearchResults>();
  (void)reads_.Begin({
      .on_worker = [inputs, results](std::string&) { *results = RunSearch(*inputs); },
      .on_complete =
          [this, &search, alive = std::weak_ptr<int>(alive_), generation,
           results](project::FileReadService::Completion done) {
            if (alive.lock() == nullptr || done.status == project::FileReadService::Status::Cancelled ||
                search.current->load() != generation) {
              return;
            }
            ApplySearch(search, std::move(*results));
          },
      .read_path = false,
  });
}

NotesService::SearchResults NotesService::RunSearch(const SearchInputs& inputs) {
  SearchResults results;
  const auto stale = [&inputs] { return inputs.current->load() != inputs.generation; };
  std::unordered_map<std::string, const OpenNoteSnapshot*> open;
  for (const OpenNoteSnapshot& note : inputs.open_notes) {
    open.emplace(note.path.lexically_normal().string(), &note);
  }
  std::string text;
  const auto line_of = [&](const std::filesystem::path& note) -> std::optional<std::string> {
    if (const auto it = open.find(note.lexically_normal().string()); it != open.end()) {
      text = it->second->serialize();
    } else if (!inputs.read_note || !inputs.read_note(note, text)) {
      return std::nullopt;
    }
    return notes::FirstMatchingLine(text, inputs.query);
  };
  const auto names_in = [&inputs](const std::filesystem::path& folder) {
    std::vector<std::string> names;
    for (notes::NoteEntry& entry : inputs.list_scope ? inputs.list_scope(folder) : std::vector<notes::NoteEntry>{}) {
      names.push_back(std::move(entry.name));
    }
    return names;
  };
  for (const auto& [folder, lines] : {std::pair{&inputs.project_folder, &results.project_lines},
                                      std::pair{&inputs.general_folder, &results.general_lines}}) {
    for (std::string& name : names_in(*folder)) {
      if (stale()) {
        return {};
      }
      if (std::optional<std::string> line = line_of(notes::NotePath(*folder, name))) {
        lines->emplace(std::move(name), std::move(*line));
      }
    }
  }
  const std::vector<std::string> keys =
      inputs.list_project_keys ? inputs.list_project_keys(inputs.projects_folder) : std::vector<std::string>{};
  for (const std::string& key : keys) {
    if (key == inputs.own_key) {
      continue;
    }
    const std::filesystem::path folder = inputs.projects_folder / key;
    for (std::string& name : names_in(folder)) {
      if (stale()) {
        return {};
      }
      std::filesystem::path note = notes::NotePath(folder, name);
      std::optional<std::string> line = line_of(note);
      if (line.has_value() || util::FindCaseInsensitiveAscii(name, inputs.query) != std::string_view::npos) {
        results.others.push_back(
            SearchHit{.path = std::move(note), .name = std::move(name), .project_key = key, .line = std::move(line)});
      }
    }
  }
  return results;
}

void NotesService::ApplySearch(NoteSearch& search, SearchResults results) {
  for (SearchHit& hit : results.others) {
    hit.project_label = SectionLabel(Scope{.kind = notes::ScopeKind::Project, .project_key = hit.project_key});
  }
  search.results = std::move(results);
  search.complete = true;
  if (&search == &finder_) {
    DeliverFoundNotes();
  } else if (operations_.listing_changed) {
    operations_.listing_changed({});
  }
}

namespace {

void DropSectionsWithoutMatches(std::vector<plugin::PluginHost::SidebarItem>& rows) {
  std::vector<plugin::PluginHost::SidebarItem> kept;
  kept.reserve(rows.size());
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const bool header_without_rows = rows[i].depth == 0 && (i + 1 == rows.size() || rows[i + 1].depth == 0);
    if (!header_without_rows) {
      kept.push_back(std::move(rows[i]));
    }
  }
  rows = std::move(kept);
}

}

std::vector<plugin::PluginHost::SidebarItem> NotesService::Rows() {
  EnsureListing();
  std::vector<plugin::PluginHost::SidebarItem> rows;
  if (!project_.scope.has_value()) {
    return rows;
  }
  const NotesSectionsState sections =
      filter_.query.empty() && operations_.sections ? operations_.sections() : NotesSectionsState{};
  AppendSection(rows, project_, kProjectSectionId, SectionLabel(*project_.scope), sections.project_collapsed);
  AppendSection(rows, general_, kGeneralSectionId, std::string(kGeneralSectionLabel), sections.general_collapsed);
  AppendOtherProjects(rows);
  if (!filter_.query.empty() && filter_.complete) {
    DropSectionsWithoutMatches(rows);
  }
  return rows;
}

bool NotesService::ActivateRow(const plugin::PluginHost::SidebarItem& row, KeyboardAfterOpen keyboard) {
  if (row.depth == 0) {
    if (!ToggleRow(row)) {
      return false;
    }
    if (operations_.listing_changed) {
      operations_.listing_changed({});
    }
    return true;
  }
  if (row.path.empty()) {
    return false;
  }
  OpenNote(row.path, keyboard);
  return true;
}

bool NotesService::ToggleRow(const plugin::PluginHost::SidebarItem& row) {
  if (!operations_.sections || !filter_.query.empty()) {
    return false;
  }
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
