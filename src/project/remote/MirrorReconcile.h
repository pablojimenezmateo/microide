#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "project/remote/HostChangeList.h"
#include "project/remote/MirrorPullSchedule.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/RecentlyDeleted.h"
#include "project/remote/RemoteManifest.h"
#include "util/ContentHash.h"

namespace microide::project::remote {

struct MirrorPlan {
  std::vector<MirrorPullSchedule::Item> pulls;
  std::vector<RecentlyDeleted::Item> restores;
  std::vector<std::string> deletes;
  std::vector<std::string> pushes;
  struct Link {
    std::string path;
    std::string target;
    std::optional<util::ContentHash> replaces;
  };
  std::vector<Link> links;
  std::vector<std::string> replaced_folders;
  std::vector<std::string> agreed_files;
  std::vector<std::string> directories;
};

struct ReconcileInputs {
  const MirrorStore& store;
  std::uint64_t max_file_bytes = 0;
  bool synced_once = false;
  std::function<bool(const std::string&)> change_underway;
  std::function<bool(const std::string&)> save_waits;
  std::function<bool(std::uint64_t bytes)> pull_waits;
};

struct Reconciled {
  enum class Write { Nothing, Put, Erase };
  struct HostChanged {
    HostChange::Kind kind = HostChange::Kind::Modified;
    std::optional<util::ContentHash> previous;

    bool operator==(const HostChanged&) const = default;
  };

  Write write = Write::Nothing;
  MirrorStore::Entry entry;
  std::optional<HostChanged> host_change;
};

enum class HostHeld { AsListed, ThePushToo };

using RemovedByBase = std::map<util::ContentHash, std::vector<std::string>>;
[[nodiscard]] RemovedByBase RemovedInListing(const MirrorStore& store, const std::vector<ManifestRow>& rows,
                                             const std::set<std::string>& held_unlisted);
[[nodiscard]] RemovedByBase RemovedInDelta(const MirrorStore& store, const std::vector<std::string>& deleted);
struct HostRename {
  std::string from;
  std::string to;

  bool operator==(const HostRename&) const = default;
};
[[nodiscard]] std::vector<HostRename> HostRenamesAmong(const MirrorStore& store, const std::vector<ManifestRow>& rows,
                                                       const RemovedByBase& gone);

struct Unlisted {
  std::string path;
  HostHeld host_held = HostHeld::AsListed;

  bool operator==(const Unlisted&) const = default;
};
struct ListingDiff {
  std::vector<std::string> acknowledged;
  std::vector<Unlisted> unlisted;
};
[[nodiscard]] ListingDiff AgainstListing(const MirrorStore& store, const std::vector<ManifestRow>& rows);
[[nodiscard]] std::vector<Unlisted> UnlistedByDelta(const MirrorStore& store, const std::vector<std::string>& deleted,
                                                    std::uint64_t manifest_id);

[[nodiscard]] Reconciled ReconcileUnreadableRow(const ReconcileInputs& inputs, const std::string& path,
                                                const MirrorStore::Entry* held);
[[nodiscard]] Reconciled ReconcileListedRow(const ReconcileInputs& inputs, ManifestRow row,
                                            const MirrorStore::Entry* held, bool readable_again,
                                            std::uint64_t manifest_id, MirrorPlan& plan);
[[nodiscard]] Reconciled ReconcileUnlisted(const ReconcileInputs& inputs, const std::string& path,
                                           const MirrorStore::Entry& held, HostHeld host_held, MirrorPlan& plan);

}
