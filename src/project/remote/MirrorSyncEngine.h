#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "project/PendingPaths.h"
#include "project/remote/FileVersionHistory.h"
#include "project/remote/HostChangeList.h"
#include "project/remote/HostUnreadablePaths.h"
#include "project/remote/MirrorObjects.h"
#include "project/remote/MirrorLock.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/RemoteWorkspace.h"
#include "util/SerialWorkQueue.h"

namespace microide::project::remote {

class MirrorSyncEngine {
 public:
  struct ConflictSides {
    std::string path;
    std::optional<std::string> base;
    std::optional<std::string> local;
    std::optional<std::string> host;
  };

  struct Settlement {
    enum class Kind { Park, Merged, KeepBoth, KeepLocal, TakeHost };
    Kind kind = Kind::Park;
    std::string merged;
  };

  struct Policy {
    std::function<Settlement(const ConflictSides& sides)> settle_conflict;
    std::function<std::string(std::string_view path, int attempt)> name_conflict_copy;
    std::function<bool(std::string_view path)> trash_pulled_delete;
    std::filesystem::path trash;
    bool follow_host_renames = false;
    bool unreadable_state_relinks = false;
    std::function<void(std::string_view path, const std::filesystem::path& file)> before_replace;
  };

  struct Options {
    Policy policy;
    std::size_t mass_delete_min_rows = 101;
    double mass_delete_fraction = 0.25;
    std::size_t pull_batch_files = 64;
    std::uint64_t pull_batch_bytes = 1024 * 1024;
    std::uint64_t large_file_bytes = 8 * 1024 * 1024;
    std::uint64_t max_file_bytes = RemoteWorkspace::kMaxStreamedObjectBytes;
    std::uint64_t object_store_budget = std::uint64_t{2} << 30;
  };

  enum class ContentState {
    Unknown,
    Current,
    Stale,
    Absent,
    Dirty,
    Conflict,
    LocalOnly,
    HostUnreadable,
  };

  struct Status {
    bool syncing = false;
    bool applying_host_changes = false;
    bool synced_once = false;
    std::string error;
    std::size_t files = 0;
    std::size_t absent = 0;
    std::size_t stale = 0;
    std::size_t dirty = 0;
    std::size_t conflicts = 0;
    std::size_t blocked = 0;
    std::size_t held_deletes = 0;
    std::size_t tree_ops_waiting = 0;
    std::uint64_t listing_failures = 0;
    std::size_t unreadable = 0;
    std::string first_unreadable;
    std::string state_set_aside;
    std::string trash_error;
    std::size_t refused_host_paths = 0;
    std::string first_refused_host_path;
    std::size_t pulled_as_delta = 0;
    std::size_t pulled_from_store = 0;
    std::size_t host_changes = 0;
    std::size_t host_changed_files = 0;
    std::uint64_t pending_revision = 0;

    bool Busy() const { return syncing || applying_host_changes; }
  };

  struct Callbacks {
    std::function<void()> changed;
    std::function<void(const std::vector<std::string>& paths)> materialized;
    std::function<void(const std::string& path, const std::string& copy)> kept_twice;
  };

  MirrorSyncEngine(RemoteWorkspace& workspace, MirrorStore& store, Options options,
                   Callbacks callbacks);
  MirrorSyncEngine(RemoteWorkspace& workspace, MirrorStore& store)
      : MirrorSyncEngine(workspace, store, Options{}, Callbacks{}) {}
  ~MirrorSyncEngine();
  MirrorSyncEngine(const MirrorSyncEngine&) = delete;
  MirrorSyncEngine& operator=(const MirrorSyncEngine&) = delete;

  void LoadStore(MirrorHandover previous = {});
  bool loading() const { return loading_.load(std::memory_order_acquire); }
  void RequestSync();
  void RescanLocalAndSync();
  void RescanLocal();
  void ApplyWatchDelta(RemoteWorkspace::WatchDelta delta);
  std::function<void(RemoteWorkspace::WatchDelta)> WatchSink();
  void Prioritize(std::vector<std::string> paths, std::function<void()> done = {});
  void NotifyLocalWrite(std::string path);
  struct LocalTreeOp {
    enum class Kind { CreateFile, CreateDirectory, Rename, Delete };
    Kind kind = Kind::CreateFile;
    std::string path;
    std::string new_path;
  };
  void NotifyLocalTreeOps(std::vector<LocalTreeOp> ops);
  void ExpectLocalChanges(std::vector<std::string> paths);
  void SettleLocalChanges(std::vector<std::string> paths);
  enum class Resolution { KeepLocal, TakeRemote };
  void ResolveConflict(std::string path, Resolution resolution,
                       std::optional<util::ContentHash> expect_host = std::nullopt);
  using HostCopyDone = std::function<void(std::optional<std::filesystem::path> copy, std::string error)>;
  void FetchHostCopy(std::string path, HostCopyDone done);
  std::filesystem::path HostCopyPath(std::string_view path) const {
    return store_.meta() / "host-copies" / path;
  }
  struct MergeSides {
    std::filesystem::path base;
    std::filesystem::path host;
    util::ContentHash host_hash;
  };
  using MergeSidesDone = std::function<void(std::optional<MergeSides> sides, std::string error)>;
  void FetchMergeSides(std::string path, MergeSidesDone done);
  void FetchHostFile(std::string host_path, std::filesystem::path local_path, HostCopyDone done);
  [[nodiscard]] std::vector<MirrorStore::Blocked> BlockedSaves() const;
  [[nodiscard]] std::vector<MirrorStore::Unpushed> UnpushedPaths() const;
  [[nodiscard]] bool WaitsToPush(std::string_view path) const;
  void RetryBlocked(std::string path);
  std::vector<std::string> Conflicts() const;
  [[nodiscard]] std::vector<MirrorStore::Conflict> ConflictDetails() const;
  void ApproveHeldDeletes();
  void KeepHeldDeletes();
  std::vector<HostChange> HostChanges() const;
  HostChangeList::Tally HostChangesSince(std::uint64_t sequence) const;
  void ClearHostChanges();
  void FetchPreviousCopy(std::string path, HostCopyDone done);
  std::vector<FileVersionHistory::Version> FileVersions(std::string_view path) const;
  void FetchVersionCopy(std::string path, util::ContentHash hash, HostCopyDone done);

  Status status() const;
  ContentState StateOf(std::string_view path) const;
  project::SharedPendingPaths PendingPaths() const;
  static constexpr std::chrono::milliseconds kPendingInterval{500};
  void Flush();
  bool FlushFor(std::chrono::milliseconds limit);
  [[nodiscard]] std::future<void> PersistNow();

 private:
  struct PullItem {
    std::string path;
    std::uint64_t size = 0;
    std::optional<util::ContentHash> base;
    std::optional<util::ContentHash> want;
  };

  struct SetAside {
    std::string path;
    std::filesystem::path aside;
    MirrorStore::Entry entry;
    std::chrono::steady_clock::time_point at;
    bool trashed = false;
  };

  struct Plan {
    std::vector<PullItem> pulls;
    std::vector<SetAside> restores;
    std::vector<std::string> deletes;
    std::vector<std::string> pushes;
    std::vector<std::pair<std::string, std::string>> links;
    std::vector<std::string> directories;
  };

  using UntrackedFiles = std::vector<std::pair<std::string, std::filesystem::path>>;
  void SyncNow(std::optional<UntrackedFiles> swept = std::nullopt);
  void RescanLocalNow();
  [[nodiscard]] bool ASweepingSyncIsComing() const;
  [[nodiscard]] bool WorkInFlight() const;
  void RunOwedRescan();
  [[nodiscard]] bool TrackedFilesChangedHere();
  MirrorStore::Entry EntryAt(std::string_view path) const;
  void PutEntry(std::string_view path, MirrorStore::Entry entry);
  void EraseEntry(std::string_view path);
  void PublishTallyLocked();
  void PublishHeldDeletes();
  void SetError(std::string error);
  void SetSyncing(bool syncing);
  void PostHostChange(std::function<void()> apply);
  void NoteUnreadable(const std::string& path, std::string_view reason);
  void NoteHostUnreadable(const std::string& path);
  void HoldAnEditHereWhileTheHostCannotRead(const std::string& path);
  bool ForgetHostUnreadable(std::string_view path);
  void SaveIfUnsaved();
  void ReconcileRow(ManifestRow row, Plan& plan, std::uint64_t manifest_id);
  void NoteRemovedOnHost(const std::string& path, std::uint64_t manifest_id);
  [[nodiscard]] bool RemovedOnHostAsOf(std::string_view path, std::uint64_t manifest_id) const;
  void ForgetRemovalsListedBefore(std::uint64_t manifest_id);
  void ReconcileListedFile(const std::string& path, MirrorStore::Entry& entry, bool listed_before,
                           const MirrorStore::RemoteContent& listed_as, Plan& plan);
  enum class HostHeld { AsListed, ThePushToo };
  void ReconcileDelete(const std::string& path, Plan& plan, HostHeld host_held);
  void HoldMassDelete(Plan& plan, std::size_t previously_remote);
  void OnRepositoryMoved(Plan& plan);
  bool InBranchEvent() const;
  void Execute(Plan plan, std::function<void()> on_done);
  bool DeleteTreeNow(const std::string& path);
  void SavePulled();
  struct PullPipeline {
    std::deque<std::vector<PullItem>> batches;
    std::size_t in_flight = 0;
    bool large_in_flight = false;
    bool drained = false;
    std::size_t deferred = 0;
    std::function<void()> on_drained;
  };
  struct DeferredPull {
    std::shared_ptr<PullPipeline> pipeline;
    PullItem item;
  };
  struct PullClaim {
    std::optional<util::ContentHash> want;
    std::vector<DeferredPull> deferring;
  };
  using PullClaims = std::vector<std::pair<std::string, std::optional<util::ContentHash>>>;
  struct PullBatch {
    std::vector<std::string> paths;
    std::vector<std::optional<util::ContentHash>> bases;
    PullClaims claims;
  };
  [[nodiscard]] static PullBatch TakePullBatch(PullPipeline& pipeline);
  void LaunchPulls(const std::shared_ptr<PullPipeline>& pipeline);
  enum class PullEnd { Answered, Failed };
  void ReleasePulls(const PullClaims& claims, PullEnd end);
  void QueueBatches(PullPipeline& pipeline, std::vector<PullItem> pulls) const;
  void ApplyFetched(std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects,
                    const std::string& error, std::uint64_t issued_epoch, const PullClaims& planned = {});
  void BeginExternalWork();
  void EndExternalWork();
  void PullNow(std::vector<PullItem> items, Lane lane);
  void StreamPriorityPull(std::string path, std::function<void()> done);
  void PushNow(const std::string& path);
  void DeleteNow(const std::vector<std::string>& paths, bool undoable);
  void RestoreNow(std::vector<SetAside> restores);
  void ExpireSetAside(bool all);
  std::filesystem::path SetAsideDirectory() const { return store_.meta() / "recently-deleted"; }
  std::filesystem::path IncomingDirectory() const { return store_.meta() / "incoming"; }
  std::filesystem::path NextIncomingFile();
  void ReconcileMissingPulls(const std::vector<std::string>& paths);
  bool RefusesHostPath(std::string_view path) const;
  void DropRefusedHostPaths(std::vector<ManifestRow>& rows, std::vector<std::string>* deleted);
  using RemovedByBase = std::map<util::ContentHash, std::vector<std::string>>;
  RemovedByBase RemovedFromHost(const std::vector<ManifestRow>& rows, const std::vector<std::string>* deleted) const;
  void FollowHostRenames(const std::vector<ManifestRow>& rows, const RemovedByBase& gone);
  void CarryToHostRename(const std::string& from, const std::string& to);
  bool RenameOnHostFirst(const std::string& path, const MirrorStore::Entry& entry);
  bool FollowedAHostRename(const std::string& path);
  void NoteTrashFailure(std::string error);
  void SettleConflicts();
  void SettleConflict(const std::string& path);
  bool WriteMerged(const std::string& path, const util::ContentHash& local, const std::string& merged);
  std::optional<std::string> KeepLocalCopy(const std::string& path, const std::string& bytes);
  bool TreeOpNow(const LocalTreeOp& op);
  void DrainTreeOps();
  [[nodiscard]] bool CoveredByPendingTreeOp(std::string_view path, bool as_source) const;
  [[nodiscard]] UntrackedFiles TakeUntrackedLocalFiles();
  void AdoptUntrackedLocalFiles(UntrackedFiles untracked);
  void KeepReplaced(std::string_view path, const Precondition& expect) const;
  void ResolveNow(const std::string& path, Resolution resolution,
                  const std::optional<util::ContentHash>& expect_host,
                  const Precondition& expect_local = Precondition::Anything());
  std::optional<RemoteWorkspace::FetchedObject> FetchCurrent(const std::string& path, std::string* error);
  std::optional<std::filesystem::path> WriteCopy(std::string_view subdir, const std::string& path,
                                                 std::string_view bytes, std::string* error);
  void ListPending();
  void RecordHostChange(const std::string& path, HostChange::Kind kind,
                        std::optional<util::ContentHash> previous);
  void Save();
  void SaveNow();
  void Journal();
  void Changed();

  RemoteWorkspace& workspace_;
  MirrorStore& store_;
  MirrorObjects objects_;
  std::vector<RemoteWorkspace::FetchedObject> FillFromStore(std::vector<PullItem>& items);
  void SweepObjects();
  Options options_;
  Callbacks callbacks_;

  [[nodiscard]] bool ExpectsLocalChange(std::string_view path) const;

  mutable std::mutex mutex_;
  Status status_;
  std::vector<std::string> expected_local_changes_;
  std::set<std::string, std::less<>> held_deletes_;
  std::chrono::steady_clock::time_point held_at_{};
  std::optional<std::chrono::steady_clock::time_point> repository_moved_at_;
  std::deque<SetAside> set_aside_;
  std::uint64_t set_aside_serial_ = 0;
  HostChangeList host_changes_;
  FileVersionHistory history_;
  bool history_unsaved_ = false;
  bool state_save_queued_ = false;
  std::size_t pull_pipelines_ = 0;
  std::map<std::string, PullClaim, std::less<>> pulls_underway_;
  std::map<std::string, std::uint64_t, std::less<>> removed_on_host_;
  HostUnreadablePaths host_unreadable_;
  bool rescan_owed_ = false;
  std::atomic<std::size_t> host_changes_queued_{0};
  std::atomic<bool> sync_requested_{false};
  std::atomic<bool> local_rescan_requested_{false};
  std::atomic<bool> loading_{false};
  bool store_failed_ = false;
  bool synced_once_ = false;
  bool state_save_deferred_ = false;
  std::chrono::steady_clock::time_point state_save_deferred_since_{};
  void SaveDeferredIfIdle();
  bool tree_unsynced_ = false;
  std::uint64_t full_sync_epoch_ = 0;
  project::SharedPendingPaths pending_;
  std::vector<MirrorStore::PendingTreeOp> published_tree_ops_;
  std::chrono::steady_clock::time_point pending_listed_{};

  struct Alive {
    explicit Alive(MirrorSyncEngine* owner) : engine(owner) {}
    std::mutex mutex;
    MirrorSyncEngine* engine;
  };
  std::shared_ptr<Alive> alive_;
  static void PullsArrived(const std::shared_ptr<Alive>& alive, std::shared_ptr<PullPipeline> pipeline,
                           std::uint64_t epoch, PullClaims claims,
                           std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects, std::string error);

  std::mutex idle_mutex_;
  std::condition_variable idle_cv_;
  std::size_t outstanding_ = 0;

  util::SerialWorkQueue queue_;
};

}
