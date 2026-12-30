#include "workspace/notes/NotesFolderListings.h"

#include <algorithm>
#include <atomic>
#include <optional>
#include <set>
#include <utility>

#include "platform/FileWatcher.h"
#include "util/InvokeIfSet.h"
#include "workspace/notes/NotesWork.h"

namespace microide::workspace {

namespace notes = project::notes;

struct NotesFolderListings::Watch : std::enable_shared_from_this<Watch> {
  platform::FileTreeWatcher watcher;
  std::atomic<std::uint64_t> epoch{0};
};

NotesFolderListings::NotesFolderListings(project::FileWriteService& writes, Inputs inputs)
    : writes_(writes), inputs_(std::move(inputs)), watch_(std::make_shared<Watch>()) {
  watch_->watcher.SetEntryFilter(
      [](const std::filesystem::path&, platform::PathType type) { return type != platform::PathType::Directory; });
  watch_->watcher.SetWakeCallback([this, writes = &writes_, alive = std::weak_ptr<int>(alive_)]() {
    writes->Begin([this, alive]() -> project::FileWriteService::Continuation {
      return [this, alive]() {
        if (alive.lock() != nullptr && showing_) {
          if (inputs_.sync_works()) {
            owed_ = true;
          } else {
            Rescan();
          }
          util::InvokeIfSet(inputs_.sync_rescan);
        }
      };
    });
  });
}

NotesFolderListings::~NotesFolderListings() {
  ++watch_->epoch;
  watch_->watcher.SetWakeCallback({});
  watch_->watcher.Clear();
}

void NotesFolderListings::SetShowing(bool showing) {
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

void NotesFolderListings::WindowFocusGained() {
  if (showing_ && !watches_natively_) {
    Rescan();
  }
}

void NotesFolderListings::WatchAgainIfPolling() {
  if (showing_ && !watches_natively_) {
    ArmWatch();
  }
}

std::vector<std::filesystem::path> NotesFolderListings::WatchedFolders() const { return watch_->watcher.roots(); }

std::vector<std::filesystem::path> NotesFolderListings::FoldersToWatch() const {
  const std::filesystem::path root = notes::NotesRoot();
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
      if (inputs_.expanded(child_folder)) {
        pending.push_back(std::move(child_folder));
      }
    }
  }
  std::ranges::sort(watched);
  return watched;
}

void NotesFolderListings::ArmWatchIfChanged() {
  if (showing_ && FoldersToWatch() != armed_folders_) {
    ArmWatch();
  }
}

void NotesFolderListings::ArmWatch() {
  armed_folders_ = FoldersToWatch();
  const std::uint64_t epoch = ++watch_->epoch;
  BeginGuardedNotesWork(
      writes_, alive_, [this, watch = watch_, epoch, folders = armed_folders_]() mutable -> std::function<void()> {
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

void NotesFolderListings::Rescan() {
  owed_ = false;
  if (!inputs_.has_project()) {
    return;
  }
  ArmWatch();
  std::vector<std::string> reachable;
  for (const std::filesystem::path& folder_path : armed_folders_) {
    if (std::optional<std::string> folder = notes::NotesFolderOf(folder_path, notes::NotesRoot())) {
      reachable.push_back(std::move(*folder));
    }
  }
  std::erase_if(folders_, [&reachable](const auto& entry) {
    return std::ranges::find(reachable, entry.first) == reachable.end();
  });
  for (const std::string& folder : reachable) {
    FolderState& state = folders_[folder];
    state.stale = true;
    if (!state.loading) {
      Load(folder);
    }
  }
  util::InvokeIfSet(inputs_.rescanned);
}

void NotesFolderListings::Ensure() {
  if (!inputs_.has_project()) {
    return;
  }
  if (owed_ && !inputs_.sync_works()) {
    Rescan();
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
      if (inputs_.expanded(child_folder)) {
        pending.push_back(std::move(child_folder));
      }
    }
  }
  ArmWatchIfChanged();
}

void NotesFolderListings::MarkStale() {
  if (inputs_.sync_works()) {
    owed_ = true;
    return;
  }
  for (auto& [folder, state] : folders_) {
    state.stale = true;
  }
}

const NotesFolderListings::FolderListing* NotesFolderListings::Listing(std::string_view folder) const {
  const auto state = folders_.find(folder);
  return state != folders_.end() && state->second.loaded ? &state->second.listing : nullptr;
}

NotesFolderListings::FolderListing* NotesFolderListings::Edit(std::string_view folder) {
  const auto state = folders_.find(folder);
  return state != folders_.end() ? &state->second.listing : nullptr;
}

void NotesFolderListings::ForEachLoaded(
    const std::function<void(const std::string& folder, const FolderListing& listing)>& visit) const {
  for (const auto& [folder, state] : folders_) {
    if (state.loaded) {
      visit(folder, state.listing);
    }
  }
}

void NotesFolderListings::Load(const std::string& folder) {
  FolderState& state = folders_[folder];
  state.loading = true;
  state.stale = false;
  const std::uint64_t generation = state.generation = ++generation_;
  BeginGuardedNotesWork(writes_, alive_,
                        [this, list = inputs_.list_folder, folder_path = notes::FolderPath(notes::NotesRoot(), folder),
                         folder, generation]() -> std::function<void()> {
                          FolderListing found =
                              folder_path.empty() || !list ? FolderListing{} : list(folder_path);
                          return [this, folder, generation, found = std::move(found)]() mutable {
                            const auto state = folders_.find(folder);
                            if (state == folders_.end() || state->second.generation != generation) {
                              return;
                            }
                            const bool changed = !state->second.loaded || state->second.listing != found;
                            state->second.listing = std::move(found);
                            state->second.loaded = true;
                            state->second.loading = false;
                            if (changed) {
                              util::InvokeIfSet(inputs_.changed);
                            }
                            Ensure();
                          };
                        });
}

void NotesFolderListings::RecordCreatedNote(const std::string& folder, std::string name) {
  const auto state = folders_.find(folder);
  if (state == folders_.end() || !state->second.loaded) {
    return;
  }
  std::vector<notes::NoteEntry>& listed = state->second.listing.notes;
  std::erase_if(listed, [&name](const notes::NoteEntry& entry) { return entry.name == name; });
  listed.insert(listed.begin(),
                notes::NoteEntry{.name = std::move(name), .modified = std::filesystem::file_time_type::clock::now()});
}

void NotesFolderListings::RecordCreatedFolder(const std::string& parent, std::string name) {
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

void NotesFolderListings::Forget(std::string_view folder) {
  std::erase_if(folders_, [folder](const auto& entry) { return notes::IsSameOrInsideFolder(folder, entry.first); });
}

void NotesFolderListings::ReplaceFolderPrefix(std::string_view from, std::string_view to) {
  std::map<std::string, FolderState, std::less<>> moved;
  for (auto it = folders_.begin(); it != folders_.end();) {
    if (notes::IsSameOrInsideFolder(from, it->first)) {
      FolderState state = std::move(it->second);
      state.stale = state.stale || state.loading;
      state.loading = false;
      moved.emplace(notes::MovedFolder(it->first, from, to), std::move(state));
      it = folders_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto& [folder, state] : moved) {
    folders_[folder] = std::move(state);
  }
}

}
