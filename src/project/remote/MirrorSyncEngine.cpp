#include "project/remote/MirrorSyncEngine.h"

#include <unordered_set>
#include "util/HeapUsage.h"
#include "util/ContentHash.h"
#include "util/Log.h"
#include "util/PerformanceTrace.h"
#include "util/PerformanceCounters.h"
#include "util/DurableFile.h"
#include "util/TextFileIO.h"
#include "util/Zstd.h"

#include <algorithm>
#include <format>
#include <future>
#include <iterator>
#include <set>
#include <string_view>
#include <utility>

#include "platform/Trash.h"
#include "project/remote/TreeFiles.h"
#include "util/InvokeIfSet.h"

namespace microide::project::remote {
namespace {

using LocalState = MirrorStore::LocalState;

bool MirrorTraceEnabled() {
  static const bool enabled = util::PerformanceTrace::FlagEnabled("MICROIDE_TRACE_MIRROR_SYNC");
  return enabled;
}

std::string_view HashPrefix(const std::optional<util::ContentHash>& hash, std::string& scratch) {
  scratch = hash.has_value() ? hash->Hex().substr(0, 12) : "-";
  return scratch;
}

void TraceMirror(std::string_view event, std::string_view path, const MirrorStore::Entry* entry,
                 std::string_view detail = {}) {
  if (!MirrorTraceEnabled()) {
    return;
  }
  if (entry == nullptr) {
    util::Log(std::format("microide mirror-sync: {} path={} entry=none {}", event, path, detail));
    return;
  }
  std::string base;
  std::string remote;
  util::Log(std::format(
      "microide mirror-sync: {} path={} base={} remote={} has_remote={} local_only={} push_pending={} "
      "conflict={} blocked={} pushed_manifest={} {}",
      event, path, HashPrefix(entry->base, base),
      HashPrefix(entry->has_remote ? std::optional(entry->remote.hash) : std::nullopt, remote),
      entry->has_remote ? 1 : 0, entry->local_only ? 1 : 0, entry->push_pending ? 1 : 0, entry->conflict ? 1 : 0,
      entry->blocked.empty() ? "-" : "\"" + entry->blocked + "\"", entry->pushed_manifest, detail));
}

struct ListingTrace {
  std::string_view event;
  std::uint64_t manifest = 0;
  std::uint64_t stored_manifest = 0;
  std::size_t rows = 0;
  std::size_t gone = 0;
  std::size_t pulls = 0;
  std::size_t deletes = 0;
  std::size_t restores = 0;
  std::size_t held = 0;
  bool branch_event = false;
};

void TraceListing(const ListingTrace& trace) {
  if (!MirrorTraceEnabled()) {
    return;
  }
  util::Log(std::format(
      "microide mirror-sync: {} manifest={} stored_manifest={} rows={} gone={} pulls={} deletes={} restores={} "
      "held={} branch_event={}",
      trace.event, trace.manifest, trace.stored_manifest, trace.rows, trace.gone, trace.pulls, trace.deletes,
      trace.restores, trace.held, trace.branch_event ? 1 : 0));
}

bool UsersState(const MirrorStore::Entry& entry) {
  return entry.push_pending || entry.conflict || entry.local_only || !entry.blocked.empty();
}

std::string PullOutcome(const FileOpResult& result, const util::ContentHash& fetched) {
  if (!MirrorTraceEnabled()) {
    return {};
  }
  std::string hash;
  std::string current;
  return std::format("status={} fetched={} here={} error=\"{}\"",
                     result.ok() ? "ok" : result.status == FileOpResult::Status::Conflict ? "conflict" : "error",
                     HashPrefix(fetched, hash), HashPrefix(result.current, current), result.error);
}

std::string WriteOutcome(const RemoteWorkspace::WriteResult& result) {
  using Status = RemoteWorkspace::WriteResult::Status;
  std::string hash;
  return std::format("status={} hash={} unreachable={} may_have_applied={} refused={} manifest={} error=\"{}\"",
                     result.status == Status::Ok         ? "ok"
                     : result.status == Status::Conflict ? "conflict"
                                                         : "error",
                     HashPrefix(result.hash, hash), result.unreachable ? 1 : 0, result.may_have_applied ? 1 : 0,
                     result.blocked ? 1 : 0, result.manifest_id, result.error);
}

constexpr std::size_t kMaxPullsInFlight = 4;
constexpr std::size_t kMaxUnacknowledgedPushes = 8;

constexpr std::uint64_t kMaxPushBytes = 256u * 1024 * 1024;
constexpr int kMaxSettleAttempts = 3;
constexpr int kMaxConflictCopyNames = 100;

constexpr auto kSameCheckout = std::chrono::seconds(10);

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

MirrorSyncEngine::MirrorSyncEngine(RemoteWorkspace& workspace, MirrorStore& store,
                                   Options options, Callbacks callbacks)
    : workspace_(workspace),
      store_(store),
      objects_(store.meta() / "objects"),
      options_(options),
      callbacks_(std::move(callbacks)),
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
    std::error_code ignored;
    if (options_.policy.trash_pulled_delete) {
      for (const auto& left : std::filesystem::directory_iterator(SetAsideDirectory(), ignored)) {
        (void)platform::MovePathToTrash(left.path());
      }
    }
    std::filesystem::remove_all(SetAsideDirectory(), ignored);
    std::filesystem::remove_all(IncomingDirectory(), ignored);
    if (const std::optional<std::string> saved = util::ReadTextFile(store_.meta() / "history")) {
      FileVersionHistory loaded = FileVersionHistory::Decode(*saved);
      std::lock_guard lock(mutex_);
      history_ = std::move(loaded);
    }
  });
}

void MirrorSyncEngine::LoadStore() {
  loading_.store(true, std::memory_order_release);
  queue_.Post([this]() {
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
    bool conflicts = false;
    {
      std::lock_guard lock(mutex_);
      store_.Adopt(contents.has_value() ? std::move(*contents) : MirrorStore::Contents{});
      PublishTallyLocked();
      status_.error = std::move(error);
      status_.state_set_aside = std::move(state_set_aside);
      conflicts = !store_.conflicts().empty();
    }
    if (conflicts && options_.policy.settle_conflict) {
      queue_.PostLatest("settle", [this]() { SettleConflicts(); });
    }
    loading_.store(false, std::memory_order_release);
    ListPending();
    Changed();
  });
}

void MirrorSyncEngine::PutEntry(std::string_view path, MirrorStore::Entry entry) {
  const bool settle = entry.conflict && options_.policy.settle_conflict;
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

void MirrorSyncEngine::PersistNow() {
  auto saved = std::make_shared<std::promise<void>>();
  std::future<void> done = saved->get_future();
  queue_.PostFront([this, saved]() {
    SaveIfUnsaved();
    saved->set_value();
  });
  saved.reset();
  done.wait();
}

MirrorSyncEngine::~MirrorSyncEngine() {
  {
    std::lock_guard lock(alive_->mutex);
    alive_->engine = nullptr;
  }
  queue_.Shutdown();
  SaveIfUnsaved();
  ExpireSetAside(true);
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
  if (!pulls_underway_.empty()) {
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
      [&changed](std::string_view, const MirrorStore::Entry& entry, LocalState local) {
        util::AddPerformanceCounter(util::PerfCounterId::RemoteLocalRescanStats);
        changed = local == LocalState::Differs || (local == LocalState::Missing && entry.base.has_value());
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
    std::vector<PullItem> items;
    for (const std::string& path : paths) {
      const MirrorStore::Entry* entry = store_.Find(path);
      if (entry == nullptr || !entry->has_remote || entry->push_pending || entry->conflict ||
          entry->remote.kind != ManifestEntryKind::File) {
        continue;
      }
      if (!entry->base.has_value() || *entry->base != entry->remote.hash) {
        items.push_back(PullItem{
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
        StreamPriorityPull(std::move(it->path), finished);
        it = items.erase(it);
      } else {
        ++it;
      }
    }
    if (!items.empty()) {
      PullNow(std::move(items), Lane::Interactive);
    }
    finished();
  });
}

std::filesystem::path MirrorSyncEngine::NextIncomingFile() {
  std::error_code ignored;
  std::filesystem::create_directories(IncomingDirectory(), ignored);
  return util::UniqueTemporaryPath(IncomingDirectory() / "pull");
}

void MirrorSyncEngine::StreamPriorityPull(std::string path, std::function<void()> done) {
  BeginExternalWork();
  workspace_.FetchObjectToFile(
      path, NextIncomingFile(), Lane::Bulk,
      [alive = alive_, done = std::move(done), epoch = full_sync_epoch_](RemoteWorkspace::FetchedObject object,
                                                                            std::string error) {
        std::lock_guard lock(alive->mutex);
        MirrorSyncEngine* engine = alive->engine;
        if (engine == nullptr) {
          return;
        }
        std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
            SingleFetchedBatch(std::move(object), error);
        engine->queue_.PostFront(
            [engine, done, epoch, objects = std::move(objects), error = std::move(error)]() mutable {
              engine->ApplyFetched(std::move(objects), error, epoch);
              if (done) {
                done();
              }
            });
        engine->EndExternalWork();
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
    PushNow(path);
  });
}

void MirrorSyncEngine::NotifyLocalTreeOps(std::vector<LocalTreeOp> ops) {
  queue_.Post([this, ops = std::move(ops)]() {
    if (store_failed_) {
      return;
    }
    using Pending = MirrorStore::PendingTreeOp;
    for (const LocalTreeOp& op : ops) {
      switch (op.kind) {
        case LocalTreeOp::Kind::CreateFile: {
          MirrorStore::Entry entry = EntryAt(op.path);
          entry.push_pending = true;
          PutEntry(op.path, std::move(entry));
          break;
        }
        case LocalTreeOp::Kind::CreateDirectory:
          store_.pending_tree_ops().push_back(Pending{Pending::Kind::CreateDirectory, op.path, {}});
          break;
        case LocalTreeOp::Kind::Rename:
          store_.pending_tree_ops().push_back(Pending{Pending::Kind::Rename, op.path, op.new_path});
          break;
        case LocalTreeOp::Kind::Delete:
          store_.pending_tree_ops().push_back(Pending{Pending::Kind::Delete, op.path, {}});
          break;
      }
    }
    Save();
    DrainTreeOps();
    for (const LocalTreeOp& op : ops) {
      if (op.kind == LocalTreeOp::Kind::CreateFile) {
        PushNow(op.path);
      }
    }
    ListPending();
    Save();
    Changed();
  });
}

void MirrorSyncEngine::ExpectLocalChanges(std::vector<std::string> paths) {
  std::lock_guard lock(mutex_);
  expected_local_changes_.insert(expected_local_changes_.end(), std::make_move_iterator(paths.begin()),
                                 std::make_move_iterator(paths.end()));
}

void MirrorSyncEngine::SettleLocalChanges(std::vector<std::string> paths) {
  queue_.Post([this, paths = std::move(paths)]() {
    std::lock_guard lock(mutex_);
    for (const std::string& path : paths) {
      if (const auto found = std::ranges::find(expected_local_changes_, path); found != expected_local_changes_.end()) {
        expected_local_changes_.erase(found);
      }
    }
  });
}

bool MirrorSyncEngine::ExpectsLocalChange(std::string_view path) const {
  std::lock_guard lock(mutex_);
  return std::ranges::any_of(expected_local_changes_, [path](const std::string& expected) {
    return path.starts_with(expected) && (path.size() == expected.size() || path[expected.size()] == '/');
  });
}

void MirrorSyncEngine::DrainTreeOps() {
  for (;;) {
    auto& pending = store_.pending_tree_ops();
    if (pending.empty()) {
      return;
    }
    const MirrorStore::PendingTreeOp& front = pending.front();
    using Pending = MirrorStore::PendingTreeOp;
    LocalTreeOp op;
    op.kind = front.kind == Pending::Kind::CreateDirectory ? LocalTreeOp::Kind::CreateDirectory
              : front.kind == Pending::Kind::Rename        ? LocalTreeOp::Kind::Rename
                                                           : LocalTreeOp::Kind::Delete;
    op.path = front.path;
    op.new_path = front.new_path;
    if (!TreeOpNow(op)) {
      return;
    }
    pending.pop_front();
    Save();
  }
}

bool MirrorSyncEngine::TreeOpNow(const LocalTreeOp& op) {
  using TreeOp = RemoteWorkspace::TreeOp;
  using Status = RemoteWorkspace::WriteResult::Status;
  if (!IsSafeRelativePath(op.path) ||
      (op.kind == LocalTreeOp::Kind::Rename && !IsSafeRelativePath(op.new_path))) {
    return true;
  }
  if (op.kind == LocalTreeOp::Kind::CreateFile) {
    PushNow(op.path);
    return true;
  }
  if (op.kind == LocalTreeOp::Kind::CreateDirectory) {
    const auto result = workspace_.ApplyTreeOpSync(TreeOp::MakeDirectory, op.path, {},
                                                   Precondition::Anything());
    if (result.unreachable) {
      return false;
    }
    if (result.status == Status::Error) {
      SetError(result.error);
    }
    return true;
  }
  if (op.kind == LocalTreeOp::Kind::Delete) {
    return DeleteTreeNow(op.path);
  }
  Precondition expect = Precondition::Anything();
  if (const MirrorStore::Entry* entry = store_.Find(op.path); entry != nullptr && entry->base.has_value()) {
    expect = Precondition::Of(*entry->base);
  }
  const bool rename = op.kind == LocalTreeOp::Kind::Rename;
  const auto result = workspace_.ApplyTreeOpSync(rename ? TreeOp::Rename : TreeOp::Delete, op.path,
                                                 rename ? op.new_path : std::string(), expect);
  if (result.unreachable) {
    return false;
  }
  const auto& entries = store_.entries();
  const std::string prefix = op.path + "/";
  std::vector<std::string> affected;
  for (auto it = entries.lower_bound(op.path);
       it != entries.end() && (it->first == op.path || it->first.rfind(prefix, 0) == 0); ++it) {
    affected.push_back(it->first);
  }
  if (result.status == Status::Ok) {
    NoteRemovedOnHost(op.path, result.manifest_id);
    for (const std::string& path : affected) {
      MirrorStore::Entry moved = EntryAt(path);
      EraseEntry(path);
      if (rename) {
        PutEntry(op.new_path + path.substr(op.path.size()), std::move(moved));
      }
    }
    return true;
  }
  if (result.status == Status::Error) {
    SetError(result.error);
    return true;
  }
  if (rename) {
    for (const std::string& path : affected) {
      MirrorStore::Entry moved = EntryAt(path);
      moved.has_remote = false;
      moved.push_pending = false;
      moved.conflict = true;
      moved.renamed_from = path;
      PutEntry(op.new_path + path.substr(op.path.size()), std::move(moved));
    }
  }
  return true;
}

void MirrorSyncEngine::ResolveConflict(std::string path, Resolution resolution,
                                       std::optional<util::ContentHash> expect_host) {
  if (!IsSafeRelativePath(path)) {
    return;
  }
  queue_.PostFront([this, path = std::move(path), resolution, expect_host]() {
    ResolveNow(path, resolution, expect_host);
    ListPending();
    Save();
    Changed();
  });
}

std::optional<RemoteWorkspace::FetchedObject> MirrorSyncEngine::FetchCurrent(const std::string& path,
                                                                           std::string* error) {
  std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
      workspace_.FetchObjectsSync({path}, Lane::Interactive, error);
  if (!objects.has_value() || objects->size() != 1) {
    if (error->empty()) {
      *error = "the host did not answer";
    }
    return std::nullopt;
  }
  RemoteWorkspace::FetchedObject& object = objects->front();
  if (object.missing) {
    *error = path + " no longer exists on the host";
    return std::nullopt;
  }
  if (!object.hash.has_value()) {
    *error = object.error;
    return std::nullopt;
  }
  return std::move(object);
}

std::optional<std::filesystem::path> MirrorSyncEngine::WriteCopy(std::string_view subdir,
                                                                const std::string& path,
                                                                std::string_view bytes, std::string* error) {
  const std::filesystem::path copies = store_.meta() / "host-copies" / subdir;
  std::error_code ec;
  std::filesystem::create_directories(copies, ec);
  const FileOpResult written = WriteTreeFile(copies, path, bytes, Precondition::Anything(), 0444);
  if (!written.ok()) {
    *error = written.error;
    return std::nullopt;
  }
  return copies / path;
}

void MirrorSyncEngine::FetchHostCopy(std::string path, HostCopyDone done) {
  if (!IsSafeRelativePath(path)) {
    done(std::nullopt, "not a path in the project");
    return;
  }
  queue_.PostFront([this, path = std::move(path), done = std::move(done)]() {
    std::string error;
    const std::optional<RemoteWorkspace::FetchedObject> object = FetchCurrent(path, &error);
    std::optional<std::filesystem::path> copy =
        object.has_value() ? WriteCopy("", path, object->content, &error) : std::nullopt;
    done(std::move(copy), std::move(error));
  });
}

void MirrorSyncEngine::FetchMergeSides(std::string path, MergeSidesDone done) {
  if (!IsSafeRelativePath(path)) {
    done(std::nullopt, "not a path in the project");
    return;
  }
  queue_.PostFront([this, path = std::move(path), done = std::move(done)]() {
    std::optional<util::ContentHash> base;
    if (const MirrorStore::Entry* entry = store_.Find(path); entry != nullptr && entry->conflict) {
      base = entry->base;
    }
    if (!base.has_value()) {
      done(std::nullopt, path + " has no version both sides started from");
      return;
    }
    const std::optional<std::string> base_bytes = objects_.Get(*base);
    if (!base_bytes.has_value()) {
      done(std::nullopt, "the version both sides started from is not kept for " + path +
                             " (too large); use Compare");
      return;
    }
    std::string error;
    const std::optional<RemoteWorkspace::FetchedObject> host = FetchCurrent(path, &error);
    if (!host.has_value()) {
      done(std::nullopt, std::move(error));
      return;
    }
    std::optional<std::filesystem::path> base_copy = WriteCopy(".base", path, *base_bytes, &error);
    std::optional<std::filesystem::path> host_copy =
        base_copy.has_value() ? WriteCopy("", path, host->content, &error) : std::nullopt;
    if (!host_copy.has_value()) {
      done(std::nullopt, std::move(error));
      return;
    }
    done(MergeSides{.base = std::move(*base_copy), .host = std::move(*host_copy), .host_hash = *host->hash},
         {});
  });
}

void MirrorSyncEngine::FetchHostFile(std::string host_path, std::filesystem::path local_path,
                                     HostCopyDone done) {
  queue_.PostFront([this, host_path = std::move(host_path), local_path = std::move(local_path),
                    done = std::move(done)]() {
    std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects;
    std::string error;
    struct Wait {
      std::mutex mutex;
      std::condition_variable cv;
      bool finished = false;
    } wait;
    workspace_.ReadHostFile(host_path, [&](std::optional<std::vector<RemoteWorkspace::FetchedObject>> got,
                                           std::string why) {
      std::lock_guard lock(wait.mutex);
      objects = std::move(got);
      error = std::move(why);
      wait.finished = true;
      wait.cv.notify_all();
    });
    {
      std::unique_lock lock(wait.mutex);
      if (!wait.cv.wait_for(lock, std::chrono::seconds(60), [&] { return wait.finished; })) {
        done(std::nullopt, "the host did not answer");
        return;
      }
    }
    if (!objects.has_value() || objects->size() != 1) {
      done(std::nullopt, error.empty() ? "the host did not answer" : error);
      return;
    }
    RemoteWorkspace::FetchedObject& object = objects->front();
    if (object.missing || !object.hash.has_value()) {
      done(std::nullopt, object.missing ? host_path + " does not exist on the host" : object.error);
      return;
    }
    std::error_code ec;
    std::filesystem::create_directories(local_path.parent_path(), ec);
    const FileOpResult written = WriteTreeFile(local_path.parent_path(), local_path.filename().string(),
                                               object.content, Precondition::Anything(), 0444);
    if (!written.ok()) {
      done(std::nullopt, written.error);
      return;
    }
    done(local_path, {});
  });
}

std::vector<MirrorSyncEngine::Blocked> MirrorSyncEngine::BlockedSaves() const {
  std::lock_guard lock(mutex_);
  std::vector<Blocked> blocked;
  blocked.reserve(store_.blocked().size());
  for (const std::string& path : store_.blocked()) {
    blocked.push_back(Blocked{.path = path, .reason = store_.Find(path)->blocked});
  }
  return blocked;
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
    PushNow(path);
  });
}

std::vector<std::string> MirrorSyncEngine::Conflicts() const {
  std::lock_guard lock(mutex_);
  return std::vector<std::string>(store_.conflicts().begin(), store_.conflicts().end());
}

std::vector<MirrorSyncEngine::Conflict> MirrorSyncEngine::ConflictDetails() const {
  std::vector<Conflict> conflicts;
  {
    std::lock_guard lock(mutex_);
    conflicts.reserve(store_.conflicts().size());
    for (const std::string& path : store_.conflicts()) {
      const MirrorStore::Entry& entry = *store_.Find(path);
      conflicts.push_back(Conflict{.path = path, .on_host = entry.has_remote, .renamed_from = entry.renamed_from});
    }
  }
  for (Conflict& conflict : conflicts) {
    std::error_code ignored;
    conflict.in_mirror = std::filesystem::exists(store_.tree() / conflict.path, ignored);
  }
  return conflicts;
}

void MirrorSyncEngine::KeepReplaced(std::string_view path, const Precondition& expect) const {
  if (options_.policy.before_replace && expect.kind == Precondition::Kind::Hash) {
    options_.policy.before_replace(path, store_.tree() / std::filesystem::path(std::string(path)));
  }
}

void MirrorSyncEngine::ResolveNow(const std::string& path, Resolution resolution,
                                  const std::optional<util::ContentHash>& expect_host,
                                  const Precondition& expect_local) {
  using Status = RemoteWorkspace::WriteResult::Status;
  std::lock_guard path_lock(store_.PathLock(path));
  const MirrorStore::Entry* held = store_.Find(path);
  if (held == nullptr) {
    return;
  }
  const bool blocked = held->push_pending && !held->blocked.empty();
  if (!(held->conflict || (blocked && resolution == Resolution::KeepLocal))) {
    return;
  }
  MirrorStore::Entry entry = *held;
  if (resolution == Resolution::KeepLocal) {
    std::string content;
    const FileOpResult read = ReadTreeFile(store_.tree(), path, kMaxPushBytes,
                                           [&](std::string_view chunk) { content.append(chunk); });
    if (read.status == FileOpResult::Status::Error) {
      SetError(read.error);
      return;
    }
    const bool local_exists = read.ok();
    const bool replacing = !entry.conflict && !entry.blocked.empty();
    RemoteWorkspace::WriteResult result;
    if (local_exists) {
      const std::optional<std::uint32_t> mode =
          entry.has_remote && entry.remote.mode != 0 ? std::optional(entry.remote.mode) : std::nullopt;
      result = workspace_.WriteFileSync(path, content,
                                        expect_host.has_value() ? Precondition::Of(*expect_host)
                                        : replacing             ? Precondition::Replacing()
                                                                : Precondition::Anything(),
                                        mode);
    } else {
      result = workspace_.ApplyTreeOpSync(
          RemoteWorkspace::TreeOp::Delete, path, {},
          expect_host.has_value() ? Precondition::Of(*expect_host) : Precondition::Anything());
    }
    TraceMirror(local_exists ? "keep-local" : "keep-local-delete", path, &entry, WriteOutcome(result));
    if (result.status != Status::Ok) {
      if (result.blocked && !entry.blocked.empty()) {
        entry.blocked = result.error;
        PutEntry(path, std::move(entry));
        return;
      }
      SetError(expect_host.has_value() && result.status == Status::Conflict
                   ? path + " changed on the host again while it was merged; merge it again"
               : result.error.empty() ? "the host refused the overwrite of " + path
                                      : result.error);
      return;
    }
    if (!local_exists) {
      NoteRemovedOnHost(path, result.manifest_id);
      EraseEntry(path);
      return;
    }
    if (!result.hash.has_value()) {
      SetError("the host's answer to the overwrite of " + path + " carried no content hash");
      return;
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
    PutEntry(path, std::move(entry));
    return;
  }
  std::string error;
  std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
      workspace_.FetchObjectsSync({path}, Lane::Interactive, &error);
  if (!objects.has_value() || objects->size() != 1) {
    SetError(error.empty() ? "the host did not send " + path : error);
    return;
  }
  RemoteWorkspace::FetchedObject& object = objects->front();
  if (!object.missing && !object.hash.has_value()) {
    SetError(object.error);
    return;
  }
  const std::uint32_t mode = entry.has_remote && entry.remote.mode != 0 ? entry.remote.mode : 0644;
  if (!object.missing) {
    KeepReplaced(path, expect_local);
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
    SetError(written.error);
    return;
  }
  if (object.missing) {
    EraseEntry(path);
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
    PutEntry(path, std::move(entry));
  }
  util::InvokeIfSet(callbacks_.materialized, std::vector<std::string>{path});
}

void MirrorSyncEngine::KeepHeldDeletes() {
  queue_.Post([this]() {
    const std::vector<std::string> kept(held_deletes_.begin(), held_deletes_.end());
    held_deletes_.clear();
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
    for (const std::string& path : kept) {
      PushNow(path);
    }
  });
}

void MirrorSyncEngine::ApproveHeldDeletes() {
  queue_.Post([this]() {
    const std::vector<std::string> deletes(held_deletes_.begin(), held_deletes_.end());
    held_deletes_.clear();
    PublishHeldDeletes();
    DeleteNow(deletes, false);
    ListPending();
    Save();
    Changed();
  });
}

void MirrorSyncEngine::RecordHostChange(const std::string& path, HostChange::Kind kind,
                                        std::optional<util::ContentHash> previous) {
  std::lock_guard lock(mutex_);
  if (previous.has_value()) {
    history_.Record(path, *previous, static_cast<std::uint64_t>(WallClockNowNs() / 1'000'000'000));
    history_unsaved_ = true;
  }
  auto [it, inserted] = host_changes_.try_emplace(path);
  HostChange& change = it->second;
  if (inserted) {
    change.path = path;
    change.previous = previous;
    change.kind = kind;
  } else {
    if (change.kind == HostChange::Kind::Added && kind == HostChange::Kind::Deleted) {
      host_changes_.erase(it);
      ++status_.host_changes;
      status_.host_changed_files = host_changes_.size();
      return;
    }
    change.kind = change.kind == HostChange::Kind::Deleted && kind == HostChange::Kind::Added
                      ? HostChange::Kind::Modified
                      : (change.kind == HostChange::Kind::Added ? change.kind : kind);
  }
  change.sequence = ++host_change_sequence_;
  ++status_.host_changes;
  if (host_changes_.size() > kMaxHostChanges) {
    auto oldest = host_changes_.begin();
    for (auto candidate = host_changes_.begin(); candidate != host_changes_.end(); ++candidate) {
      if (candidate->second.sequence < oldest->second.sequence) {
        oldest = candidate;
      }
    }
    evicted_host_change_sequence_ = std::max(evicted_host_change_sequence_, oldest->second.sequence);
    host_changes_.erase(oldest);
  }
  status_.host_changed_files = host_changes_.size();
}

MirrorSyncEngine::HostChangeTally MirrorSyncEngine::HostChangesSince(std::uint64_t sequence) const {
  std::lock_guard lock(mutex_);
  HostChangeTally tally{.more = evicted_host_change_sequence_ > sequence, .through = host_change_sequence_};
  for (const auto& [path, change] : host_changes_) {
    (void)path;
    tally.files += change.sequence > sequence ? 1 : 0;
  }
  return tally;
}

std::vector<MirrorSyncEngine::HostChange> MirrorSyncEngine::HostChanges() const {
  std::vector<HostChange> changes;
  {
    std::lock_guard lock(mutex_);
    changes.reserve(host_changes_.size());
    for (const auto& [path, change] : host_changes_) {
      (void)path;
      changes.push_back(change);
    }
  }
  std::sort(changes.begin(), changes.end(),
            [](const HostChange& a, const HostChange& b) { return a.sequence > b.sequence; });
  return changes;
}

void MirrorSyncEngine::ClearHostChanges() {
  {
    std::lock_guard lock(mutex_);
    host_changes_.clear();
    status_.host_changes = 0;
    status_.host_changed_files = 0;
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
      if (const auto it = host_changes_.find(path); it != host_changes_.end()) {
        previous = it->second.previous;
      }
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
    std::optional<std::filesystem::path> copy = WriteCopy(".before", path, *bytes, &error);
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
    std::optional<std::filesystem::path> copy = WriteCopy(".history", path, *bytes, &error);
    done(std::move(copy), std::move(error));
  });
}

MirrorSyncEngine::Status MirrorSyncEngine::status() const {
  Status status;
  {
    std::lock_guard lock(mutex_);
    status = status_;
  }
  status.syncing = status.syncing || sync_requested_.load(std::memory_order_acquire);
  return status;
}

MirrorSyncEngine::ContentState MirrorSyncEngine::StateOf(std::string_view path) const {
  std::lock_guard lock(mutex_);
  const auto it = store_.entries().find(path);
  if (it == store_.entries().end()) {
    return host_unreadable_.Contains(path) ? ContentState::HostUnreadable : ContentState::Unknown;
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
    status_.tree_ops_waiting = store_.pending_tree_ops().size();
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
    if ((pull_pipelines_ > 0 || watch_deltas_queued_.load(std::memory_order_acquire) > 0) &&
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
  if (state_save_deferred_ && pull_pipelines_ == 0 &&
      watch_deltas_queued_.load(std::memory_order_acquire) == 0) {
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
      util::WriteTextFileAtomically(store_.meta() / "history", history_.Encode(), nullptr,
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
  if (RemovedOnHostAsOf(row.path, manifest_id)) {
    TraceMirror("host-row", row.path, store_.Find(row.path),
                std::format("skipped: removed here as of manifest {}", manifest_id));
    return;
  }
  if (row.kind == ManifestEntryKind::Unreadable) {
    NoteHostUnreadable(row.path);
    HoldAnEditHereWhileTheHostCannotRead(row.path);
    return;
  }
  const bool readable_again = ForgetHostUnreadable(row.path);
  const MirrorStore::Entry* held = store_.Find(row.path);
  const bool listed_before = held != nullptr && held->has_remote;
  MirrorStore::Entry entry = held != nullptr ? *held : MirrorStore::Entry{};
  const std::string path = std::move(row.path);
  if (held != nullptr && (UsersState(entry) || !entry.has_remote || entry.remote.hash != row.hash)) {
    std::string hash;
    TraceMirror("host-row", path, &entry,
                std::format("before: row={} manifest={}", HashPrefix(row.hash, hash), manifest_id));
  }
  if (held != nullptr && manifest_id != 0 && manifest_id <= entry.pushed_manifest) {
    return;
  }
  const MirrorStore::RemoteContent listed_as = entry.remote;
  if (synced_once_ && row.kind == ManifestEntryKind::File) {
    const std::optional<util::ContentHash> host_held =
        listed_before && entry.remote.kind == ManifestEntryKind::File ? std::optional(entry.remote.hash)
        : entry.local_only                                             ? entry.base
                                                                       : std::nullopt;
    if (!host_held.has_value()) {
      RecordHostChange(path, HostChange::Kind::Added, std::nullopt);
    } else if (*host_held != row.hash) {
      RecordHostChange(path, HostChange::Kind::Modified, host_held);
    }
  }
  entry.has_remote = true;
  entry.local_only = false;
  entry.remote = MirrorStore::RemoteContent(std::move(row));
  switch (entry.remote.kind) {
    case ManifestEntryKind::Symlink:
      plan.links.emplace_back(path, entry.remote.link_target);
      break;
    case ManifestEntryKind::Submodule:
      plan.directories.push_back(path);
      break;
    case ManifestEntryKind::File:
      ReconcileListedFile(path, entry, listed_before && !readable_again, listed_as, plan);
      break;
    case ManifestEntryKind::Unreadable:
      break;
  }
  PutEntry(path, std::move(entry));
}

void MirrorSyncEngine::NoteRemovedOnHost(const std::string& path, std::uint64_t manifest_id) {
  std::uint64_t& newest = removed_on_host_[path];
  newest = std::max(newest, manifest_id);
}

bool MirrorSyncEngine::RemovedOnHostAsOf(std::string_view path, std::uint64_t manifest_id) const {
  for (std::string_view prefix = path; !removed_on_host_.empty();) {
    if (const auto found = removed_on_host_.find(prefix);
        found != removed_on_host_.end() && manifest_id <= found->second) {
      return true;
    }
    const std::size_t slash = prefix.rfind('/');
    if (slash == std::string_view::npos) {
      return false;
    }
    prefix = prefix.substr(0, slash);
  }
  return false;
}

void MirrorSyncEngine::ForgetRemovalsListedBefore(std::uint64_t manifest_id) {
  std::erase_if(removed_on_host_, [manifest_id](const auto& removal) { return removal.second < manifest_id; });
}

void MirrorSyncEngine::ReconcileListedFile(const std::string& path, MirrorStore::Entry& entry,
                                           bool listed_before, const MirrorStore::RemoteContent& listed_as,
                                           Plan& plan) {
  if (entry.push_pending) {
    if (!entry.blocked.empty()) {
      if (listed_before && listed_as == entry.remote) {
        return;
      }
      entry.blocked.clear();
    }
    plan.pushes.push_back(path);
    return;
  }
  const auto adopt_if_local_is_the_hosts = [&]() {
    if (util::HashFileContent(store_.tree() / path) != std::optional(entry.remote.hash)) {
      return false;
    }
    entry.conflict = false;
    entry.renamed_from.clear();
    entry.base = entry.remote.hash;
    store_.RecordLocal(path, entry);
    return true;
  };
  if (entry.conflict) {
    (void)adopt_if_local_is_the_hosts();
    return;
  }
  const LocalState local = store_.CheckLocal(path, entry);
  const bool host_moved = !entry.base.has_value() || *entry.base != entry.remote.hash;
  if (local == LocalState::Missing) {
    if (ExpectsLocalChange(path)) {
      return;
    }
    entry.base.reset();
    entry.local_known = false;
    if (entry.remote.size <= options_.max_file_bytes) {
      plan.pulls.push_back(PullItem{
          .path = path, .size = entry.remote.size, .base = {}, .want = entry.remote.hash});
    }
  } else if (local == LocalState::MatchesBase) {
    if (host_moved) {
      plan.pulls.push_back(PullItem{
          .path = path, .size = entry.remote.size, .base = entry.base, .want = entry.remote.hash});
    }
  } else if (adopt_if_local_is_the_hosts()) {
    return;
  } else if (!host_moved) {
    entry.push_pending = true;
    plan.pushes.push_back(path);
  } else {
    entry.conflict = true;
  }
}

void MirrorSyncEngine::ReconcileDelete(const std::string& path, Plan& plan, HostHeld host_held) {
  ForgetHostUnreadable(path);
  const MirrorStore::Entry* held = store_.Find(path);
  if (held == nullptr) {
    return;
  }
  MirrorStore::Entry entry = *held;
  if (host_held == HostHeld::ThePushToo && entry.local_only && !entry.push_pending && !entry.conflict &&
      entry.blocked.empty() && entry.base.has_value()) {
    entry.local_only = false;
    entry.has_remote = true;
    entry.remote = MirrorStore::RemoteContent{};
    entry.remote.hash = *entry.base;
  }
  if (synced_once_ && entry.has_remote && entry.remote.kind == ManifestEntryKind::File) {
    RecordHostChange(path, HostChange::Kind::Deleted, entry.remote.hash);
  }
  if (UsersState(entry)) {
    TraceMirror("host-delete", path, &entry, "before");
  }
  if (entry.local_only || entry.push_pending || entry.conflict) {
    if (!entry.blocked.empty() && !entry.has_remote) {
      TraceMirror("host-delete", path, &entry, "kept: blocked and never listed");
      PutEntry(path, std::move(entry));
      return;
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
    PutEntry(path, std::move(entry));
    return;
  }
  if (!entry.has_remote) {
    EraseEntry(path);
    return;
  }
  const LocalState local = entry.remote.kind == ManifestEntryKind::File ? store_.CheckLocal(path, entry)
                                                                        : LocalState::MatchesBase;
  if (local == LocalState::Missing) {
    EraseEntry(path);
    return;
  }
  if (local == LocalState::Differs) {
    entry.has_remote = false;
    entry.conflict = true;
    TraceMirror("host-delete", path, &entry, "conflict: changed here");
  } else {
    plan.deletes.push_back(path);
  }
  PutEntry(path, std::move(entry));
}

void MirrorSyncEngine::HoldMassDelete(Plan& plan, std::size_t previously_remote) {
  ExpireSetAside(false);
  if (!InBranchEvent()) {
    const std::size_t window = set_aside_.size();
    const std::size_t removing = plan.deletes.size() + window;
    const double share = options_.mass_delete_fraction * static_cast<double>(previously_remote + window);
    if (!plan.deletes.empty() && removing >= options_.mass_delete_min_rows &&
        static_cast<double>(removing) > share) {
      held_deletes_.insert(plan.deletes.begin(), plan.deletes.end());
      held_at_ = std::chrono::steady_clock::now();
      plan.deletes.clear();
      std::move(set_aside_.begin(), set_aside_.end(), std::back_inserter(plan.restores));
      set_aside_.clear();
    }
  }
  PublishHeldDeletes();
}

void MirrorSyncEngine::PublishHeldDeletes() {
  std::lock_guard lock(mutex_);
  status_.held_deletes = held_deletes_.size();
}

void MirrorSyncEngine::ExpireSetAside(bool all) {
  const auto cutoff = std::chrono::steady_clock::now() - kSameCheckout;
  while (!set_aside_.empty() && (all || set_aside_.front().at < cutoff)) {
    std::error_code ignored;
    if (!set_aside_.front().trashed) {
      std::filesystem::remove_all(set_aside_.front().aside, ignored);
    }
    set_aside_.pop_front();
  }
}

void MirrorSyncEngine::OnRepositoryMoved(Plan& plan) {
  const auto now = std::chrono::steady_clock::now();
  repository_moved_at_ = now;
  if (!held_deletes_.empty() && now - held_at_ <= kSameCheckout) {
    plan.deletes.insert(plan.deletes.end(), held_deletes_.begin(), held_deletes_.end());
    held_deletes_.clear();
  }
  PublishHeldDeletes();
}

bool MirrorSyncEngine::InBranchEvent() const {
  return repository_moved_at_.has_value() &&
         std::chrono::steady_clock::now() - *repository_moved_at_ <= kSameCheckout;
}

void MirrorSyncEngine::SetSyncing(bool syncing) {
  std::lock_guard lock(mutex_);
  status_.syncing = syncing;
  status_.synced_once = synced_once_;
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
  if (!synced_once_ || rescan_requested || swept.has_value()) {
    AdoptUntrackedLocalFiles(swept.has_value() ? std::move(*swept) : TakeUntrackedLocalFiles());
  }
  DrainTreeOps();
  std::string error;
  std::optional<RemoteWorkspace::Manifest> manifest = workspace_.FetchManifestSync(&error);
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
  DropRefusedHostPaths(manifest->rows, nullptr);
  if (options_.policy.follow_host_renames) {
    FollowHostRenames(manifest->rows, RemovedFromHost(manifest->rows, nullptr));
  }
  Plan plan;
  const std::size_t previously_remote = store_.tally().remote;
  held_deletes_.clear();
  {
    std::lock_guard lock(mutex_);
    status_.unreadable = 0;
    status_.first_unreadable.clear();
    host_unreadable_.StartListing();
  }
  std::vector<std::string> acknowledged;
  std::set<std::string, std::less<>> pushed_before_this_manifest;
  std::vector<std::string> unlisted;
  auto listed = manifest->rows.cbegin();
  for (const auto& [path, entry] : store_.entries()) {
    if (entry.pushed_manifest != 0) {
      acknowledged.push_back(path);
      if (manifest->id > entry.pushed_manifest) {
        pushed_before_this_manifest.insert(path);
      }
    }
    while (listed != manifest->rows.cend() && listed->path < path) {
      ++listed;
    }
    if (listed == manifest->rows.cend() || listed->path != path) {
      unlisted.push_back(path);
    }
  }
  for (const std::string& path : acknowledged) {
    MirrorStore::Entry entry = EntryAt(path);
    entry.pushed_manifest = 0;
    PutEntry(path, std::move(entry));
  }
  for (ManifestRow& row : manifest->rows) {
    ReconcileRow(std::move(row), plan, manifest->id);
  }
  {
    std::lock_guard lock(mutex_);
    host_unreadable_.EndListing();
  }
  for (const std::string& path : unlisted) {
    ReconcileDelete(path, plan,
                    pushed_before_this_manifest.contains(path) ? HostHeld::ThePushToo : HostHeld::AsListed);
  }
  HoldMassDelete(plan, previously_remote);
  TraceListing({.event = "listing",
                .manifest = manifest->id,
                .stored_manifest = store_.manifest_id(),
                .rows = manifest->rows.size(),
                .gone = unlisted.size(),
                .pulls = plan.pulls.size(),
                .deletes = plan.deletes.size(),
                .restores = plan.restores.size(),
                .held = held_deletes_.size(),
                .branch_event = InBranchEvent()});
  store_.set_manifest_id(manifest->id);
  ForgetRemovalsListedBefore(manifest->id);
  SetError({});
  ListPending();
  Save();
  Changed();
  Execute(std::move(plan), [this]() {
    synced_once_ = true;
    SetSyncing(false);
    ListPending();
    Save();
    Changed();
    SweepObjects();
    util::ReleaseFreedHeap();
    RunOwedRescan();
  });
}

bool MirrorSyncEngine::CoveredByPendingTreeOp(std::string_view path, bool as_source) const {
  using Pending = MirrorStore::PendingTreeOp;
  for (const Pending& op : store_.pending_tree_ops()) {
    const std::string_view root = as_source ? std::string_view(op.path) : std::string_view(op.new_path);
    if (root.empty() || (!as_source && op.kind != Pending::Kind::Rename)) {
      continue;
    }
    if (path == root || (path.size() > root.size() && path.starts_with(root) && path[root.size()] == '/')) {
      return true;
    }
  }
  return false;
}

MirrorSyncEngine::UntrackedFiles MirrorSyncEngine::TakeUntrackedLocalFiles() {
  UntrackedFiles untracked;
  for (std::string& relative : store_.TakeUnrecordedFiles()) {
    if (!IsSafeRelativePath(relative) || store_.entries().contains(relative) ||
        CoveredByPendingTreeOp(relative, false)) {
      continue;
    }
    std::filesystem::path absolute = store_.tree() / relative;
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
        return entry.base.has_value() && !entry.push_pending && !entry.conflict && !CoveredByPendingTreeOp(path, true);
      },
      [this, &gone_by_base](std::string_view path, const MirrorStore::Entry& entry, LocalState local) {
        if (local == LocalState::Missing && !ExpectsLocalChange(path)) {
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

void MirrorSyncEngine::ApplyWatchDelta(RemoteWorkspace::WatchDelta delta) {
  watch_deltas_queued_.fetch_add(1, std::memory_order_acq_rel);
  queue_.Post([this, delta = std::move(delta)]() mutable {
    struct CountedOut {
      MirrorSyncEngine* engine;
      ~CountedOut() {
        engine->watch_deltas_queued_.fetch_sub(1, std::memory_order_acq_rel);
        engine->SaveDeferredIfIdle();
      }
    } counted_out{this};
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
      FollowHostRenames(delta.rows, RemovedFromHost(delta.rows, &delta.deleted));
    }
    const std::size_t previously_remote = store_.tally().remote;
    for (ManifestRow& row : delta.rows) {
      if (!held_deletes_.empty()) {
        held_deletes_.erase(row.path);
      }
      ReconcileRow(std::move(row), plan, delta.manifest_id);
    }
    for (const std::string& path : delta.deleted) {
      const MirrorStore::Entry* held = store_.Find(path);
      if (held != nullptr && delta.manifest_id > held->pushed_manifest) {
        ReconcileDelete(path, plan, held->pushed_manifest != 0 ? HostHeld::ThePushToo : HostHeld::AsListed);
      }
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
    ForgetRemovalsListedBefore(delta.manifest_id);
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
  DeleteNow(plan.deletes, true);
  RestoreNow(std::move(plan.restores));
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
  for (std::string& path : plan.pushes) {
    queue_.Post([this, path = std::move(path)]() { PushNow(path); });
  }
  auto pipeline = std::make_shared<PullPipeline>();
  pipeline->on_drained = std::move(on_done);
  std::erase_if(plan.pulls, [&](const PullItem& item) {
    const auto underway = pulls_underway_.find(item.path);
    if (underway == pulls_underway_.end() || underway->second.want != item.want) {
      return false;
    }
    underway->second.deferring.push_back(pipeline);
    ++pipeline->deferred;
    return true;
  });
  if (std::vector<RemoteWorkspace::FetchedObject> held = FillFromStore(plan.pulls); !held.empty()) {
    ApplyFetched(std::move(held), {}, full_sync_epoch_);
  }
  for (const PullItem& item : plan.pulls) {
    pulls_underway_[item.path].want = item.want;
  }
  ++pull_pipelines_;
  std::vector<PullItem> batch;
  std::uint64_t batch_bytes = 0;
  std::vector<PullItem> large;
  for (PullItem& item : plan.pulls) {
    if (item.size > options_.large_file_bytes) {
      large.push_back(std::move(item));
      continue;
    }
    if (!batch.empty() && (batch.size() >= options_.pull_batch_files ||
                           batch_bytes + item.size > options_.pull_batch_bytes)) {
      pipeline->batches.push_back(std::move(batch));
      batch.clear();
      batch_bytes = 0;
    }
    batch_bytes += item.size;
    batch.push_back(std::move(item));
  }
  if (!batch.empty()) {
    pipeline->batches.push_back(std::move(batch));
  }
  for (PullItem& item : large) {
    pipeline->batches.push_back({std::move(item)});
  }
  LaunchPulls(pipeline);
}

void MirrorSyncEngine::LaunchPulls(const std::shared_ptr<PullPipeline>& pipeline) {
  if (pipeline->batches.empty() && pipeline->in_flight == 0 && pipeline->deferred == 0) {
    if (!pipeline->drained) {
      pipeline->drained = true;
      --pull_pipelines_;
      SaveDeferredIfIdle();
    }
    if (pipeline->on_drained) {
      queue_.Post(std::exchange(pipeline->on_drained, {}));
    }
    return;
  }
  while (pipeline->in_flight < kMaxPullsInFlight && !pipeline->batches.empty() &&
         !pipeline->large_in_flight) {
    const std::vector<PullItem>& next = pipeline->batches.front();
    const bool large = next.size() == 1 && next.front().size > options_.large_file_bytes;
    if (large && pipeline->in_flight > 0) {
      return;
    }
    if (large) {
      const MirrorStore::Entry* entry = store_.Find(next.front().path);
      if (entry == nullptr || (entry->base.has_value() && next.front().want == entry->base)) {
        ReleasePulls({{next.front().path, next.front().want}});
        pipeline->batches.pop_front();
        continue;
      }
    }
    PullBatch batch = TakePullBatch(*pipeline);
    ++pipeline->in_flight;
    pipeline->large_in_flight = large;
    BeginExternalWork();
    if (large) {
      workspace_.FetchObjectToFile(
          batch.paths.front(), NextIncomingFile(), Lane::Bulk,
          [alive = alive_, pipeline, epoch = full_sync_epoch_, claims = std::move(batch.claims)](
              RemoteWorkspace::FetchedObject object, std::string error) mutable {
            std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
                SingleFetchedBatch(std::move(object), error);
            PullsArrived(alive, pipeline, epoch, std::move(claims), std::move(objects), std::move(error));
          });
      continue;
    }
    workspace_.FetchObjects(
        std::move(batch.paths), Lane::Bulk,
        [alive = alive_, pipeline, epoch = full_sync_epoch_, claims = std::move(batch.claims)](
            std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects, std::string error) mutable {
          PullsArrived(alive, pipeline, epoch, std::move(claims), std::move(objects), std::move(error));
        },
        0, std::move(batch.bases));
  }
}

MirrorSyncEngine::PullBatch MirrorSyncEngine::TakePullBatch(PullPipeline& pipeline) {
  PullBatch batch;
  for (PullItem& item : pipeline.batches.front()) {
    batch.claims.emplace_back(item.path, item.want);
    batch.paths.push_back(std::move(item.path));
    batch.bases.push_back(item.base);
  }
  pipeline.batches.pop_front();
  return batch;
}

void MirrorSyncEngine::PullsArrived(const std::shared_ptr<Alive>& alive, std::shared_ptr<PullPipeline> pipeline,
                                    std::uint64_t epoch, PullClaims claims,
                                    std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects,
                                    std::string error) {
  std::lock_guard lock(alive->mutex);
  MirrorSyncEngine* engine = alive->engine;
  if (engine == nullptr) {
    return;
  }
  engine->queue_.Post([engine, pipeline = std::move(pipeline), epoch, claims = std::move(claims),
                       objects = std::move(objects), error = std::move(error)]() mutable {
    engine->ApplyFetched(std::move(objects), error, epoch, claims);
    engine->ReleasePulls(claims);
    --pipeline->in_flight;
    pipeline->large_in_flight = false;
    engine->LaunchPulls(pipeline);
  });
  engine->EndExternalWork();
}

void MirrorSyncEngine::ReleasePulls(const PullClaims& claims) {
  std::vector<std::shared_ptr<PullPipeline>> deferring;
  for (const auto& [path, want] : claims) {
    const auto underway = pulls_underway_.find(path);
    if (underway == pulls_underway_.end() || underway->second.want != want) {
      continue;
    }
    std::ranges::move(underway->second.deferring, std::back_inserter(deferring));
    pulls_underway_.erase(underway);
  }
  for (const std::shared_ptr<PullPipeline>& pipeline : deferring) {
    --pipeline->deferred;
    LaunchPulls(pipeline);
  }
  RunOwedRescan();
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

std::vector<RemoteWorkspace::FetchedObject> MirrorSyncEngine::FillFromStore(
    std::vector<PullItem>& items) {
  std::vector<RemoteWorkspace::FetchedObject> held;
  std::erase_if(items, [&](const PullItem& item) {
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
  if (!held.empty()) {
    std::lock_guard lock(mutex_);
    status_.pulled_from_store += held.size();
  }
  return held;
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
    for (const auto& [path, change] : host_changes_) {
      (void)path;
      if (change.previous.has_value()) {
        reachable.insert(change.previous->Hex());
      }
    }
  }
  (void)objects_.Sweep(reachable, options_.object_store_budget);
}

void MirrorSyncEngine::PullNow(std::vector<PullItem> items, Lane lane) {
  if (std::vector<RemoteWorkspace::FetchedObject> held = FillFromStore(items); !held.empty()) {
    ApplyFetched(std::move(held), {}, full_sync_epoch_);
  }
  if (items.empty()) {
    return;
  }
  std::vector<std::string> paths;
  paths.reserve(items.size());
  for (PullItem& item : items) {
    paths.push_back(std::move(item.path));
  }
  std::string error;
  std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
      workspace_.FetchObjectsSync(paths, lane, &error);
  ApplyFetched(std::move(objects), error, full_sync_epoch_);
}

void MirrorSyncEngine::NoteHostUnreadable(const std::string& path) {
  bool added = false;
  {
    std::lock_guard lock(mutex_);
    added = host_unreadable_.Note(path);
  }
  if (added) {
    NoteUnreadable(path, "the host cannot read it");
  }
}

void MirrorSyncEngine::HoldAnEditHereWhileTheHostCannotRead(const std::string& path) {
  const MirrorStore::Entry* held = store_.Find(path);
  if (held == nullptr || held->conflict || !held->has_remote || held->remote.kind != ManifestEntryKind::File) {
    return;
  }
  MirrorStore::Entry entry = *held;
  if (!entry.push_pending && store_.CheckLocal(path, entry) == LocalState::Differs) {
    entry.push_pending = true;
  }
  if (entry != *held) {
    PutEntry(path, std::move(entry));
  }
}

bool MirrorSyncEngine::ForgetHostUnreadable(std::string_view path) {
  std::lock_guard lock(mutex_);
  return host_unreadable_.Forget(path);
}

void MirrorSyncEngine::NoteUnreadable(const std::string& path, std::string_view reason) {
  TraceMirror("pull-skipped", path, store_.Find(path), reason);
  std::lock_guard lock(mutex_);
  if (status_.unreadable++ == 0) {
    status_.first_unreadable = path + ": " + std::string(reason);
  }
}

void MirrorSyncEngine::ApplyFetched(std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects,
                                    const std::string& error, std::uint64_t issued_epoch, const PullClaims& planned) {
  if (!objects.has_value()) {
    if (issued_epoch != full_sync_epoch_) {
      return;
    }
    SetError(error);
    Changed();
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
        NoteUnreadable(object.path, object.error);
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
    if (const auto claim = std::ranges::find(planned, object.path, &PullClaims::value_type::first);
        claim != planned.end() && claim->second != std::optional(held->remote.hash)) {
      TraceMirror("pull-skipped", object.path, held, "a newer listing replanned it");
      continue;
    }
    MirrorStore::Entry entry = *held;
    const LocalState local = store_.CheckLocal(object.path, entry);
    if (local == LocalState::Differs) {
      entry.conflict = true;
      TraceMirror("pull-skipped", object.path, &entry, "changed here");
      PutEntry(object.path, std::move(entry));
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
        NoteUnreadable(object.path, "the host's delta did not apply");
        continue;
      }
      object.content = std::move(*applied);
      object.delta_base.reset();
      std::lock_guard lock(mutex_);
      ++status_.pulled_as_delta;
    }
    std::uint64_t size = object.content.size();
    KeepReplaced(object.path, expect);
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
    tree_unsynced_ = tree_unsynced_ || result.ok();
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
      SetError(result.error);
    }
    PutEntry(object.path, std::move(entry));
  }
  if (!gone.empty()) {
    ReconcileMissingPulls(gone);
  }
  if (!written.empty()) {
    (void)store_.WritePulledHint();
  }
  ListPending();
  if (!written.empty() && callbacks_.materialized) {
    callbacks_.materialized(written);
  }
  Changed();
}

void MirrorSyncEngine::PushNow(const std::string& path) {
  std::string content;
  MirrorStore::Entry entry;
  {
    std::lock_guard path_lock(store_.PathLock(path));
    const MirrorStore::Entry* held = store_.Find(path);
    if (held == nullptr || !held->push_pending) {
      return;
    }
    entry = *held;
    const FileOpResult read = ReadTreeFile(store_.tree(), path, kMaxPushBytes,
                                           [&](std::string_view chunk) { content.append(chunk); });
    if (!read.ok()) {
      entry.push_pending = false;
      TraceMirror("push-skipped-unreadable-here", path, &entry, read.error);
      PutEntry(path, std::move(entry));
      if (read.status == FileOpResult::Status::Error) {
        SetError(read.error);
      }
      Changed();
      return;
    }
  }
  const Precondition expect = entry.base.has_value() ? Precondition::Of(*entry.base) : Precondition::NotThere();
  const std::optional<std::uint32_t> mode =
      entry.has_remote && entry.remote.mode != 0 ? std::optional(entry.remote.mode) : std::nullopt;
  const RemoteWorkspace::WriteResult result = workspace_.WriteFileSync(path, content, expect, mode);
  using Status = RemoteWorkspace::WriteResult::Status;
  const bool own_unacknowledged =
      result.hash.has_value() && std::find(entry.unacknowledged.begin(), entry.unacknowledged.end(),
                                           *result.hash) != entry.unacknowledged.end();
  if (!result.unreachable) {
    entry.unacknowledged.clear();
  }
  const auto host_holds = [&](const std::optional<util::ContentHash>& hash) {
    entry.base = hash;
    entry.conflict = false;
    entry.renamed_from.clear();
    entry.pushed_manifest = result.manifest_id;
    if (entry.has_remote) {
      entry.remote.hash = *hash;
    }
  };
  bool push_again = false;
  if (result.status == Status::Ok && result.hash.has_value()) {
    objects_.Put(*result.hash, content);
    host_holds(result.hash);
    entry.push_pending = false;
    if (entry.has_remote) {
      entry.remote.size = content.size();
    } else {
      entry.local_only = true;
    }
    entry.blocked.clear();
    entry.local_known = false;
    if (store_.CheckLocal(path, entry) != LocalState::MatchesBase) {
      entry.push_pending = true;
      push_again = true;
    }
  } else if (result.status == Status::Conflict && result.hash == std::optional(util::HashContent(content))) {
    host_holds(result.hash);
    entry.push_pending = false;
  } else if (result.status == Status::Conflict && own_unacknowledged) {
    host_holds(result.hash);
    push_again = true;
  } else if (result.status == Status::Conflict) {
    entry.blocked.clear();
    entry.conflict = true;
    if (!result.hash.has_value()) {
      entry.has_remote = false;
    }
  } else {
    if (result.may_have_applied && entry.push_pending) {
      const util::ContentHash sent = util::HashContent(content);
      objects_.Put(sent, content);
      entry.unacknowledged.push_back(sent);
      if (entry.unacknowledged.size() > kMaxUnacknowledgedPushes) {
        entry.unacknowledged.erase(entry.unacknowledged.begin());
      }
    }
    if (result.blocked && !result.unreachable && entry.push_pending) {
      entry.blocked = result.error.empty() ? "the host refused the write" : result.error;
    } else {
      SetError(result.error);
    }
  }
  TraceMirror("push", path, &entry, WriteOutcome(result));
  PutEntry(path, std::move(entry));
  if (push_again) {
    queue_.Post([this, path]() { PushNow(path); });
  }
  ListPending();
  Save();
  Changed();
}

bool MirrorSyncEngine::DeleteTreeNow(const std::string& path) {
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
        EraseEntry(item.path);
        removed.push_back(item.path);
        removed_as_of = std::max(removed_as_of, item.result.manifest_id);
      } else if (item.result.status == Status::Conflict) {
        MirrorStore::Entry entry = *held;
        entry.conflict = true;
        entry.push_pending = false;
        PutEntry(item.path, std::move(entry));
        kept = true;
      } else {
        SetError(item.result.error);
      }
    }
  }
  const auto note_removed_files = [&]() {
    for (const std::string& file : removed) {
      NoteRemovedOnHost(file, removed_as_of);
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
      SetError(result.error);
    }
    if (dir == path && result.status == Status::Ok) {
      NoteRemovedOnHost(path, std::max(removed_as_of, result.manifest_id));
      return true;
    }
  }
  note_removed_files();
  return true;
}

void MirrorSyncEngine::DeleteNow(const std::vector<std::string>& paths, bool undoable) {
  if (paths.empty()) {
    return;
  }
  std::vector<std::string> removed;
  bool aside_directory_made = false;
  for (const std::string& path : paths) {
    const bool trash = options_.policy.trash_pulled_delete && options_.policy.trash_pulled_delete(path);
    std::lock_guard path_lock(store_.PathLock(path));
    const MirrorStore::Entry* held = store_.Find(path);
    if (held == nullptr || held->push_pending || held->conflict) {
      continue;
    }
    const Precondition expect = held->base.has_value() ? Precondition::Of(*held->base)
                                                       : Precondition::Anything();
    FileOpResult result;
    if (undoable || trash) {
      if (!aside_directory_made) {
        std::error_code ignored;
        std::filesystem::create_directories(SetAsideDirectory(), ignored);
        aside_directory_made = true;
      }
      std::filesystem::path aside = SetAsideDirectory() / std::to_string(++set_aside_serial_);
      bool moved = false;
      result = SetAsideTreeEntry(store_.tree(), path, expect, aside, &moved);
      if (result.status == FileOpResult::Status::Error) {
        if (trash) {
          NoteTrashFailure("cannot move " + path + " to the trash: " + result.error);
          continue;
        }
        result = DeleteTreeEntry(store_.tree(), path, expect);
      } else if (result.ok() && moved && trash) {
        const platform::TrashOperationResult trashed = platform::MovePathToTrashAs(aside, store_.tree() / path);
        if (!trashed.ok) {
          const bool back = RestoreTreeEntry(store_.tree(), path, aside).ok();
          NoteTrashFailure("cannot move " + path + " to the trash: " + trashed.error_message +
                           (back ? std::string() : "; it is kept at " + aside.string()));
          continue;
        }
        aside = trashed.resulting_path;
      }
      if (result.ok() && moved && undoable) {
        set_aside_.push_back(SetAside{.path = path,
                                      .aside = std::move(aside),
                                      .entry = *held,
                                      .at = std::chrono::steady_clock::now(),
                                      .trashed = trash});
      }
    } else {
      result = DeleteTreeEntry(store_.tree(), path, expect);
    }
    if (result.ok()) {
      EraseEntry(path);
      removed.push_back(path);
    } else if (result.status == FileOpResult::Status::Conflict) {
      MirrorStore::Entry entry = *held;
      entry.has_remote = false;
      entry.conflict = true;
      PutEntry(path, std::move(entry));
    }
  }
  if (!removed.empty() && callbacks_.materialized) {
    callbacks_.materialized(removed);
  }
}

void MirrorSyncEngine::RestoreNow(std::vector<SetAside> restores) {
  if (restores.empty()) {
    return;
  }
  std::vector<std::string> restored;
  for (SetAside& item : restores) {
    std::lock_guard path_lock(store_.PathLock(item.path));
    const bool relisted = store_.Find(item.path) != nullptr;
    if (!relisted && RestoreTreeEntry(store_.tree(), item.path, item.aside).ok()) {
      if (item.trashed) {
        platform::ForgetTrashInfo(item.aside);
      }
      PutEntry(item.path, std::move(item.entry));
      held_deletes_.insert(item.path);
      restored.push_back(item.path);
      continue;
    }
    if (!item.trashed) {
      std::error_code ignored;
      std::filesystem::remove_all(item.aside, ignored);
    }
  }
  PublishHeldDeletes();
  ListPending();
  Save();
  if (!restored.empty() && callbacks_.materialized) {
    callbacks_.materialized(restored);
  }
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
  DeleteNow(plan.deletes, true);
  RestoreNow(std::move(plan.restores));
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

void MirrorSyncEngine::NoteTrashFailure(std::string error) {
  std::lock_guard lock(mutex_);
  if (status_.trash_error.empty()) {
    status_.trash_error = std::move(error);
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
    SettleConflict(path);
  }
  ListPending();
  Save();
  Changed();
}

void MirrorSyncEngine::SettleConflict(const std::string& path) {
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
      SetError(read.error);
      return;
    }
    if (read.ok()) {
      sides.local = std::move(local);
    }
    std::string error;
    std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
        workspace_.FetchObjectsSync({path}, Lane::Interactive, &error);
    if (!objects.has_value() || objects->size() != 1) {
      SetError(error.empty() ? "the host did not send " + path : error);
      return;
    }
    RemoteWorkspace::FetchedObject& object = objects->front();
    if (!object.missing && !object.hash.has_value()) {
      SetError(object.error);
      return;
    }
    if (!object.missing) {
      sides.host = std::move(object.content);
    } else if (!held->renamed_from.empty() ? RenameOnHostFirst(path, *held) : FollowedAHostRename(path)) {
      continue;
    }
    if (!sides.local.has_value() && !sides.host.has_value()) {
      EraseEntry(path);
      return;
    }
    const Precondition local_as_read =
        sides.local.has_value() ? Precondition::Of(util::HashContent(*sides.local)) : Precondition::NotThere();
    const Settlement settlement = options_.policy.settle_conflict(sides);
    switch (settlement.kind) {
      case Kind::Park:
        return;
      case Kind::TakeHost:
        ResolveNow(path, Resolution::TakeRemote, std::nullopt, local_as_read);
        break;
      case Kind::KeepLocal:
        ResolveNow(path, Resolution::KeepLocal, object.hash);
        break;
      case Kind::Merged:
        if (!sides.local.has_value() || !WriteMerged(path, util::HashContent(*sides.local), settlement.merged)) {
          return;
        }
        ResolveNow(path, Resolution::KeepLocal, object.hash);
        break;
      case Kind::KeepBoth: {
        if (!sides.local.has_value()) {
          return;
        }
        const std::optional<std::string> copy = KeepLocalCopy(path, *sides.local);
        if (!copy.has_value()) {
          return;
        }
        ResolveNow(path, Resolution::TakeRemote, std::nullopt, local_as_read);
        if (callbacks_.kept_twice) {
          callbacks_.kept_twice(path, *copy);
        }
        break;
      }
    }
  }
}

bool MirrorSyncEngine::WriteMerged(const std::string& path, const util::ContentHash& local,
                                   const std::string& merged) {
  FileOpResult written;
  {
    std::lock_guard path_lock(store_.PathLock(path));
    const MirrorStore::Entry* held = store_.Find(path);
    const std::uint32_t mode =
        held != nullptr && held->has_remote && held->remote.mode != 0 ? held->remote.mode : 0644;
    KeepReplaced(path, Precondition::Of(local));
    written = WriteTreeFile(store_.tree(), path, merged, Precondition::Of(local), mode, std::nullopt,
                            Durability::Synced, store_.staging());
  }
  if (!written.ok()) {
    if (written.status == FileOpResult::Status::Error) {
      SetError(written.error);
    }
    return false;
  }
  util::InvokeIfSet(callbacks_.materialized, std::vector<std::string>{path});
  return true;
}

std::optional<std::string> MirrorSyncEngine::KeepLocalCopy(const std::string& path, const std::string& bytes) {
  if (!options_.policy.name_conflict_copy) {
    return std::nullopt;
  }
  for (int attempt = 1; attempt <= kMaxConflictCopyNames; ++attempt) {
    std::string copy = options_.policy.name_conflict_copy(path, attempt);
    if (!IsSafeRelativePath(copy) || RefusesHostPath(copy)) {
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
      SetError(written.error);
      return std::nullopt;
    }
    MirrorStore::Entry entry;
    entry.push_pending = true;
    PutEntry(copy, std::move(entry));
    Save();
    util::InvokeIfSet(callbacks_.materialized, std::vector<std::string>{copy});
    queue_.Post([this, copy]() { PushNow(copy); });
    return copy;
  }
  SetError("no free name for a conflict copy of " + path);
  return std::nullopt;
}


MirrorSyncEngine::RemovedByBase MirrorSyncEngine::RemovedFromHost(const std::vector<ManifestRow>& rows,
                                                                 const std::vector<std::string>* deleted) const {
  RemovedByBase gone;
  const auto consider = [&](const std::string& path) {
    const MirrorStore::Entry* entry = store_.Find(path);
    if (entry != nullptr && entry->base.has_value() &&
        ((entry->has_remote && entry->remote.kind == ManifestEntryKind::File) || entry->local_only)) {
      gone[*entry->base].push_back(path);
    }
  };
  if (deleted != nullptr) {
    for (const std::string& path : *deleted) {
      consider(path);
    }
    return gone;
  }
  auto listed = rows.cbegin();
  for (const auto& [path, entry] : store_.entries()) {
    (void)entry;
    while (listed != rows.cend() && listed->path < path) {
      ++listed;
    }
    if (listed == rows.cend() || listed->path != path) {
      consider(path);
    }
  }
  return gone;
}

void MirrorSyncEngine::FollowHostRenames(const std::vector<ManifestRow>& rows, const RemovedByBase& gone) {
  if (gone.empty()) {
    return;
  }
  RemovedByBase added;
  for (const ManifestRow& row : rows) {
    if (row.kind == ManifestEntryKind::File && gone.contains(row.hash) && store_.Find(row.path) == nullptr) {
      added[row.hash].push_back(row.path);
    }
  }
  for (const auto& [hash, from] : gone) {
    const auto to = added.find(hash);
    if (to != added.end() && from.size() == 1 && to->second.size() == 1) {
      CarryToHostRename(from.front(), to->second.front());
    }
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
  const std::optional<RemoteWorkspace::FetchedObject> source = FetchCurrent(entry.renamed_from, &error);
  if (!source.has_value() || !source->hash.has_value()) {
    return false;
  }
  const RemoteWorkspace::WriteResult renamed = workspace_.ApplyTreeOpSync(
      RemoteWorkspace::TreeOp::Rename, entry.renamed_from, path, Precondition::Of(*source->hash));
  TraceMirror("rename-on-host", path, &entry, WriteOutcome(renamed));
  if (renamed.status != RemoteWorkspace::WriteResult::Status::Ok) {
    return false;
  }
  NoteRemovedOnHost(entry.renamed_from, renamed.manifest_id);
  MirrorStore::Entry moved = entry;
  moved.renamed_from.clear();
  PutEntry(path, std::move(moved));
  return true;
}

}
