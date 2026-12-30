#include "project/remote/MirrorDeleter.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <utility>

#include "platform/Trash.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/TreeFiles.h"

namespace microide::project::remote {

void ForgetRemovedOnHost(const MirrorStore& store, const std::string& path,
                         const std::function<void(std::string_view, MirrorStore::Entry)>& put_entry,
                         const std::function<void(std::string_view)>& erase_entry) {
  const MirrorStore::Entry* held = store.Find(path);
  MirrorStore::Entry made_again;
  if (held == nullptr || !held->push_pending ||
      store.CheckLocal(path, made_again) == MirrorStore::LocalState::Missing) {
    erase_entry(path);
    return;
  }
  made_again.push_pending = true;
  put_entry(path, std::move(made_again));
}

MirrorDeleter::MirrorDeleter(RemoteWorkspace& workspace, MirrorStore& store, Ledgers ledgers, Policy policy,
                             Engine engine)
    : workspace_(workspace),
      store_(store),
      recently_deleted_(ledgers.recently_deleted),
      held_deletes_(ledgers.held_deletes),
      removed_on_host_(ledgers.removed_on_host),
      trash_failures_(ledgers.trash_failures),
      policy_(std::move(policy)),
      engine_(std::move(engine)) {}

bool MirrorDeleter::DeleteTreeOnHost(const std::string& path) {
  using TreeOp = RemoteWorkspace::TreeOp;
  using Status = RemoteWorkspace::WriteResult::Status;
  struct Item {
    std::string path;
    Precondition expect;
    RemoteWorkspace::WriteResult result;
  };
  struct Batch {
    std::mutex mutex;
    std::condition_variable done;
    std::vector<Item> items;
    std::size_t outstanding = 0;
  };
  auto batch = std::make_shared<Batch>();
  const auto& entries = store_.entries();
  const std::string prefix = path + "/";
  for (auto it = entries.lower_bound(path);
       it != entries.end() && (it->first == path || it->first.rfind(prefix, 0) == 0); ++it) {
    const MirrorStore::Entry& entry = it->second;
    const Precondition expect =
        entry.base.has_value() ? Precondition::Of(*entry.base)
        : entry.has_remote && entry.remote.kind == ManifestEntryKind::File ? Precondition::Of(entry.remote.hash)
                                                                           : Precondition::Anything();
    batch->items.push_back(Item{.path = it->first, .expect = expect, .result = {}});
  }
  batch->outstanding = batch->items.size();
  for (std::size_t i = 0; i < batch->items.size(); ++i) {
    workspace_.ApplyTreeOp(TreeOp::Delete, batch->items[i].path, {}, batch->items[i].expect,
                           [batch, i](RemoteWorkspace::WriteResult result) {
                             std::lock_guard lock(batch->mutex);
                             batch->items[i].result = std::move(result);
                             --batch->outstanding;
                             batch->done.notify_all();
                           });
  }
  {
    std::unique_lock lock(batch->mutex);
    if (!batch->done.wait_for(lock, std::chrono::seconds(120), [&] { return batch->outstanding == 0; })) {
      return false;
    }
  }
  bool unreachable = false;
  bool kept = false;
  std::vector<std::string> removed;
  std::uint64_t removed_as_of = 0;
  std::set<std::string> directories;
  const bool directory = batch->items.empty() || batch->items.size() > 1 || batch->items.front().path != path;
  {
    std::lock_guard path_lock(store_.PathLock(path));
    for (Item& item : batch->items) {
      if (directory) {
        for (std::size_t slash = item.path.rfind('/'); slash != std::string::npos && slash > path.size();
             slash = item.path.rfind('/', slash - 1)) {
          directories.insert(item.path.substr(0, slash));
        }
      }
      if (item.result.unreachable) {
        unreachable = true;
        continue;
      }
      const MirrorStore::Entry* held = store_.Find(item.path);
      if (held == nullptr) {
        continue;
      }
      if (item.result.status == Status::Ok ||
          (item.result.status == Status::Conflict && !item.result.hash.has_value())) {
        ForgetRemovedOnHost(store_, item.path, engine_.put_entry, engine_.erase_entry);
        removed.push_back(item.path);
        removed_as_of = std::max(removed_as_of, item.result.manifest_id);
      } else if (item.result.status == Status::Conflict) {
        MirrorStore::Entry entry = *held;
        entry.conflict = true;
        entry.push_pending = false;
        engine_.put_entry(item.path, std::move(entry));
        kept = true;
      } else {
        engine_.set_error(item.result.error);
      }
    }
  }
  const auto note_removed_files = [&]() {
    for (const std::string& file : removed) {
      removed_on_host_.Note(file, removed_as_of);
    }
  };
  if (unreachable || !directory) {
    note_removed_files();
    return !unreachable;
  }
  directories.insert(path);
  std::vector<std::string> ordered(directories.begin(), directories.end());
  std::sort(ordered.begin(), ordered.end(),
            [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
  for (const std::string& dir : ordered) {
    const auto result = workspace_.ApplyTreeOpSync(TreeOp::Delete, dir, {}, Precondition::Anything());
    if (result.unreachable) {
      note_removed_files();
      return false;
    }
    if (result.status == Status::Error && !kept) {
      engine_.set_error(result.error);
    }
    if (dir == path && result.status == Status::Ok) {
      removed_on_host_.Note(path, std::max(removed_as_of, result.manifest_id));
      return true;
    }
  }
  note_removed_files();
  return true;
}

void MirrorDeleter::DeleteHere(const std::vector<std::string>& paths, bool undoable) {
  if (paths.empty()) {
    return;
  }
  std::vector<std::string> removed;
  for (const std::string& path : paths) {
    const bool trash = policy_.trash_pulled_delete && policy_.trash_pulled_delete(path);
    std::lock_guard path_lock(store_.PathLock(path));
    const MirrorStore::Entry* held = store_.Find(path);
    if (held == nullptr || held->push_pending || held->conflict) {
      continue;
    }
    const Precondition expect = held->base.has_value() ? Precondition::Of(*held->base)
                                                       : Precondition::Anything();
    FileOpResult result;
    if (undoable || trash) {
      std::filesystem::path aside;
      bool moved = false;
      if (trash) {
        RecentlyDeleted::Trashed trashed = recently_deleted_.SetAsideInTrash(store_.tree(), path, expect, policy_.trash);
        if (!trashed.failure.empty()) {
          trash_failures_.Note(path, trashed.failure);
          continue;
        }
        result = std::move(trashed.result);
        moved = trashed.moved;
        aside = std::move(trashed.place);
      } else {
        aside = recently_deleted_.NextPlace();
        result = SetAsideTreeEntry(store_.tree(), path, expect, aside, &moved);
        if (result.status == FileOpResult::Status::Error) {
          result = DeleteTreeEntry(store_.tree(), path, expect);
        }
      }
      if (result.ok() && moved && undoable) {
        recently_deleted_.Keep({.path = path,
                               .aside = std::move(aside),
                               .entry = *held,
                               .at = policy_.clock(),
                               .trashed = trash});
      }
    } else {
      result = DeleteTreeEntry(store_.tree(), path, expect);
    }
    if (result.ok()) {
      engine_.erase_entry(path);
      removed.push_back(path);
    } else if (result.status == FileOpResult::Status::Conflict) {
      MirrorStore::Entry entry = *held;
      entry.has_remote = false;
      entry.conflict = true;
      engine_.put_entry(path, std::move(entry));
    }
  }
  if (!removed.empty() && engine_.materialized) {
    engine_.materialized(removed);
  }
}

void MirrorDeleter::Restore(std::vector<RecentlyDeleted::Item> restores) {
  if (restores.empty()) {
    return;
  }
  std::vector<std::string> restored;
  for (RecentlyDeleted::Item& item : restores) {
    std::lock_guard path_lock(store_.PathLock(item.path));
    const MirrorStore::Entry* const now = store_.Find(item.path);
    if (now == nullptr && RestoreTreeEntry(store_.tree(), item.path, item.aside).ok()) {
      if (item.trashed) {
        platform::ForgetTrashInfo(item.aside);
      }
      engine_.put_entry(item.path, std::move(item.entry));
      held_deletes_.Hold(item.path);
      restored.push_back(item.path);
      continue;
    }
    if (item.trashed) {
      continue;
    }
    if (now != nullptr && now->has_remote) {
      item.Erase();
      continue;
    }
    TrashWhatCannotGoBack(item);
  }
  engine_.publish_held_deletes();
  engine_.list_pending();
  engine_.save();
  if (!restored.empty() && engine_.materialized) {
    engine_.materialized(restored);
  }
}

void MirrorDeleter::TrashWhatCannotGoBack(const RecentlyDeleted::Item& item) {
  const platform::TrashOperationResult trashed =
      platform::MovePathToTrashFolder(policy_.trash, item.aside, store_.tree() / item.path);
  engine_.set_error("the host deleted " + item.path + " and it cannot be put back here; " +
           (trashed.ok ? std::string("it is in the trash") : "it is kept at " + item.aside.string()));
}

}
