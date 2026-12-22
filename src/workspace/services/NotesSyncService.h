#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "project/FileWriteGate.h"
#include "project/remote/NotesSyncLink.h"
#include "util/StringUtil.h"
#include "workspace/services/BlockedSaveNotices.h"
#include "workspace/services/NotificationService.h"

namespace microide::workspace {

inline constexpr std::string_view kNotesSyncHostSetting = "notes.sync_host";
inline constexpr std::string_view kNotesSyncHeldKey = "notes-sync:held";
inline constexpr std::string_view kNotesSyncTrashKey = "notes-sync:trash";
inline constexpr std::string_view kNotesSyncSetAsideKey = "notes-sync:set-aside";
inline constexpr std::string_view kNotesSyncRefusedKey = "notes-sync:refused";
inline constexpr std::string_view kNotesSyncOtherHubKey = "notes-sync:other-hub";
inline constexpr std::string_view kNotesSyncUnreadableKey = "notes-sync:unreadable";
inline constexpr std::string_view kNotesSyncCopyKeyPrefix = "notes-sync:copy:";
inline constexpr std::string_view kNotesSyncRowId = "notes-sync:status";

struct NotesSyncServiceTestAccess;

class NotesSyncService {
 public:
  using Link = project::remote::NotesSyncLink;

  struct Operations {
    std::function<std::optional<Link::Config>(const project::remote::RemoteHostTarget& hub)> link_config;
    std::function<void(const std::filesystem::path& notes, project::FileWriteGate& gate)> route_writes;
    std::function<void(const std::filesystem::path& notes)> stop_routing;
    std::function<void(std::function<void()> on_shell_thread)> post;
    std::function<void(std::shared_ptr<Link> link)> retire;
    std::function<void(std::function<void()> job)> after_pending_writes;
    std::function<void(NotificationService::Request request)> notify;
    std::function<void(std::string_view key)> dismiss;
    std::function<void(std::vector<std::filesystem::path> changed, std::vector<std::filesystem::path> removed)> pulled;
    std::function<void()> changed;
  };

  struct Line {
    Link::State state = Link::State::Syncing;
    std::string text;
    std::size_t waiting = 0;
    std::string reason;
  };

  explicit NotesSyncService(Operations operations);
  ~NotesSyncService();
  NotesSyncService(const NotesSyncService&) = delete;
  NotesSyncService& operator=(const NotesSyncService&) = delete;

  void Apply(std::string_view setting, std::string session_settings);
  void Quit();
  [[nodiscard]] bool On() const { return !setting_.empty(); }
  [[nodiscard]] bool Linked() const { return link_ != nullptr; }
  [[nodiscard]] bool Synced() const { return link_ != nullptr && status_.state == Link::State::Synced; }
  [[nodiscard]] std::optional<bool> HubLists(std::string_view note) const {
    return link_ != nullptr ? link_->HubLists(note) : std::nullopt;
  }
  [[nodiscard]] bool FirstOutcomePending(std::string_view setting) const;
  [[nodiscard]] static bool Wanted(std::string_view setting) { return !util::TrimAsciiWhitespace(setting).empty(); }

  void Wrote(const std::filesystem::path& path);
  void Applied(std::span<const project::FileWriteGate::TreeOp> ops);
  void ExpectChanges(std::vector<std::filesystem::path> paths) const;
  void SettleChanges(std::vector<std::filesystem::path> paths);
  void PushWaiting();
  void SyncNow();
  bool ServerStopped(std::string_view hub, std::string reason);
  bool Reconnect(std::string_view hub);
  void Rescan();
  void KeepHeldDeletes();
  bool SettleBlockedSaves(const std::filesystem::path& target, bool replace);
  void ApproveHeldDeletes();

  [[nodiscard]] std::vector<Link::Unpushed> WaitingChanges() const {
    return link_ != nullptr ? link_->WaitingChanges() : std::vector<Link::Unpushed>{};
  }
  [[nodiscard]] const std::filesystem::path& notes() const { return notes_; }
  [[nodiscard]] std::optional<Line> StatusLine() const;
  [[nodiscard]] static std::string_view StateName(Link::State state);
  [[nodiscard]] static std::string LineText(const Link::Status& status, std::string_view host,
                                           std::string_view synced_at);
  [[nodiscard]] bool WantsAttention(const std::filesystem::path& note) const;
  void Seen(const std::filesystem::path& note);

 private:
  friend struct NotesSyncServiceTestAccess;

  struct Relay {
    std::mutex mutex;
    std::function<void(std::function<void()> on_shell_thread)> post;
  };
  struct Shown {
    std::size_t held = 0;
    std::string trash_error;
    std::string state_set_aside;
    std::size_t refused = 0;
    std::string other_hub_set_aside;
    std::vector<Link::Blocked> blocked;
    std::size_t unreadable = 0;
  };

  void Stop();
  void PublishBlocked(const std::vector<Link::Blocked>& blocked);
  [[nodiscard]] std::string SyncedAtLabel() const;
  [[nodiscard]] Link::Callbacks LinkCallbacks();
  void Refresh();
  void PostRefresh();
  void Announce(const Link::Status& status);
  void Show(std::string_view key, NotificationService::Tone tone, std::string message);
  void KeptTwice(const std::filesystem::path& note, const std::filesystem::path& copy);

  Operations operations_;
  std::string setting_;
  std::string session_settings_;
  std::string invalid_;
  std::string host_;
  std::string hub_;
  std::filesystem::path notes_;
  std::shared_ptr<Link> link_;
  std::shared_ptr<Link::Departure> previous_gone_;
  Link::Status status_;
  std::optional<std::int64_t> synced_at_;
  std::set<std::filesystem::path> unseen_copies_;
  Shown shown_;
  BlockedSaveNotices blocked_notices_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::shared_ptr<Relay> relay_ = std::make_shared<Relay>();
  std::shared_ptr<std::atomic<bool>> refresh_posted_ = std::make_shared<std::atomic<bool>>(false);
};

}
