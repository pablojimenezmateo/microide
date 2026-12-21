#include "workspace/services/NotesService.h"

#include "workspace/services/PromptSurfaceService.h"

#include <algorithm>
#include <atomic>
#include <ctime>
#include <span>
#include <unordered_map>
#include <utility>

#include "platform/FileWatcher.h"
#include "project/NoteHistory.h"
#include "util/InvokeIfSet.h"
#include "util/Parse.h"
#include "util/PathMatch.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"

namespace microide::workspace {

namespace notes = project::notes;
using TreeOp = project::FileWriteGate::TreeOp;

namespace {

constexpr std::string_view kNoNotesYet = "No notes yet.";
constexpr std::string_view kEmptyRowSuffix = ":empty";
constexpr std::size_t kRecentNotesListed = 100;
constexpr std::string_view kNoDataDirectory = "Notes need a data directory: set XDG_DATA_HOME or HOME";

std::string Quoted(std::string_view name) {
  std::string text = "“";
  text.append(name);
  text.append("”");
  return text;
}

std::string NoteNameOf(const std::filesystem::path& note) { return note.stem().string(); }

bool NewerFirst(const NotesService::NoteEntry& a, const NotesService::NoteEntry& b) {
  return a.modified != b.modified ? a.modified > b.modified : a.name < b.name;
}

std::string ReplaceFolderPrefixIn(std::string_view value, std::string_view from, std::string_view to) {
  std::string replaced(to);
  replaced.append(value.substr(from.size()));
  return replaced;
}

}

NotesService::Io NotesService::LocalIo() {
  return Io{
      .list_folder = [](const std::filesystem::path& folder) { return notes::ListFolder(folder); },
      .create_note = [](const std::filesystem::path& note,
                        std::error_code* error) { return notes::CreateNoteExclusive(note, error); },
      .create_folder = [](const std::filesystem::path& folder,
                          std::error_code* error) { return notes::CreateFolderExclusive(folder, error); },
      .rename_entry = [](const std::filesystem::path& from, const std::filesystem::path& to,
                         std::error_code* error) { return notes::RenameEntryExclusive(from, to, error); },
      .move_note = [](const std::filesystem::path& note, const std::filesystem::path& destination,
                      std::span<const notes::OpenNoteText> open_notes) {
        return notes::MoveNote(note, destination, open_notes);
      },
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
      .list_note_tree = [](const std::filesystem::path& root,
                           const std::function<bool()>& stop) { return notes::ListNoteTree(root, stop); },
      .list_folder_tree = [](const std::filesystem::path& root) { return notes::ListFolderTree(root); },
      .read_note = [](const std::filesystem::path& note,
                      std::string& text) { return util::ReadFileForTextSearch(note, text); },
  };
}

struct NotesService::Watch : std::enable_shared_from_this<Watch> {
  platform::FileTreeWatcher watcher;
  std::atomic<std::uint64_t> epoch{0};
};

NotesService::NotesService(project::FileWriteService& writes, project::FileReadService& reads, Services services,
                           Operations operations, Io io)
    : writes_(writes),
      reads_(reads),
      services_(services),
      operations_(std::move(operations)),
      io_(std::move(io)),
      watch_(std::make_shared<Watch>()) {
  watch_->watcher.SetEntryFilter(
      [](const std::filesystem::path&, platform::PathType type) { return type != platform::PathType::Directory; });
  watch_->watcher.SetWakeCallback([this, writes = &writes_, alive = std::weak_ptr<int>(alive_)]() {
    writes->Begin([this, alive]() -> project::FileWriteService::Continuation {
      return [this, alive]() {
        if (alive.lock() != nullptr && showing_) {
          Rescan();
          util::InvokeIfSet(operations_.sync_rescan);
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

const std::filesystem::path& NotesService::Root() { return notes::NotesRoot(); }

std::optional<std::string> NotesService::FolderOfPath(const std::filesystem::path& folder_path) {
  return notes::NotesFolderOf(folder_path);
}

std::string NotesService::FolderRowId(std::string_view folder) {
  std::string id(kFolderRowIdPrefix);
  id.append(folder);
  return id;
}

std::string NotesService::FolderDisplay(std::string_view folder) {
  if (folder.empty()) {
    return std::string(kNotesPlaceName);
  }
  std::string display;
  std::size_t start = 0;
  while (start <= folder.size()) {
    const std::size_t slash = folder.find('/', start);
    const std::size_t end = slash == std::string_view::npos ? folder.size() : slash;
    if (!display.empty()) {
      display.append(kHierarchySeparator);
    }
    display.append(folder.substr(start, end - start));
    start = end + 1;
  }
  return display;
}

std::string_view NotesService::NoteLabel::Place() const {
  return folders.empty() ? kNotesPlaceName : std::string_view(folders.back());
}

std::optional<NotesService::NoteLabel> NotesService::LabelOf(const std::filesystem::path& note) {
  const std::optional<std::string> folder = notes::NoteFolderOf(note);
  if (!folder.has_value()) {
    return std::nullopt;
  }
  NoteLabel label{.name = NoteNameOf(note)};
  std::size_t start = 0;
  while (!folder->empty() && start <= folder->size()) {
    const std::size_t slash = folder->find('/', start);
    const std::size_t end = slash == std::string::npos ? folder->size() : slash;
    label.folders.push_back(folder->substr(start, end - start));
    start = end + 1;
  }
  return label;
}

std::string NotesService::FolderForNew(const Target& target) {
  if (target.kind == TreeContextTargetKind::NoteRow) {
    return notes::NoteFolderOf(target.path).value_or(std::string());
  }
  if (target.kind == TreeContextTargetKind::NotesFolder) {
    return notes::NotesFolderOf(target.path).value_or(std::string());
  }
  return {};
}

bool NotesService::MovableTarget(const Target& target) {
  if (target.empty_row) {
    return false;
  }
  if (target.kind == TreeContextTargetKind::NoteRow) {
    return true;
  }
  if (target.kind != TreeContextTargetKind::NotesFolder) {
    return false;
  }
  const std::optional<std::string> folder = notes::NotesFolderOf(target.path);
  return folder.has_value() && !folder->empty();
}

NotesService::Target NotesService::TargetOf(const SidebarState& sidebar, const TreeContextMenuState& menu) {
  if (menu.open) {
    const bool on_notes =
        menu.target == TreeContextTargetKind::NoteRow || menu.target == TreeContextTargetKind::NotesFolder;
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
  return kind.has_value() ? Target{.kind = *kind, .path = row.path, .empty_row = row.empty_state} : Target{};
}

std::optional<TreeContextTargetKind> NotesService::TargetKindOf(const plugin::PluginHost::SidebarItem& row) {
  if (row.path.empty()) {
    return std::nullopt;
  }
  return row.collapsible || row.empty_state ? TreeContextTargetKind::NotesFolder : TreeContextTargetKind::NoteRow;
}

std::string NotesService::NoMatchSentence(std::string_view filter) {
  return "No notes match " + Quoted(filter) + ".";
}

std::string NotesService::DescribeRefusal(NameRefusal refusal, std::string_view name, bool folder) {
  const std::string_view noun = folder ? "folder" : "note";
  switch (refusal) {
    case NameRefusal::None:
      return {};
    case NameRefusal::Empty:
      return "Type a name for the " + std::string(noun) + ".";
    case NameRefusal::LeadingDot:
      return "A " + std::string(noun) + "'s name cannot start with a dot.";
    case NameRefusal::Slash:
      return "A " + std::string(noun) + "'s name cannot contain a slash.";
    case NameRefusal::ControlCharacter:
      return "A " + std::string(noun) + "'s name cannot contain a control character.";
    case NameRefusal::Reserved:
      return "A folder cannot be named " + Quoted(name) + ": that name holds a folder's attachments.";
    case NameRefusal::DuplicateNote:
      return "A note named " + Quoted(name) + " already exists here.";
    case NameRefusal::DuplicateFolder:
      return "A folder named " + Quoted(name) + " already exists here.";
  }
  return {};
}

bool NotesService::HasProject() const {
  return operations_.project_root && !operations_.project_root().empty();
}

NotesTreeState* NotesService::TreeState() const { return operations_.tree ? &operations_.tree() : nullptr; }

bool NotesService::Expanded(std::string_view folder) const {
  if (folder.empty()) {
    return true;
  }
  const NotesTreeState* tree = TreeState();
  return tree != nullptr && tree->expanded.contains(folder);
}

void NotesService::Expand(std::string_view folder) {
  NotesTreeState* tree = TreeState();
  if (tree == nullptr || folder.empty()) {
    return;
  }
  std::size_t end = 0;
  while (end != std::string_view::npos) {
    end = folder.find('/', end + 1);
    tree->expanded.emplace(folder.substr(0, end));
  }
}

bool NotesService::RevealNote(const std::filesystem::path& note) {
  const std::optional<std::string> folder = notes::NoteFolderOf(note);
  if (!folder.has_value()) {
    return false;
  }
  bool shown = true;
  for (std::string ancestor = *folder; !ancestor.empty(); ancestor = notes::ParentFolder(ancestor)) {
    shown = shown && Expanded(ancestor);
  }
  if (shown) {
    return false;
  }
  Expand(*folder);
  return true;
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
  armed_folders_.clear();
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

std::vector<std::filesystem::path> NotesService::FoldersToWatch() const {
  const std::filesystem::path root = Root();
  std::vector<std::filesystem::path> watched;
  if (root.empty()) {
    return watched;
  }
  std::vector<std::string> pending{std::string()};
  while (!pending.empty()) {
    const std::string folder = std::move(pending.back());
    pending.pop_back();
    watched.push_back(notes::FolderPath(root, folder));
    const auto state = folders_.find(folder);
    if (state == folders_.end() || !state->second.loaded) {
      continue;
    }
    for (const notes::FolderEntry& child : state->second.listing.folders) {
      std::string child_folder = notes::ChildFolder(folder, child.name);
      if (Expanded(child_folder)) {
        pending.push_back(std::move(child_folder));
      }
    }
  }
  std::ranges::sort(watched);
  return watched;
}

void NotesService::ArmWatchIfChanged() {
  if (showing_ && FoldersToWatch() != armed_folders_) {
    ArmWatch();
  }
}

void NotesService::ArmWatch() {
  armed_folders_ = FoldersToWatch();
  const std::uint64_t epoch = ++watch_->epoch;
  Dispatch([this, watch = watch_, epoch, folders = armed_folders_]() mutable -> std::function<void()> {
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
  if (!HasProject()) {
    return;
  }
  ArmWatch();
  std::vector<std::string> reachable;
  for (const std::filesystem::path& folder_path : armed_folders_) {
    if (std::optional<std::string> folder = notes::NotesFolderOf(folder_path, Root())) {
      reachable.push_back(std::move(*folder));
    }
  }
  std::erase_if(folders_, [&reachable](const auto& entry) {
    return std::ranges::find(reachable, entry.first) == reachable.end();
  });
  for (const std::string& folder : reachable) {
    Load(folder);
  }
  RestartSearches();
}

void NotesService::EnsureListing() {
  if (!HasProject()) {
    return;
  }
  std::vector<std::string> pending{std::string()};
  while (!pending.empty()) {
    const std::string folder = std::move(pending.back());
    pending.pop_back();
    FolderState& state = folders_[folder];
    if ((!state.loaded || state.stale) && !state.loading) {
      Load(folder);
    }
    if (!state.loaded) {
      continue;
    }
    for (const notes::FolderEntry& child : state.listing.folders) {
      std::string child_folder = notes::ChildFolder(folder, child.name);
      if (Expanded(child_folder)) {
        pending.push_back(std::move(child_folder));
      }
    }
  }
  ArmWatchIfChanged();
}

void NotesService::MarkListingStale() {
  for (auto& [folder, state] : folders_) {
    state.generation = ++listing_generation_;
    state.stale = true;
    state.loading = false;
  }
}

const NotesService::FolderListing* NotesService::Listing(std::string_view folder) const {
  const auto state = folders_.find(folder);
  return state != folders_.end() && state->second.loaded ? &state->second.listing : nullptr;
}

void NotesService::Load(const std::string& folder) {
  FolderState& state = folders_[folder];
  state.loading = true;
  const std::uint64_t generation = state.generation = ++listing_generation_;
  Dispatch([this, list = io_.list_folder, folder_path = notes::FolderPath(Root(), folder), folder, generation]() {
    FolderListing found = folder_path.empty() || !list ? FolderListing{} : list(folder_path);
    return [this, folder, generation, found = std::move(found)]() mutable {
      const auto state = folders_.find(folder);
      if (state == folders_.end() || state->second.generation != generation) {
        return;
      }
      const bool changed = !state->second.loaded || state->second.listing != found;
      if (folder.empty()) {
        MigrateLegacyLayoutIfListed(found);
      }
      state->second.listing = std::move(found);
      state->second.loaded = true;
      state->second.stale = false;
      state->second.loading = false;
      if (changed) {
        Changed();
      }
      EnsureListing();
    };
  });
}

void NotesService::MigrateLegacyLayoutIfListed(const FolderListing& root_listing) {
  if (legacy_layout_checked_ || !io_.migrate_legacy_layout || !NotesLayoutMigration::ListsOldFolders(root_listing)) {
    return;
  }
  legacy_layout_checked_ = true;
  Dispatch([this, migrate = io_.migrate_legacy_layout, root = Root()]() {
    NotesLayoutMigration::Result result = migrate(root);
    return [this, result = std::move(result)]() { FinishLegacyLayout(result); };
  });
}

void NotesService::FinishLegacyLayout(const NotesLayoutMigration::Result& result) {
  const std::filesystem::path root = Root();
  for (const notes::LegacyFolderMove& move : result.moves) {
    if (operations_.follow_rename) {
      operations_.follow_rename(notes::FolderPath(root, move.from), notes::FolderPath(root, move.to));
    }
  }
  if (!result.moves.empty() && !result.error && operations_.legacy_layout_moved) {
    operations_.legacy_layout_moved(result.moves);
  }
  if (std::optional<NotificationService::Request> notice = LegacyLayoutNotice(result)) {
    Notify(notice->tone, std::move(notice->message));
  } else if (!result.moves.empty()) {
    std::string moved = "Moved notes from the old layout: ";
    for (std::size_t index = 0; index < result.moves.size(); ++index) {
      moved.append(index == 0 ? "" : ", ")
          .append(Quoted(result.moves[index].from))
          .append(kDirectionArrow)
          .append(Quoted(result.moves[index].to));
    }
    Notify(NotificationService::Tone::Info, std::move(moved));
  }
  if (!result.moves.empty()) {
    MarkListingStale();
    EnsureListing();
    Changed();
  }
}

std::optional<NotificationService::Request> NotesService::LegacyLayoutNotice(const NotesLayoutMigration::Result& result) {
  if (result.error) {
    return NotificationService::Request{
        .tone = NotificationService::Tone::Error,
        .message = "Notes could not be moved to the new folder layout: " + util::DescribeWriteError(result.error) +
                   ". microide tries again at the next start."};
  }
  if (!result.left_behind.empty()) {
    return NotificationService::Request{
        .tone = NotificationService::Tone::Warning,
        .message = "An old notes folder stayed where it was, because a folder of its new name exists: " +
                   result.left_behind.front()};
  }
  return std::nullopt;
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

bool NotesService::RefuseWithoutAProject() {
  if (HasProject()) {
    return false;
  }
  Notify(NotificationService::Tone::Warning, std::string(kNotesNeedAProject));
  return true;
}

void NotesService::Changed(std::string_view select_row) {
  if (operations_.listing_changed) {
    operations_.listing_changed(select_row);
  }
}

void NotesService::Notify(NotificationService::Tone tone, std::string message) {
  if (operations_.notify) {
    operations_.notify(NotificationService::Request{.tone = tone, .message = std::move(message)});
  }
}

void NotesService::RecordCreatedNote(const std::string& folder, std::string name) {
  const auto state = folders_.find(folder);
  if (state == folders_.end() || !state->second.loaded) {
    return;
  }
  std::vector<NoteEntry>& listed = state->second.listing.notes;
  std::erase_if(listed, [&name](const NoteEntry& entry) { return entry.name == name; });
  listed.insert(listed.begin(),
                NoteEntry{.name = std::move(name), .modified = std::filesystem::file_time_type::clock::now()});
}

void NotesService::RecordCreatedFolder(const std::string& parent, std::string name) {
  const auto state = folders_.find(parent);
  if (state == folders_.end() || !state->second.loaded) {
    return;
  }
  std::vector<notes::FolderEntry>& listed = state->second.listing.folders;
  if (std::ranges::none_of(listed, [&name](const notes::FolderEntry& entry) { return entry.name == name; })) {
    listed.push_back(notes::FolderEntry{.name = std::move(name)});
    notes::SortFoldersByName(listed);
  }
}

void NotesService::ForgetFolderListings(std::string_view folder) {
  std::erase_if(folders_, [folder](const auto& entry) { return notes::IsSameOrInsideFolder(folder, entry.first); });
  if (NotesTreeState* tree = TreeState()) {
    std::erase_if(tree->expanded,
                  [folder](const std::string& entry) { return notes::IsSameOrInsideFolder(folder, entry); });
  }
}

void NotesService::ReplaceFolderPrefix(std::string_view from, std::string_view to) {
  std::map<std::string, FolderState, std::less<>> moved;
  for (auto it = folders_.begin(); it != folders_.end();) {
    if (notes::IsSameOrInsideFolder(from, it->first)) {
      moved.emplace(ReplaceFolderPrefixIn(it->first, from, to), std::move(it->second));
      it = folders_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto& [folder, state] : moved) {
    folders_[folder] = std::move(state);
  }
  if (NotesTreeState* tree = TreeState()) {
    std::set<std::string, std::less<>> expanded;
    for (const std::string& folder : tree->expanded) {
      expanded.insert(notes::IsSameOrInsideFolder(from, folder) ? ReplaceFolderPrefixIn(folder, from, to) : folder);
    }
    tree->expanded = std::move(expanded);
  }
}

NotesService::NameRefusal NotesService::ValidateIn(std::string_view folder, std::string_view name, bool for_folder,
                                                   std::string_view except) const {
  FolderListing listing;
  if (const FolderListing* listed = Listing(folder)) {
    listing = *listed;
  }
  if (!except.empty()) {
    if (for_folder) {
      std::erase_if(listing.folders, [except](const notes::FolderEntry& entry) { return entry.name == except; });
    } else {
      std::erase_if(listing.notes, [except](const NoteEntry& entry) { return entry.name == except; });
    }
  }
  return for_folder ? notes::ValidateFolderName(name, listing) : notes::ValidateNoteName(name, listing);
}

NotesService::NameRefusal NotesService::CreateNote(std::string_view folder, std::string_view name) {
  if (RefuseWithoutAProject()) {
    return NameRefusal::None;
  }
  const NameRefusal refusal = ValidateIn(folder, name, false, {});
  if (refusal != NameRefusal::None) {
    return refusal;
  }
  const std::filesystem::path folder_path = notes::FolderPath(Root(), folder);
  if (folder_path.empty()) {
    Notify(NotificationService::Tone::Error, std::string(kNoDataDirectory));
    return NameRefusal::None;
  }
  const std::filesystem::path note = notes::NotePath(folder_path, name);
  Dispatch([this, create = io_.create_note, note, folder = std::string(folder), name = std::string(name)]() {
    std::error_code error;
    const bool created = create(note, &error);
    return [this, created, error, note, folder, name]() {
      if (!created) {
        Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning : NotificationService::Tone::Error,
               error == std::errc::file_exists ? "A note named " + Quoted(name) + " already exists"
                                               : "Could not create the note " + Quoted(name) + ": " +
                                                     util::DescribeWriteError(error));
        return;
      }
      SyncWrote(note);
      RecordCreatedNote(folder, name);
      Expand(folder);
      if (showing_ && !watches_natively_) {
        ArmWatch();
      }
      if (HasProject() && operations_.open_note) {
        operations_.open_note(note, KeyboardAfterOpen::MovesToTheEditor);
      }
      Changed(note.string());
    };
  });
  return NameRefusal::None;
}

NotesService::NameRefusal NotesService::CreateFolder(std::string_view parent, std::string_view name) {
  if (RefuseWithoutAProject()) {
    return NameRefusal::None;
  }
  const NameRefusal refusal = ValidateIn(parent, name, true, {});
  if (refusal != NameRefusal::None) {
    return refusal;
  }
  const std::filesystem::path root = Root();
  if (root.empty()) {
    Notify(NotificationService::Tone::Error, std::string(kNoDataDirectory));
    return NameRefusal::None;
  }
  std::string folder = notes::ChildFolder(parent, name);
  const std::filesystem::path folder_path = notes::FolderPath(root, folder);
  Dispatch([this, create = io_.create_folder, folder_path, parent = std::string(parent), folder = std::move(folder),
            name = std::string(name)]() {
    std::error_code error;
    const bool created = create(folder_path, &error);
    return [this, created, error, folder_path, parent, folder, name]() {
      if (!created) {
        Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning : NotificationService::Tone::Error,
               error == std::errc::file_exists ? "A note or folder named " + Quoted(name) + " already exists"
                                               : "Could not create the folder " + Quoted(name) + ": " +
                                                     util::DescribeWriteError(error));
        return;
      }
      SyncTreeOps({TreeOp{.kind = TreeOp::Kind::CreateDirectory, .path = folder_path}});
      RecordCreatedFolder(parent, name);
      Expand(parent);
      Changed(FolderRowId(folder));
    };
  });
  return NameRefusal::None;
}

std::string NotesService::NamePromptDetail(PromptSurfaceState::Action action, const std::filesystem::path& path) {
  switch (action) {
    case PromptSurfaceState::Action::NewNote:
    case PromptSurfaceState::Action::NewNoteFolder:
      return "Create in " + FolderDisplay(notes::NotesFolderOf(path).value_or(std::string())) + ".";
    case PromptSurfaceState::Action::RenameNote:
      return "Enter a new name for " + (notes::IsNote(path) ? path.stem().string() : path.filename().string()) + ".";
    default:
      return {};
  }
}

std::string NotesService::CommitNamePrompt(PromptSurfaceState::Action action, const std::filesystem::path& path,
                                           std::string_view name) {
  const std::string folder = notes::NotesFolderOf(path).value_or(std::string());
  NameRefusal refusal = NameRefusal::None;
  bool names_a_folder = false;
  switch (action) {
    case PromptSurfaceState::Action::NewNote:
      refusal = CreateNote(folder, name);
      break;
    case PromptSurfaceState::Action::NewNoteFolder:
      names_a_folder = true;
      refusal = CreateFolder(folder, name);
      break;
    case PromptSurfaceState::Action::RenameNote:
      names_a_folder = !notes::IsNote(path);
      refusal = Rename(path, name);
      break;
    default:
      break;
  }
  return DescribeRefusal(refusal, name, names_a_folder);
}

void NotesService::OpenNote(const std::filesystem::path& note, KeyboardAfterOpen keyboard) {
  if (!RefuseWithoutAProject() && operations_.open_note) {
    operations_.open_note(note, keyboard);
  }
}

void NotesService::OpenQuickNote() {
  if (RefuseWithoutAProject()) {
    return;
  }
  const std::filesystem::path root = Root();
  if (root.empty()) {
    Notify(NotificationService::Tone::Error, std::string(kNoDataDirectory));
    return;
  }
  const std::filesystem::path note = notes::NotePath(root, notes::kQuickNoteName);
  Dispatch([this, create = io_.create_note, note]() {
    std::error_code error;
    const bool created = create(note, &error);
    return [this, created, error, note]() {
      if (!created && error != std::errc::file_exists) {
        Notify(NotificationService::Tone::Error,
               "Could not create the note " + Quoted(notes::kQuickNoteName) + ": " + util::DescribeWriteError(error));
        return;
      }
      if (created) {
        SyncWrote(note);
        RecordCreatedNote({}, std::string(notes::kQuickNoteName));
        Changed();
      }
      if (!HasProject()) {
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

void NotesService::SyncWrote(const std::filesystem::path& path) const {
  util::InvokeIfSet(operations_.sync_wrote, path);
}

void NotesService::SyncTreeOps(std::vector<TreeOp> ops) const {
  if (!ops.empty()) {
    util::InvokeIfSet(operations_.sync_tree_ops, std::move(ops));
  }
}

void NotesService::ExpectSync(std::vector<std::filesystem::path> paths) const {
  util::InvokeIfSet(operations_.sync_expect, std::move(paths));
}

NotesService::SyncSettle::SyncSettle(const NotesService& service, std::vector<std::filesystem::path> paths)
    : service_(service), paths_(std::move(paths)) {}

NotesService::SyncSettle::~SyncSettle() { util::InvokeIfSet(service_.operations_.sync_settle, std::move(paths_)); }

void NotesService::SyncMovedNote(const notes::NoteMove& moved) const {
  std::vector<TreeOp> ops{TreeOp{.kind = TreeOp::Kind::Rename, .path = moved.from, .new_path = moved.to}};
  const std::filesystem::path source = notes::AttachmentsFolder(moved.from.parent_path());
  for (const std::string& removed : moved.removed_from_source) {
    ops.push_back(TreeOp{.kind = TreeOp::Kind::Delete, .path = source / removed});
  }
  SyncTreeOps(std::move(ops));
  const std::filesystem::path target = notes::AttachmentsFolder(moved.to.parent_path());
  for (const std::string& copied : moved.copied_attachments) {
    SyncWrote(target / copied);
  }
  if (moved.rewrote_note) {
    SyncWrote(moved.to);
  }
}

void NotesService::FinishRename(const std::filesystem::path& from, const std::filesystem::path& to, bool folder) {
  SyncTreeOps({TreeOp{.kind = TreeOp::Kind::Rename, .path = from, .new_path = to}});
  if (operations_.follow_rename) {
    operations_.follow_rename(from, to);
  }
  Changed(folder ? FolderRowId(notes::NotesFolderOf(to, Root()).value_or(std::string())) : to.string());
}

NotesService::NameRefusal NotesService::Rename(const std::filesystem::path& path, std::string_view new_name) {
  const std::filesystem::path root = Root();
  if (const std::optional<std::string> folder = notes::NoteFolderOf(path, root)) {
    const std::string old_name = NoteNameOf(path);
    if (new_name == old_name) {
      return NameRefusal::None;
    }
    const NameRefusal refusal = ValidateIn(*folder, new_name, false, old_name);
    if (refusal != NameRefusal::None) {
      return refusal;
    }
    const std::filesystem::path target = notes::NotePath(path.parent_path(), new_name);
    ExpectSync({path, target});
    in_flight_.push_back(path);
    in_flight_.push_back(target);
    Dispatch([this, rename = io_.rename_entry, path, target, folder = *folder, old_name,
              name = std::string(new_name)]() {
      std::error_code error;
      const bool renamed = rename(path, target, &error);
      return [this, renamed, error, path, target, folder, old_name, name]() {
        const SyncSettle settle(*this, {path, target});
        std::erase(in_flight_, path);
        std::erase(in_flight_, target);
        if (!renamed) {
          Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning
                                                 : NotificationService::Tone::Error,
                 error == std::errc::file_exists ? "A note named " + Quoted(name) + " already exists"
                                                 : "Could not rename the note " + Quoted(old_name) + ": " +
                                                       util::DescribeWriteError(error));
          return;
        }
        if (const auto state = folders_.find(folder); state != folders_.end()) {
          for (NoteEntry& entry : state->second.listing.notes) {
            if (entry.name == old_name) {
              entry.name = name;
            }
          }
          notes::SortNewestFirst(state->second.listing.notes);
        }
        FinishRename(path, target, false);
      };
    });
    return NameRefusal::None;
  }
  const std::optional<std::string> folder = notes::NotesFolderOf(path, root);
  if (!folder.has_value() || folder->empty()) {
    return NameRefusal::None;
  }
  const std::string old_name(notes::FolderName(*folder));
  if (new_name == old_name) {
    return NameRefusal::None;
  }
  const std::string parent = notes::ParentFolder(*folder);
  const NameRefusal refusal = ValidateIn(parent, new_name, true, old_name);
  if (refusal != NameRefusal::None) {
    return refusal;
  }
  std::string renamed_folder = notes::ChildFolder(parent, new_name);
  const std::filesystem::path from = notes::FolderPath(root, *folder);
  const std::filesystem::path to = notes::FolderPath(root, renamed_folder);
  ExpectSync({from, to});
  in_flight_.push_back(from);
  in_flight_.push_back(to);
  Dispatch([this, rename = io_.rename_entry, from, to, parent, folder = *folder,
            renamed_folder = std::move(renamed_folder), old_name, name = std::string(new_name)]() {
    std::error_code error;
    const bool renamed = rename(from, to, &error);
    return [this, renamed, error, from, to, parent, folder, renamed_folder, old_name, name]() {
      const SyncSettle settle(*this, {from, to});
      std::erase(in_flight_, from);
      std::erase(in_flight_, to);
      if (!renamed) {
        Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning : NotificationService::Tone::Error,
               error == std::errc::file_exists ? "A note or folder named " + Quoted(name) + " already exists"
                                               : "Could not rename the folder " + Quoted(old_name) + ": " +
                                                     util::DescribeWriteError(error));
        return;
      }
      if (const auto state = folders_.find(parent); state != folders_.end()) {
        for (notes::FolderEntry& entry : state->second.listing.folders) {
          if (entry.name == old_name) {
            entry.name = name;
          }
        }
        notes::SortFoldersByName(state->second.listing.folders);
      }
      ReplaceFolderPrefix(folder, renamed_folder);
      FinishRename(from, to, true);
    };
  });
  return NameRefusal::None;
}

std::vector<NotesService::OpenNoteSnapshot> NotesService::OpenNotesUnder(const std::filesystem::path& folder_path) const {
  if (!operations_.open_note_texts) {
    return {};
  }
  return operations_.open_note_texts([folder = folder_path.lexically_normal()](const std::filesystem::path& open) {
    return open.parent_path().lexically_normal() == folder;
  });
}

std::vector<NotesService::UnsavedNoteWrite> NotesService::UnsavedWritesWithin(const std::filesystem::path& path) const {
  if (!operations_.unsaved_note_writes) {
    return {};
  }
  return operations_.unsaved_note_writes([trashed = path.lexically_normal()](const std::filesystem::path& open) {
    return util::NormalizedPathEqualsOrWithin(open.lexically_normal(), trashed);
  });
}

std::optional<std::string> NotesService::WriteUnsaved(std::vector<UnsavedNoteWrite>& writes) {
  std::optional<std::string> failure;
  for (UnsavedNoteWrite& unsaved : writes) {
    std::error_code error;
    if (!unsaved.write(&error) && !failure.has_value()) {
      failure = "the unsaved text of " + Quoted(NoteNameOf(unsaved.path)) +
                " could not be written: " + util::DescribeWriteError(error);
    }
  }
  return failure;
}

void NotesService::Land(std::vector<UnsavedNoteWrite>& writes) {
  for (UnsavedNoteWrite& unsaved : writes) {
    unsaved.land();
  }
}

void NotesService::DeleteNote(const std::filesystem::path& note) {
  const std::optional<std::string> listed_in = notes::NoteFolderOf(note);
  if (!listed_in.has_value()) {
    return;
  }
  const std::filesystem::path folder_path = note.parent_path();
  ExpectSync({note, notes::AttachmentsFolder(folder_path)});
  in_flight_.push_back(note);
  Dispatch([this, trash = io_.move_to_trash, orphans_of = io_.orphaned_attachments, note, folder_path,
            folder = *listed_in, open_notes = OpenNotesUnder(folder_path),
            unsaved = UnsavedWritesWithin(note)]() mutable {
    const std::optional<std::string> unwritten = WriteUnsaved(unsaved);
    std::vector<notes::OpenNoteText> texts;
    texts.reserve(open_notes.size());
    for (const OpenNoteSnapshot& open : open_notes) {
      texts.push_back(notes::OpenNoteText{.path = open.path, .text = open.serialize()});
    }
    const std::vector<std::string> orphans =
        orphans_of && !unwritten.has_value() ? orphans_of(folder_path, note, texts) : std::vector<std::string>{};
    platform::TrashOperationResult result =
        unwritten.has_value() ? platform::TrashOperationResult{.ok = false, .error_message = *unwritten} : trash(note);
    std::vector<std::string> kept;
    std::vector<TreeOp> trashed;
    if (result.ok) {
      trashed.push_back(TreeOp{.kind = TreeOp::Kind::Trash, .path = note});
      const std::filesystem::path attachments = notes::AttachmentsFolder(folder_path);
      for (const std::string& orphan : orphans) {
        if (trash(attachments / orphan).ok) {
          trashed.push_back(TreeOp{.kind = TreeOp::Kind::Trash, .path = attachments / orphan});
        } else {
          kept.push_back(orphan);
        }
      }
    }
    return [this, result = std::move(result), note, folder, kept = std::move(kept), trashed = std::move(trashed),
            unsaved = std::move(unsaved), folder_path]() mutable {
      const SyncSettle settle(*this, {note, notes::AttachmentsFolder(folder_path)});
      std::erase(in_flight_, note);
      const std::string name = NoteNameOf(note);
      if (!result.ok) {
        Land(unsaved);
        Notify(NotificationService::Tone::Error,
               "Could not move the note " + Quoted(name) + " to the trash: " + result.error_message);
        return;
      }
      SyncTreeOps(std::move(trashed));
      if (kept.empty()) {
        Notify(NotificationService::Tone::Info, "Moved " + Quoted(name) + " to the trash");
      } else {
        Notify(NotificationService::Tone::Warning,
               "Could not move the attachment " + Quoted(kept.front()) + " of the note " + Quoted(name) +
                   " to the trash");
      }
      if (const auto state = folders_.find(folder); state != folders_.end()) {
        std::erase_if(state->second.listing.notes, [&name](const NoteEntry& entry) { return entry.name == name; });
      }
      if (operations_.close_deleted) {
        operations_.close_deleted(note);
      }
      Land(unsaved);
      Changed();
    };
  });
}

void NotesService::DeleteFolder(const std::filesystem::path& folder_path, bool confirmed) {
  const std::optional<std::string> folder = notes::NotesFolderOf(folder_path);
  if (!folder.has_value() || folder->empty()) {
    return;
  }
  if (confirmed) {
    TrashFolder(folder_path);
    return;
  }
  Dispatch([this, list = io_.list_note_tree, folder_path, folder = *folder]() {
    const std::size_t count = list ? list(folder_path, {}).size() : 0;
    return [this, count, folder_path, folder]() {
      if (count == 0) {
        TrashFolder(folder_path);
        return;
      }
      const std::string noun = count == 1 ? "note" : "notes";
      services_.prompt_surfaces.OpenConfirmCommandPrompt(
          "notes-delete " + QuoteCommandArg(folder), "Move the folder " + Quoted(notes::FolderName(folder)) +
                                                         " and its " + std::to_string(count) + " " + noun +
                                                         " to the trash?");
    };
  });
}

void NotesService::TrashFolder(const std::filesystem::path& folder_path) {
  const std::optional<std::string> folder = notes::NotesFolderOf(folder_path);
  if (!folder.has_value() || folder->empty()) {
    return;
  }
  ExpectSync({folder_path});
  in_flight_.push_back(folder_path);
  Dispatch([this, trash = io_.move_to_trash, folder_path, folder = *folder,
            unsaved = UnsavedWritesWithin(folder_path)]() mutable {
    const std::optional<std::string> unwritten = WriteUnsaved(unsaved);
    platform::TrashOperationResult result =
        unwritten.has_value() ? platform::TrashOperationResult{.ok = false, .error_message = *unwritten}
                              : trash(folder_path);
    return [this, result = std::move(result), folder_path, folder, unsaved = std::move(unsaved)]() mutable {
      const SyncSettle settle(*this, {folder_path});
      std::erase(in_flight_, folder_path);
      const std::string name(notes::FolderName(folder));
      if (!result.ok) {
        Land(unsaved);
        Notify(NotificationService::Tone::Error,
               "Could not move the folder " + Quoted(name) + " to the trash: " + result.error_message);
        return;
      }
      SyncTreeOps({TreeOp{.kind = TreeOp::Kind::Trash, .path = folder_path}});
      Notify(NotificationService::Tone::Info, "Moved the folder " + Quoted(name) + " to the trash");
      if (const auto state = folders_.find(notes::ParentFolder(folder)); state != folders_.end()) {
        std::erase_if(state->second.listing.folders,
                      [&name](const notes::FolderEntry& entry) { return entry.name == name; });
      }
      ForgetFolderListings(folder);
      if (operations_.close_deleted) {
        operations_.close_deleted(folder_path);
      }
      Land(unsaved);
      Changed();
    };
  });
}

void NotesService::Move(const std::filesystem::path& path, std::string_view destination_folder) {
  if (RefuseWithoutAProject()) {
    return;
  }
  if (!destination_folder.empty() && !notes::IsNotesFolderPath(destination_folder)) {
    Notify(NotificationService::Tone::Warning, "There is no notes folder " + Quoted(destination_folder) + ".");
    return;
  }
  if (notes::IsNote(path)) {
    MoveNote(path, std::string(destination_folder));
  } else {
    MoveFolder(path, std::string(destination_folder));
  }
}

void NotesService::MoveNote(const std::filesystem::path& note, std::string destination) {
  const std::filesystem::path root = Root();
  const std::string source = notes::NoteFolderOf(note, root).value_or(std::string());
  const std::string name = NoteNameOf(note);
  if (source == destination) {
    Notify(NotificationService::Tone::Warning,
           Quoted(name) + " is already in " + FolderDisplay(destination) + ".");
    return;
  }
  const std::filesystem::path destination_path = notes::FolderPath(root, destination);
  std::vector<std::filesystem::path> touched{note, notes::AttachmentsFolder(note.parent_path()),
                                             destination_path / note.filename(),
                                             notes::AttachmentsFolder(destination_path)};
  ExpectSync(touched);
  in_flight_.push_back(note);
  Dispatch([this, move = io_.move_note, note, destination_path, touched = std::move(touched),
            open_notes = OpenNotesUnder(note.parent_path()), source, destination, name]() {
    std::vector<notes::OpenNoteText> texts;
    texts.reserve(open_notes.size());
    for (const OpenNoteSnapshot& open : open_notes) {
      texts.push_back(notes::OpenNoteText{.path = open.path, .text = open.serialize()});
    }
    notes::NoteMoveResult result =
        move ? move(note, destination_path, texts) : notes::NoteMoveResult{.error = std::make_error_code(std::errc::io_error)};
    return [this, result = std::move(result), note, source, destination, name, touched]() {
      const SyncSettle settle(*this, touched);
      std::erase(in_flight_, note);
      if (!result.moved.has_value()) {
        if (result.error == std::errc::file_exists) {
          const FolderListing* listing = Listing(destination);
          const bool folder = listing != nullptr &&
                              std::ranges::any_of(listing->folders, [&name](const notes::FolderEntry& entry) {
                                return entry.name == name;
                              });
          Notify(NotificationService::Tone::Warning, FolderDisplay(destination) + " already has a " +
                                                         (folder ? "folder" : "note") + " named " + Quoted(name) +
                                                         ".");
        } else {
          Notify(NotificationService::Tone::Error,
                 "Could not move the note " + Quoted(name) + ": " + util::DescribeWriteError(result.error));
        }
        return;
      }
      std::optional<NoteEntry> entry;
      if (const auto state = folders_.find(source); state != folders_.end()) {
        std::vector<NoteEntry>& listed = state->second.listing.notes;
        if (const auto found = std::ranges::find(listed, name, &NoteEntry::name); found != listed.end()) {
          entry = *found;
          listed.erase(found);
        }
      }
      if (const auto state = folders_.find(destination); state != folders_.end() && entry.has_value()) {
        state->second.listing.notes.push_back(*entry);
        std::ranges::sort(state->second.listing.notes, NewerFirst);
      }
      if (!result.moved->left_in_source.empty()) {
        Notify(NotificationService::Tone::Warning,
               "Could not remove the attachment " + Quoted(result.moved->left_in_source.front()) +
                   " from the note's old folder");
      }
      SyncMovedNote(*result.moved);
      if (operations_.follow_rename) {
        operations_.follow_rename(result.moved->from, result.moved->to);
      }
      if (!result.moved->renamed_attachments.empty() && !result.moved->rewrote_note && operations_.rewrite_links) {
        operations_.rewrite_links(result.moved->to, result.moved->renamed_attachments);
      }
      Expand(destination);
      Changed(result.moved->to.string());
    };
  });
}

void NotesService::MoveFolder(const std::filesystem::path& folder_path, std::string destination) {
  const std::filesystem::path root = Root();
  const std::optional<std::string> folder = notes::NotesFolderOf(folder_path, root);
  if (!folder.has_value() || folder->empty()) {
    return;
  }
  if (notes::IsSameOrInsideFolder(*folder, destination)) {
    Notify(NotificationService::Tone::Warning, "A folder cannot be moved into itself.");
    return;
  }
  const std::string parent = notes::ParentFolder(*folder);
  const std::string name(notes::FolderName(*folder));
  if (parent == destination) {
    Notify(NotificationService::Tone::Warning, Quoted(name) + " is already in " + FolderDisplay(destination) + ".");
    return;
  }
  std::string moved_folder = notes::ChildFolder(destination, name);
  const std::filesystem::path to = notes::FolderPath(root, moved_folder);
  ExpectSync({folder_path, to});
  in_flight_.push_back(folder_path);
  Dispatch([this, rename = io_.rename_entry, from = folder_path, to, folder = *folder, parent, destination,
            moved_folder = std::move(moved_folder), name]() {
    std::error_code error;
    const bool moved = rename(from, to, &error);
    return [this, moved, error, from, to, folder, parent, destination, moved_folder, name]() {
      const SyncSettle settle(*this, {from, to});
      std::erase(in_flight_, from);
      if (!moved) {
        Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning : NotificationService::Tone::Error,
               error == std::errc::file_exists
                   ? FolderDisplay(destination) + " already has a note or folder named " + Quoted(name) + "."
                   : "Could not move the folder " + Quoted(name) + ": " + util::DescribeWriteError(error));
        return;
      }
      if (const auto state = folders_.find(parent); state != folders_.end()) {
        std::erase_if(state->second.listing.folders,
                      [&name](const notes::FolderEntry& entry) { return entry.name == name; });
      }
      RecordCreatedFolder(destination, name);
      ReplaceFolderPrefix(folder, moved_folder);
      Expand(destination);
      FinishRename(from, to, true);
    };
  });
}

void NotesService::ListMoveDestinations(const std::filesystem::path& moving,
                                        std::function<void(std::vector<FolderPick>)> deliver) {
  const std::filesystem::path root = Root();
  const std::optional<std::string> note_folder = notes::NoteFolderOf(moving, root);
  const std::optional<std::string> folder = note_folder.has_value() ? std::nullopt : notes::NotesFolderOf(moving, root);
  Dispatch([list = io_.list_folder_tree, root, note_folder, folder, deliver = std::move(deliver)]() mutable {
    std::vector<std::string> folders = list && !root.empty() ? list(root) : std::vector<std::string>{};
    folders.insert(folders.begin(), std::string());
    return [note_folder, folder, folders = std::move(folders), deliver = std::move(deliver)]() {
      std::vector<FolderPick> picks;
      for (const std::string& candidate : folders) {
        const bool own_place = note_folder.has_value() ? candidate == *note_folder
                               : folder.has_value()
                                   ? notes::IsSameOrInsideFolder(*folder, candidate) ||
                                         candidate == notes::ParentFolder(*folder)
                                   : false;
        if (!own_place) {
          picks.push_back(FolderPick{.folder = candidate, .label = FolderDisplay(candidate)});
        }
      }
      deliver(std::move(picks));
    };
  });
}

void NotesService::ListHistory(const std::filesystem::path& note,
                               std::function<void(std::vector<VersionPick>)> deliver) {
  const std::filesystem::path root = Root();
  const std::string relative = note.lexically_normal().lexically_relative(root.lexically_normal()).generic_string();
  Dispatch([root, relative, deliver = std::move(deliver)]() mutable {
    std::vector<VersionPick> picks;
    for (const notes::NoteVersion& version : notes::ListVersions(root, relative)) {
      picks.push_back(VersionPick{.version = version.file, .label = notes::VersionLabel(version.replaced_ns)});
    }
    return [picks = std::move(picks), deliver = std::move(deliver)]() mutable { deliver(std::move(picks)); };
  });
}

std::optional<std::filesystem::path> NotesService::VersionNote(const std::filesystem::path& version) {
  const std::optional<std::string> owner = notes::VersionOwner(Root(), version);
  if (!owner.has_value()) {
    return std::nullopt;
  }
  return Root() / std::filesystem::path(*owner);
}

void NotesService::ReadVersion(const std::filesystem::path& version,
                               std::function<void(std::optional<VersionTexts>)> deliver) {
  const std::optional<std::filesystem::path> note = VersionNote(version);
  if (!note.has_value()) {
    deliver(std::nullopt);
    return;
  }
  Dispatch([version, note = *note, deliver = std::move(deliver)]() mutable {
    std::optional<VersionTexts> texts;
    std::optional<CompareInput> current = ReadFileCompareInput(note, true);
    std::optional<std::string> replaced = util::ReadTextFile(version);
    if (current.has_value() && replaced.has_value()) {
      const std::optional<std::int64_t> ns = util::ParseInt64(version.stem().string());
      texts = VersionTexts{
          .replaced = CompareInput{.content = std::move(*replaced),
                                   .label = note.filename().string() + std::string(kFactSeparator) +
                                            notes::VersionLabel(ns.value_or(0)),
                                   .path = {},
                                   .editable = false},
          .current = std::move(*current)};
    }
    return [texts = std::move(texts), deliver = std::move(deliver)]() mutable { deliver(std::move(texts)); };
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
  if (!notes::IsNote(note) || !operations_.open_note_document) {
    return false;
  }
  const std::filesystem::path folder = note.parent_path();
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
      for (const StoredAttachment& attachment : stored) {
        SyncWrote(notes::AttachmentsFolder(folder) / attachment.name);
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
      ExpectSync(orphans);
      Dispatch([this, discard, orphans = std::move(orphans)]() {
        for (const std::filesystem::path& orphan : orphans) {
          discard(orphan);
        }
        return [this, orphans]() {
          const SyncSettle settle(*this, orphans);
          std::vector<TreeOp> deleted;
          for (const std::filesystem::path& orphan : orphans) {
            deleted.push_back(TreeOp{.kind = TreeOp::Kind::Delete, .path = orphan});
          }
          SyncTreeOps(std::move(deleted));
        };
      });
    };
  });
  return true;
}

bool NotesService::MutationInFlight(const std::filesystem::path& note) const {
  return std::ranges::any_of(in_flight_, [&note](const std::filesystem::path& path) {
    return util::PathEqualsOrWithinNormalized(note, path);
  });
}

plugin::PluginHost::SidebarItem NotesService::FolderRow(const std::string& folder, int depth,
                                                       bool collapsed) const {
  return plugin::PluginHost::SidebarItem{.label = std::string(notes::FolderName(folder)),
                                         .path = notes::FolderPath(Root(), folder),
                                         .id = FolderRowId(folder),
                                         .depth = depth,
                                         .collapsible = true,
                                         .collapsed = collapsed};
}

plugin::PluginHost::SidebarItem NotesService::NoteRow(const std::string& folder, const std::string& name,
                                                     const std::string* line, int depth) const {
  std::filesystem::path note = notes::NotePath(Root(), folder, name);
  std::string row_id = note.string();
  std::optional<ReminderMark> reminder =
      operations_.reminder_mark ? operations_.reminder_mark(note) : std::optional<ReminderMark>{};
  const bool shows_reminder = reminder.has_value() && line == nullptr && !reminder->label.empty();
  return plugin::PluginHost::SidebarItem{
      .label = name,
      .detail = line != nullptr ? *line : shows_reminder ? std::move(reminder->label) : std::string(),
      .path = std::move(note),
      .id = std::move(row_id),
      .depth = depth,
      .detail_trailing = shows_reminder,
      .label_first = true,
      .mark = reminder.has_value() ? reminder->mark : plugin::PluginHost::SidebarItem::Mark::None};
}

void NotesService::AppendFolderRows(std::vector<plugin::PluginHost::SidebarItem>& rows, const std::string& folder,
                                    int depth) const {
  const FolderListing* listing = Listing(folder);
  if (listing == nullptr) {
    return;
  }
  for (const notes::FolderEntry& child : listing->folders) {
    const std::string child_folder = notes::ChildFolder(folder, child.name);
    const bool expanded = Expanded(child_folder);
    rows.push_back(FolderRow(child_folder, depth, !expanded));
    if (!expanded) {
      continue;
    }
    const FolderListing* child_listing = Listing(child_folder);
    if (child_listing != nullptr && child_listing->folders.empty() && child_listing->notes.empty()) {
      rows.push_back(plugin::PluginHost::SidebarItem{.label = std::string(kNoNotesYet),
                                                     .path = notes::FolderPath(Root(), child_folder),
                                                     .id = FolderRowId(child_folder) + std::string(kEmptyRowSuffix),
                                                     .depth = depth + 1,
                                                     .empty_state = true});
      continue;
    }
    AppendFolderRows(rows, child_folder, depth + 1);
  }
  for (const NoteEntry& note : listing->notes) {
    rows.push_back(NoteRow(folder, note.name, nullptr, depth));
  }
}

std::set<std::string, std::less<>> NotesService::ListedFolders() const {
  std::set<std::string, std::less<>> listed;
  std::vector<std::string> pending{std::string()};
  while (!pending.empty()) {
    const std::string folder = std::move(pending.back());
    pending.pop_back();
    const FolderListing* listing = Listing(folder);
    if (listing == nullptr || !Expanded(folder)) {
      continue;
    }
    for (const notes::FolderEntry& child : listing->folders) {
      std::string child_folder = notes::ChildFolder(folder, child.name);
      listed.insert(child_folder);
      pending.push_back(std::move(child_folder));
    }
  }
  return listed;
}

std::vector<NotesService::Match> NotesService::ProvisionalMatches() const {
  std::vector<Match> matches;
  const auto contains = [this](std::string_view text) {
    return util::FindCaseInsensitiveAscii(text, filter_.query) != std::string_view::npos;
  };
  const auto listed = [&matches](std::string_view folder, std::string_view name) {
    return std::ranges::any_of(matches,
                               [&](const Match& match) { return match.folder == folder && match.name == name; });
  };
  for (const Match& previous : filter_.results) {
    if (contains(previous.name)) {
      matches.push_back(Match{.folder = previous.folder, .name = previous.name, .modified = previous.modified});
    } else if (previous.line.has_value() && contains(*previous.line)) {
      matches.push_back(previous);
    }
  }
  for (const auto& [folder, state] : folders_) {
    if (!state.loaded) {
      continue;
    }
    for (const NoteEntry& note : state.listing.notes) {
      if (contains(note.name) && !listed(folder, note.name)) {
        matches.push_back(Match{.folder = folder, .name = note.name, .modified = note.modified});
      }
    }
  }
  return matches;
}

std::vector<NotesService::TreeEntry> NotesService::OrderAsTree(const std::vector<Match>& matches,
                                                               const std::set<std::string, std::less<>>& kept_folders) {
  std::set<std::string, std::less<>> folders;
  const auto add_with_ancestors = [&folders](std::string folder) {
    while (!folder.empty() && folders.insert(folder).second) {
      folder = notes::ParentFolder(folder);
    }
  };
  for (const std::string& folder : kept_folders) {
    add_with_ancestors(folder);
  }
  std::map<std::string, std::vector<const Match*>, std::less<>> notes_in;
  for (const Match& match : matches) {
    add_with_ancestors(match.folder);
    notes_in[match.folder].push_back(&match);
  }
  std::map<std::string, std::vector<notes::FolderEntry>, std::less<>> children;
  for (const std::string& folder : folders) {
    children[notes::ParentFolder(folder)].push_back(notes::FolderEntry{.name = std::string(notes::FolderName(folder))});
  }
  std::vector<TreeEntry> ordered;
  const std::function<void(const std::string&, int)> emit = [&](const std::string& folder, int depth) {
    if (auto child_list = children.find(folder); child_list != children.end()) {
      notes::SortFoldersByName(child_list->second);
      for (const notes::FolderEntry& child : child_list->second) {
        std::string child_folder = notes::ChildFolder(folder, child.name);
        ordered.push_back(TreeEntry{.folder = true, .path = child_folder, .depth = depth});
        emit(child_folder, depth + 1);
      }
    }
    if (auto listed = notes_in.find(folder); listed != notes_in.end()) {
      std::ranges::sort(listed->second, [](const Match* a, const Match* b) {
        return a->modified != b->modified ? a->modified > b->modified : a->name < b->name;
      });
      for (const Match* match : listed->second) {
        ordered.push_back(TreeEntry{.folder = false, .path = folder, .match = match, .depth = depth});
      }
    }
  };
  emit({}, 0);
  return ordered;
}

void NotesService::AppendFilteredRows(std::vector<plugin::PluginHost::SidebarItem>& rows) {
  const std::vector<Match> provisional = filter_.complete ? std::vector<Match>{} : ProvisionalMatches();
  const std::vector<Match>& matches = filter_.complete ? filter_.results : provisional;
  const std::set<std::string, std::less<>> kept =
      filter_.complete ? std::set<std::string, std::less<>>{} : filter_listed_folders_;
  std::set<std::string, std::less<>> listed_folders;
  for (const TreeEntry& entry : OrderAsTree(matches, kept)) {
    if (entry.folder) {
      listed_folders.insert(entry.path);
      rows.push_back(FolderRow(entry.path, entry.depth, false));
    } else {
      rows.push_back(NoteRow(entry.path, entry.match->name,
                             entry.match->line.has_value() ? &*entry.match->line : nullptr, entry.depth));
    }
  }
  filter_listed_folders_ = std::move(listed_folders);
}

void NotesService::SetFilter(std::string query) {
  if (query == filter_.query) {
    return;
  }
  if (filter_.query.empty()) {
    filter_listed_folders_ = ListedFolders();
  }
  filter_.query = std::move(query);
  if (filter_.query.empty()) {
    filter_.results.clear();
    filter_listed_folders_.clear();
  }
  StartSearch(filter_);
  Changed();
}

void NotesService::FindNotes(std::string query, std::function<void(std::vector<NoteMatch>)> deliver) {
  finder_.query = std::move(query);
  finder_.recent = finder_.query.empty();
  finder_deliver_ = std::move(deliver);
  StartSearch(finder_);
  Dispatch([this] { return std::function<void()>([this] { DeliverFoundNotes(); }); });
}

std::vector<NotesService::NoteMatch> NotesService::FoundNotes() const {
  const std::filesystem::path root = Root();
  std::vector<NoteMatch> found;
  const auto add = [&](const Match& match) {
    found.push_back(NoteMatch{.path = notes::NotePath(notes::FolderPath(root, match.folder), match.name),
                              .name = match.name,
                              .place = FolderDisplay(match.folder),
                              .line = match.line.value_or(std::string())});
  };
  if (finder_.recent) {
    for (const Match& match : finder_.results) {
      add(match);
    }
    return found;
  }
  for (const TreeEntry& entry : OrderAsTree(finder_.results, {})) {
    if (!entry.folder) {
      add(*entry.match);
    }
  }
  return found;
}

void NotesService::DeliverFoundNotes() {
  if (!finder_deliver_ || !finder_.complete) {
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
  bool recent = false;
  std::uint64_t generation = 0;
  std::shared_ptr<const std::atomic<std::uint64_t>> current;
  std::filesystem::path root;
  std::vector<NotesService::OpenNoteSnapshot> open_notes;
  std::function<std::vector<notes::TreeNote>(const std::filesystem::path&, const std::function<bool()>&)> list_tree;
  std::function<bool(const std::filesystem::path&, std::string&)> read_note;
};

void NotesService::StartSearch(NoteSearch& search) {
  const std::uint64_t generation = ++*search.current;
  search.complete = true;
  if (!HasProject() || (search.query.empty() && !search.recent)) {
    search.results.clear();
    return;
  }
  search.complete = false;
  auto inputs = std::make_shared<SearchInputs>(SearchInputs{
      .query = search.query,
      .recent = search.recent && search.query.empty(),
      .generation = generation,
      .current = search.current,
      .root = Root(),
      .open_notes = operations_.open_note_texts && !search.query.empty()
                        ? operations_.open_note_texts([](const std::filesystem::path& note) {
                            return notes::IsNote(note);
                          })
                        : std::vector<OpenNoteSnapshot>{},
      .list_tree = io_.list_note_tree,
      .read_note = io_.read_note,
  });
  auto results = std::make_shared<std::vector<Match>>();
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

std::vector<NotesService::Match> NotesService::RunSearch(const SearchInputs& inputs) {
  const auto stale = [&inputs] { return inputs.current->load() != inputs.generation; };
  std::vector<notes::TreeNote> tree =
      inputs.list_tree && !inputs.root.empty() ? inputs.list_tree(inputs.root, stale) : std::vector<notes::TreeNote>{};
  std::vector<Match> results;
  if (stale()) {
    return results;
  }
  if (inputs.recent) {
    std::ranges::sort(tree, [](const notes::TreeNote& a, const notes::TreeNote& b) {
      return a.modified != b.modified ? a.modified > b.modified : a.name < b.name;
    });
    if (tree.size() > kRecentNotesListed) {
      tree.resize(kRecentNotesListed);
    }
    for (notes::TreeNote& note : tree) {
      results.push_back(Match{.folder = std::move(note.folder), .name = std::move(note.name), .modified = note.modified});
    }
    return results;
  }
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
  for (notes::TreeNote& note : tree) {
    if (stale()) {
      return {};
    }
    std::optional<std::string> line = line_of(notes::NotePath(notes::FolderPath(inputs.root, note.folder), note.name));
    if (line.has_value() || util::FindCaseInsensitiveAscii(note.name, inputs.query) != std::string_view::npos) {
      results.push_back(Match{.folder = std::move(note.folder),
                              .name = std::move(note.name),
                              .modified = note.modified,
                              .line = std::move(line)});
    }
  }
  return results;
}

void NotesService::ApplySearch(NoteSearch& search, std::vector<Match> results) {
  search.results = std::move(results);
  search.complete = true;
  if (&search == &finder_) {
    DeliverFoundNotes();
  } else {
    Changed();
  }
}

std::vector<plugin::PluginHost::SidebarItem> NotesService::Rows() {
  EnsureListing();
  std::vector<plugin::PluginHost::SidebarItem> rows;
  if (!HasProject()) {
    return rows;
  }
  if (std::optional<SyncLine> sync = operations_.sync_line ? operations_.sync_line() : std::nullopt) {
    rows.push_back(plugin::PluginHost::SidebarItem{
        .label = std::move(sync->text), .id = std::string(kSyncRowId), .depth = 0, .status = sync->status});
  }
  if (!filter_.query.empty()) {
    AppendFilteredRows(rows);
    return rows;
  }
  const FolderListing* root = Listing({});
  if (root == nullptr) {
    return rows;
  }
  if (root->folders.empty() && root->notes.empty()) {
    rows.push_back(plugin::PluginHost::SidebarItem{.label = std::string(kNoNotesYet),
                                                   .path = Root(),
                                                   .id = std::string(kRootEmptyRowId),
                                                   .depth = 0,
                                                   .empty_state = true});
    return rows;
  }
  AppendFolderRows(rows, {}, 0);
  return rows;
}

bool NotesService::ActivateRow(const plugin::PluginHost::SidebarItem& row, KeyboardAfterOpen keyboard) {
  if (row.id == kSyncRowId) {
    util::InvokeIfSet(operations_.sync_now);
    return true;
  }
  if (row.collapsible) {
    if (!ToggleRow(row)) {
      return false;
    }
    Changed();
    return true;
  }
  if (row.path.empty() || row.empty_state) {
    return false;
  }
  OpenNote(row.path, keyboard);
  return true;
}

bool NotesService::ToggleRow(const plugin::PluginHost::SidebarItem& row) {
  NotesTreeState* tree = TreeState();
  if (tree == nullptr || !row.collapsible || !filter_.query.empty()) {
    return false;
  }
  const std::optional<std::string> folder = notes::NotesFolderOf(row.path);
  if (!folder.has_value() || folder->empty()) {
    return false;
  }
  if (!tree->expanded.erase(*folder)) {
    tree->expanded.insert(*folder);
  }
  return true;
}

}
