#include "project/remote/MirrorReconcile.h"

#include <filesystem>
#include <format>
#include <system_error>

#include "project/remote/MirrorPush.h"
#include "project/remote/MirrorTrace.h"

namespace microide::project::remote {
namespace {

using LocalState = MirrorStore::LocalState;

std::filesystem::file_type LocalType(const ReconcileInputs& inputs, const std::string& path) {
  std::error_code error;
  return std::filesystem::symlink_status(inputs.store.tree() / path, error).type();
}

bool UsersState(const MirrorStore::Entry& entry) {
  return entry.push_pending || entry.conflict || entry.local_only || !entry.blocked.empty();
}

bool AgreesWithTheHost(const ReconcileInputs& inputs, const std::string& path, MirrorStore::Entry& entry,
                       MirrorPlan& plan) {
  if (!inputs.store.TakeLocalIfItIsTheHosts(path, entry)) {
    return false;
  }
  plan.agreed_files.push_back(path);
  return true;
}

void ReconcileListedFile(const ReconcileInputs& inputs, const std::string& path, MirrorStore::Entry& entry,
                         bool listed_before, const MirrorStore::RemoteContent& listed_as, MirrorPlan& plan) {
  AgreeOnAPushTheHostHolds(entry);
  const bool host_moved = !entry.base.has_value() || *entry.base != entry.remote.hash;
  if (entry.push_pending) {
    if (host_moved && AgreesWithTheHost(inputs, path, entry, plan)) {
      return;
    }
    if (!entry.blocked.empty()) {
      if (listed_before && listed_as == entry.remote) {
        return;
      }
      entry.blocked.clear();
    }
    plan.pushes.push_back(path);
    return;
  }
  if (entry.conflict) {
    (void)AgreesWithTheHost(inputs, path, entry, plan);
    return;
  }
  LocalState local = inputs.store.CheckLocal(path, entry);
  if (local == LocalState::Differs && !entry.base.has_value() &&
      LocalType(inputs, path) == std::filesystem::file_type::directory) {
    plan.replaced_folders.push_back(path);
    local = LocalState::Missing;
  }
  if (local == LocalState::Missing) {
    if (inputs.change_underway(path)) {
      return;
    }
    entry.base.reset();
    entry.local_known = false;
    if (entry.remote.size <= inputs.max_file_bytes && !inputs.pull_waits(entry.remote.size)) {
      plan.pulls.push_back(MirrorPullSchedule::Item{
          .path = path, .size = entry.remote.size, .base = {}, .want = entry.remote.hash});
    }
  } else if (local == LocalState::MatchesBase) {
    if (host_moved && !inputs.pull_waits(entry.remote.size)) {
      plan.pulls.push_back(MirrorPullSchedule::Item{
          .path = path, .size = entry.remote.size, .base = entry.base, .want = entry.remote.hash});
    }
  } else if (AgreesWithTheHost(inputs, path, entry, plan)) {
    return;
  } else if (!host_moved) {
    if (inputs.save_waits(path)) {
      return;
    }
    entry.push_pending = true;
    plan.pushes.push_back(path);
  } else {
    entry.conflict = true;
  }
}

void ReconcileListedLink(const ReconcileInputs& inputs, const std::string& path, MirrorStore::Entry& entry,
                         MirrorPlan& plan) {
  using std::filesystem::file_type;
  if (UsersState(entry)) {
    return;
  }
  MirrorPlan::Link link{.path = path, .target = entry.remote.link_target, .replaces = std::nullopt};
  const file_type here = LocalType(inputs, path);
  if (here == file_type::directory) {
    plan.replaced_folders.push_back(path);
  } else if (here == file_type::regular && entry.base.has_value()) {
    if (inputs.store.CheckLocal(path, entry) == LocalState::Differs) {
      if (!inputs.save_waits(path)) {
        entry.push_pending = true;
        plan.pushes.push_back(path);
      }
      return;
    }
    link.replaces = entry.base;
  }
  entry.base.reset();
  entry.local_known = false;
  plan.links.push_back(std::move(link));
}

Reconciled Put(MirrorStore::Entry entry, std::optional<Reconciled::HostChanged> host_change) {
  return Reconciled{.write = Reconciled::Write::Put, .entry = std::move(entry), .host_change = std::move(host_change)};
}

}

ListingDiff AgainstListing(const MirrorStore& store, const std::vector<ManifestRow>& rows) {
  ListingDiff diff;
  auto listed = rows.cbegin();
  for (const auto& [path, entry] : store.entries()) {
    if (entry.pushed_manifest != 0) {
      diff.acknowledged.push_back(path);
    }
    while (listed != rows.cend() && listed->path < path) {
      ++listed;
    }
    if (listed == rows.cend() || listed->path != path) {
      diff.unlisted.push_back(
          {.path = path, .host_held = entry.pushed_manifest != 0 ? HostHeld::ThePushToo : HostHeld::AsListed});
    }
  }
  return diff;
}

std::vector<Unlisted> UnlistedByDelta(const MirrorStore& store, const std::vector<std::string>& deleted,
                                      std::uint64_t manifest_id) {
  std::vector<Unlisted> unlisted;
  for (const std::string& path : deleted) {
    const MirrorStore::Entry* held = store.Find(path);
    if (held != nullptr && manifest_id > held->pushed_manifest) {
      unlisted.push_back(
          {.path = path, .host_held = held->pushed_manifest != 0 ? HostHeld::ThePushToo : HostHeld::AsListed});
    }
  }
  return unlisted;
}

Reconciled ReconcileUnreadableRow(const ReconcileInputs& inputs, const std::string& path,
                                  const MirrorStore::Entry* held) {
  if (held == nullptr || held->conflict || !held->has_remote || held->remote.kind != ManifestEntryKind::File) {
    return {};
  }
  MirrorStore::Entry entry = *held;
  if (!entry.push_pending && inputs.store.CheckLocal(path, entry) == LocalState::Differs) {
    entry.push_pending = true;
  }
  return entry != *held ? Put(std::move(entry), std::nullopt) : Reconciled{};
}

Reconciled ReconcileListedRow(const ReconcileInputs& inputs, ManifestRow row, const MirrorStore::Entry* held,
                              bool readable_again, std::uint64_t manifest_id, MirrorPlan& plan) {
  const bool listed_before = held != nullptr && held->has_remote;
  MirrorStore::Entry entry = held != nullptr ? *held : MirrorStore::Entry{};
  const std::string path = std::move(row.path);
  if (held != nullptr && (UsersState(entry) || !entry.has_remote || entry.remote.hash != row.hash)) {
    std::string hash;
    TraceMirror("host-row", path, &entry,
                std::format("before: row={} manifest={}", HashPrefix(row.hash, hash), manifest_id));
  }
  if (held != nullptr && manifest_id != 0 && manifest_id <= entry.pushed_manifest) {
    return {};
  }
  std::optional<Reconciled::HostChanged> host_change;
  const MirrorStore::RemoteContent listed_as = entry.remote;
  if (inputs.synced_once && row.kind == ManifestEntryKind::File && !IsAnUnansweredPush(entry, row.hash)) {
    const std::optional<util::ContentHash> host_held =
        listed_before && entry.remote.kind == ManifestEntryKind::File ? std::optional(entry.remote.hash)
        : entry.local_only                                             ? entry.base
                                                                       : std::nullopt;
    if (!host_held.has_value()) {
      host_change = Reconciled::HostChanged{.kind = HostChange::Kind::Added, .previous = std::nullopt};
    } else if (*host_held != row.hash) {
      host_change = Reconciled::HostChanged{.kind = HostChange::Kind::Modified, .previous = host_held};
    }
  }
  entry.has_remote = true;
  entry.local_only = false;
  entry.remote = MirrorStore::RemoteContent(std::move(row));
  switch (entry.remote.kind) {
    case ManifestEntryKind::Symlink:
      ReconcileListedLink(inputs, path, entry, plan);
      break;
    case ManifestEntryKind::Submodule:
      plan.directories.push_back(path);
      break;
    case ManifestEntryKind::File:
      ReconcileListedFile(inputs, path, entry, listed_before && !readable_again, listed_as, plan);
      break;
    case ManifestEntryKind::Unreadable:
      break;
  }
  return Put(std::move(entry), std::move(host_change));
}

Reconciled ReconcileUnlisted(const ReconcileInputs& inputs, const std::string& path, const MirrorStore::Entry& held,
                             HostHeld host_held, MirrorPlan& plan) {
  MirrorStore::Entry entry = held;
  if (host_held == HostHeld::ThePushToo && entry.local_only && !entry.push_pending && !entry.conflict &&
      entry.blocked.empty() && entry.base.has_value()) {
    entry.local_only = false;
    entry.has_remote = true;
    entry.remote = MirrorStore::RemoteContent{};
    entry.remote.hash = *entry.base;
  }
  std::optional<Reconciled::HostChanged> host_change;
  if (inputs.synced_once && entry.has_remote && entry.remote.kind == ManifestEntryKind::File) {
    host_change = Reconciled::HostChanged{.kind = HostChange::Kind::Deleted, .previous = entry.remote.hash};
  }
  if (UsersState(entry)) {
    TraceMirror("host-delete", path, &entry, "before");
  }
  if (entry.local_only || entry.push_pending || entry.conflict) {
    if (!entry.blocked.empty() && !entry.has_remote) {
      TraceMirror("host-delete", path, &entry, "kept: blocked and never listed");
      return Put(std::move(entry), std::move(host_change));
    }
    entry.blocked.clear();
    if (entry.has_remote) {
      entry.has_remote = false;
      if (!entry.local_only && !entry.push_pending) {
        entry.conflict = true;
      }
    }
    if (entry.push_pending) {
      plan.pushes.push_back(path);
    }
    TraceMirror("host-delete", path, &entry, entry.push_pending ? "kept: push planned" : "kept");
    return Put(std::move(entry), std::move(host_change));
  }
  const auto erase = [&] {
    return Reconciled{.write = Reconciled::Write::Erase, .entry = {}, .host_change = std::move(host_change)};
  };
  if (!entry.has_remote) {
    return erase();
  }
  const LocalState local = entry.remote.kind == ManifestEntryKind::File ? inputs.store.CheckLocal(path, entry)
                                                                        : LocalState::MatchesBase;
  if (local == LocalState::Missing) {
    return erase();
  }
  if (local == LocalState::Differs) {
    entry.has_remote = false;
    entry.conflict = true;
    TraceMirror("host-delete", path, &entry, "conflict: changed here");
  } else {
    plan.deletes.push_back(path);
  }
  return Put(std::move(entry), std::move(host_change));
}

namespace {

void NoteRemoved(const MirrorStore& store, const std::string& path, RemovedByBase& gone) {
  const MirrorStore::Entry* entry = store.Find(path);
  if (entry != nullptr && entry->base.has_value() &&
      ((entry->has_remote && entry->remote.kind == ManifestEntryKind::File) || entry->local_only)) {
    gone[*entry->base].push_back(path);
  }
}

}

RemovedByBase RemovedInListing(const MirrorStore& store, const std::vector<ManifestRow>& rows,
                               const std::set<std::string>& held_unlisted) {
  RemovedByBase gone;
  for (const Unlisted& unlisted : AgainstListing(store, rows).unlisted) {
    if (!held_unlisted.contains(unlisted.path)) {
      NoteRemoved(store, unlisted.path, gone);
    }
  }
  return gone;
}

RemovedByBase RemovedInDelta(const MirrorStore& store, const std::vector<std::string>& deleted) {
  RemovedByBase gone;
  for (const std::string& path : deleted) {
    NoteRemoved(store, path, gone);
  }
  return gone;
}

std::vector<HostRename> HostRenamesAmong(const MirrorStore& store, const std::vector<ManifestRow>& rows,
                                         const RemovedByBase& gone) {
  std::vector<HostRename> renames;
  if (gone.empty()) {
    return renames;
  }
  RemovedByBase added;
  for (const ManifestRow& row : rows) {
    if (row.kind == ManifestEntryKind::File && gone.contains(row.hash) && store.Find(row.path) == nullptr) {
      added[row.hash].push_back(row.path);
    }
  }
  for (const auto& [hash, from] : gone) {
    const auto to = added.find(hash);
    if (to != added.end() && from.size() == 1 && to->second.size() == 1) {
      renames.push_back(HostRename{.from = from.front(), .to = to->second.front()});
    }
  }
  return renames;
}

}
