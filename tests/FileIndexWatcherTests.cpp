#include "TestSupport.h"

#include "platform/FileIndexWatcher.h"

#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

using microide::platform::FileIndexWatcher;
using microide::platform::IndexUpdateBatch;

template <typename Pred>
bool WaitFor(std::mutex& mutex, std::condition_variable& cv, Pred pred,
             std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex);
  return cv.wait_for(lock, timeout, pred);
}

bool BatchContainsPath(const IndexUpdateBatch& batch, const std::filesystem::path& relative_path) {
  for (const auto& change : batch.changes) {
    if (change.entry.relative_path == relative_path) {
      return true;
    }
  }
  return false;
}

void TestFileIndexWatcherInitialBatchContainsExistingFiles() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "src" / "main.cpp", "int main() {}\n");
  WriteFile(root / "src" / "util.h", "// util\n");
  WriteFile(root / "README.md", "# Project\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<IndexUpdateBatch> batches;

  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    std::lock_guard lock(mutex);
    batches.push_back(std::move(batch));
    cv.notify_all();
  });

  const bool ok = watcher.Watch(root);
  Expect(ok, "FileIndexWatcher::Watch should succeed on an existing directory");

  const bool found_initial_batch = WaitFor(
      mutex, cv,
      [&] {
        for (const auto& batch : batches) {
          if (batch.is_initial) {
            return true;
          }
        }
        return false;
      },
      std::chrono::milliseconds(1200));
  Expect(found_initial_batch, "FileIndexWatcher should emit an initial batch with is_initial=true");

  bool found_initial = false;
  {
    std::lock_guard lock(mutex);
    for (const auto& batch : batches) {
      if (batch.is_initial) {
        found_initial = true;
        std::size_t file_count = 0;
        for (const auto& change : batch.changes) {
          if (change.kind == IndexUpdateBatch::Kind::CreatedOrModified) {
            ++file_count;
          }
        }
        Expect(file_count >= 3,
               "initial IndexUpdateBatch should include all pre-existing files");
      }
    }
  }
  Expect(found_initial, "initial batch should remain available after emission");

  watcher.Unwatch();
}

void TestFileIndexWatcherBatchesReplayToTheTree() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "watch_replay";
  std::filesystem::create_directories(root / "keep");
  std::filesystem::create_directories(root / "dir");
  WriteFile(root / "dir/inner.txt", "v0\n");
  WriteFile(root / "keep/gone.txt", "v0\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::set<std::string> index;
  bool initial = false;
  std::chrono::steady_clock::time_point last_batch = std::chrono::steady_clock::now();
  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    std::lock_guard lock(mutex);
    if (batch.is_initial) {
      index.clear();
      initial = true;
    }
    for (const auto& change : batch.changes) {
      const std::string path = change.entry.relative_path.generic_string();
      if (change.kind == IndexUpdateBatch::Kind::CreatedOrModified) {
        index.insert(path);
      } else if (change.recursive) {
        std::erase_if(index, [&](const std::string& p) { return p == path || p.rfind(path + "/", 0) == 0; });
      } else {
        index.erase(path);
      }
    }
    last_batch = std::chrono::steady_clock::now();
    cv.notify_all();
  });
  Expect(watcher.Watch(root), "watches");
  Expect(WaitFor(mutex, cv, [&] { return initial; }, std::chrono::milliseconds(2000)), "the initial batch");

  for (int round = 0; round < 3; ++round) {
    for (int i = 0; i < 400; ++i) {
      const std::filesystem::path target = root / "keep" / ("file_" + std::to_string(i) + ".txt");
      const std::filesystem::path temp = root / "keep" / (".file_" + std::to_string(i) + ".txt.tmp");
      WriteFile(temp, "round " + std::to_string(round) + "\n");
      std::filesystem::rename(temp, target);
    }
    std::filesystem::remove(root / "keep/gone.txt");
    WriteFile(root / "keep/gone.txt", "back\n");
    std::filesystem::remove(root / "dir/inner.txt");
    std::filesystem::remove_all(root / "dir");
    std::filesystem::create_directories(root / "dir");
    WriteFile(root / "dir/inner.txt", "again\n");
  }
  std::filesystem::remove(root / "keep/file_7.txt");

  std::set<std::string> tree;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
    if (entry.is_regular_file()) {
      tree.insert(entry.path().lexically_relative(root).generic_string());
    }
  }
  bool settled = false;
  for (const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
       !settled && std::chrono::steady_clock::now() < deadline;) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::lock_guard lock(mutex);
    settled = index == tree && std::chrono::steady_clock::now() - last_batch > std::chrono::milliseconds(300);
  }
  std::string have;
  {
    std::lock_guard lock(mutex);
    for (const std::string& p : index) {
      if (!tree.contains(p)) have += " +" + p;
    }
    for (const std::string& p : tree) {
      if (!index.contains(p)) have += " -" + p;
    }
  }
  Expect(settled, "the replayed batches equal the tree; differences:" + have);
  watcher.Unwatch();
}

void TestFileIndexWatcherLateDeleteSelfSparesTheDirectoryNowAtThePath() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "late_self";
  std::filesystem::create_directories(root / "dir");
  WriteFile(root / "dir/old.txt", "v0\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::set<std::string> index;
  bool initial = false;
  int batches_seen = 0;
  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    std::lock_guard lock(mutex);
    if (batch.is_initial) {
      index.clear();
      initial = true;
    }
    for (const auto& change : batch.changes) {
      const std::string path = change.entry.relative_path.generic_string();
      if (change.kind == IndexUpdateBatch::Kind::CreatedOrModified) {
        index.insert(path);
      } else if (change.recursive) {
        std::erase_if(index, [&](const std::string& p) { return p == path || p.rfind(path + "/", 0) == 0; });
      } else {
        index.erase(path);
      }
    }
    ++batches_seen;
    cv.notify_all();
  });
  Expect(watcher.Watch(root), "watches");
  Expect(WaitFor(mutex, cv, [&] { return initial; }, std::chrono::milliseconds(2000)), "the initial batch");
  Expect(watcher.IsNative(), "this test is about inotify's ordering");

  const int held = ::open((root / "dir").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  Expect(held >= 0, "the old directory opens");
  std::filesystem::remove(root / "dir/old.txt");
  std::filesystem::remove(root / "dir");
  std::filesystem::create_directories(root / "dir");
  WriteFile(root / "dir/new.txt", "v1\n");
  Expect(WaitFor(mutex, cv, [&] { return index.contains("dir/new.txt") && !index.contains("dir/old.txt"); },
                 std::chrono::milliseconds(5000)),
         "the new directory's file is indexed and the old one's is gone");
  int seen_before_close = 0;
  {
    std::lock_guard lock(mutex);
    seen_before_close = batches_seen;
  }
  ::close(held);
  WriteFile(root / "marker.txt", "m\n");
  Expect(WaitFor(mutex, cv, [&] { return index.contains("marker.txt"); }, std::chrono::milliseconds(5000)),
         "the watcher read past the late self-event");
  watcher.Unwatch();
  std::lock_guard lock(mutex);
  Expect(batches_seen > seen_before_close, "batches arrived after the close");
  Expect(index.contains("dir/new.txt"),
         "the late IN_DELETE_SELF of the old directory left the new one's file indexed");
}

void TestFileIndexWatcherMovedOutSubtreeStopsSpeakingForItsOldPaths() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "moved_out";
  const std::filesystem::path outside = temp_dir.path() / "outside";
  WriteFile(root / "lib/sub/f.txt", "v0\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::set<std::string> index;
  bool initial = false;
  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    std::lock_guard lock(mutex);
    if (batch.is_initial) {
      index.clear();
      initial = true;
    }
    for (const auto& change : batch.changes) {
      const std::string path = change.entry.relative_path.generic_string();
      if (change.kind == IndexUpdateBatch::Kind::CreatedOrModified) {
        index.insert(path);
      } else if (change.recursive) {
        std::erase_if(index, [&](const std::string& p) { return p == path || p.rfind(path + "/", 0) == 0; });
      } else {
        index.erase(path);
      }
    }
    cv.notify_all();
  });
  Expect(watcher.Watch(root), "watches");
  Expect(WaitFor(mutex, cv, [&] { return initial && index.contains("lib/sub/f.txt"); },
                 std::chrono::milliseconds(2000)),
         "the initial batch");
  Expect(watcher.IsNative(), "this test is about inotify's watch descriptors");

  std::filesystem::rename(root / "lib", outside);
  Expect(WaitFor(mutex, cv, [&] { return !index.contains("lib/sub/f.txt"); }, std::chrono::milliseconds(5000)),
         "the moved-out file leaves the index");
  WriteFile(root / "lib/sub/f.txt", "new\n");
  Expect(WaitFor(mutex, cv, [&] { return index.contains("lib/sub/f.txt"); }, std::chrono::milliseconds(5000)),
         "the new file at the old path is indexed");

  std::filesystem::remove(outside / "sub/f.txt");
  WriteFile(root / "marker.txt", "m\n");
  Expect(WaitFor(mutex, cv, [&] { return index.contains("marker.txt"); }, std::chrono::milliseconds(5000)),
         "the watcher read past the outside deletion");
  watcher.Unwatch();
  std::lock_guard lock(mutex);
  Expect(index.contains("lib/sub/f.txt"),
         "a deletion outside the project does not remove the file now at the old path");
}

void TestFileIndexWatcherDetectsCreatedFile() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "watch_create";
  std::filesystem::create_directories(root);

  std::mutex mutex;
  std::condition_variable cv;
  bool saw_created = false;
  std::filesystem::path created_rel;

  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    if (batch.is_initial) {
      return;
    }
    std::lock_guard lock(mutex);
    for (const auto& change : batch.changes) {
      if (change.kind == IndexUpdateBatch::Kind::CreatedOrModified) {
        saw_created = true;
        created_rel = change.entry.relative_path;
      }
    }
    cv.notify_all();
  });

  Expect(watcher.Watch(root), "Watch should succeed on empty directory");

  WriteFile(root / "new_file.txt", "hello\n");

  const bool notified =
      WaitFor(mutex, cv, [&] { return saw_created; }, std::chrono::milliseconds(600));
  Expect(notified,
         "FileIndexWatcher should detect newly created file within 600ms");
  if (notified) {
    std::filesystem::path created_rel_snapshot;
    {
      std::lock_guard lock(mutex);
      created_rel_snapshot = created_rel;
    }
    Expect(created_rel_snapshot == std::filesystem::path("new_file.txt"),
           "FileIndexWatcher should report correct relative path for created file");
  }

  watcher.Unwatch();
}

void TestFileIndexWatcherASymlinkLoopDoesNotRelabelTheRoot() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "watch_loop";
  std::filesystem::create_directories(root);
  WriteFile(root / "README.md", "readme\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<std::filesystem::path> changed;
  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    if (batch.is_initial) {
      return;
    }
    std::lock_guard lock(mutex);
    for (const auto& change : batch.changes) {
      changed.push_back(change.entry.relative_path);
    }
    cv.notify_all();
  });
  Expect(watcher.Watch(root), "Watch should succeed");
  std::filesystem::create_directories(root / "sub");
  std::filesystem::create_directory_symlink("..", root / "sub" / "loop");
  std::filesystem::create_directories(temp_dir.path() / "staged");
  std::filesystem::create_directory_symlink("..", temp_dir.path() / "staged" / "loop");
  std::filesystem::rename(temp_dir.path() / "staged", root / "moved");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  {
    std::lock_guard lock(mutex);
    changed.clear();
  }
  WriteFile(root / "README.md", "readme, edited outside\n");
  const bool notified = WaitFor(mutex, cv, [&] {
    return std::find(changed.begin(), changed.end(), std::filesystem::path("README.md")) != changed.end();
  }, std::chrono::milliseconds(1500));
  std::string seen;
  {
    std::lock_guard lock(mutex);
    for (const auto& path : changed) {
      seen += path.generic_string() + " ";
    }
  }
  Expect(notified, "an edit to README.md after a symlink loop appeared is reported as README.md, not under the "
                   "link (saw: " + seen + ")");
  watcher.Unwatch();
}

void TestFileIndexWatcherReportsADanglingLinkMadeInAWatchedDirectory() {
  for (const bool loop_beside : {false, true}) {
    TemporaryDirectory temp_dir;
    const std::filesystem::path root = temp_dir.path() / "watch_dangling";
    std::filesystem::create_directories(root / "qa-ext");
    WriteFile(root / "README.md", "readme\n");
    if (loop_beside) {
      std::filesystem::create_directory_symlink("..", root / "qa-ext" / "loop2");
    }
    std::mutex mutex;
    std::condition_variable cv;
    bool structure_changed = false;
    std::vector<std::filesystem::path> changed;
    FileIndexWatcher watcher;
    watcher.SetCallback([&](IndexUpdateBatch batch) {
      if (batch.is_initial) {
        return;
      }
      std::lock_guard lock(mutex);
      structure_changed = structure_changed || batch.tree_structure_changed;
      for (const auto& change : batch.changes) {
        changed.push_back(change.entry.relative_path);
      }
      cv.notify_all();
    });
    Expect(watcher.Watch(root), "Watch should succeed");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    std::filesystem::create_symlink(root / "qa-weird" / "mixed.txt", root / "qa-ext" / "link1");
    const bool notified = WaitFor(mutex, cv, [&] {
      return structure_changed ||
             std::find(changed.begin(), changed.end(), std::filesystem::path("qa-ext/link1")) != changed.end();
    }, std::chrono::milliseconds(1500));
    Expect(notified, std::string("a dangling link made in a watched directory is reported (loop beside it: ") +
                         (loop_beside ? "yes" : "no") + ")");
    watcher.Unwatch();
  }
}

void TestFileIndexWatcherSkipsGitMetadataInInitialBatch() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / ".git" / "HEAD", "ref: refs/heads/main\n");
  WriteFile(root / ".git" / "config", "[core]\n");
  WriteFile(root / "README.md", "# Project\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<IndexUpdateBatch> batches;

  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    std::lock_guard lock(mutex);
    batches.push_back(std::move(batch));
    cv.notify_all();
  });

  Expect(watcher.Watch(root), "Watch should succeed on a git-backed directory");

  const bool found_initial_batch = WaitFor(
      mutex, cv,
      [&] {
        for (const auto& batch : batches) {
          if (batch.is_initial) {
            return true;
          }
        }
        return false;
      },
      std::chrono::milliseconds(1200));
  Expect(found_initial_batch, "FileIndexWatcher should emit an initial batch for git-backed projects");

  bool found_initial = false;
  bool saw_readme = false;
  bool saw_git_head = false;
  bool saw_git_config = false;
  {
    std::lock_guard lock(mutex);
    for (const auto& batch : batches) {
      if (!batch.is_initial) {
        continue;
      }
      found_initial = true;
      saw_readme = saw_readme || BatchContainsPath(batch, std::filesystem::path("README.md"));
      saw_git_head = saw_git_head || BatchContainsPath(batch, std::filesystem::path(".git/HEAD"));
      saw_git_config =
          saw_git_config || BatchContainsPath(batch, std::filesystem::path(".git/config"));
    }
  }

  Expect(found_initial, "initial batch should remain available for git-backed projects");
  Expect(saw_readme, "initial IndexUpdateBatch should still include visible project files");
  Expect(!saw_git_head,
         "initial IndexUpdateBatch should skip .git metadata files such as HEAD");
  Expect(!saw_git_config,
         "initial IndexUpdateBatch should skip .git metadata files such as config");

  watcher.Unwatch();
}

void TestFileIndexWatcherIgnoresGitMetadataUpdates() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "watch_git_metadata";
  std::filesystem::create_directories(root / ".git");

  std::mutex mutex;
  std::condition_variable cv;
  bool saw_project_file = false;
  bool saw_git_metadata = false;

  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    if (batch.is_initial) {
      return;
    }
    std::lock_guard lock(mutex);
    for (const auto& change : batch.changes) {
      if (change.entry.relative_path == std::filesystem::path("visible.txt")) {
        saw_project_file = true;
      }
      if (!change.entry.relative_path.empty() &&
          *change.entry.relative_path.begin() == std::filesystem::path(".git")) {
        saw_git_metadata = true;
      }
    }
    cv.notify_all();
  });

  Expect(watcher.Watch(root), "Watch should succeed on a repository root");

  WriteFile(root / ".git" / "index.lock", "lock\n");
  WriteFile(root / "visible.txt", "tracked\n");

  const bool notified =
      WaitFor(mutex, cv, [&] { return saw_project_file; }, std::chrono::milliseconds(1200));
  bool saw_git_metadata_snapshot = false;
  {
    std::lock_guard lock(mutex);
    saw_git_metadata_snapshot = saw_git_metadata;
  }
  Expect(notified,
         "FileIndexWatcher should still detect visible project files after git metadata changes");
  Expect(!saw_git_metadata_snapshot,
         "FileIndexWatcher should not report .git metadata updates such as index.lock");

  watcher.Unwatch();
}

struct StructureBatches {
  std::mutex mutex;
  std::condition_variable cv;
  bool initial = false;
  int structure_changes = 0;
  std::set<std::string> files;

  void Follow(FileIndexWatcher& watcher) {
    watcher.SetCallback([this](IndexUpdateBatch batch) {
      std::lock_guard lock(mutex);
      initial = initial || batch.is_initial;
      structure_changes += !batch.is_initial && batch.tree_structure_changed ? 1 : 0;
      for (const auto& change : batch.changes) {
        if (change.kind == IndexUpdateBatch::Kind::CreatedOrModified) {
          files.insert(change.entry.relative_path.generic_string());
        }
      }
      cv.notify_all();
    });
  }

  bool SeesFile(const std::string& path) {
    return WaitFor(mutex, cv, [&] { return files.contains(path); }, std::chrono::milliseconds(5000));
  }

  bool SeesStructureChanges(int count) {
    return WaitFor(mutex, cv, [&] { return structure_changes >= count; }, std::chrono::milliseconds(5000));
  }

  int StructureChanges() {
    std::lock_guard lock(mutex);
    return structure_changes;
  }
};

void MakeGitDirectoryARepository(const std::filesystem::path& git_directory) {
  std::filesystem::create_directories(git_directory / "refs");
  std::filesystem::create_directories(git_directory / "objects");
  WriteFile(git_directory / "HEAD.lock", "ref: refs/heads/main\n");
  std::filesystem::rename(git_directory / "HEAD.lock", git_directory / "HEAD");
}

void TestFileIndexWatcherReportsANestedRepositoryWhenItBecomesOneAndWhenItGoes() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "nested_repository";
  WriteFile(root / "sub/a.txt", "a\n");
  WriteFile(root / "tree/b.txt", "b\n");

  StructureBatches seen;
  FileIndexWatcher watcher;
  seen.Follow(watcher);
  Expect(watcher.Watch(root), "watches");
  Expect(WaitFor(seen.mutex, seen.cv, [&] { return seen.initial; }, std::chrono::milliseconds(5000)),
         "the initial batch");
  if (!watcher.IsNative()) {
    return;
  }

  std::filesystem::create_directories(root / "sub/.git");
  WriteFile(root / "sub/after-mkdir.txt", "m\n");
  Expect(seen.SeesFile("sub/after-mkdir.txt"), "the watcher read past the mkdir of sub/.git");
  Expect(seen.StructureChanges() == 0,
         "a .git directory that holds no repository yet changes no membership: git init makes the directory "
         "first, and a relist then would still find the folder's files content");

  MakeGitDirectoryARepository(root / "sub/.git");
  Expect(seen.SeesStructureChanges(1),
         "the folder became a repository (HEAD, objects and refs are there): its files left the content set, "
         "and that is a change of structure (soak 4399652f0e70: nothing was reported, and the files stayed "
         "listed for 19 s)");

  WriteFile(root / "sub/.git/index", "i\n");
  std::filesystem::create_directories(root / "sub/.git/objects/ab");
  WriteFile(root / "sub/after-born.txt", "m\n");
  Expect(seen.SeesFile("sub/after-born.txt"), "the watcher read past the writes inside the repository");
  Expect(seen.StructureChanges() == 1, "what happens inside a repository's .git stays unwatched and unreported");

  std::filesystem::remove_all(root / "sub/.git");
  Expect(seen.SeesStructureChanges(2), "the repository went, and its folder's files are content again");

  WriteFile(root / "tree/.git", "gitdir: ../sub/.git/worktrees/tree\n");
  Expect(seen.SeesStructureChanges(3),
         "a .git file (a worktree's, a submodule's) makes its folder a repository at once");
  watcher.Unwatch();
}

void TestFileIndexWatcherFollowsARepositoryThatWasUnbornWhenTheWatchStarted() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "unborn_at_start";
  WriteFile(root / "sub/a.txt", "a\n");
  std::filesystem::create_directories(root / "sub/.git");
  std::filesystem::create_directories(root / "moved/.git");

  StructureBatches seen;
  FileIndexWatcher watcher;
  seen.Follow(watcher);
  Expect(watcher.Watch(root), "watches");
  Expect(WaitFor(seen.mutex, seen.cv, [&] { return seen.initial; }, std::chrono::milliseconds(5000)),
         "the initial batch");
  if (!watcher.IsNative()) {
    return;
  }
  MakeGitDirectoryARepository(root / "sub/.git");
  Expect(seen.SeesStructureChanges(1), "a .git directory found unborn by the first walk is followed until it is one");

  std::filesystem::remove_all(root / "moved/.git");
  WriteFile(root / "moved/after.txt", "m\n");
  Expect(seen.SeesFile("moved/after.txt"), "the watcher read past the removal");
  Expect(seen.StructureChanges() == 1, "a .git directory that never held a repository goes without a relist");
  watcher.Unwatch();
}

void TestFileIndexWatcherDetectsDeletedFile() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "watch_delete";
  WriteFile(root / "target.txt", "to be deleted\n");

  std::mutex mutex;
  std::condition_variable cv;
  bool saw_deleted = false;

  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    if (batch.is_initial) {
      return;
    }
    std::lock_guard lock(mutex);
    for (const auto& change : batch.changes) {
      if (change.kind == IndexUpdateBatch::Kind::Deleted &&
          change.entry.relative_path == std::filesystem::path("target.txt")) {
        saw_deleted = true;
      }
    }
    cv.notify_all();
  });

  Expect(watcher.Watch(root), "Watch should succeed");

  std::filesystem::remove(root / "target.txt");

  const bool notified =
      WaitFor(mutex, cv, [&] { return saw_deleted; }, std::chrono::milliseconds(600));
  Expect(notified,
         "FileIndexWatcher should detect deleted file within 600ms");

  watcher.Unwatch();
}

void TestFileIndexWatcherUnwatchStopsNotifications() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "watch_stop";
  std::filesystem::create_directories(root);

  std::atomic<int> call_count{0};

  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch ) {
    ++call_count;
  });

  Expect(watcher.Watch(root), "Watch should succeed");
  watcher.Unwatch();

  const int count_after_unwatch = call_count.load();

  WriteFile(root / "late_file.txt", "late\n");
  std::this_thread::sleep_for(std::chrono::milliseconds(200));

  Expect(call_count.load() == count_after_unwatch,
         "FileIndexWatcher should not fire callback after Unwatch()");
}

void TestFileIndexWatcherSkipsGitignoredDirectoriesInInitialBatch() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / ".gitignore", "build/\nnode_modules/\n");
  WriteFile(root / "src" / "main.cpp", "int main() {}\n");
  WriteFile(root / "build" / "out.o", "binary\n");
  WriteFile(root / "node_modules" / "pkg" / "index.js", "module.exports = 1;\n");
  WriteFile(root / "README.md", "# Project\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<IndexUpdateBatch> batches;

  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    std::lock_guard lock(mutex);
    batches.push_back(std::move(batch));
    cv.notify_all();
  });

  Expect(watcher.Watch(root), "Watch should succeed on .gitignore-backed project");

  const bool got_initial = WaitFor(
      mutex, cv,
      [&] {
        for (const auto& batch : batches) {
          if (batch.is_initial) {
            return true;
          }
        }
        return false;
      },
      std::chrono::milliseconds(1500));
  Expect(got_initial, "FileIndexWatcher should emit an initial batch when .gitignore is present");

  bool saw_main = false;
  bool saw_readme = false;
  bool saw_build_artifact = false;
  bool saw_node_modules = false;
  {
    std::lock_guard lock(mutex);
    for (const auto& batch : batches) {
      if (!batch.is_initial) {
        continue;
      }
      saw_main = saw_main || BatchContainsPath(batch, std::filesystem::path("src/main.cpp"));
      saw_readme = saw_readme || BatchContainsPath(batch, std::filesystem::path("README.md"));
      saw_build_artifact =
          saw_build_artifact || BatchContainsPath(batch, std::filesystem::path("build/out.o"));
      saw_node_modules = saw_node_modules ||
                         BatchContainsPath(batch, std::filesystem::path("node_modules/pkg/index.js"));
    }
  }
  Expect(saw_main, "initial batch should contain non-ignored sources");
  Expect(saw_readme, "initial batch should contain non-ignored top-level files");
  Expect(!saw_build_artifact,
         "initial batch should skip files under .gitignored directories (build/)");
  Expect(!saw_node_modules,
         "initial batch should skip files under .gitignored directories (node_modules/)");

  watcher.Unwatch();
}

void TestFileIndexWatcherIgnoresChangesInsideGitignoredDirectory() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "watch_ignored_changes";
  WriteFile(root / ".gitignore", "ignored/\n");
  std::filesystem::create_directories(root / "ignored");

  std::mutex mutex;
  std::condition_variable cv;
  bool saw_visible = false;
  bool saw_ignored = false;

  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    if (batch.is_initial) {
      return;
    }
    std::lock_guard lock(mutex);
    for (const auto& change : batch.changes) {
      const auto first = change.entry.relative_path.empty()
                             ? std::filesystem::path{}
                             : *change.entry.relative_path.begin();
      if (first == std::filesystem::path("ignored")) {
        saw_ignored = true;
      } else if (change.entry.relative_path == std::filesystem::path("visible.txt")) {
        saw_visible = true;
      }
    }
    cv.notify_all();
  });

  Expect(watcher.Watch(root), "Watch should succeed");

  WriteFile(root / "ignored" / "secret.txt", "hidden\n");
  WriteFile(root / "visible.txt", "tracked\n");

  const bool notified =
      WaitFor(mutex, cv, [&] { return saw_visible; }, std::chrono::milliseconds(1500));
  bool saw_ignored_snapshot = false;
  {
    std::lock_guard lock(mutex);
    saw_ignored_snapshot = saw_ignored;
  }
  Expect(notified, "FileIndexWatcher should still notify for non-ignored files");
  Expect(!saw_ignored_snapshot,
         "FileIndexWatcher should not emit change events for files under .gitignored dirs");

  watcher.Unwatch();
}

void TestFileIndexWatcherAGitignoreEditRefiltersTheIndex() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "watch_gitignore_edit";
  WriteFile(root / ".gitignore", "ignored/\n");
  WriteFile(root / "ignored" / "old.txt", "old\n");
  WriteFile(root / "visible.txt", "visible\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<IndexUpdateBatch> batches;
  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    std::lock_guard lock(mutex);
    batches.push_back(std::move(batch));
    cv.notify_all();
  });
  Expect(watcher.Watch(root), "Watch should succeed");
  const auto seen = [&](const auto& pred) {
    return WaitFor(mutex, cv, [&] { return std::any_of(batches.begin(), batches.end(), pred); },
                   std::chrono::milliseconds(3000));
  };
  Expect(seen([](const IndexUpdateBatch& b) { return b.is_initial; }), "the initial batch arrives");

  WriteFile(root / ".gitignore", "visible.txt\n");
  Expect(seen([](const IndexUpdateBatch& b) {
           return b.is_initial && b.tree_structure_changed && BatchContainsPath(b, "ignored/old.txt") &&
                  !BatchContainsPath(b, "visible.txt");
         }),
         "a .gitignore edit re-lists the project under its new rules: ignored/old.txt is in, "
         "visible.txt is out");
  Expect(seen([](const IndexUpdateBatch& b) { return !b.is_initial && BatchContainsPath(b, ".gitignore"); }),
         "and the edit itself is still reported file by file, for whoever follows single files");

  WriteFile(root / "ignored" / "new.txt", "new\n");
  Expect(seen([](const IndexUpdateBatch& b) { return !b.is_initial && BatchContainsPath(b, "ignored/new.txt"); }),
         "a directory the edit stopped ignoring is watched: a file made in it is reported");

  watcher.Unwatch();
}

void TestFileIndexWatcherWatchReturnsPromptly() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "wide_tree";
  std::filesystem::create_directories(root);
  for (int outer = 0; outer < 40; ++outer) {
    for (int inner = 0; inner < 50; ++inner) {
      const auto sub = root / ("d" + std::to_string(outer)) / ("s" + std::to_string(inner));
      std::filesystem::create_directories(sub);
      WriteFile(sub / "file.txt", "x\n");
    }
  }

  FileIndexWatcher watcher;
  watcher.SetCallback([](IndexUpdateBatch ) {});

  const auto start = std::chrono::steady_clock::now();
  const TimingWindow start_timing;
  const bool ok = watcher.Watch(root);
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
  Expect(ok, "Watch should succeed on wide tree");
  Expect(start_timing.Within(elapsed, std::chrono::milliseconds(200)),
         "FileIndexWatcher::Watch should return promptly while watches build asynchronously");

  watcher.Unwatch();
}

void TestFileIndexWatcherUnwatchDuringBootstrapIsSafe() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "bootstrap_cancel";
  std::filesystem::create_directories(root);
  for (int outer = 0; outer < 30; ++outer) {
    for (int inner = 0; inner < 30; ++inner) {
      const auto sub = root / ("a" + std::to_string(outer)) / ("b" + std::to_string(inner));
      std::filesystem::create_directories(sub);
    }
  }

  for (int trial = 0; trial < 5; ++trial) {
    FileIndexWatcher watcher;
    watcher.SetCallback([](IndexUpdateBatch ) {});
    Expect(watcher.Watch(root), "Watch should succeed");
    watcher.Unwatch();
  }
}

void TestFileIndexWatcherPollDiffSingleTickEmitsUniqueCreateModifyDelete() {
  using Snapshot = microide::platform::detail::FileIndexSnapshot;
  const auto t0 = std::filesystem::file_time_type::clock::now();

  Snapshot previous;
  previous[std::filesystem::path("modify.txt")] = {t0, 10};
  previous[std::filesystem::path("delete.txt")] = {t0, 20};
  previous[std::filesystem::path("same.txt")] = {t0, 30};

  Snapshot current;
  current[std::filesystem::path("modify.txt")] = {t0 + std::chrono::seconds(1), 11};
  current[std::filesystem::path("create.txt")] = {t0 + std::chrono::seconds(2), 40};
  current[std::filesystem::path("same.txt")] = {t0, 30};

  const std::vector<IndexUpdateBatch::Change> changes =
      microide::platform::detail::BuildPollSnapshotDiff(previous, current);
  Expect(changes.size() == 3,
         "single-tick poll diff should emit exactly one create, one modify, and one delete");

  std::set<std::filesystem::path> created_or_modified;
  std::set<std::filesystem::path> deleted;
  for (const auto& change : changes) {
    if (change.kind == IndexUpdateBatch::Kind::CreatedOrModified) {
      created_or_modified.insert(change.entry.relative_path);
    } else if (change.kind == IndexUpdateBatch::Kind::Deleted) {
      deleted.insert(change.entry.relative_path);
    }
  }

  Expect(created_or_modified.size() == 2 &&
             created_or_modified.contains(std::filesystem::path("create.txt")) &&
             created_or_modified.contains(std::filesystem::path("modify.txt")),
         "poll diff should contain exactly one create and one modify entry");
  Expect(deleted.size() == 1 && deleted.contains(std::filesystem::path("delete.txt")),
         "poll diff should contain exactly one delete entry");
}

void TestFileIndexWatcherExcludesDefaultsAndFileLevelIgnore() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "svn_project";
  WriteFile(root / "src" / "main.cpp", "int main() {}\n");
  WriteFile(root / ".svn" / "wc.db", "svn-metadata\n");
  WriteFile(root / "builds" / "artifact.o", "binary\n");
  WriteFile(root / "node_modules" / "pkg" / "index.js", "1;\n");
  WriteFile(root / "src" / ".gitignore", "secret.txt\n");
  WriteFile(root / "src" / "secret.txt", "shh\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<IndexUpdateBatch> batches;

  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    std::lock_guard lock(mutex);
    batches.push_back(std::move(batch));
    cv.notify_all();
  });
  Expect(watcher.Watch(root), "Watch should succeed without a root .gitignore");

  const bool got_initial = WaitFor(
      mutex, cv,
      [&] {
        for (const auto& batch : batches) {
          if (batch.is_initial) return true;
        }
        return false;
      },
      std::chrono::milliseconds(1500));
  Expect(got_initial, "FileIndexWatcher should emit an initial batch");

  bool saw_main = false, saw_svn = false, saw_build = false, saw_node = false, saw_secret = false;
  {
    std::lock_guard lock(mutex);
    for (const auto& batch : batches) {
      if (!batch.is_initial) continue;
      saw_main = saw_main || BatchContainsPath(batch, std::filesystem::path("src/main.cpp"));
      saw_svn = saw_svn || BatchContainsPath(batch, std::filesystem::path(".svn/wc.db"));
      saw_build = saw_build || BatchContainsPath(batch, std::filesystem::path("builds/artifact.o"));
      saw_node =
          saw_node || BatchContainsPath(batch, std::filesystem::path("node_modules/pkg/index.js"));
      saw_secret = saw_secret || BatchContainsPath(batch, std::filesystem::path("src/secret.txt"));
    }
  }
  Expect(saw_main, "initial batch should contain real sources");
  Expect(!saw_svn, "default rules should prune .svn/ even without a .gitignore");
  Expect(!saw_build, "default rules should prune builds/ even without a .gitignore");
  Expect(!saw_node, "default rules should prune node_modules/");
  Expect(!saw_secret, "a file-level nested .gitignore rule should exclude the file from the index");

  watcher.Unwatch();
}

void TestFileIndexWatcherHonorsUserExcludeGlobs() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "custom_excludes";
  WriteFile(root / "src" / "main.cpp", "int main() {}\n");
  WriteFile(root / "vendored" / "lib.c", "// vendored\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<IndexUpdateBatch> batches;

  FileIndexWatcher watcher;
  watcher.SetExcludeGlobs({"vendored/"});
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    std::lock_guard lock(mutex);
    batches.push_back(std::move(batch));
    cv.notify_all();
  });
  Expect(watcher.Watch(root), "Watch should succeed");

  const bool got_initial = WaitFor(
      mutex, cv,
      [&] {
        for (const auto& batch : batches) {
          if (batch.is_initial) return true;
        }
        return false;
      },
      std::chrono::milliseconds(1500));
  Expect(got_initial, "FileIndexWatcher should emit an initial batch");

  bool saw_main = false, saw_vendored = false;
  {
    std::lock_guard lock(mutex);
    for (const auto& batch : batches) {
      if (!batch.is_initial) continue;
      saw_main = saw_main || BatchContainsPath(batch, std::filesystem::path("src/main.cpp"));
      saw_vendored =
          saw_vendored || BatchContainsPath(batch, std::filesystem::path("vendored/lib.c"));
    }
  }
  Expect(saw_main, "initial batch should contain real sources");
  Expect(!saw_vendored, "a user exclude glob should prune the custom directory");
  watcher.Unwatch();
}

void TestFileIndexWatcherInitialBatchRespectsEntryBudget() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "big_project";
  for (int i = 0; i < 20; ++i) {
    WriteFile(root / "src" / ("file" + std::to_string(i) + ".cpp"), "// x\n");
  }

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<IndexUpdateBatch> batches;

  FileIndexWatcher watcher;
  watcher.SetEntryBudget(5);
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    std::lock_guard lock(mutex);
    batches.push_back(std::move(batch));
    cv.notify_all();
  });
  Expect(watcher.Watch(root), "Watch should succeed");

  const bool got_initial = WaitFor(
      mutex, cv,
      [&] {
        for (const auto& batch : batches) {
          if (batch.is_initial) return true;
        }
        return false;
      },
      std::chrono::milliseconds(1500));
  Expect(got_initial, "FileIndexWatcher should emit an initial batch");

  bool truncated = false;
  std::size_t kept = 0;
  {
    std::lock_guard lock(mutex);
    for (const auto& batch : batches) {
      if (!batch.is_initial) continue;
      truncated = truncated || batch.truncated;
      kept = batch.changes.size();
    }
  }
  Expect(truncated, "an initial scan exceeding the entry budget should be flagged truncated");
  Expect(kept <= 5, "a truncated batch should keep at most the budgeted number of entries");
  watcher.Unwatch();
}

}

void TestFileIndexWatcherTheStartupListingComesBeforeEveryLaterBatch() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "watch_listing_order";
  for (int dir = 0; dir < 40; ++dir) {
    for (int file = 0; file < 100; ++file) {
      WriteFile(root / ("d" + std::to_string(dir)) / ("f" + std::to_string(file) + ".txt"), "x\n");
    }
  }
  WriteFile(root / "skipped.log", "log\n");

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<IndexUpdateBatch> batches;
  std::atomic<bool> listed{false};
  bool startup_recorded = false;
  FileIndexWatcher watcher;
  watcher.SetCallback([&](IndexUpdateBatch batch) {
    const bool startup = batch.is_initial && !listed.exchange(true);
    if (startup) {
      WriteFile(root / ".gitignore", "*.log\n");
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    std::lock_guard lock(mutex);
    batches.push_back(std::move(batch));
    startup_recorded = startup_recorded || startup;
    cv.notify_all();
  });
  Expect(watcher.Watch(root), "Watch should succeed");

  const auto settled_listing_skips_the_log = [&] {
    const auto last_listing = std::find_if(batches.rbegin(), batches.rend(),
                                           [](const IndexUpdateBatch& b) { return b.is_initial; });
    return last_listing != batches.rend() && BatchContainsPath(*last_listing, "d0/f0.txt") &&
           !BatchContainsPath(*last_listing, "skipped.log");
  };
  Expect(WaitFor(mutex, cv, [&] { return startup_recorded && settled_listing_skips_the_log(); },
                 std::chrono::milliseconds(5000)),
         "the listing delivered last follows the .gitignore written while the startup listing was "
         "being delivered: no older listing arrives after it");
  std::lock_guard lock(mutex);
  Expect(batches.front().is_initial && BatchContainsPath(batches.front(), "skipped.log"),
         "the startup listing is delivered before anything else");
}

void RegisterFileIndexWatcherTests(std::vector<TestCase>& tests) {
  AddTest(tests, "FileIndexWatcher/TheStartupListingComesBeforeEveryLaterBatch",
          TestFileIndexWatcherTheStartupListingComesBeforeEveryLaterBatch);
  AddTest(tests, "FileIndexWatcher/BatchesReplayToTheTree", TestFileIndexWatcherBatchesReplayToTheTree);
  AddTest(tests, "FileIndexWatcher/LateDeleteSelfSparesTheDirectoryNowAtThePath",
          TestFileIndexWatcherLateDeleteSelfSparesTheDirectoryNowAtThePath);
  AddTest(tests, "FileIndexWatcher/MovedOutSubtreeStopsSpeakingForItsOldPaths",
          TestFileIndexWatcherMovedOutSubtreeStopsSpeakingForItsOldPaths);
  AddTest(tests, "FileIndexWatcher/InitialBatchContainsExistingFiles",
          TestFileIndexWatcherInitialBatchContainsExistingFiles);
  AddTest(tests, "FileIndexWatcher/DetectsCreatedFile",
          TestFileIndexWatcherDetectsCreatedFile);
  AddTest(tests, "FileIndexWatcher/SkipsGitMetadataInInitialBatch",
          TestFileIndexWatcherSkipsGitMetadataInInitialBatch);
  AddTest(tests, "FileIndexWatcher/IgnoresGitMetadataUpdates",
          TestFileIndexWatcherIgnoresGitMetadataUpdates);
  AddTest(tests, "FileIndexWatcher/DetectsDeletedFile",
          TestFileIndexWatcherDetectsDeletedFile);
  AddTest(tests, "FileIndexWatcher/UnwatchStopsNotifications",
          TestFileIndexWatcherUnwatchStopsNotifications);
  AddTest(tests, "FileIndexWatcher/SkipsGitignoredDirectoriesInInitialBatch",
          TestFileIndexWatcherSkipsGitignoredDirectoriesInInitialBatch);
  AddTest(tests, "FileIndexWatcher/IgnoresChangesInsideGitignoredDirectory",
          TestFileIndexWatcherIgnoresChangesInsideGitignoredDirectory);
  AddTest(tests, "FileIndexWatcher/AGitignoreEditRefiltersTheIndex",
          TestFileIndexWatcherAGitignoreEditRefiltersTheIndex);
  AddTest(tests, "FileIndexWatcher/WatchReturnsPromptly",
          TestFileIndexWatcherWatchReturnsPromptly);
  AddTest(tests, "FileIndexWatcher/UnwatchDuringBootstrapIsSafe",
          TestFileIndexWatcherUnwatchDuringBootstrapIsSafe);
  AddTest(tests, "FileIndexWatcher/PollDiffSingleTickEmitsUniqueCreateModifyDelete",
          TestFileIndexWatcherPollDiffSingleTickEmitsUniqueCreateModifyDelete);
  AddTest(tests, "FileIndexWatcher/ExcludesDefaultsAndFileLevelIgnore",
          TestFileIndexWatcherExcludesDefaultsAndFileLevelIgnore);
  AddTest(tests, "FileIndexWatcher/ASymlinkLoopDoesNotRelabelTheRoot",
          TestFileIndexWatcherASymlinkLoopDoesNotRelabelTheRoot);
  AddTest(tests, "FileIndexWatcher/ReportsADanglingLinkMadeInAWatchedDirectory",
          TestFileIndexWatcherReportsADanglingLinkMadeInAWatchedDirectory);
  AddTest(tests, "FileIndexWatcher/ReportsANestedRepositoryWhenItBecomesOneAndWhenItGoes",
          TestFileIndexWatcherReportsANestedRepositoryWhenItBecomesOneAndWhenItGoes);
  AddTest(tests, "FileIndexWatcher/FollowsARepositoryThatWasUnbornWhenTheWatchStarted",
          TestFileIndexWatcherFollowsARepositoryThatWasUnbornWhenTheWatchStarted);
  AddTest(tests, "FileIndexWatcher/HonorsUserExcludeGlobs",
          TestFileIndexWatcherHonorsUserExcludeGlobs);
  AddTest(tests, "FileIndexWatcher/InitialBatchRespectsEntryBudget",
          TestFileIndexWatcherInitialBatchRespectsEntryBudget);
}

}
