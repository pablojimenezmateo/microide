#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "platform/Filesystem.h"

namespace microide::platform {

class FileTreeWatcher {
 public:
  using WakeCallback = std::function<void()>;

  explicit FileTreeWatcher(
      std::chrono::milliseconds poll_interval = std::chrono::milliseconds(750));
  ~FileTreeWatcher();

  FileTreeWatcher(const FileTreeWatcher&) = delete;
  FileTreeWatcher& operator=(const FileTreeWatcher&) = delete;

  void SetPollInterval(std::chrono::milliseconds poll_interval);
  void SetWakeCallback(WakeCallback callback);
  void SetEntryFilter(TreeTraversalFilter filter);
  void SetRoots(std::vector<std::filesystem::path> roots);
  void Clear();

  void SetEntryBudget(std::size_t max_entries);

  std::optional<std::chrono::milliseconds> NextPollDelay() const;
  bool Poll();

  bool TreeTooLarge() const;
  bool WatchesNatively() const;

  const std::vector<std::filesystem::path>& roots() const { return roots_; }

 private:
  struct NativeBackend;

  struct PreparedNativeBackend {
    std::unique_ptr<NativeBackend> backend;
    bool polling_required = true;
    bool tree_too_large = false;
  };

  PreparedNativeBackend PrepareNativeBackend(const std::vector<std::filesystem::path>& roots,
                                             const TreeTraversalFilter& filter);
  struct PreparedTree {
    PreparedNativeBackend backend;
    std::vector<TreeSnapshotEntry> snapshot;
  };
  PreparedTree PrepareTree(const std::vector<std::filesystem::path>& roots,
                           const TreeTraversalFilter& filter);
  std::unique_ptr<NativeBackend> InstallPreparedBackendLocked(PreparedNativeBackend prepared);
  void ResetNextPollAt();
  void NotifyWake();

  mutable std::mutex mutex_;
  std::chrono::milliseconds poll_interval_;
  std::vector<std::filesystem::path> roots_;
  std::shared_ptr<const std::vector<TreeSnapshotEntry>> snapshot_;
  TreeTraversalFilter entry_filter_;
  WakeCallback wake_callback_;
  std::unique_ptr<NativeBackend> native_backend_;
  bool pending_change_ = false;
  bool polling_required_ = true;
  bool tree_too_large_ = false;
  std::atomic<std::size_t> entry_budget_{kTreeTraversalEntryBudget};
  std::chrono::steady_clock::time_point next_poll_at_ = std::chrono::steady_clock::time_point::min();
};

}
