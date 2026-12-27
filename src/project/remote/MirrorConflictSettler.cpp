#include "project/remote/MirrorConflictSettler.h"

#include <mutex>
#include <string_view>
#include <utility>
#include <vector>

#include "project/remote/MirrorPush.h"
#include "project/remote/RemoteManifest.h"
#include "project/remote/TreeFiles.h"
#include "util/InvokeIfSet.h"

namespace microide::project::remote {
namespace {

constexpr int kMaxSettleAttempts = 3;
constexpr int kMaxConflictCopyNames = 100;

}

MirrorConflictSettler::MirrorConflictSettler(RemoteWorkspace& workspace, MirrorStore& store, MirrorObjects& objects,
                                             Policy policy, Engine engine)
    : workspace_(workspace),
      store_(store),
      objects_(objects),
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
    const Settlement settlement = policy_.settle_conflict(sides);
    switch (settlement.kind) {
      case Kind::Park:
        return;
      case Kind::TakeHost:
        engine_.take_host(path, local_as_read);
        break;
      case Kind::KeepLocal:
        engine_.keep_local(path, object.hash);
        break;
      case Kind::Merged:
        if (!sides.local.has_value()) {
          return;
        }
        if (engine_.keep_replaced(path, local_as_read)) {
          if (WriteMerged(path, util::HashContent(*sides.local), settlement.merged)) {
            engine_.keep_local(path, object.hash);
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
        engine_.take_host_keeping_the_copy(path, local_as_read);
        if (engine_.kept_twice) {
          engine_.kept_twice(path, *copy);
        }
        break;
      }
    }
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

}
