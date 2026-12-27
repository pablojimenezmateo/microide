#include "server/WorkspaceWatch.h"
#include "util/ThreadName.h"

#include <algorithm>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace microide::server {

WorkspaceWatch::WorkspaceWatch(std::filesystem::path root, Options options,
                               std::function<void(WorkspaceTree::Changes)> changed)
    : options_(options), changed_(std::move(changed)) {
  thread_ = std::thread([this]() {
    util::NameCurrentThread("srv-watch");
    Run();
  });
  watcher_.SetCallback([this](platform::IndexUpdateBatch batch) { OnBatch(std::move(batch)); });
  watcher_.SetTracked([this](std::string_view relative, platform::PathType type) {
    std::lock_guard lock(followed_mutex_);
    return std::ranges::binary_search(
        type == platform::PathType::Directory ? followed_directories_ : followed_files_, relative, std::less<>{});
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

namespace {

std::string_view ParentDirectory(std::string_view path) {
  const std::size_t slash = path.rfind('/');
  return slash == std::string_view::npos ? std::string_view() : path.substr(0, slash);
}

std::vector<std::filesystem::path> DirectoriesToWalkFor(const std::vector<std::string>& newly_followed_members,
                                                        const std::vector<std::string>& newly_followed_directories) {
  const auto newly_followed = [&](std::string_view directory) {
    return !directory.empty() && std::ranges::binary_search(newly_followed_directories, directory, std::less<>{});
  };
  std::vector<std::string_view> tops;
  for (const std::string& member : newly_followed_members) {
    std::string_view top = ParentDirectory(member);
    while (newly_followed(ParentDirectory(top))) {
      top = ParentDirectory(top);
    }
    tops.push_back(top);
  }
  std::ranges::sort(tops);
  const auto [first_duplicate, end] = std::ranges::unique(tops);
  tops.erase(first_duplicate, end);
  std::vector<std::filesystem::path> directories;
  for (const std::string_view top : tops) {
    bool covered = false;
    for (std::string_view above = ParentDirectory(top); !above.empty() && !covered; above = ParentDirectory(above)) {
      covered = std::ranges::binary_search(tops, above);
    }
    if (!covered) {
      directories.emplace_back(top);
    }
  }
  return directories;
}

}

void WorkspaceWatch::FollowMembersOf(const WorkspaceTree& tree) {
  WorkspaceTree::FilteredMembers filtered = tree.MembersTheTraversalFilterDrops();
  std::vector<std::string> files;
  files.reserve(filtered.ignored.size() + filtered.in_skipped_directories.size());
  std::ranges::merge(filtered.ignored, filtered.in_skipped_directories, std::back_inserter(files));
  std::vector<std::string> newly_followed_members;
  std::vector<std::string> newly_followed_directories;
  {
    std::lock_guard lock(followed_mutex_);
    std::ranges::set_difference(filtered.in_skipped_directories, members_in_skipped_directories_,
                                std::back_inserter(newly_followed_members));
    std::ranges::set_difference(filtered.skipped_directories, followed_directories_,
                                std::back_inserter(newly_followed_directories));
    followed_files_ = std::move(files);
    followed_directories_ = std::move(filtered.skipped_directories);
    members_in_skipped_directories_ = std::move(filtered.in_skipped_directories);
  }
  watcher_.WalkTrackedDirectories(DirectoriesToWalkFor(newly_followed_members, newly_followed_directories));
}

void WorkspaceWatch::Run() {
  std::unique_lock lock(mutex_);
  while (!stop_) {
    cv_.wait(lock, [this] { return stop_ || has_pending_; });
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
