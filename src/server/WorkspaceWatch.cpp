#include "server/WorkspaceWatch.h"
#include "util/ThreadName.h"

#include <algorithm>
#include <functional>
#include <string_view>
#include <utility>

#include <sys/stat.h>

namespace microide::server {

WorkspaceWatch::WorkspaceWatch(std::filesystem::path root, Options options,
                               std::function<void(WorkspaceTree::Changes)> changed)
    : options_(options), changed_(std::move(changed)), root_(root) {
  thread_ = std::thread([this]() {
    util::NameCurrentThread("srv-watch");
    Run();
  });
  watcher_.SetCallback([this](platform::IndexUpdateBatch batch) { OnBatch(std::move(batch)); });
  watcher_.SetTrackedFiles([this](std::string_view relative) {
    std::lock_guard lock(ignored_mutex_);
    return std::binary_search(ignored_members_.begin(), ignored_members_.end(), relative, std::less<>{});
  });
  (void)watcher_.Watch(root);
}

WorkspaceWatch::~WorkspaceWatch() {
  watcher_.Unwatch();
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
}

void WorkspaceWatch::OnBatch(platform::IndexUpdateBatch batch) {
  {
    std::lock_guard lock(mutex_);
    if (batch.is_initial) {
      pending_.full = true;
    } else {
      for (const platform::IndexUpdateBatch::Change& change : batch.changes) {
        std::string path = change.entry.relative_path.generic_string();
        if (change.kind == platform::IndexUpdateBatch::Kind::Deleted && change.recursive) {
          pending_.deleted_directories.push_back(path);
        }
        pending_.touched.push_back(std::move(path));
      }
      pending_.full = pending_.full || batch.tree_structure_changed || batch.truncated;
    }
    has_pending_ = true;
  }
  cv_.notify_all();
}

WorkspaceWatch::Polled WorkspaceWatch::StatPolled(const std::filesystem::path& root, std::string path) {
  Polled polled;
  struct stat info {};
  if (::lstat((root / path).c_str(), &info) == 0) {
    polled.size = static_cast<std::int64_t>(info.st_size);
    polled.mtime_ns = static_cast<std::int64_t>(info.st_mtim.tv_sec) * 1'000'000'000 + info.st_mtim.tv_nsec;
    polled.ctime_ns = static_cast<std::int64_t>(info.st_ctim.tv_sec) * 1'000'000'000 + info.st_ctim.tv_nsec;
  }
  polled.path = std::move(path);
  return polled;
}

void WorkspaceWatch::FollowMembersOf(const WorkspaceTree& tree) {
  SetPolledPaths(tree.UnwatchedMembers());
  std::vector<std::string> ignored = tree.IgnoredMembers();
  std::sort(ignored.begin(), ignored.end());
  std::lock_guard lock(ignored_mutex_);
  ignored_members_ = std::move(ignored);
}

void WorkspaceWatch::SetPolledPaths(std::vector<std::string> relative_paths) {
  if (relative_paths.size() > kMaxPolledPaths) {
    relative_paths.resize(kMaxPolledPaths);
  }
  std::sort(relative_paths.begin(), relative_paths.end());
  {
    std::lock_guard lock(mutex_);
    std::vector<Polled> polled;
    polled.reserve(relative_paths.size());
    for (std::string& path : relative_paths) {
      const auto followed = std::ranges::lower_bound(polled_, path, {}, &Polled::path);
      if (followed != polled_.end() && followed->path == path) {
        polled.push_back(*followed);
        continue;
      }
      pending_.touched.push_back(path);
      has_pending_ = true;
      polled.push_back(StatPolled(root_, std::move(path)));
    }
    polled_ = std::move(polled);
  }
  cv_.notify_all();
}

void WorkspaceWatch::PollLocked() {
  bool any = false;
  for (Polled& polled : polled_) {
    Polled now = StatPolled(root_, polled.path);
    if (!(now == polled)) {
      pending_.touched.push_back(polled.path);
      polled = std::move(now);
      any = true;
    }
  }
  has_pending_ = has_pending_ || any;
}

void WorkspaceWatch::Run() {
  std::unique_lock lock(mutex_);
  auto next_poll = std::chrono::steady_clock::now() + options_.poll_interval;
  const auto poll = [&] {
    PollLocked();
    next_poll = std::chrono::steady_clock::now() + options_.poll_interval;
  };
  while (!stop_) {
    while (!stop_ && !has_pending_) {
      if (polled_.empty()) {
        cv_.wait(lock, [this] { return stop_ || has_pending_ || !polled_.empty(); });
      } else if (!cv_.wait_until(lock, next_poll, [this] { return stop_ || has_pending_; })) {
        poll();
      }
    }
    if (stop_) {
      return;
    }
    const auto first = std::chrono::steady_clock::now();
    for (;;) {
      has_pending_ = false;
      const auto deadline =
          std::min(std::chrono::steady_clock::now() + options_.quiet, first + options_.max_delay);
      if (!cv_.wait_until(lock, deadline, [this] { return stop_ || has_pending_; }) || stop_ ||
          std::chrono::steady_clock::now() >= first + options_.max_delay) {
        break;
      }
    }
    if (stop_) {
      return;
    }
    if (std::chrono::steady_clock::now() >= next_poll) {
      poll();
    }
    WorkspaceTree::Changes changes = std::exchange(pending_, {});
    has_pending_ = false;
    lock.unlock();
    if (changed_) {
      changed_(std::move(changes));
    }
    lock.lock();
  }
}

}
