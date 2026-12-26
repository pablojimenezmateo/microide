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
#include "project/remote/HostRemovals.h"
#include "project/remote/HostUnreadablePaths.h"
#include "project/remote/LocalChangesUnderway.h"
#include "project/remote/MirrorObjects.h"
#include "project/remote/MirrorLock.h"
#include "project/remote/MirrorPullSchedule.h"
#include "project/remote/MirrorPush.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/RecentlyDeleted.h"
#include "project/remote/RemoteWorkspace.h"
#include "project/remote/PathFailures.h"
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
    std::function<std::string(std::string_view path, const std::filesystem::path& file)> before_replace;
  };

  struct Options {
    Policy policy;
    std::size_t mass_delete_min_rows = 101;
    double mass_delete_fraction = 0.25;
    std::size_t pull_batch_files = 64;
    std::uint64_t pull_batch_bytes = 1024 * 1024;
    std::uint64_t large_file_bytes = 8 * 1024 * 1024;
    PushLimits push_limits;
    std::uint64_t max_file_bytes = RemoteWorkspace::kMaxStreamedObjectBytes;
    std::uint64_t object_store_budget = std::uint64_t{2} << 30;
    std::function<bool(std::uint64_t bytes)> transfer_waits;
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
    std::size_t dirty_until_host_reads = 0;
    std::size_t pushes_held = 0;
    std::string state_set_aside;
    std::size_t trash_failures = 0;
    std::string trash_error;
    std::size_t unkept_versions = 0;
    std::string unkept_version_error;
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
    std::function<bool(const std::string& path)> save_waits;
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
  struct Plan {
    std::vector<MirrorPullSchedule::Item> pulls;
    std::vector<RecentlyDeleted::Item> restores;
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
  void PublishHeldPushesLocked();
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
  [[nodiscard]] bool StillWanted(const MirrorPullSchedule::Item& item) const;
  void LaunchPulls(const MirrorPullSchedule::RunPtr& run);
  void ReleasePulls(const MirrorPullSchedule::Claims& claims, MirrorPullSchedule::End end);
  void ApplyFetched(std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects,
                    const std::string& error, std::uint64_t issued_epoch, const MirrorPullSchedule::Claims& planned = {});
  void BeginExternalWork();
  void EndExternalWork();
  void PullNow(std::vector<MirrorPullSchedule::Item> items, Lane lane);
  void StreamPriorityPull(std::string path, std::function<void()> done);
  void PushAll(std::vector<std::string> paths);
  void PushBatch(const std::vector<std::string>& paths);
  [[nodiscard]] std::optional<MirrorPush> ReadPush(const std::string& path);
  [[nodiscard]] bool TransferWaits(std::uint64_t bytes) const;
  [[nodiscard]] bool PushWaits(const std::string& path);
  void PlanPull(Plan& plan, MirrorPullSchedule::Item item) const;
  void RecordUnanswered(const std::vector<MirrorPush>& batch);
  void DeleteNow(const std::vector<std::string>& paths, bool undoable);
  void RestoreNow(std::vector<RecentlyDeleted::Item> restores);
  void TrashWhatCannotGoBack(const RecentlyDeleted::Item& item);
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
  void SettleConflicts();
  void SettleConflict(const std::string& path);
  bool WriteMerged(const std::string& path, const util::ContentHash& local, const std::string& merged);
  std::optional<std::string> KeepLocalCopy(const std::string& path, const std::string& bytes);
  bool TreeOpNow(const LocalTreeOp& op);
  void DrainTreeOps();
  [[nodiscard]] bool CoveredByPendingTreeOp(std::string_view path, bool as_source) const;
  [[nodiscard]] UntrackedFiles TakeUntrackedLocalFiles();
  void AdoptUntrackedLocalFiles(UntrackedFiles untracked);
  [[nodiscard]] bool KeepReplaced(std::string_view path, const Precondition& expect);
  enum class Replaced { KeepsAVersion, IsKeptAsACopy };
  void ResolveNow(const std::string& path, Resolution resolution, const std::optional<util::ContentHash>& expect_host,
                  const Precondition& expect_local = Precondition::Anything(),
                  Replaced replaced = Replaced::KeepsAVersion);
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
  std::vector<RemoteWorkspace::FetchedObject> FillFromStore(std::vector<MirrorPullSchedule::Item>& items);
  void SweepObjects();
  Options options_;
  Callbacks callbacks_;

  [[nodiscard]] bool SaveWaits(const std::string& path) const;

  mutable std::mutex mutex_;
  Status status_;
  LocalChangesUnderway local_changes_underway_;
  std::set<std::string, std::less<>> held_deletes_;
  std::chrono::steady_clock::time_point held_at_{};
  std::optional<std::chrono::steady_clock::time_point> repository_moved_at_;
  RecentlyDeleted recently_deleted_{store_.meta() / "recently-deleted"};
  HostChangeList host_changes_;
  FileVersionHistory history_;
  bool history_unsaved_ = false;
  bool state_save_queued_ = false;
  MirrorPullSchedule pulls_;
  HostRemovals removed_on_host_;
  HostUnreadablePaths host_unreadable_;
  std::set<std::string, std::less<>> pushes_held_;
  PathFailures trash_failures_{"cannot move ", " to the trash: "};
  PathFailures unkept_versions_{"", ": "};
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
  static void PullsArrived(const std::shared_ptr<Alive>& alive, MirrorPullSchedule::RunPtr run,
                           std::uint64_t epoch, MirrorPullSchedule::Claims claims,
                           std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects, std::string error);

  std::mutex idle_mutex_;
  std::condition_variable idle_cv_;
  std::size_t outstanding_ = 0;

  util::SerialWorkQueue queue_;
};

}
