#include "project/remote/NotesSyncLink.h"

#include <algorithm>
#include <system_error>
#include <utility>

#include "persistence/PersistedRecordReader.h"
#include "persistence/PersistedRecordWriter.h"
#include "platform/OpenFileWatcher.h"
#include "project/NotesLibrary.h"
#include "project/NotesSyncPolicy.h"
#include "project/remote/NotesHubRecord.h"
#include "project/remote/RemoteManifest.h"
#include "project/remote/RemoteProtocol.h"
#include "util/CrashPoint.h"
#include "util/InvokeIfSet.h"
#include "util/PerformanceCounters.h"

namespace microide::project::remote {

namespace {
std::filesystem::path HubRecordPath(const std::filesystem::path& notes) {
  return notes / notes::kSyncFolderName / "hub";
}

std::optional<HubIdentity> ReadHubRecord(const std::filesystem::path& notes) {
  const auto read = persistence::PersistedRecordReader::ReadFile(HubRecordPath(notes));
  if (!read.has_value()) {
    return std::nullopt;
  }
  return DecodeHubRecord(std::string_view(reinterpret_cast<const char*>(read->body.data()), read->body.size()));
}

bool WriteHubRecord(const std::filesystem::path& notes, const HubIdentity& hub) {
  const std::string body = EncodeHubRecord(hub);
  return persistence::PersistedRecordWriter::WriteFile(
      HubRecordPath(notes), std::span<const std::byte>(reinterpret_cast<const std::byte*>(body.data()), body.size()),
      0);
}

}

void PushDebounce::Note(std::string path, Clock::time_point now) { due_[std::move(path)] = now + delay_; }

std::vector<std::string> PushDebounce::Due(Clock::time_point now) {
  std::vector<std::string> due;
  for (auto it = due_.begin(); it != due_.end();) {
    if (it->second <= now) {
      due.push_back(it->first);
      it = due_.erase(it);
    } else {
      ++it;
    }
  }
  return due;
}

std::vector<std::string> PushDebounce::TakeAll() {
  std::vector<std::string> all;
  all.reserve(due_.size());
  for (auto& [path, when] : due_) {
    all.push_back(path);
  }
  due_.clear();
  return all;
}

std::vector<std::string> PushDebounce::Paths() const {
  std::vector<std::string> paths;
  paths.reserve(due_.size());
  for (const auto& [path, due] : due_) {
    paths.push_back(path);
  }
  return paths;
}

bool PushDebounce::Holds(std::string_view path) const { return due_.contains(path); }

std::optional<PushDebounce::Clock::time_point> PushDebounce::Next() const {
  std::optional<Clock::time_point> next;
  for (const auto& [path, when] : due_) {
    if (!next.has_value() || when < *next) {
      next = when;
    }
  }
  return next;
}

FileWriteGate::Result NotesSyncLink::Gate::WriteText(const std::filesystem::path& path, std::string_view text,
                                                     const WriteExpectation& expect,
                                                     Signature signature) {
  if (const std::shared_ptr<Engine> engine = link_.CurrentEngine()) {
    return engine->gate->WriteText(path, text, expect, signature);
  }
  return LocalFileWriteGate().WriteText(path, text, expect, signature);
}

FileWriteGate::TreeResult NotesSyncLink::Gate::ApplyTreeOps(std::span<const TreeOp> ops) {
  if (const std::shared_ptr<Engine> engine = link_.CurrentEngine()) {
    return engine->gate->ApplyTreeOps(ops);
  }
  return LocalFileWriteGate().ApplyTreeOps(ops);
}

void NotesSyncLink::Gate::DisposeStaged(std::span<const std::filesystem::path> staged) {
  LocalFileWriteGate().DisposeStaged(staged);
}

NotesSyncLink::NotesSyncLink(Config config, Callbacks callbacks)
    : config_(std::move(config)),
      callbacks_(std::move(callbacks)),
      debounce_(config_.push_delay) {
  sync_lock_.emplace(config_.notes / notes::kSyncFolderName);
}

void NotesSyncLink::Departure::Mark() {
  {
    std::lock_guard lock(mutex_);
    gone_ = true;
  }
  departed_.notify_all();
}

bool NotesSyncLink::Departure::AwaitUnless(const std::stop_token& stop) {
  std::unique_lock lock(mutex_);
  awaited_ = true;
  return departed_.wait(lock, stop, [this] { return gone_; });
}

bool NotesSyncLink::Departure::Awaited() const {
  std::lock_guard lock(mutex_);
  return awaited_;
}

NotesSyncLink::~NotesSyncLink() {
  Quit();
  Retire();
  std::shared_ptr<Engine> engine;
  {
    std::lock_guard opening(opening_);
    std::lock_guard lock(mutex_);
    engine = std::exchange(engine_, nullptr);
  }
  if (engine != nullptr) {
    engine->engine->Flush();
  }
  engine.reset();
  sync_lock_.reset();
  departure_->Mark();
  hub_.reset();
  workspace_.reset();
}

void NotesSyncLink::Retire() {
  {
    std::lock_guard lock(mutex_);
    connecting_ = Connecting::Retired;
  }
  if (hub_ != nullptr) {
    hub_->Disconnect();
  }
}

void NotesSyncLink::ConnectUnlessHeld() {
  bool held = false;
  {
    std::lock_guard lock(mutex_);
    if (connecting_ == Connecting::NotYet) {
      connecting_ = Connecting::Allowed;
    }
    held = connecting_ == Connecting::Retired || !held_offline_.empty();
  }
  if (!held) {
    hub_->Connect();
  }
}

void NotesSyncLink::Quit() {
  {
    std::lock_guard lock(mutex_);
    if (closing_) {
      return;
    }
    closing_ = true;
  }
  worker_.request_stop();
  util::CrashPoint("notes-link.quitting");
  if (worker_.joinable()) {
    worker_.join();
  }
  sync_lock_watch_.reset();
  std::vector<std::function<void()>> leftover;
  {
    std::lock_guard lock(mutex_);
    leftover.swap(jobs_);
  }
  for (std::function<void()>& job : leftover) {
    job();
  }
  PushWaiting();
  if (const std::shared_ptr<Engine> engine = CurrentEngine()) {
    (void)engine->engine->FlushFor(config_.quit_budget);
  }
}

void NotesSyncLink::Start() {
  hub_ = config_.connect_hub([this](const NotesHubConnection::Status& status) { OnHubStatus(status); });
  workspace_ = std::make_unique<RemoteWorkspace>(hub_->connection());
  worker_ = std::jthread([this](const std::stop_token& stop) { RunWorker(stop); });
}

bool NotesSyncLink::Closing() const {
  std::lock_guard lock(mutex_);
  return closing_;
}

std::optional<bool> NotesSyncLink::HubLists(std::string_view path) const {
  const std::shared_ptr<Engine> engine = CurrentEngine();
  if (engine == nullptr || !engine->engine->status().synced_once()) {
    return std::nullopt;
  }
  const MirrorSyncEngine::ContentState state = engine->engine->StateOf(path);
  return state != MirrorSyncEngine::ContentState::Unknown && state != MirrorSyncEngine::ContentState::LocalOnly;
}

std::shared_ptr<NotesSyncLink::Engine> NotesSyncLink::CurrentEngine() const {
  std::lock_guard lock(mutex_);
  return engine_;
}

std::shared_ptr<NotesSyncLink::Engine> NotesSyncLink::OpenEngine(std::string* error) {
  auto engine = std::make_shared<Engine>(
      MirrorStore::UserTree{.tree = config_.notes, .meta = config_.notes / notes::kSyncFolderName});
  if (!engine->store.EnsureDirectories(error)) {
    return nullptr;
  }
  MirrorSyncEngine::Options options = notes::NotesSyncOptions(config_.machine_name, config_.notes, config_.trash);
  options.transfer_waits = config_.transfer_waits;
  engine->engine = std::make_unique<MirrorSyncEngine>(
      *workspace_, engine->store, std::move(options),
      MirrorSyncEngine::Callbacks{
          .changed = [this]() { OnEngineChanged(); },
          .materialized =
              [this](const std::vector<std::string>& paths) {
                if (!Closing() && callbacks_.materialized) {
                  callbacks_.materialized(paths);
                }
              },
          .kept_twice =
              [this](const std::string& path, const std::string& copy) {
                util::InvokeIfSet(callbacks_.kept_twice, path, copy);
              },
          .save_waits =
              [this](const std::string& path) {
                std::lock_guard lock(mutex_);
                return debounce_.Holds(path);
              },
      });
  engine->engine->LoadStore();
  engine->gate = std::make_unique<MirrorWriteGate>(engine->store, *engine->engine,
                                                   [this](std::string relative) { Queue(std::move(relative)); });
  std::lock_guard lock(mutex_);
  engine_ = engine;
  return engine;
}

void NotesSyncLink::OpenIfLinked() {
  std::error_code linked_error;
  if (!std::filesystem::exists(HubRecordPath(config_.notes), linked_error)) {
    return;
  }
  bool opened = false;
  {
    std::lock_guard opening(opening_);
    if (HoldSyncLock()) {
      std::string error;
      opened = CurrentEngine() != nullptr || OpenEngine(&error) != nullptr;
      if (!opened) {
        Refuse(std::move(error));
      }
    }
  }
  if (!opened) {
    Changed();
  }
}

void NotesSyncLink::RunWorker(const std::stop_token& stop) {
  if (stop.stop_requested()) {
    return;
  }
  own_machine_id_ = config_.machine_id ? config_.machine_id() : std::string();
  if (config_.after_previous != nullptr && !config_.after_previous->AwaitUnless(stop)) {
    return;
  }
  OpenIfLinked();
  ConnectUnlessHeld();
  for (;;) {
    std::vector<std::function<void()>> jobs;
    std::vector<std::string> due;
    {
      std::unique_lock lock(mutex_);
      const std::uint64_t seen = wakes_;
      const auto woken = [this, seen] { return wakes_ != seen || !jobs_.empty(); };
      if (const std::optional<PushDebounce::Clock::time_point> next = debounce_.Next()) {
        (void)woken_.wait_until(lock, stop, *next, woken);
      } else {
        (void)woken_.wait(lock, stop, woken);
      }
      if (stop.stop_requested()) {
        return;
      }
      jobs.swap(jobs_);
      due = debounce_.Due(PushDebounce::Clock::now());
    }
    for (std::function<void()>& job : jobs) {
      job();
    }
    Push(due);
    if (!jobs.empty() || !due.empty()) {
      Changed();
    }
  }
}

void NotesSyncLink::Post(std::function<void()> job) {
  {
    std::lock_guard lock(mutex_);
    jobs_.push_back(std::move(job));
    ++wakes_;
  }
  util::AddPerformanceCounter(util::PerfCounterId::NotesSyncLinkJobs);
  woken_.notify_all();
}

void NotesSyncLink::OnHubStatus(const NotesHubConnection::Status& status) {
  {
    std::lock_guard lock(mutex_);
    if (closing_ || connecting_ == Connecting::Retired) {
      return;
    }
    hub_state_ = status.state;
    hub_reason_ = status.reason;
  }
  if (status.state == NotesHubConnection::State::Ready) {
    const std::optional<std::string> refusal =
        status.served.has_value()
            ? notes::HubRefusal(*status.served, own_machine_id_, config_.notes)
            : std::optional<std::string>("The hub did not serve its notes folder.");
    if (refusal.has_value()) {
      Refuse(*refusal);
      Changed();
      return;
    }
    const std::shared_ptr<Engine> engine = OpenFor(*status.served);
    if (engine == nullptr) {
      Changed();
      return;
    }
    AskForHubChanges(*engine);
    engine->engine->RescanLocalAndSync();
  }
  Changed();
}

void NotesSyncLink::AskForHubChanges(const Engine& engine) {
  std::string refused;
  bool native = false;
  if (workspace_->SubscribeWatch(engine.engine->WatchSink(), &native, &refused)) {
    refused.clear();
  }
  if (workspace_->connected()) {
    std::lock_guard lock(mutex_);
    changes_refused_ = std::move(refused);
  }
}

std::shared_ptr<NotesSyncLink::Engine> NotesSyncLink::OpenFor(const NamedRoot& hub) {
  std::lock_guard opening(opening_);
  if (Closing() || !HoldSyncLock()) {
    return nullptr;
  }
  {
    std::lock_guard lock(mutex_);
    refusal_.clear();
  }
  std::string error;
  std::shared_ptr<Engine> engine = EngineFor(hub, &error);
  if (engine == nullptr) {
    Refuse(std::move(error));
  }
  return engine;
}

std::shared_ptr<NotesSyncLink::Engine> NotesSyncLink::EngineFor(const NamedRoot& named, std::string* error) {
  const HubIdentity hub{.machine_id = named.machine_id, .path = named.path};
  const std::optional<HubIdentity> recorded = ReadHubRecord(config_.notes);
  std::shared_ptr<Engine> engine = CurrentEngine();
  if (recorded.has_value() && *recorded != hub) {
    {
      std::lock_guard lock(mutex_);
      engine_.reset();
    }
    if (engine != nullptr) {
      engine->engine->Flush();
      engine.reset();
    }
    MirrorStore previous(MirrorStore::UserTree{.tree = config_.notes, .meta = config_.notes / notes::kSyncFolderName});
    const std::optional<std::filesystem::path> aside = previous.SetStateAside(MirrorStore::AsideReason::OtherHub, error);
    if (!aside.has_value()) {
      return nullptr;
    }
    std::lock_guard lock(mutex_);
    other_hub_set_aside_ = aside->string();
  }
  if (engine == nullptr) {
    engine = OpenEngine(error);
  }
  if (engine != nullptr && recorded != std::optional(hub) && !WriteHubRecord(config_.notes, hub)) {
    *error = "cannot write " + HubRecordPath(config_.notes).string();
    return nullptr;
  }
  return engine;
}

void NotesSyncLink::OnEngineChanged() {
  const std::shared_ptr<Engine> engine = CurrentEngine();
  if (engine == nullptr || Closing()) {
    Changed();
    return;
  }
  const MirrorSyncEngine::Status status = engine->engine->status();
  bool forged = false;
  {
    std::lock_guard lock(mutex_);
    if (status.listing_failures != listing_failures_seen_) {
      listing_failures_seen_ = status.listing_failures;
      forged = status.error.find(kPathOutsideRootError) != std::string::npos;
    }
  }
  if (forged) {
    Refuse(std::string(kForgedListing));
  }
  Changed();
}

void NotesSyncLink::Refuse(std::string reason) {
  {
    std::lock_guard lock(mutex_);
    refusal_ = std::move(reason);
  }
  hub_->Disconnect();
}

void NotesSyncLink::Queue(std::string relative) {
  bool debounced = false;
  {
    std::lock_guard lock(mutex_);
    if (hub_state_ == NotesHubConnection::State::Ready && refusal_.empty()) {
      debounce_.Note(std::move(relative), PushDebounce::Clock::now());
      ++wakes_;
      woken_.notify_all();
      debounced = true;
    }
  }
  if (debounced) {
    Changed();
  } else if (const std::shared_ptr<Engine> engine = CurrentEngine()) {
    engine->engine->NotifyLocalWrite(std::move(relative));
  }
}

void NotesSyncLink::Wrote(const std::filesystem::path& path) {
  Post([this, path]() {
    if (const std::shared_ptr<Engine> engine = CurrentEngine()) {
      if (std::optional<std::string> relative = engine->gate->HostRelative(path)) {
        Queue(std::move(*relative));
      }
    }
  });
}

void NotesSyncLink::Applied(std::span<const FileWriteGate::TreeOp> ops) {
  Post([this, ops = std::vector<FileWriteGate::TreeOp>(ops.begin(), ops.end())]() {
    if (const std::shared_ptr<Engine> engine = CurrentEngine()) {
      engine->gate->NotifyApplied(ops);
    }
  });
}

void NotesSyncLink::ExpectChanges(std::vector<std::filesystem::path> paths) const {
  if (const std::shared_ptr<Engine> engine = CurrentEngine()) {
    engine->gate->ExpectChanges(paths);
  }
}

void NotesSyncLink::SettleChanges(std::vector<std::filesystem::path> paths) {
  Post([this, paths = std::move(paths)]() {
    if (const std::shared_ptr<Engine> engine = CurrentEngine()) {
      engine->gate->SettleChanges(paths);
    }
  });
}

void NotesSyncLink::Push(const std::vector<std::string>& paths) const {
  if (paths.empty()) {
    return;
  }
  if (const std::shared_ptr<Engine> engine = CurrentEngine()) {
    for (const std::string& path : paths) {
      engine->engine->NotifyLocalWrite(path);
    }
  }
}

void NotesSyncLink::PushWaiting() {
  std::vector<std::string> waiting;
  {
    std::lock_guard lock(mutex_);
    waiting = debounce_.TakeAll();
  }
  Push(waiting);
}

void NotesSyncLink::ServerStopped(std::string reason) {
  HoldOffline(std::move(reason));
  Changed();
}

void NotesSyncLink::HoldOffline(std::string reason) {
  {
    std::lock_guard lock(mutex_);
    held_offline_ = std::move(reason);
  }
  hub_->Disconnect();
}

bool NotesSyncLink::HoldSyncLock() {
  std::string error;
  switch (sync_lock_->Take(&error)) {
    case MirrorLock::Result::Held:
      return true;
    case MirrorLock::Result::HeldElsewhere:
      HoldOffline(std::string(kSyncedElsewhere));
      Post([this]() { WatchSyncLock(); });
      return false;
    case MirrorLock::Result::Failed:
      break;
  }
  Refuse(std::move(error));
  return false;
}

void NotesSyncLink::WatchSyncLock() {
  if (Closing()) {
    return;
  }
  if (sync_lock_watch_ == nullptr) {
    util::CrashPoint("notes-link.sync-lock-watched");
    sync_lock_watch_ = std::make_unique<platform::OpenFileWatcher>(
        [this](const std::vector<std::filesystem::path>&) { Post([this]() { RetrySyncLock(); }); });
    sync_lock_watch_->SetFiles(1, {sync_lock_->path()});
  }
  RetrySyncLock();
}

void NotesSyncLink::RetrySyncLock() {
  std::string error;
  if (sync_lock_watch_ == nullptr || Closing() || sync_lock_->Take(&error) != MirrorLock::Result::Held) {
    return;
  }
  sync_lock_watch_.reset();
  OpenIfLinked();
  SyncNow();
}

void NotesSyncLink::SyncNow() {
  bool connect = false;
  {
    std::lock_guard lock(mutex_);
    refusal_.clear();
    held_offline_.clear();
    connect = connecting_ == Connecting::Allowed;
  }
  Post([this]() {
    PushWaiting();
    if (const std::shared_ptr<Engine> engine = ReadyEngine()) {
      engine->engine->RescanLocalAndSync();
    }
  });
  if (connect) {
    hub_->Connect();
  }
  Changed();
}

void NotesSyncLink::Rescan() {
  Post([this]() {
    if (const std::shared_ptr<Engine> engine = ReadyEngine()) {
      engine->engine->RescanLocal();
    }
  });
}

std::shared_ptr<NotesSyncLink::Engine> NotesSyncLink::ReadyEngine() const {
  bool ready = false;
  {
    std::lock_guard lock(mutex_);
    ready = refusal_.empty() && hub_state_ == NotesHubConnection::State::Ready;
  }
  return ready ? CurrentEngine() : nullptr;
}

void NotesSyncLink::KeepHeldDeletes() {
  if (const std::shared_ptr<Engine> engine = CurrentEngine()) {
    engine->engine->KeepHeldDeletes();
  }
}

void NotesSyncLink::ApproveHeldDeletes() {
  if (const std::shared_ptr<Engine> engine = CurrentEngine()) {
    engine->engine->ApproveHeldDeletes();
  }
}

bool NotesSyncLink::SettleBlockedSaves(std::string_view relative, bool replace) {
  const std::shared_ptr<Engine> engine = CurrentEngine();
  if (engine == nullptr) {
    return false;
  }
  bool any = false;
  for (const Blocked& save : engine->engine->BlockedSaves()) {
    if (!relative.empty() && save.path != relative) {
      continue;
    }
    any = true;
    if (replace) {
      engine->engine->ResolveConflict(save.path, Resolution::KeepLocal);
    } else {
      engine->engine->RetryBlocked(save.path);
    }
  }
  return any;
}

std::vector<std::string> NotesSyncLink::DebouncedOnly(std::vector<std::string> debounced, const Engine* engine) {
  if (engine != nullptr) {
    std::erase_if(debounced, [engine](const std::string& path) { return engine->engine->WaitsToPush(path); });
  }
  return debounced;
}

std::vector<NotesSyncLink::Unpushed> NotesSyncLink::WaitingChanges() const {
  std::shared_ptr<Engine> engine;
  std::vector<std::string> debounced;
  {
    std::lock_guard lock(mutex_);
    engine = engine_;
    debounced = debounce_.Paths();
  }
  std::vector<Unpushed> waiting = engine != nullptr ? engine->engine->UnpushedPaths() : std::vector<Unpushed>{};
  for (std::string& path : DebouncedOnly(std::move(debounced), engine.get())) {
    waiting.push_back(Unpushed{.kind = Unpushed::Kind::Save, .path = std::move(path), .new_path = {}});
  }
  return waiting;
}

NotesSyncLink::Status NotesSyncLink::status() const {
  std::shared_ptr<Engine> engine;
  Status out;
  NotesHubConnection::State hub = NotesHubConnection::State::Connecting;
  std::string hub_reason;
  std::string refusal;
  std::string held_offline;
  std::vector<std::string> debounced;
  {
    std::lock_guard lock(mutex_);
    engine = engine_;
    hub = hub_state_;
    hub_reason = hub_reason_;
    refusal = refusal_;
    held_offline = held_offline_;
    out.other_hub_set_aside = other_hub_set_aside_;
    out.changes_refused = changes_refused_;
    debounced = debounce_.Paths();
  }
  MirrorSyncEngine::Status synced;
  if (engine != nullptr) {
    synced = engine->engine->status();
    out.held_deletes = synced.held_deletes;
    out.refused_hub_paths = synced.refused_host_paths;
    out.first_refused_hub_path = synced.first_refused_host_path;
    if (synced.blocked != 0) {
      out.blocked = engine->engine->BlockedSaves();
    }
    out.unreadable = synced.unreadable;
    out.first_unreadable = synced.first_unreadable;
    out.trash_failures = synced.trash_failures;
    out.trash_error = synced.trash_error;
    out.unkept_versions = synced.unkept_versions;
    out.unkept_version_error = synced.unkept_version_error;
    out.state_set_aside = synced.state_set_aside;
  }
  out.waiting = synced.dirty + synced.tree_ops_waiting +
                DebouncedOnly(std::move(debounced), engine.get()).size();
  if (!refusal.empty()) {
    out.state = State::Stopped;
    out.reason = std::move(refusal);
  } else if (!held_offline.empty()) {
    out.state = State::Offline;
    out.reason = std::move(held_offline);
    out.held = true;
  } else if (hub == NotesHubConnection::State::Ready) {
    if (synced.Busy()) {
      out.state = State::Syncing;
    } else if (!synced.error.empty()) {
      out.state = State::Stopped;
      out.reason = synced.error;
    } else if (!synced.synced_once()) {
      out.state = State::Syncing;
    } else {
      out.state = out.waiting <= synced.pushes_held ? State::Synced : State::Syncing;
    }
  } else if (hub == NotesHubConnection::State::Connecting) {
    out.state = State::Syncing;
  } else {
    out.state = hub == NotesHubConnection::State::NeedsUser ? State::Stopped : State::Offline;
    out.reason = std::move(hub_reason);
  }
  return out;
}

void NotesSyncLink::Changed() const {
  if (!Closing() && callbacks_.changed) {
    callbacks_.changed();
  }
}

}
