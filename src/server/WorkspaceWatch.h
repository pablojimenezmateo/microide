#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "platform/FileIndexWatcher.h"
#include "server/WorkspaceTree.h"

namespace microide::server {

class WorkspaceWatch {
 public:
  struct Options {
    std::chrono::milliseconds quiet{250};
    std::chrono::milliseconds max_delay{1000};
  };

  WorkspaceWatch(std::filesystem::path root, Options options,
                 std::function<void(WorkspaceTree::Changes)> changed);
  ~WorkspaceWatch();
  WorkspaceWatch(const WorkspaceWatch&) = delete;
  WorkspaceWatch& operator=(const WorkspaceWatch&) = delete;

  bool native() const { return watcher_.IsNative(); }

  void FollowMembersOf(const WorkspaceTree& tree);

 private:
  void OnBatch(platform::IndexUpdateBatch batch);
  void Run();

  Options options_;
  std::function<void(WorkspaceTree::Changes)> changed_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  WorkspaceTree::Changes pending_;
  bool has_pending_ = false;
  bool stop_ = false;
  std::thread thread_;
  mutable std::mutex followed_mutex_;
  std::vector<std::string> followed_files_;
  std::vector<std::string> followed_directories_;
  std::vector<std::string> members_in_skipped_directories_;
  platform::FileIndexWatcher watcher_;
};

}
