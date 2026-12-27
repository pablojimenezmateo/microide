#include "project/remote/MirrorPuller.h"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <string_view>
#include <system_error>
#include <utility>

#include "project/remote/MirrorTrace.h"
#include "project/remote/RemoteManifest.h"
#include "project/remote/TreeFiles.h"
#include "util/ContentHash.h"
#include "util/DurableFile.h"
#include "util/TextFileIO.h"
#include "util/Zstd.h"

namespace microide::project::remote {
namespace {

using LocalState = MirrorStore::LocalState;

std::optional<std::vector<RemoteWorkspace::FetchedObject>> SingleFetchedBatch(
    RemoteWorkspace::FetchedObject object, const std::string& error) {
  std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects;
  if (error.empty()) {
    objects.emplace().push_back(std::move(object));
  } else if (!object.staged_file.empty()) {
    std::error_code ignored_error;
    std::filesystem::remove(object.staged_file, ignored_error);
  }
  return objects;
}

}

MirrorPuller::MirrorPuller(RemoteWorkspace& workspace, MirrorStore& store, MirrorObjects& objects,
                           util::SerialWorkQueue& queue, MirrorPullSchedule::Limits limits,
                           std::filesystem::path incoming, Engine engine)
    : workspace_(workspace),
      store_(store),
      objects_(objects),
      queue_(queue),
      pulls_(limits),
      incoming_(std::move(incoming)),
      engine_(std::move(engine)),
      alive_(std::make_shared<Alive>(this)) {}

void MirrorPuller::Detach() {
  std::lock_guard lock(alive_->mutex);
  alive_->puller = nullptr;
}

void MirrorPuller::Run(std::vector<MirrorPullSchedule::Item> pulls, std::function<void()> on_done) {
  const MirrorPullSchedule::RunPtr run = pulls_.Open(pulls, std::move(on_done));
  if (std::vector<RemoteWorkspace::FetchedObject> held = FillFromStore(pulls); !held.empty()) {
    ApplyFetched(std::move(held), {}, engine_.epoch());
  }
  pulls_.Start(*run, std::move(pulls));
  LaunchPulls(run);
}

std::filesystem::path MirrorPuller::NextIncomingFile() {
  std::error_code ignored;
  std::filesystem::create_directories(incoming_, ignored);
  return util::UniqueTemporaryPath(incoming_ / "pull");
}

void MirrorPuller::StreamPriorityPull(std::string path, std::function<void()> done) {
  engine_.begin_transfer();
  workspace_.FetchObjectToFile(
      path, NextIncomingFile(), Lane::Bulk,
      [alive = alive_, done = std::move(done), epoch = engine_.epoch()](RemoteWorkspace::FetchedObject object,
                                                                            std::string error) {
        std::lock_guard lock(alive->mutex);
        MirrorPuller* puller = alive->puller;
        if (puller == nullptr) {
          return;
        }
        std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
            SingleFetchedBatch(std::move(object), error);
        puller->queue_.PostFront(
            [puller, done, epoch, objects = std::move(objects), error = std::move(error)]() mutable {
              puller->ApplyFetched(std::move(objects), error, epoch);
              if (done) {
                done();
              }
            });
        puller->engine_.end_transfer();
      });
}

bool MirrorPuller::StillWanted(const MirrorPullSchedule::Item& item) const {
  const MirrorStore::Entry* entry = store_.Find(item.path);
  return entry != nullptr && (!entry->base.has_value() || item.want != entry->base);
}

void MirrorPuller::LaunchPulls(const MirrorPullSchedule::RunPtr& run) {
  while (pulls_.CanTake(*run)) {
    const MirrorPullSchedule::Item* large = pulls_.NextLarge(*run);
    const bool wanted = large == nullptr || StillWanted(*large);
    MirrorPullSchedule::Batch batch = pulls_.Take(*run);
    if (!wanted) {
      ReleasePulls(batch.claims, MirrorPullSchedule::End::Answered);
      continue;
    }
    pulls_.Launched(*run, batch.large);
    engine_.begin_transfer();
    if (batch.large) {
      workspace_.FetchObjectToFile(
          batch.paths.front(), NextIncomingFile(), Lane::Bulk,
          [alive = alive_, run, epoch = engine_.epoch(), claims = std::move(batch.claims)](
              RemoteWorkspace::FetchedObject object, std::string error) mutable {
            std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
                SingleFetchedBatch(std::move(object), error);
            PullsArrived(alive, run, epoch, std::move(claims), std::move(objects), std::move(error));
          });
      continue;
    }
    workspace_.FetchObjects(
        std::move(batch.paths), Lane::Bulk,
        [alive = alive_, run, epoch = engine_.epoch(), claims = std::move(batch.claims)](
            std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects, std::string error) mutable {
          PullsArrived(alive, run, epoch, std::move(claims), std::move(objects), std::move(error));
        },
        0, std::move(batch.bases));
  }
  if (std::optional<std::function<void()>> on_drained = pulls_.Finish(*run)) {
    engine_.run_drained();
    if (*on_drained) {
      queue_.Post(std::move(*on_drained));
    }
  }
}

void MirrorPuller::PullsArrived(const std::shared_ptr<Alive>& alive, MirrorPullSchedule::RunPtr run,
                                    std::uint64_t epoch, MirrorPullSchedule::Claims claims,
                                    std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects,
                                    std::string error) {
  std::lock_guard lock(alive->mutex);
  MirrorPuller* puller = alive->puller;
  if (puller == nullptr) {
    return;
  }
  puller->queue_.Post([puller, run = std::move(run), epoch, claims = std::move(claims),
                       objects = std::move(objects), error = std::move(error)]() mutable {
    const auto end = objects.has_value() ? MirrorPullSchedule::End::Answered : MirrorPullSchedule::End::Failed;
    puller->ApplyFetched(std::move(objects), error, epoch, claims);
    puller->ReleasePulls(claims, end);
    puller->pulls_.Arrived(*run);
    puller->LaunchPulls(run);
  });
  puller->engine_.end_transfer();
}

void MirrorPuller::ReleasePulls(const MirrorPullSchedule::Claims& claims, MirrorPullSchedule::End end) {
  for (const MirrorPullSchedule::RunPtr& run : pulls_.Release(claims, end)) {
    LaunchPulls(run);
  }
  engine_.pulls_released();
}

std::vector<RemoteWorkspace::FetchedObject> MirrorPuller::FillFromStore(
    std::vector<MirrorPullSchedule::Item>& items) {
  std::vector<RemoteWorkspace::FetchedObject> held;
  std::erase_if(items, [&](const MirrorPullSchedule::Item& item) {
    if (!item.want.has_value() || item.size > MirrorObjects::kMaxObjectBytes) {
      return false;
    }
    std::optional<std::string> bytes = objects_.Get(*item.want);
    if (!bytes.has_value()) {
      return false;
    }
    RemoteWorkspace::FetchedObject& object = held.emplace_back();
    object.path = item.path;
    object.hash = item.want;
    object.content = std::move(*bytes);
    return true;
  });
  pulled_from_store_.fetch_add(held.size(), std::memory_order_relaxed);
  return held;
}

void MirrorPuller::PullNow(std::vector<MirrorPullSchedule::Item> items, Lane lane) {
  if (std::vector<RemoteWorkspace::FetchedObject> held = FillFromStore(items); !held.empty()) {
    ApplyFetched(std::move(held), {}, engine_.epoch());
  }
  if (items.empty()) {
    return;
  }
  std::vector<std::string> paths;
  paths.reserve(items.size());
  for (MirrorPullSchedule::Item& item : items) {
    paths.push_back(std::move(item.path));
  }
  std::string error;
  std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
      workspace_.FetchObjectsSync(paths, lane, &error);
  ApplyFetched(std::move(objects), error, engine_.epoch());
}

void MirrorPuller::ApplyFetched(std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects,
                                    const std::string& error, std::uint64_t issued_epoch, const MirrorPullSchedule::Claims& planned) {
  if (!objects.has_value()) {
    if (issued_epoch != engine_.epoch()) {
      return;
    }
    engine_.set_error(error);
    engine_.changed();
    return;
  }
  std::vector<std::string> written;
  std::vector<std::string> gone;
  for (RemoteWorkspace::FetchedObject& object : *objects) {
    struct RemoveStaged {
      const std::filesystem::path& file;
      ~RemoveStaged() {
        if (!file.empty()) {
          std::error_code ignored;
          std::filesystem::remove(file, ignored);
        }
      }
    } remove_staged{object.staged_file};
    if (object.missing || !object.hash.has_value()) {
      if (!object.error.empty()) {
        engine_.note_unreadable(object.path, object.error);
      } else if (object.missing) {
        gone.push_back(object.path);
      }
      continue;
    }
    const util::ContentHash fetched_hash = object.hash.value_or(util::ContentHash{});
    std::lock_guard path_lock(store_.PathLock(object.path));
    const MirrorStore::Entry* held = store_.Find(object.path);
    if (held == nullptr || held->push_pending || held->conflict) {
      TraceMirror("pull-skipped", object.path, held, "held here");
      continue;
    }
    if (const auto claim = std::ranges::find(planned, object.path, &MirrorPullSchedule::Claims::value_type::first);
        claim != planned.end() && claim->second != std::optional(held->remote.hash)) {
      TraceMirror("pull-skipped", object.path, held, "a newer listing replanned it");
      continue;
    }
    MirrorStore::Entry entry = *held;
    const LocalState local = store_.CheckLocal(object.path, entry);
    if (local == LocalState::Differs) {
      entry.conflict = true;
      TraceMirror("pull-skipped", object.path, &entry, "changed here");
      engine_.put_entry(object.path, std::move(entry));
      continue;
    }
    const Precondition expect = local == LocalState::Missing || !entry.base.has_value()
                                    ? Precondition::NotThere()
                                    : Precondition::Of(*entry.base);
    const std::uint32_t mode = entry.remote.mode != 0 ? entry.remote.mode : 0644;
    std::optional<std::int64_t> mtime_ns;
    if (entry.remote.hash == fetched_hash && entry.remote.mtime_ns > 0 &&
        entry.remote.mtime_ns < WallClockNowNs()) {
      mtime_ns = entry.remote.mtime_ns;
    }
    if (object.delta_base.has_value()) {
      constexpr std::size_t kMaxDeltaResultBytes = 16u * 1024 * 1024;
      std::optional<std::string> applied;
      if (expect.kind != Precondition::Kind::Absent) {
        std::optional<std::string> base = util::ReadTextFile(store_.tree() / object.path);
        if (base.has_value() && util::HashContent(*base) == *object.delta_base) {
          applied = object.content.empty()
                        ? std::move(base)
                        : util::ZstdApplyDelta(*base, object.content, kMaxDeltaResultBytes);
        }
      }
      if (!applied.has_value() || util::HashContent(*applied) != fetched_hash) {
        engine_.note_unreadable(object.path, "the host's delta did not apply");
        continue;
      }
      object.content = std::move(*applied);
      object.delta_base.reset();
      pulled_as_delta_.fetch_add(1, std::memory_order_relaxed);
    }
    std::uint64_t size = object.content.size();
    if (!engine_.keep_replaced(object.path, expect)) {
      TraceMirror("pull-skipped", object.path, &entry, "no version of it could be kept");
      continue;
    }
    FileOpResult result;
    if (!object.staged_file.empty()) {
      std::error_code ignored;
      size = std::filesystem::file_size(object.staged_file, ignored);
      result = CopyFileIntoTree(store_.tree(), object.path, object.staged_file, fetched_hash, expect,
                                mode, mtime_ns, Durability::Deferred, store_.staging());
    } else {
      result = WriteTreeFile(store_.tree(), object.path, object.content, expect, mode, mtime_ns,
                             Durability::Deferred, store_.staging());
    }
    if (result.ok()) {
      engine_.tree_written();
    }
    TraceMirror("pull", object.path, &entry, PullOutcome(result, fetched_hash));
    if (result.ok()) {
      if (object.staged_file.empty()) {
        objects_.Put(fetched_hash, object.content);
      }
      entry.base = fetched_hash;
      entry.remote.hash = fetched_hash;
      entry.remote.size = size;
      store_.RecordLocal(object.path, entry);
      store_.NotePulled(object.path, fetched_hash);
      written.push_back(object.path);
    } else if (result.status == FileOpResult::Status::Conflict) {
      entry.conflict = true;
    } else {
      engine_.set_error(result.error);
    }
    engine_.put_entry(object.path, std::move(entry));
  }
  if (!gone.empty()) {
    engine_.host_no_longer_has(gone);
  }
  if (!written.empty()) {
    (void)store_.WritePulledHint();
  }
  engine_.list_pending();
  if (!written.empty() && engine_.materialized) {
    engine_.materialized(written);
  }
  engine_.changed();
}

}
