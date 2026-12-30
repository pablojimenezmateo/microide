#include "project/remote/MirrorConflictSettler.h"

#include <mutex>
#include <string_view>
#include <utility>
#include <vector>

#include "project/remote/MirrorPush.h"
#include "project/remote/MirrorTrace.h"
#include "project/remote/RemoteManifest.h"
#include "project/remote/TreeFiles.h"
#include "util/InvokeIfSet.h"

namespace microide::project::remote {
namespace {

constexpr int kMaxSettleAttempts = 3;
constexpr int kMaxConflictCopyNames = 100;

}

MirrorConflictSettler::MirrorConflictSettler(RemoteWorkspace& workspace, MirrorStore& store, MirrorObjects& objects,
                                             HostCopies& copies, HostRemovals& removed_on_host, Policy policy,
                                             Engine engine)
    : workspace_(workspace),
      store_(store),
      objects_(objects),
      copies_(copies),
      removed_on_host_(removed_on_host),
      policy_(std::move(policy)),
      engine_(std::move(engine)) {}

void MirrorConflictSettler::Settle(const std::string& path) {
  using Kind = Settlement::Kind;
  for (int attempt = 0; attempt < kMaxSettleAttempts; ++attempt) {
    const MirrorStore::Entry* held = store_.Find(path);
    if (held == nullptr || !held->conflict) {
      return;
    }
    ConflictSides sides{.path = path, .base = {}, .local = {}, .host = {}};
    if (held->base.has_value()) {
      sides.base = objects_.Get(*held->base);
    }
    std::string local;
    const FileOpResult read = ReadTreeFile(store_.tree(), path, kMaxPushBytes,
                                           [&](std::string_view chunk) { local.append(chunk); });
    if (read.status == FileOpResult::Status::Error) {
      engine_.set_error(read.error);
      return;
    }
    if (read.ok()) {
      sides.local = std::move(local);
    }
    std::string error;
    std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
        workspace_.FetchObjectsSync({path}, Lane::Interactive, &error);
    if (!objects.has_value() || objects->size() != 1) {
      engine_.set_error(error.empty() ? "the host did not send " + path : error);
      return;
    }
    RemoteWorkspace::FetchedObject& object = objects->front();
    if (!object.missing && !object.hash.has_value()) {
      engine_.set_error(object.error);
      return;
    }
    if (!object.missing) {
      sides.host = std::move(object.content);
    } else if (!held->renamed_from.empty() ? engine_.rename_on_host_first(path, *held) : engine_.followed_a_host_rename(path)) {
      continue;
    }
    if (!sides.local.has_value() && !sides.host.has_value()) {
      engine_.erase_entry(path);
      return;
    }
    const Precondition local_as_read =
        sides.local.has_value() ? Precondition::Of(util::HashContent(*sides.local)) : Precondition::NotThere();
    const Precondition host_as_read = object.hash.has_value() ? Precondition::Of(*object.hash) : Precondition::NotThere();
    const Settlement settlement = policy_.settle_conflict(sides);
    switch (settlement.kind) {
      case Kind::Park:
        return;
      case Kind::TakeHost:
        ResolveOrFail(path, Resolution::TakeRemote, std::nullopt, local_as_read);
        break;
      case Kind::KeepLocal:
        ResolveOrFail(path, Resolution::KeepLocal, host_as_read);
        break;
      case Kind::Merged:
        if (!sides.local.has_value()) {
          return;
        }
        if (engine_.keep_replaced(path, local_as_read)) {
          if (WriteMerged(path, util::HashContent(*sides.local), settlement.merged)) {
            ResolveOrFail(path, Resolution::KeepLocal, host_as_read);
            break;
          }
          return;
        }
        [[fallthrough]];
      case Kind::KeepBoth: {
        if (!sides.local.has_value()) {
          return;
        }
        const std::optional<std::string> copy = KeepLocalCopy(path, *sides.local);
        if (!copy.has_value()) {
          return;
        }
        ResolveOrFail(path, Resolution::TakeRemote, std::nullopt, local_as_read, Replaced::IsKeptAsACopy);
        if (engine_.kept_twice) {
          engine_.kept_twice(path, *copy);
        }
        break;
      }
    }
  }
}

void MirrorConflictSettler::Resolve(const std::string& path, Resolution resolution,
                                    const std::optional<Precondition>& expect_host,
                                    const std::function<void(std::string)>& failed) {
  if (std::optional<std::string> error =
          TryResolve(path, resolution, expect_host, Precondition::Anything(), Replaced::KeepsAVersion)) {
    failed ? failed(std::move(*error)) : engine_.set_error(std::move(*error));
  }
}

void MirrorConflictSettler::ResolveOrFail(const std::string& path, Resolution resolution,
                                          const std::optional<Precondition>& expect_host,
                                          const Precondition& expect_local, Replaced replaced) {
  if (std::optional<std::string> error = TryResolve(path, resolution, expect_host, expect_local, replaced)) {
    engine_.set_error(std::move(*error));
  }
}

bool MirrorConflictSettler::WriteMerged(const std::string& path, const util::ContentHash& local,
                                   const std::string& merged) {
  FileOpResult written;
  {
    std::lock_guard path_lock(store_.PathLock(path));
    const MirrorStore::Entry* held = store_.Find(path);
    const std::uint32_t mode =
        held != nullptr && held->has_remote && held->remote.mode != 0 ? held->remote.mode : 0644;
    written = WriteTreeFile(store_.tree(), path, merged, Precondition::Of(local), mode, std::nullopt,
                            Durability::Synced, store_.staging());
  }
  if (!written.ok()) {
    if (written.status == FileOpResult::Status::Error) {
      engine_.set_error(written.error);
    }
    return false;
  }
  util::InvokeIfSet(engine_.materialized, std::vector<std::string>{path});
  return true;
}

std::optional<std::string> MirrorConflictSettler::KeepLocalCopy(const std::string& path, const std::string& bytes) {
  if (!policy_.name_conflict_copy) {
    return std::nullopt;
  }
  for (int attempt = 1; attempt <= kMaxConflictCopyNames; ++attempt) {
    std::string copy = policy_.name_conflict_copy(path, attempt);
    if (!IsSafeRelativePath(copy) || engine_.refuses_host_path(copy)) {
      return std::nullopt;
    }
    if (store_.Find(copy) != nullptr) {
      continue;
    }
    const FileOpResult written = WriteTreeFile(store_.tree(), copy, bytes, Precondition::NotThere(), 0644,
                                               std::nullopt, Durability::Synced, store_.staging());
    if (written.status == FileOpResult::Status::Conflict) {
      continue;
    }
    if (!written.ok()) {
      engine_.set_error(written.error);
      return std::nullopt;
    }
    MirrorStore::Entry entry;
    entry.push_pending = true;
    engine_.put_entry(copy, std::move(entry));
    engine_.save();
    util::InvokeIfSet(engine_.materialized, std::vector<std::string>{copy});
    engine_.push_later(copy);
    return copy;
  }
  engine_.set_error("no free name for a conflict copy of " + path);
  return std::nullopt;
}

std::optional<MergeSides> MirrorConflictSettler::FetchMergeSides(const std::string& path, std::string* error) {
  std::optional<util::ContentHash> base;
  if (const MirrorStore::Entry* entry = store_.Find(path); entry != nullptr && entry->conflict) {
    base = entry->base;
  }
  if (!base.has_value()) {
    *error = path + " has no version both sides started from";
    return std::nullopt;
  }
  const std::optional<std::string> base_bytes = objects_.Get(*base);
  if (!base_bytes.has_value()) {
    *error = "the version both sides started from is not kept for " + path + " (too large); use Compare";
    return std::nullopt;
  }
  const std::optional<RemoteWorkspace::FetchedObject> host = copies_.Current(path, error);
  if (!host.has_value()) {
    return std::nullopt;
  }
  std::optional<std::filesystem::path> base_copy = copies_.Write(".base", path, *base_bytes, error);
  std::optional<std::filesystem::path> host_copy =
      base_copy.has_value() ? copies_.Write("", path, host->content, error) : std::nullopt;
  if (!host_copy.has_value()) {
    return std::nullopt;
  }
  return MergeSides{.base = std::move(*base_copy), .host = std::move(*host_copy), .host_hash = *host->hash};
}

std::optional<std::string> MirrorConflictSettler::TryResolve(const std::string& path, Resolution resolution,
                                                             const std::optional<Precondition>& expect_host,
                                                             const Precondition& expect_local, Replaced replaced) {
  using Status = RemoteWorkspace::WriteResult::Status;
  std::lock_guard path_lock(store_.PathLock(path));
  const MirrorStore::Entry* held = store_.Find(path);
  if (held == nullptr) {
    return std::nullopt;
  }
  const bool blocked = held->push_pending && !held->blocked.empty();
  if (!(held->conflict || (blocked && resolution == Resolution::KeepLocal))) {
    return std::nullopt;
  }
  MirrorStore::Entry entry = *held;
  if (resolution == Resolution::KeepLocal) {
    std::string content;
    const FileOpResult read = ReadTreeFile(store_.tree(), path, kMaxPushBytes,
                                           [&](std::string_view chunk) { content.append(chunk); });
    if (read.status == FileOpResult::Status::Error) {
      return read.error;
    }
    const bool local_exists = read.ok();
    const bool replacing = !entry.conflict && !entry.blocked.empty();
    RemoteWorkspace::WriteResult result;
    if (local_exists) {
      const std::optional<std::uint32_t> mode =
          entry.has_remote && entry.remote.mode != 0 ? std::optional(entry.remote.mode) : std::nullopt;
      result = workspace_.WriteFileSync(path, content,
                                        expect_host.has_value() ? *expect_host
                                        : replacing             ? Precondition::Replacing()
                                                                : Precondition::Anything(),
                                        mode);
    } else {
      result = workspace_.ApplyTreeOpSync(
          RemoteWorkspace::TreeOp::Delete, path, {},
          expect_host.value_or(Precondition::Anything()));
    }
    TraceMirror(local_exists ? "keep-local" : "keep-local-delete", path, &entry, WriteOutcome(result));
    if (result.status != Status::Ok) {
      if (result.blocked && !entry.blocked.empty()) {
        entry.blocked = result.error;
        engine_.put_entry(path, std::move(entry));
        return std::nullopt;
      }
      return expect_host.has_value() && result.status == Status::Conflict
                 ? path + " changed on the host again while it was merged; merge it again"
             : result.error.empty() ? "the host refused the overwrite of " + path
                                    : result.error;
    }
    if (!local_exists) {
      removed_on_host_.Note(path, result.manifest_id);
      engine_.erase_entry(path);
      return std::nullopt;
    }
    if (!result.hash.has_value()) {
      return "the host's answer to the overwrite of " + path + " carried no content hash";
    }
    objects_.Put(*result.hash, content);
    entry.blocked.clear();
    entry.conflict = false;
    entry.renamed_from.clear();
    entry.push_pending = false;
    entry.base = result.hash;
    entry.pushed_manifest = result.manifest_id;
    if (entry.has_remote) {
      entry.remote.hash = *result.hash;
      entry.remote.size = content.size();
    } else {
      entry.local_only = true;
    }
    entry.local_known = false;
    (void)store_.CheckLocal(path, entry);
    engine_.put_entry(path, std::move(entry));
    return std::nullopt;
  }
  std::string error;
  std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
      workspace_.FetchObjectsSync({path}, Lane::Interactive, &error);
  if (!objects.has_value() || objects->size() != 1) {
    return error.empty() ? "the host did not send " + path : error;
  }
  RemoteWorkspace::FetchedObject& object = objects->front();
  if (!object.missing && !object.hash.has_value()) {
    return object.error;
  }
  const std::uint32_t mode = entry.has_remote && entry.remote.mode != 0 ? entry.remote.mode : 0644;
  if (!object.missing && !engine_.keep_replaced(path, expect_local) && replaced == Replaced::KeepsAVersion) {
    return std::nullopt;
  }
  const FileOpResult written =
      object.missing ? DeleteTreeEntry(store_.tree(), path, expect_local)
                     : WriteTreeFile(store_.tree(), path, object.content, expect_local, mode,
                                     std::nullopt, Durability::Synced, store_.staging());
  if (written.ok() && !object.missing) {
    objects_.Put(*object.hash, object.content);
  }
  TraceMirror(object.missing ? "take-remote-gone" : "take-remote", path, &entry,
              written.ok() ? std::string_view{} : std::string_view{written.error});
  if (!written.ok()) {
    return written.error;
  }
  if (object.missing) {
    engine_.erase_entry(path);
  } else {
    entry.conflict = false;
    entry.renamed_from.clear();
    entry.push_pending = false;
    entry.local_only = false;
    entry.has_remote = true;
    entry.base = *object.hash;
    entry.remote.hash = *object.hash;
    entry.remote.size = object.content.size();
    store_.RecordLocal(path, entry);
    store_.NotePulled(path, *object.hash);
    engine_.put_entry(path, std::move(entry));
  }
  util::InvokeIfSet(engine_.materialized, std::vector<std::string>{path});
  return std::nullopt;
}

}
