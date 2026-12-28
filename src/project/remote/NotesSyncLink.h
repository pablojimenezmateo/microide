#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "project/FileWriteGate.h"
#include "project/remote/MirrorLock.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/MirrorSyncEngine.h"
#include "project/remote/MirrorWriteGate.h"
#include "project/remote/NotesHubConnection.h"
#include "project/remote/RemoteWorkspace.h"

namespace microide::platform {
class OpenFileWatcher;
}

namespace microide::project::remote {

class PushDebounce {
 public:
  using Clock = std::chrono::steady_clock;

  explicit PushDebounce(std::chrono::milliseconds delay) : delay_(delay) {}

  void Note(std::string path, Clock::time_point now);
  [[nodiscard]] std::vector<std::string> Due(Clock::time_point now);
  [[nodiscard]] std::vector<std::string> TakeAll();
  [[nodiscard]] std::optional<Clock::time_point> Next() const;
  [[nodiscard]] std::vector<std::string> Paths() const;
  [[nodiscard]] bool Holds(std::string_view path) const;

 private:
  std::chrono::milliseconds delay_;
  std::map<std::string, Clock::time_point, std::less<>> due_;
};

class NotesSyncLink {
 public:
  enum class State : std::uint8_t { Syncing, Synced, Offline, Stopped };

  class Departure {
   public:
    void Mark();
    [[nodiscard]] bool AwaitUnless(const std::stop_token& stop);
    [[nodiscard]] bool Awaited() const;

   private:
    mutable std::mutex mutex_;
    std::condition_variable_any departed_;
    bool gone_ = false;
    bool awaited_ = false;
  };

  using Blocked = MirrorStore::Blocked;
  using Unpushed = MirrorStore::Unpushed;

  struct Status {
    State state = State::Syncing;
    std::string reason;
    bool held = false;
    std::size_t waiting = 0;
    std::size_t held_deletes = 0;
    std::size_t refused_hub_paths = 0;
    std::string first_refused_hub_path;
    std::vector<Blocked> blocked;
    std::size_t unreadable = 0;
    std::string first_unreadable;
    std::size_t trash_failures = 0;
    std::string trash_error;
    std::size_t unkept_versions = 0;
    std::string unkept_version_error;
    std::string state_set_aside;
    std::string other_hub_set_aside;
    std::string changes_refused;
  };

  struct Callbacks {
    std::function<void()> changed;
    std::function<void(const std::vector<std::string>& paths)> materialized;
    std::function<void(const std::string& path, const std::string& copy)> kept_twice;
  };

  struct Config {
    std::string host;
    NotesHubConnector connect_hub;
    std::filesystem::path notes;
    std::filesystem::path trash;
    std::string machine_name;
    std::function<std::string()> machine_id;
    std::function<bool(std::uint64_t bytes)> transfer_waits;
    std::chrono::milliseconds push_delay{5000};
    std::chrono::milliseconds quit_budget{2000};
    std::shared_ptr<Departure> after_previous;
  };

  static constexpr std::string_view kForgedListing = "The hub sent a path outside the notes folder.";
  static constexpr std::string_view kSyncedElsewhere = "Another microide window syncs these notes.";

  NotesSyncLink(Config config, Callbacks callbacks);
  ~NotesSyncLink();
  NotesSyncLink(const NotesSyncLink&) = delete;
  NotesSyncLink& operator=(const NotesSyncLink&) = delete;

  void Start();
  void Retire();
  void Quit();
  [[nodiscard]] std::shared_ptr<Departure> Gone() const { return departure_; }
  [[nodiscard]] FileWriteGate& gate() { return gate_; }
  void Wrote(const std::filesystem::path& path);
  void Applied(std::span<const FileWriteGate::TreeOp> ops);
  void ExpectChanges(std::vector<std::filesystem::path> paths) const;
  void SettleChanges(std::vector<std::filesystem::path> paths);
  void PushWaiting();
  void SyncNow();
  void ServerStopped(std::string reason);
  void Rescan();
  void KeepHeldDeletes();
  void ApproveHeldDeletes();
  bool SettleBlockedSaves(std::string_view relative, bool replace);
  [[nodiscard]] std::vector<Unpushed> WaitingChanges() const;

  [[nodiscard]] Status status() const;
  [[nodiscard]] std::optional<bool> HubLists(std::string_view path) const;
  [[nodiscard]] const std::string& host() const { return config_.host; }
  [[nodiscard]] const std::filesystem::path& notes() const { return config_.notes; }

 private:
  struct Engine {
    explicit Engine(MirrorStore::UserTree layout) : store(std::move(layout)) {}
    MirrorStore store;
    std::unique_ptr<MirrorSyncEngine> engine;
    std::unique_ptr<MirrorWriteGate> gate;
  };
  [[nodiscard]] static std::vector<std::string> DebouncedOnly(std::vector<std::string> debounced, const Engine* engine);

  class Gate final : public FileWriteGate {
   public:
    explicit Gate(NotesSyncLink& link) : link_(link) {}
    [[nodiscard]] Result WriteText(const std::filesystem::path& path, std::string_view text,
                                   const WriteExpectation& expect,
                                   Signature signature = Signature::Skip) override;
    [[nodiscard]] TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override;
    void DisposeStaged(std::span<const std::filesystem::path> staged) override;

   private:
    NotesSyncLink& link_;
  };

  void OnHubStatus(const NotesHubConnection::Status& status);
  void ConnectUnlessHeld();
  [[nodiscard]] std::shared_ptr<Engine> OpenFor(const NamedRoot& hub);
  std::shared_ptr<Engine> EngineFor(const NamedRoot& hub, std::string* error);
  void AskForHubChanges(const Engine& engine);
  void OnEngineChanged();
  [[nodiscard]] std::shared_ptr<Engine> CurrentEngine() const;
  [[nodiscard]] std::shared_ptr<Engine> ReadyEngine() const;
  [[nodiscard]] bool Closing() const;
  std::shared_ptr<Engine> OpenEngine(std::string* error);
  void Refuse(std::string reason);
  void HoldOffline(std::string reason);
  [[nodiscard]] bool HoldSyncLock();
  void WatchSyncLock();
  void RetrySyncLock();
  void Queue(std::string relative);
  void Post(std::function<void()> job);
  void RunWorker(const std::stop_token& stop);
  void OpenIfLinked();
  void Push(const std::vector<std::string>& paths) const;
  void Changed() const;

  std::string own_machine_id_;
  Config config_;
  Callbacks callbacks_;
  std::optional<MirrorLock> sync_lock_;
  std::unique_ptr<platform::OpenFileWatcher> sync_lock_watch_;
  Gate gate_{*this};
  std::unique_ptr<NotesHubConnection> hub_;
  std::unique_ptr<RemoteWorkspace> workspace_;

  std::mutex opening_;
  mutable std::mutex mutex_;
  std::shared_ptr<Engine> engine_;
  std::string refusal_;
  std::string held_offline_;
  bool closing_ = false;
  enum class Connecting : std::uint8_t { NotYet, Allowed, Retired };
  Connecting connecting_ = Connecting::NotYet;
  std::shared_ptr<Departure> departure_ = std::make_shared<Departure>();
  NotesHubConnection::State hub_state_ = NotesHubConnection::State::Connecting;
  std::string hub_reason_;
  std::uint64_t listing_failures_seen_ = 0;
  std::string other_hub_set_aside_;
  std::string changes_refused_;
  PushDebounce debounce_;
  std::vector<std::function<void()>> jobs_;
  std::uint64_t wakes_ = 0;
  std::condition_variable_any woken_;
  std::jthread worker_;
};

}
