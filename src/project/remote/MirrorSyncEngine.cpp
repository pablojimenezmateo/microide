#include "project/remote/MirrorSyncEngine.h"

#include <unordered_set>
#include "util/HeapUsage.h"
#include "util/PerformanceTrace.h"
#include "util/PerformanceCounters.h"
#include "util/TextFileIO.h"

#include <algorithm>
#include <format>
#include <future>
#include <string_view>
#include <tuple>
#include <utility>

#include "project/ProjectTraversalFilter.h"
#include "project/remote/HostListing.h"
#include "project/remote/MirrorTrace.h"
#include "project/remote/TreeFiles.h"
#include "util/InvokeIfSet.h"

namespace microide::project::remote {
namespace {

using LocalState = MirrorStore::LocalState;

}

MirrorSyncEngine::MirrorSyncEngine(RemoteWorkspace& workspace, MirrorStore& store,
                                   Options options, Callbacks callbacks)
    : workspace_(workspace),
      store_(store),
      objects_(store.meta() / "objects"),
      options_(options),
      callbacks_(std::move(callbacks)),
      pusher_(workspace_, store_, objects_, options_.push_limits,
              MirrorPusher::Engine{
                  .put_entry = [this](std::string_view path, MirrorStore::Entry entry) { PutEntry(path, std::move(entry)); },
                  .set_error = [this](std::string error) { SetError(std::move(error)); },
                  .save_now = [this]() { SaveNow(); },
                  .save = [this]() { Save(); },
                  .list_pending = [this]() { ListPending(); },
                  .changed = [this]() { Changed(); },
                  .push_later =
                      [this](std::string path) {
                        queue_.Post([this, path = std::move(path)]() { pusher_.PushBatch({path}); });
                      },
                  .push_waits =
                      [this](const std::string& path, std::uint64_t bytes) {
                        return held_transfers_.PushWaits(path, bytes);
                      }}),
      settler_(workspace_, store_, objects_, copies_, removed_on_host_,
               MirrorConflictSettler::Policy{.settle_conflict = options_.policy.settle_conflict,
                                             .name_conflict_copy = options_.policy.name_conflict_copy},
               MirrorConflictSettler::Engine{
                   .put_entry = [this](std::string_view path, MirrorStore::Entry entry) { PutEntry(path, std::move(entry)); },
                   .erase_entry = [this](std::string_view path) { EraseEntry(path); },
                   .set_error = [this](std::string error) { SetError(std::move(error)); },
                   .save = [this]() { Save(); },
                   .push_later =
                       [this](std::string path) {
                         queue_.Post([this, path = std::move(path)]() { pusher_.PushBatch({path}); });
                       },
                   .keep_replaced = [this](std::string_view path, const Precondition& expect) { return KeepReplaced(path, expect); },
                   .rename_on_host_first =
                       [this](const std::string& path, const MirrorStore::Entry& entry) { return RenameOnHostFirst(path, entry); },
                   .followed_a_host_rename = [this](const std::string& path) { return FollowedAHostRename(path); },
                   .refuses_host_path = [this](std::string_view path) { return RefusesHostPath(path); },
                   .materialized = callbacks_.materialized,
                   .kept_twice = callbacks_.kept_twice}),
      puller_(workspace_, store_, objects_, queue_,
              MirrorPullSchedule::Limits{.batch_files = options_.pull_batch_files,
                                         .batch_bytes = options_.pull_batch_bytes,
                                         .large_file_bytes = options_.large_file_bytes},
              IncomingDirectory(),
              MirrorPuller::Engine{
                  .put_entry = [this](std::string_view path, MirrorStore::Entry entry) { PutEntry(path, std::move(entry)); },
                  .set_error = [this](std::string error) { SetError(std::move(error)); },
                  .changed = [this]() { Changed(); },
                  .list_pending = [this]() { ListPending(); },
                  .materialized = callbacks_.materialized,
                  .keep_replaced = [this](std::string_view path, const Precondition& expect) { return KeepReplaced(path, expect); },
                  .note_unreadable = [this](const std::string& path, std::string_view reason) { NoteUnreadable(path, reason); },
                  .tree_written = [this]() { tree_unsynced_ = true; },
                  .host_no_longer_has = [this](const std::vector<std::string>& paths) { ReconcileMissingPulls(paths); },
                  .epoch = [this]() { return full_sync_epoch_; },
                  .begin_transfer = [this]() { BeginExternalWork(); },
                  .end_transfer = [this]() { EndExternalWork(); },
                  .pulls_released = [this]() { RunOwedRescan(); },
                  .run_drained = [this]() { SaveDeferredIfIdle(); }}),
      deleter_(workspace_, store_,
               MirrorDeleter::Ledgers{.recently_deleted = recently_deleted_,
                                      .held_deletes = held_deletes_,
                                      .removed_on_host = removed_on_host_,
                                      .trash_failures = trash_failures_},
               MirrorDeleter::Policy{.trash_pulled_delete = options_.policy.trash_pulled_delete,
                                     .trash = options_.policy.trash,
                                     .clock = options_.hold_clock},
               MirrorDeleter::Engine{
                   .put_entry = [this](std::string_view path, MirrorStore::Entry entry) { PutEntry(path, std::move(entry)); },
                   .erase_entry = [this](std::string_view path) { EraseEntry(path); },
                   .set_error = [this](std::string error) { SetError(std::move(error)); },
                   .save = [this]() { Save(); },
                   .list_pending = [this]() { ListPending(); },
                   .publish_held_deletes = [this]() { PublishHeldDeletes(); },
                   .materialized = callbacks_.materialized}),
      tree_ops_(workspace_, store_, deleter_, removed_on_host_,
                MirrorTreeOps::Engine{
                    .entry_at = [this](std::string_view path) { return EntryAt(path); },
                    .put_entry = [this](std::string_view path, MirrorStore::Entry entry) { PutEntry(path, std::move(entry)); },
                    .erase_entry = [this](std::string_view path) { EraseEntry(path); },
                    .set_error = [this](std::string error) { SetError(std::move(error)); },
                    .save = [this]() { Save(); }}),
      alive_(std::make_shared<Alive>(this)),
      queue_(util::SerialWorkQueue::StartMode::kEager,
             util::SerialWorkQueue::Hooks{
                 .on_enqueue =
                     [this]() {
                       std::lock_guard lock(idle_mutex_);
                       ++outstanding_;
                     },
                 .on_complete =
                     [this]() {
                       std::lock_guard lock(idle_mutex_);
                       if (--outstanding_ == 0) {
                         idle_cv_.notify_all();
                       }
                     },
             },
             util::SerialWorkQueue::Limits{}, "mirror-sync") {
  {
    std::lock_guard lock(mutex_);
    PublishTallyLocked();
  }
  queue_.Post([this]() {
    if (options_.policy.trash_pulled_delete) {
      recently_deleted_.TrashLeftovers(options_.policy.trash, store_.tree());
    } else {
      recently_deleted_.EraseLeftovers();
    }
    std::error_code ignored;
    std::filesystem::remove_all(IncomingDirectory(), ignored);
    store_.FreeTheHistoryFolderName();
    if (const std::optional<std::string> saved = util::ReadTextFile(store_.replaced_versions_path())) {
      FileVersionHistory loaded = FileVersionHistory::Decode(*saved);
      std::lock_guard lock(mutex_);
      history_ = std::move(loaded);
    }
  });
}

void MirrorSyncEngine::LoadStore(MirrorHandover previous) {
  loading_.store(true, std::memory_order_release);
  queue_.Post([this, previous = std::move(previous)]() {
    previous.AwaitRelease();
    util::PerformanceTrace::Scope perf_scope("MirrorSyncEngine::LoadStore");
    std::string error;
    std::optional<MirrorStore::Contents> contents = store_.Load(&error);
    std::string state_set_aside;
    if (!contents.has_value() && options_.policy.unreadable_state_relinks) {
      std::string aside_error;
      if (const std::optional<std::filesystem::path> aside = store_.SetStateAside(MirrorStore::AsideReason::Damaged, &aside_error)) {
        state_set_aside = aside->string();
        error.clear();
        contents = store_.Load(&error);
      } else {
        error = std::move(aside_error);
      }
    }
    store_failed_ = !contents.has_value();
    {
      std::lock_guard lock(mutex_);
      store_.Adopt(contents.has_value() ? std::move(*contents) : MirrorStore::Contents{});
      PublishTallyLocked();
      status_.error = std::move(error);
      status_.state_set_aside = std::move(state_set_aside);
    }
    if (options_.policy.settle_conflict && !store_.conflicts().empty()) {
      queue_.PostLatest("settle", [this]() { SettleConflicts(); });
    }
    loading_.store(false, std::memory_order_release);
    ListPending();
    Changed();
  });
}

void MirrorSyncEngine::PutEntry(std::string_view path, MirrorStore::Entry entry) {
  const bool settle = entry.conflict && options_.policy.settle_conflict;
  if (!entry.conflict && entry.base == std::optional(entry.remote.hash)) {
    unkept_versions_.Forget(path);
    unreadable_.ForgetFailedPull(path);
  }
  {
    std::lock_guard lock(mutex_);
    store_.Put(path, std::move(entry));
    PublishTallyLocked();
  }
  if (settle) {
    queue_.PostLatest("settle", [this]() { SettleConflicts(); });
  }
}

void MirrorSyncEngine::EraseEntry(std::string_view path) {
  trash_failures_.Forget(path);
  unkept_versions_.Forget(path);
  unreadable_.Forget(path);
  std::lock_guard lock(mutex_);
  if (store_.Erase(path)) {
    PublishTallyLocked();
  }
}

void MirrorSyncEngine::PublishTallyLocked() {
  const MirrorStore::Tally& tally = store_.tally();
  status_.files = tally.files;
  status_.absent = tally.absent;
  status_.stale = tally.stale;
  status_.dirty = tally.dirty;
  status_.conflicts = tally.conflicts;
  status_.blocked = tally.blocked;
  PublishEditsHeldUntilTheHostReadsLocked();
}

void MirrorSyncEngine::PublishEditsHeldUntilTheHostReadsLocked() {
  std::size_t held = 0;
  unreadable_.ForEachOnHost([this, &held](const std::string& path) { held += store_.WaitsToPush(path) ? 1 : 0; });
  status_.dirty_until_host_reads = held;
}

void MirrorSyncEngine::SetError(std::string error) {
  std::lock_guard lock(mutex_);
  status_.error = std::move(error);
}

void MirrorSyncEngine::Flush() {
  std::unique_lock lock(idle_mutex_);
  idle_cv_.wait(lock, [this] { return outstanding_ == 0; });
}

bool MirrorSyncEngine::FlushFor(std::chrono::milliseconds limit) {
  std::unique_lock lock(idle_mutex_);
  return idle_cv_.wait_for(lock, limit, [this] { return outstanding_ == 0; });
}

void MirrorSyncEngine::SaveIfUnsaved() {
  if (state_save_queued_ || tree_unsynced_) {
    SaveNow();
  }
}

std::future<void> MirrorSyncEngine::PersistNow() {
  auto saved = std::make_shared<std::promise<void>>();
  std::future<void> done = saved->get_future();
  queue_.PostFront([this, saved]() {
    SaveIfUnsaved();
    saved->set_value();
  });
  return done;
}

MirrorSyncEngine::~MirrorSyncEngine() {
  {
    std::lock_guard lock(alive_->mutex);
    alive_->engine = nullptr;
  }
  puller_.Detach();
  queue_.Shutdown();
  SaveIfUnsaved();
  recently_deleted_.ExpireAll();
}

void MirrorSyncEngine::Changed() { util::InvokeIfSet(callbacks_.changed); }

void MirrorSyncEngine::RequestSync() {
  sync_requested_.store(true, std::memory_order_release);
  queue_.PostLatest("sync", [this]() { SyncNow(); });
}

void MirrorSyncEngine::RescanLocalAndSync() {
  local_rescan_requested_.store(true, std::memory_order_release);
  RequestSync();
}

void MirrorSyncEngine::RescanLocal() {
  queue_.PostLatest("rescan", [this]() { RescanLocalNow(); });
}

void MirrorSyncEngine::RescanLocalNow() {
  if (store_failed_ || ASweepingSyncIsComing()) {
    return;
  }
  if (WorkInFlight()) {
    rescan_owed_ = true;
    TraceMirror("local-rescan", {}, nullptr, "owed: a sync is in flight");
    return;
  }
  util::AddPerformanceCounter(util::PerfCounterId::RemoteLocalRescans);
  store_.FindUnrecordedFiles();
  UntrackedFiles untracked = TakeUntrackedLocalFiles();
  if (untracked.empty() && store_.pending_tree_ops().empty() && !TrackedFilesChangedHere()) {
    TraceMirror("local-rescan", {}, nullptr, "nothing changed here");
    return;
  }
  TraceMirror("local-rescan", {}, nullptr, std::format("syncs: {} untracked", untracked.size()));
  SyncNow(std::move(untracked));
}

bool MirrorSyncEngine::WorkInFlight() const {
  if (!puller_.nothing_underway()) {
    return true;
  }
  std::lock_guard lock(mutex_);
  return status_.syncing;
}

void MirrorSyncEngine::RunOwedRescan() {
  if (rescan_owed_ && !WorkInFlight()) {
    rescan_owed_ = false;
    RescanLocal();
  }
}

bool MirrorSyncEngine::ASweepingSyncIsComing() const {
  return full_sync_epoch_ == 0 || local_rescan_requested_.load(std::memory_order_acquire);
}

bool MirrorSyncEngine::TrackedFilesChangedHere() {
  bool changed = false;
  std::vector<MirrorStore::LocalChange> refreshed = store_.LocalChanges(
      [](std::string_view, const MirrorStore::Entry& entry) {
        return !entry.push_pending && !entry.conflict && entry.blocked.empty() &&
               (!entry.has_remote || entry.remote.kind == ManifestEntryKind::File);
      },
      [this, &changed](std::string_view path, const MirrorStore::Entry& entry, LocalState local) {
        util::AddPerformanceCounter(util::PerfCounterId::RemoteLocalRescanStats);
        changed = (local == LocalState::Differs && !SaveWaits(std::string(path))) || (local == LocalState::Missing && entry.base.has_value());
        return !changed;
      });
  for (MirrorStore::LocalChange& change : refreshed) {
    PutEntry(change.path, std::move(change.checked));
  }
  return changed;
}

MirrorStore::Entry MirrorSyncEngine::EntryAt(std::string_view path) const {
  const MirrorStore::Entry* entry = store_.Find(path);
  return entry != nullptr ? *entry : MirrorStore::Entry{};
}

void MirrorSyncEngine::Prioritize(std::vector<std::string> paths, std::function<void()> done) {
  queue_.PostFront([this, paths = std::move(paths), done = std::move(done)]() mutable {
    std::vector<MirrorPullSchedule::Item> items;
    for (const std::string& path : paths) {
      const MirrorStore::Entry* entry = store_.Find(path);
      if (entry == nullptr || !entry->has_remote || entry->push_pending || entry->conflict ||
          entry->remote.kind != ManifestEntryKind::File) {
        continue;
      }
      if (!entry->base.has_value() || *entry->base != entry->remote.hash) {
        items.push_back(MirrorPullSchedule::Item{
            .path = path, .size = entry->remote.size, .base = {}, .want = entry->remote.hash});
      }
    }
    auto remaining = std::make_shared<std::size_t>(1);
    const auto finished = [this, remaining, done]() {
      if (--*remaining != 0) {
        return;
      }
      SavePulled();
      if (done) {
        done();
      }
    };
    for (auto it = items.begin(); it != items.end();) {
      if (it->size > options_.large_file_bytes) {
        ++*remaining;
        puller_.StreamPriorityPull(std::move(it->path), finished);
        it = items.erase(it);
      } else {
        ++it;
      }
    }
    if (!items.empty()) {
      puller_.PullNow(std::move(items), Lane::Interactive);
    }
    finished();
  });
}

void MirrorSyncEngine::NotifyLocalWrite(std::string path) {
  if (!IsSafeRelativePath(path)) {
    return;
  }
  queue_.Post([this, path = std::move(path)]() {
    if (store_failed_) {
      return;
    }
    MirrorStore::Entry entry = EntryAt(path);
    entry.push_pending = true;
    TraceMirror("local-write", path, &entry);
    PutEntry(path, std::move(entry));
    Save();
    ListPending();
    Changed();
    pusher_.PushBatch({path});
  });
}

void MirrorSyncEngine::NotifyLocalTreeOps(std::vector<LocalTreeOp> ops) {
  queue_.Post([this, ops = std::move(ops)]() {
    if (store_failed_) {
      return;
    }
    tree_ops_.Record(ops);
    Save();
    tree_ops_.Drain();
    std::vector<std::string> created;
    for (const LocalTreeOp& op : ops) {
      if (op.kind == LocalTreeOp::Kind::CreateFile) {
        created.push_back(op.path);
      }
    }
    pusher_.PushAll(std::move(created));
    ListPending();
    Save();
    Changed();
  });
}

void MirrorSyncEngine::ExpectLocalChanges(std::vector<std::string> paths) {
  local_changes_underway_.Expect(std::move(paths));
}

void MirrorSyncEngine::SettleLocalChanges(std::vector<std::string> paths) {
  queue_.Post([this, paths = std::move(paths)]() { local_changes_underway_.Settle(paths); });
}

bool MirrorSyncEngine::SaveWaits(const std::string& path) const {
  return local_changes_underway_.Covers(path) || (callbacks_.save_waits && callbacks_.save_waits(path));
}

void MirrorSyncEngine::ResolveConflict(std::string path, Resolution resolution,
                                       std::optional<util::ContentHash> expect_host) {
  if (!IsSafeRelativePath(path)) {
    return;
  }
  queue_.PostFront([this, path = std::move(path), resolution, expect_host]() {
    settler_.Resolve(path, resolution, expect_host ? std::optional(Precondition::Of(*expect_host)) : std::nullopt);
    ListPending();
    Save();
    Changed();
  });
}

void MirrorSyncEngine::FetchHostCopy(std::string path, HostCopyDone done) {
  if (!IsSafeRelativePath(path)) {
    done(std::nullopt, "not a path in the project");
    return;
  }
  queue_.PostFront([this, path = std::move(path), done = std::move(done)]() {
    std::string error;
    const std::optional<RemoteWorkspace::FetchedObject> object = copies_.Current(path, &error);
    std::optional<std::filesystem::path> copy =
        object.has_value() ? copies_.Write("", path, object->content, &error) : std::nullopt;
    done(std::move(copy), std::move(error));
  });
}

void MirrorSyncEngine::FetchMergeSides(std::string path, MergeSidesDone done) {
  if (!IsSafeRelativePath(path)) {
    done(std::nullopt, "not a path in the project");
    return;
  }
  queue_.PostFront([this, path = std::move(path), done = std::move(done)]() {
    std::string error;
    std::optional<MergeSides> sides = settler_.FetchMergeSides(path, &error);
    done(std::move(sides), std::move(error));
  });
}

void MirrorSyncEngine::FetchHostFile(std::string host_path, std::filesystem::path local_path,
                                     HostCopyDone done) {
  queue_.PostFront([this, host_path = std::move(host_path), local_path = std::move(local_path),
                    done = std::move(done)]() {
    std::string error;
    std::optional<std::filesystem::path> copy = copies_.OfHostFile(host_path, local_path, &error);
    done(std::move(copy), std::move(error));
  });
}

std::vector<MirrorStore::Blocked> MirrorSyncEngine::BlockedSaves() const {
  std::lock_guard lock(mutex_);
  return store_.BlockedSaves();
}

std::vector<MirrorStore::Unpushed> MirrorSyncEngine::UnpushedPaths() const {
  std::lock_guard lock(mutex_);
  return store_.UnpushedPaths(published_tree_ops_);
}

bool MirrorSyncEngine::WaitsToPush(std::string_view path) const {
  std::lock_guard lock(mutex_);
  return store_.WaitsToPush(path);
}

void MirrorSyncEngine::RetryBlocked(std::string path) {
  if (!IsSafeRelativePath(path)) {
    return;
  }
  queue_.PostFront([this, path = std::move(path)]() {
    const MirrorStore::Entry* blocked = store_.Find(path);
    if (blocked == nullptr || !blocked->push_pending || blocked->blocked.empty()) {
      return;
    }
    MirrorStore::Entry entry = *blocked;
    entry.blocked.clear();
    TraceMirror("retry-blocked", path, &entry);
    PutEntry(path, std::move(entry));
    ListPending();
    Changed();
    pusher_.PushBatch({path});
  });
}

std::vector<std::string> MirrorSyncEngine::Conflicts() const {
  std::lock_guard lock(mutex_);
  return std::vector<std::string>(store_.conflicts().begin(), store_.conflicts().end());
}

std::vector<MirrorStore::Conflict> MirrorSyncEngine::ConflictDetails() const {
  std::vector<MirrorStore::Conflict> conflicts;
  {
    std::lock_guard lock(mutex_);
    conflicts = store_.ConflictDetails();
  }
  for (MirrorStore::Conflict& conflict : conflicts) {
    std::error_code ignored;
    conflict.in_mirror = std::filesystem::exists(store_.tree() / conflict.path, ignored);
  }
  return conflicts;
}

bool MirrorSyncEngine::KeepReplaced(std::string_view path, const Precondition& expect) {
  if (!options_.policy.before_replace || expect.kind != Precondition::Kind::Hash) {
    return true;
  }
  const std::string error = options_.policy.before_replace(path, store_.tree() / std::filesystem::path(path));
  if (!error.empty()) {
    unkept_versions_.Note(path, error);
  }
  return error.empty();
}

void MirrorSyncEngine::KeepHeldDeletes() {
  queue_.Post([this]() {
    std::vector<std::string> kept = held_deletes_.TakeAll();
    PublishHeldDeletes();
    for (const std::string& path : kept) {
      const MirrorStore::Entry* held = store_.Find(path);
      if (held == nullptr) {
        continue;
      }
      MirrorStore::Entry entry = *held;
      entry.has_remote = false;
      entry.base.reset();
      entry.push_pending = true;
      PutEntry(path, std::move(entry));
    }
    Save();
    ListPending();
    Changed();
    pusher_.PushAll(std::move(kept));
  });
}

void MirrorSyncEngine::ApproveHeldDeletes() {
  PostHostChange([this]() {
    const std::vector<std::string> deletes = held_deletes_.TakeAll();
    PublishHeldDeletes();
    deleter_.DeleteHere(deletes, false);
    ListPending();
    Save();
  });
}

void MirrorSyncEngine::RecordHostChange(const std::string& path, HostChange::Kind kind,
                                        std::optional<util::ContentHash> previous) {
  std::lock_guard lock(mutex_);
  if (previous.has_value()) {
    history_.Record(path, *previous, static_cast<std::uint64_t>(WallClockNowNs() / 1'000'000'000));
    history_unsaved_ = true;
  }
  host_changes_.Record(path, kind, previous);
}

HostChangeList::Tally MirrorSyncEngine::HostChangesSince(std::uint64_t sequence) const {
  std::lock_guard lock(mutex_);
  return host_changes_.Since(sequence);
}

std::vector<HostChange> MirrorSyncEngine::HostChanges() const {
  std::lock_guard lock(mutex_);
  return host_changes_.NewestFirst();
}

void MirrorSyncEngine::ClearHostChanges() {
  {
    std::lock_guard lock(mutex_);
    host_changes_.Clear();
  }
  Changed();
}

void MirrorSyncEngine::FetchPreviousCopy(std::string path, HostCopyDone done) {
  if (!IsSafeRelativePath(path)) {
    done(std::nullopt, "not a path in the project");
    return;
  }
  queue_.PostFront([this, path = std::move(path), done = std::move(done)]() {
    std::optional<util::ContentHash> previous;
    {
      std::lock_guard lock(mutex_);
      previous = host_changes_.PreviousOf(path);
    }
    if (!previous.has_value()) {
      done(std::nullopt, path + " had no earlier version here");
      return;
    }
    const std::optional<std::string> bytes = objects_.Get(*previous);
    if (!bytes.has_value()) {
      done(std::nullopt, "the earlier version of " + path + " is no longer kept");
      return;
    }
    std::string error;
    std::optional<std::filesystem::path> copy = copies_.Write(".before", path, *bytes, &error);
    done(std::move(copy), std::move(error));
  });
}

std::vector<FileVersionHistory::Version> MirrorSyncEngine::FileVersions(std::string_view path) const {
  std::vector<FileVersionHistory::Version> versions;
  {
    std::lock_guard lock(mutex_);
    versions = history_.VersionsOf(path);
  }
  std::erase_if(versions, [this](const FileVersionHistory::Version& version) { return !objects_.Has(version.hash); });
  return versions;
}

void MirrorSyncEngine::FetchVersionCopy(std::string path, util::ContentHash hash, HostCopyDone done) {
  if (!IsSafeRelativePath(path)) {
    done(std::nullopt, "not a path in the project");
    return;
  }
  queue_.PostFront([this, path = std::move(path), hash, done = std::move(done)]() {
    const std::optional<std::string> bytes = objects_.Get(hash);
    if (!bytes.has_value()) {
      done(std::nullopt, "that version of " + path + " is no longer kept");
      return;
    }
    std::string error;
    std::optional<std::filesystem::path> copy = copies_.Write(".history", path, *bytes, &error);
    done(std::move(copy), std::move(error));
  });
}

MirrorSyncEngine::Status MirrorSyncEngine::status() const {
  Status status;
  {
    std::lock_guard lock(mutex_);
    status = status_;
    status.host_changes = host_changes_.recorded();
    status.host_changed_files = host_changes_.files();
    status.pushes_held = held_transfers_.Pushes([this](const std::string& path) { return store_.WaitsToPush(path); });
  }
  status.pulled_as_delta = puller_.pulled_as_delta();
  status.pulled_from_store = puller_.pulled_from_store();
  std::tie(status.trash_failures, status.trash_error) = trash_failures_.CountAndFirst();
  std::tie(status.unkept_versions, status.unkept_version_error) = unkept_versions_.CountAndFirst();
  std::tie(status.unreadable, status.first_unreadable) = unreadable_.CountAndFirst();
  status.syncing = status.syncing || sync_requested_.load(std::memory_order_acquire);
  status.applying_host_changes = host_changes_queued_.load(std::memory_order_acquire) > 0;
  return status;
}

MirrorSyncEngine::ContentState MirrorSyncEngine::StateOf(std::string_view path) const {
  std::lock_guard lock(mutex_);
  const auto it = store_.entries().find(path);
  if (it == store_.entries().end()) {
    return unreadable_.OnHost(path) ? ContentState::HostUnreadable : ContentState::Unknown;
  }
  const MirrorStore::Entry& entry = it->second;
  if (entry.conflict) {
    return ContentState::Conflict;
  }
  if (entry.push_pending) {
    return ContentState::Dirty;
  }
  if (!entry.has_remote) {
    return entry.local_only ? ContentState::LocalOnly : ContentState::Unknown;
  }
  if (entry.remote.kind != ManifestEntryKind::File) {
    return ContentState::Current;
  }
  if (!entry.base.has_value()) {
    return ContentState::Absent;
  }
  return *entry.base == entry.remote.hash ? ContentState::Current : ContentState::Stale;
}

void MirrorSyncEngine::ListPending() {
  const std::size_t absent = store_.tally().absent;
  if (absent == 0 && pending_ == nullptr) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (absent != 0 && now - pending_listed_ < kPendingInterval) {
    std::lock_guard lock(mutex_);
    if (status_.syncing) {
      return;
    }
  }
  pending_listed_ = now;
  std::vector<std::string> files;
  files.reserve(absent);
  for (const auto& [path, entry] : store_.entries()) {
    if (entry.has_remote && entry.remote.kind == ManifestEntryKind::File && !entry.base.has_value() &&
        !entry.conflict && !entry.push_pending) {
      files.push_back(path);
    }
  }
  if (pending_ != nullptr ? files == pending_->files() : files.empty()) {
    return;
  }
  project::SharedPendingPaths built =
      files.empty() ? nullptr : std::make_shared<const project::PendingPaths>(std::move(files));
  std::lock_guard lock(mutex_);
  pending_ = std::move(built);
  ++status_.pending_revision;
}

project::SharedPendingPaths MirrorSyncEngine::PendingPaths() const {
  std::lock_guard lock(mutex_);
  return pending_;
}

void MirrorSyncEngine::Save() {
  {
    std::lock_guard lock(mutex_);
    published_tree_ops_.assign(store_.pending_tree_ops().begin(), store_.pending_tree_ops().end());
    status_.tree_ops_waiting = published_tree_ops_.size();
  }
  Journal();
  if (state_save_queued_) {
    return;
  }
  state_save_queued_ = true;
  queue_.Post([this]() {
    state_save_queued_ = false;
    constexpr auto kMaxStateSaveDeferral = std::chrono::seconds(2);
    const auto now = std::chrono::steady_clock::now();
    if ((!puller_.idle() || host_changes_queued_.load(std::memory_order_acquire) > 0) &&
        (!state_save_deferred_ || now - state_save_deferred_since_ < kMaxStateSaveDeferral)) {
      if (!state_save_deferred_) {
        state_save_deferred_ = true;
        state_save_deferred_since_ = now;
      }
      return;
    }
    state_save_deferred_ = false;
    SaveNow();
  });
}

void MirrorSyncEngine::SaveDeferredIfIdle() {
  if (state_save_deferred_ && puller_.idle() &&
      host_changes_queued_.load(std::memory_order_acquire) == 0) {
    Save();
  }
}

void MirrorSyncEngine::SaveNow() {
  if (store_failed_) {
    return;
  }
  if (tree_unsynced_) {
    if (!SyncTreeFilesystem(store_.tree())) {
      SetError("could not flush the mirror to disk; its state is not saved yet");
      return;
    }
    tree_unsynced_ = false;
  }
  if (std::string error; !store_.Save(&error)) {
    SetError(std::move(error));
  }
  if (history_unsaved_ &&
      util::WriteTextFileAtomically(store_.replaced_versions_path(), history_.Encode(), nullptr,
                                    util::WriteTarget::Replace, store_.staging())) {
    history_unsaved_ = false;
  }
}

void MirrorSyncEngine::Journal() {
  if (store_failed_) {
    return;
  }
  if (std::string error; !store_.SaveJournal(&error)) {
    SetError(std::move(error));
  }
}

void MirrorSyncEngine::ReconcileRow(ManifestRow row, Plan& plan, std::uint64_t manifest_id) {
  if (removed_on_host_.RemovedAsOf(row.path, manifest_id)) {
    TraceMirror("host-row", row.path, store_.Find(row.path),
                std::format("skipped: removed here as of manifest {}", manifest_id));
    return;
  }
  if (row.kind == ManifestEntryKind::Unreadable) {
    NoteHostUnreadable(row.path);
    WriteReconciled(row.path, ReconcileUnreadableRow(InputsOfReconcile(), row.path, store_.Find(row.path)));
    return;
  }
  trash_failures_.Forget(row.path);
  const bool readable_again = ForgetHostUnreadable(row.path);
  const std::string path = row.path;
  WriteReconciled(path, ReconcileListedRow(InputsOfReconcile(), std::move(row), store_.Find(path), readable_again,
                                           manifest_id, plan));
}

void MirrorSyncEngine::ReconcileDelete(const std::string& path, Plan& plan, HostHeld host_held) {
  ForgetHostUnreadable(path);
  if (const MirrorStore::Entry* held = store_.Find(path)) {
    WriteReconciled(path, ReconcileUnlisted(InputsOfReconcile(), path, *held, host_held, plan));
  }
}

ReconcileInputs MirrorSyncEngine::InputsOfReconcile() const {
  return ReconcileInputs{
      .store = store_,
      .max_file_bytes = options_.max_file_bytes,
      .synced_once = passes_completed_ > 0,
      .change_underway = [this](const std::string& path) { return local_changes_underway_.Covers(path); },
      .save_waits = [this](const std::string& path) { return SaveWaits(path); },
      .pull_waits = [this](std::uint64_t bytes) { return held_transfers_.PullWaits(bytes); }};
}

void MirrorSyncEngine::WriteReconciled(const std::string& path, Reconciled reconciled) {
  if (reconciled.host_change.has_value()) {
    RecordHostChange(path, reconciled.host_change->kind, reconciled.host_change->previous);
  }
  if (reconciled.write == Reconciled::Write::Put) {
    PutEntry(path, std::move(reconciled.entry));
  } else if (reconciled.write == Reconciled::Write::Erase) {
    EraseEntry(path);
  }
}

void MirrorSyncEngine::HoldMassDelete(Plan& plan, std::size_t previously_remote) {
  held_deletes_.HoldAMassDelete(
      plan, previously_remote, recently_deleted_,
      {.min_rows = options_.mass_delete_min_rows, .fraction = options_.mass_delete_fraction}, options_.hold_clock());
  PublishHeldDeletes();
}

void MirrorSyncEngine::PublishHeldDeletes() {
  std::lock_guard lock(mutex_);
  status_.held_deletes = held_deletes_.size();
}

void MirrorSyncEngine::OnRepositoryMoved(Plan& plan) {
  held_deletes_.RepositoryMoved(plan, options_.hold_clock());
  PublishHeldDeletes();
}

bool MirrorSyncEngine::InBranchEvent() const { return held_deletes_.InBranchEvent(options_.hold_clock()); }

void MirrorSyncEngine::SetSyncing(bool syncing) {
  std::lock_guard lock(mutex_);
  status_.syncing = syncing;
  status_.passes_completed = passes_completed_;
}

void MirrorSyncEngine::SyncNow(std::optional<UntrackedFiles> swept) {
  SetSyncing(true);
  sync_requested_.store(false, std::memory_order_release);
  if (store_failed_) {
    SetSyncing(false);
    Changed();
    return;
  }
  ++full_sync_epoch_;
  const bool rescan_requested = local_rescan_requested_.exchange(false, std::memory_order_acq_rel);
  if (rescan_requested && !swept.has_value()) {
    store_.FindUnrecordedFiles();
  }
  if (passes_completed_ == 0 || rescan_requested || swept.has_value()) {
    AdoptUntrackedLocalFiles(swept.has_value() ? std::move(*swept) : TakeUntrackedLocalFiles());
  }
  tree_ops_.Drain();
  std::string error;
  std::optional<HostListing> manifest = FetchHostListing(workspace_, store_, &error);
  if (!manifest.has_value()) {
    {
      std::lock_guard lock(mutex_);
      status_.error = error.empty() ? "the host did not send its manifest" : std::move(error);
      ++status_.listing_failures;
    }
    SetSyncing(false);
    Changed();
    return;
  }
  removed_on_host_.Clear();
  DropRefusedHostPaths(manifest->rows, nullptr);
  if (options_.policy.follow_host_renames) {
    FollowHostRenames(manifest->rows, RemovedInListing(store_, manifest->rows, manifest->held_unlisted));
  }
  Plan plan;
  const std::size_t previously_remote = store_.tally().remote;
  held_deletes_.Clear();
  {
    std::lock_guard lock(mutex_);
    unreadable_.StartListing();
    PublishEditsHeldUntilTheHostReadsLocked();
  }
  const ListingDiff diff = AgainstListing(store_, manifest->rows);
  for (const std::string& path : diff.acknowledged) {
    MirrorStore::Entry entry = EntryAt(path);
    entry.pushed_manifest = 0;
    PutEntry(path, std::move(entry));
  }
  for (ManifestRow& row : manifest->rows) {
    ReconcileRow(std::move(row), plan, manifest->id);
  }
  unreadable_.EndListing();
  for (const Unlisted& gone : diff.unlisted) {
    ReconcileDelete(gone.path, plan, manifest->held_unlisted.contains(gone.path) ? HostHeld::AsListed : gone.host_held);
  }
  HoldMassDelete(plan, previously_remote);
  TraceListing({.event = "listing",
                .manifest = manifest->id,
                .stored_manifest = store_.manifest_id(),
                .rows = manifest->rows.size(),
                .gone = diff.unlisted.size(),
                .pulls = plan.pulls.size(),
                .deletes = plan.deletes.size(),
                .restores = plan.restores.size(),
                .held = held_deletes_.size(),
                .branch_event = InBranchEvent()});
  store_.set_manifest_id(manifest->id);
  SetError({});
  ListPending();
  Save();
  Changed();
  Execute(std::move(plan), [this]() {
    ++passes_completed_;
    SetSyncing(false);
    ListPending();
    Save();
    Changed();
    SweepObjects();
    util::ReleaseFreedHeap();
    RunOwedRescan();
  });
}

MirrorSyncEngine::UntrackedFiles MirrorSyncEngine::TakeUntrackedLocalFiles() {
  UntrackedFiles untracked;
  std::optional<ProjectTraversalFilter> sent;
  if (options_.policy.keep_git_ignored_files_here) {
    sent.emplace(ProjectTraversalFilter::OfGitIgnoreFiles(store_.tree()));
  }
  for (std::string& relative : store_.TakeUnrecordedFiles()) {
    if (!IsSafeRelativePath(relative) || store_.entries().contains(relative) ||
        tree_ops_.Covers(relative, false) || SaveWaits(relative)) {
      continue;
    }
    std::filesystem::path absolute = store_.tree() / relative;
    if (sent.has_value() && !sent->Includes(absolute, platform::PathType::RegularFile)) {
      continue;
    }
    std::error_code error;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(absolute, error))) {
      continue;
    }
    untracked.emplace_back(std::move(relative), std::move(absolute));
  }
  return untracked;
}

void MirrorSyncEngine::AdoptUntrackedLocalFiles(UntrackedFiles untracked) {
  util::PerformanceTrace::Scope perf_scope("MirrorSyncEngine::AdoptUntrackedLocalFiles");
  using Pending = MirrorStore::PendingTreeOp;
  if (untracked.empty()) {
    return;
  }
  std::map<util::ContentHash, std::vector<std::string>> gone_by_base;
  std::vector<MirrorStore::LocalChange> remembered = store_.LocalChanges(
      [this](std::string_view path, const MirrorStore::Entry& entry) {
        return entry.base.has_value() && !entry.push_pending && !entry.conflict && !tree_ops_.Covers(path, true);
      },
      [this, &gone_by_base](std::string_view path, const MirrorStore::Entry& entry, LocalState local) {
        if (local == LocalState::Missing && !local_changes_underway_.Covers(path)) {
          gone_by_base[*entry.base].emplace_back(path);
        }
        return true;
      });
  std::erase_if(remembered, [](const MirrorStore::LocalChange& change) { return change.state == LocalState::Missing; });
  for (MirrorStore::LocalChange& change : remembered) {
    PutEntry(change.path, std::move(change.checked));
  }
  for (const auto& [relative, absolute] : untracked) {
    const std::optional<util::ContentHash> hash = util::HashFileContent(absolute);
    if (!hash.has_value()) {
      continue;
    }
    if (auto from = gone_by_base.find(*hash); from != gone_by_base.end() && from->second.size() == 1) {
      store_.pending_tree_ops().push_back(Pending{Pending::Kind::Rename, from->second.front(), relative});
      gone_by_base.erase(from);
      continue;
    }
    MirrorStore::Entry entry;
    entry.push_pending = true;
    PutEntry(relative, std::move(entry));
  }
  Save();
}

std::function<void(RemoteWorkspace::WatchDelta)> MirrorSyncEngine::WatchSink() {
  return [alive = alive_](RemoteWorkspace::WatchDelta delta) {
    std::lock_guard lock(alive->mutex);
    if (alive->engine != nullptr) {
      alive->engine->ApplyWatchDelta(std::move(delta));
    }
  };
}

void MirrorSyncEngine::PostHostChange(std::function<void()> apply) {
  host_changes_queued_.fetch_add(1, std::memory_order_acq_rel);
  queue_.Post([this, apply = std::move(apply)]() {
    apply();
    const bool last = host_changes_queued_.fetch_sub(1, std::memory_order_acq_rel) == 1;
    SaveDeferredIfIdle();
    if (last) {
      Changed();
    }
  });
}

void MirrorSyncEngine::ApplyWatchDelta(RemoteWorkspace::WatchDelta delta) {
  PostHostChange([this, delta = std::move(delta)]() mutable {
    if (store_failed_) {
      return;
    }
    Plan plan;
    if (delta.repository_moved) {
      OnRepositoryMoved(plan);
      TraceListing({.event = "repository-moved",
                    .manifest = delta.manifest_id,
                    .stored_manifest = store_.manifest_id(),
                    .deletes = plan.deletes.size(),
                    .held = held_deletes_.size(),
                    .branch_event = true});
      if (!plan.deletes.empty()) {
        Execute(std::move(plan), [this]() {
          ListPending();
          Save();
          Changed();
        });
      }
      return;
    }
    if (delta.manifest_id < store_.manifest_id()) {
      TraceListing({.event = "delta-older-than-the-listing",
                    .manifest = delta.manifest_id,
                    .stored_manifest = store_.manifest_id(),
                    .rows = delta.rows.size(),
                    .gone = delta.deleted.size(),
                    .held = held_deletes_.size(),
                    .branch_event = InBranchEvent()});
      return;
    }
    DropRefusedHostPaths(delta.rows, &delta.deleted);
    if (options_.policy.follow_host_renames) {
      FollowHostRenames(delta.rows, RemovedInDelta(store_, delta.deleted));
    }
    const std::size_t previously_remote = store_.tally().remote;
    for (ManifestRow& row : delta.rows) {
      held_deletes_.Release(row.path);
      ReconcileRow(std::move(row), plan, delta.manifest_id);
    }
    for (const std::string& path : delta.deleted) {
      if (store_.Find(path) == nullptr) {
        (void)ForgetHostUnreadable(path);
      }
    }
    for (const Unlisted& gone : UnlistedByDelta(store_, delta.deleted, delta.manifest_id)) {
      ReconcileDelete(gone.path, plan, gone.host_held);
    }
    HoldMassDelete(plan, previously_remote);
    TraceListing({.event = "delta",
                  .manifest = delta.manifest_id,
                  .stored_manifest = store_.manifest_id(),
                  .rows = delta.rows.size(),
                  .gone = delta.deleted.size(),
                  .pulls = plan.pulls.size(),
                  .deletes = plan.deletes.size(),
                  .restores = plan.restores.size(),
                  .held = held_deletes_.size(),
                  .branch_event = InBranchEvent()});
    store_.set_manifest_id(delta.manifest_id);
    removed_on_host_.ForgetListedBefore(delta.manifest_id);
    ListPending();
    Save();
    Changed();
    Execute(std::move(plan), [this]() { SavePulled(); });
  });
}

void MirrorSyncEngine::SavePulled() {
  if (tree_unsynced_) {
    Save();
  }
}

void MirrorSyncEngine::Execute(Plan plan, std::function<void()> on_done) {
  deleter_.DeleteHere(plan.deletes, true);
  deleter_.Restore(std::move(plan.restores));
  std::vector<std::string> changed_paths;
  for (const auto& [path, target] : plan.links) {
    if (MakeTreeSymlink(store_.tree(), path, target).ok()) {
      changed_paths.push_back(path);
    }
  }
  for (const std::string& path : plan.directories) {
    (void)MakeTreeDirectory(store_.tree(), path);
  }
  if (!changed_paths.empty() && callbacks_.materialized) {
    callbacks_.materialized(changed_paths);
  }
  for (std::vector<std::string>& batch : PushBatches(std::move(plan.pushes), store_.tree(), options_.push_limits)) {
    queue_.Post([this, batch = std::move(batch)]() { pusher_.PushBatch(batch); });
  }
  puller_.Run(std::move(plan.pulls), std::move(on_done));
}

void MirrorSyncEngine::BeginExternalWork() {
  std::lock_guard lock(idle_mutex_);
  ++outstanding_;
}

void MirrorSyncEngine::EndExternalWork() {
  std::lock_guard lock(idle_mutex_);
  if (--outstanding_ == 0) {
    idle_cv_.notify_all();
  }
}

void MirrorSyncEngine::SweepObjects() {
  std::unordered_set<std::string> reachable;
  for (const auto& [path, entry] : store_.entries()) {
    (void)path;
    if (entry.has_remote) {
      reachable.insert(entry.remote.hash.Hex());
    }
    if (entry.base.has_value()) {
      reachable.insert(entry.base->Hex());
    }
  }
  {
    std::lock_guard lock(mutex_);
    for (const auto& [path, change] : host_changes_.by_path()) {
      (void)path;
      if (change.previous.has_value()) {
        reachable.insert(change.previous->Hex());
      }
    }
  }
  (void)objects_.Sweep(reachable, options_.object_store_budget);
}

void MirrorSyncEngine::NoteHostUnreadable(const std::string& path) {
  if (unreadable_.OnHost(path)) {
    return;
  }
  TraceMirror("pull-skipped", path, store_.Find(path), UnreadablePaths::kHostCannotRead);
  std::lock_guard lock(mutex_);
  unreadable_.NoteOnHost(path);
  PublishEditsHeldUntilTheHostReadsLocked();
}

bool MirrorSyncEngine::ForgetHostUnreadable(std::string_view path) {
  std::lock_guard lock(mutex_);
  const bool forgotten = unreadable_.ForgetOnHost(path);
  if (forgotten) {
    PublishEditsHeldUntilTheHostReadsLocked();
  }
  return forgotten;
}

void MirrorSyncEngine::NoteUnreadable(const std::string& path, std::string_view reason) {
  TraceMirror("pull-skipped", path, store_.Find(path), reason);
  unreadable_.NoteFailedPull(path, reason);
}

void MirrorSyncEngine::ReconcileMissingPulls(const std::vector<std::string>& paths) {
  Plan plan;
  const std::size_t previously_remote = store_.tally().remote;
  for (const std::string& path : paths) {
    const MirrorStore::Entry* held = store_.Find(path);
    if (held != nullptr && held->has_remote && held->remote.kind == ManifestEntryKind::File &&
        !held->push_pending && !held->conflict) {
      ReconcileDelete(path, plan, HostHeld::AsListed);
    }
  }
  HoldMassDelete(plan, previously_remote);
  ListPending();
  Save();
  deleter_.DeleteHere(plan.deletes, true);
  deleter_.Restore(std::move(plan.restores));
}

bool MirrorSyncEngine::RefusesHostPath(std::string_view path) const {
  const std::string& meta = store_.meta_in_tree();
  return !meta.empty() && path.starts_with(meta) && (path.size() == meta.size() || path[meta.size()] == '/');
}

void MirrorSyncEngine::DropRefusedHostPaths(std::vector<ManifestRow>& rows, std::vector<std::string>* deleted) {
  std::size_t refused = 0;
  std::string first;
  const auto refuse = [&](const std::string& path) {
    if (!RefusesHostPath(path)) {
      return false;
    }
    if (refused++ == 0) {
      first = path;
    }
    return true;
  };
  std::erase_if(rows, [&](const ManifestRow& row) { return refuse(row.path); });
  if (deleted != nullptr) {
    std::erase_if(*deleted, refuse);
  }
  if (refused == 0) {
    return;
  }
  std::lock_guard lock(mutex_);
  status_.refused_host_paths += refused;
  if (status_.first_refused_host_path.empty()) {
    status_.first_refused_host_path = std::move(first);
  }
}

void MirrorSyncEngine::SettleConflicts() {
  std::vector<std::string> paths;
  {
    std::lock_guard lock(mutex_);
    paths.assign(store_.conflicts().begin(), store_.conflicts().end());
  }
  if (paths.empty()) {
    return;
  }
  for (const std::string& path : paths) {
    settler_.Settle(path);
  }
  ListPending();
  Save();
  Changed();
}

void MirrorSyncEngine::FollowHostRenames(const std::vector<ManifestRow>& rows, const RemovedByBase& gone) {
  for (const HostRename& rename : HostRenamesAmong(store_, rows, gone)) {
    CarryToHostRename(rename.from, rename.to);
  }
}

void MirrorSyncEngine::CarryToHostRename(const std::string& from, const std::string& to) {
  {
    std::lock_guard path_lock(store_.PathLock(from));
    std::error_code missing;
    if (!std::filesystem::exists(std::filesystem::symlink_status(store_.tree() / from, missing))) {
      EraseEntry(from);
      return;
    }
    const FileOpResult moved = RenameTreeEntry(store_.tree(), from, to, Precondition::Anything());
    TraceMirror("host-rename", from, store_.Find(from), moved.ok() ? std::string_view{} : std::string_view{moved.error});
    if (!moved.ok()) {
      return;
    }
    MirrorStore::Entry entry = EntryAt(from);
    EraseEntry(from);
    entry.local_known = false;
    if (!entry.conflict && store_.CheckLocal(to, entry) == LocalState::Differs) {
      entry.push_pending = true;
    }
    PutEntry(to, std::move(entry));
  }
  std::filesystem::path parent = (store_.tree() / from).parent_path();
  std::error_code ignored;
  while (parent != store_.tree() && std::filesystem::is_empty(parent, ignored) &&
         std::filesystem::remove(parent, ignored)) {
    parent = parent.parent_path();
  }
  util::InvokeIfSet(callbacks_.materialized, std::vector<std::string>{from, to});
}

bool MirrorSyncEngine::FollowedAHostRename(const std::string& path) {
  const MirrorStore::Entry* held = store_.Find(path);
  if (!options_.policy.follow_host_renames || held == nullptr || !held->base.has_value()) {
    return false;
  }
  std::string error;
  std::optional<RemoteWorkspace::Manifest> manifest = workspace_.FetchManifestSync(&error);
  if (!manifest.has_value()) {
    return false;
  }
  DropRefusedHostPaths(manifest->rows, nullptr);
  FollowHostRenames(manifest->rows, RemovedByBase{{*held->base, {path}}});
  return store_.Find(path) == nullptr;
}

bool MirrorSyncEngine::RenameOnHostFirst(const std::string& path, const MirrorStore::Entry& entry) {
  std::string error;
  const std::optional<RemoteWorkspace::FetchedObject> source = copies_.Current(entry.renamed_from, &error);
  if (!source.has_value() || !source->hash.has_value()) {
    return false;
  }
  const RemoteWorkspace::WriteResult renamed = workspace_.ApplyTreeOpSync(
      RemoteWorkspace::TreeOp::Rename, entry.renamed_from, path, Precondition::Of(*source->hash));
  TraceMirror("rename-on-host", path, &entry, WriteOutcome(renamed));
  if (renamed.status != RemoteWorkspace::WriteResult::Status::Ok) {
    return false;
  }
  removed_on_host_.Note(entry.renamed_from, renamed.manifest_id);
  MirrorStore::Entry moved = entry;
  moved.renamed_from.clear();
  PutEntry(path, std::move(moved));
  return true;
}

}
