#include "TestSupport.h"

#include "platform/FileIndexWatcher.h"
#include "project/FileIndex.h"
#include "util/CrashPoint.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::tests {
namespace {

namespace fs = std::filesystem;

struct WatcherContractFixture {
  TemporaryDirectory temp;
  platform::FileIndexWatcher watcher;
  project::FileIndex index;
  std::mutex mutex;
  std::vector<platform::IndexUpdateBatch> pending;
  bool saw_initial = false;
  bool saw_tree_structure_change = false;
  int shape_change_batches = 0;

  explicit WatcherContractFixture(bool force_poll) {
    index.SetRoot(temp.path());
    watcher.SetForcePollForTesting(force_poll);
    watcher.SetPollIntervalForTesting(std::chrono::milliseconds(25));
    watcher.SetCallback([this](platform::IndexUpdateBatch batch) {
      std::lock_guard<std::mutex> lock(mutex);
      pending.push_back(std::move(batch));
    });
  }

  ~WatcherContractFixture() { watcher.Unwatch(); }

  void Pump() {
    std::vector<platform::IndexUpdateBatch> local;
    {
      std::lock_guard<std::mutex> lock(mutex);
      local.swap(pending);
    }
    for (platform::IndexUpdateBatch& batch : local) {
      saw_initial = saw_initial || batch.is_initial;
      if (batch.tree_structure_changed) {
        ++shape_change_batches;
        saw_tree_structure_change = true;
      }
      index.ApplyBatch(batch);
    }
  }

  bool IndexHas(const char* relative) {
    const project::FilePathSnapshot indexed =
        index.SnapshotPathsWithVersion(project::ProjectFileScanMode::IncludeHidden);
    return std::ranges::find(*indexed.files, relative) != indexed.files->end();
  }


  bool WaitIndexed(const char* relative) {
    return WaitUntil([&] { return IndexHas(relative); }, std::chrono::seconds(5),
                     std::chrono::milliseconds(5), [&] { Pump(); });
  }

  bool WaitGone(const char* relative) {
    return WaitUntil([&] { return !IndexHas(relative); }, std::chrono::seconds(5),
                     std::chrono::milliseconds(5), [&] { Pump(); });
  }

  bool WaitTreeStructureChange() {
    return WaitUntil([&] { return saw_tree_structure_change; }, std::chrono::seconds(5),
                     std::chrono::milliseconds(5), [&] { Pump(); });
  }

  bool Quiesce(const char* marker) {
    WriteFile(temp.path() / marker, "quiesce\n");
    if (!WaitIndexed(marker)) {
      return false;
    }
    Pump();
    saw_tree_structure_change = false;
    return true;
  }
};

void TestADirectoryMovedBeforeItsNewParentIsWatchedStaysWatched() {
  TemporaryDirectory temp;
  const fs::path root = temp.path() / "root";
  WriteFile(root / "a" / "deep" / "f.txt", "f\n");
  platform::FileIndexWatcher watcher;
  std::mutex mutex;
  std::vector<std::string> seen;
  bool moved = false;
  watcher.SetCallback([&](platform::IndexUpdateBatch batch) {
    if (batch.is_initial && !moved) {
      moved = true;
      fs::create_directories(root / "new");
      fs::rename(root / "a", root / "new" / "a");
    }
    std::lock_guard<std::mutex> lock(mutex);
    for (const platform::IndexUpdateBatch::Change& change : batch.changes) {
      seen.push_back((change.recursive ? "gone " : "") + change.entry.relative_path.generic_string());
    }
  });
  const auto await_report = [&](const std::string& what) {
    Await(
        [&] {
          std::lock_guard<std::mutex> lock(mutex);
          return std::find(seen.begin(), seen.end(), what) != seen.end();
        },
        what);
  };
  Expect(watcher.Watch(root), "the watcher starts");
  await_report("gone a");
  WriteFile(root / "settled.txt", "s\n");
  await_report("settled.txt");
  WriteFile(root / "new" / "a" / "x.txt", "x\n");
  WriteFile(root / "new" / "a" / "deep" / "y.txt", "y\n");
  WriteFile(root / "marker.txt", "m\n");
  await_report("marker.txt");
  std::lock_guard<std::mutex> lock(mutex);
  Expect(std::find(seen.begin(), seen.end(), "new/a/x.txt") != seen.end(),
         "a directory moved into one that was not watched yet is still watched");
  Expect(std::find(seen.begin(), seen.end(), "new/a/deep/y.txt") != seen.end(), "and so is what it holds");
}

void RunWatcherContract(bool force_poll) {
  WatcherContractFixture fixture(force_poll);
  const fs::path& root = fixture.temp.path();

  WriteFile(root / "a.txt", "alpha\n");
  fs::create_directories(root / "sub");
  WriteFile(root / "sub" / "b.txt", "beta\n");
  WriteFile(root / ".gitignore", "ignored/\n");
  fs::create_directories(root / "ignored");
  WriteFile(root / "ignored" / "c.txt", "c\n");

  Expect(fixture.watcher.Watch(root), "watcher contract: Watch should start");
  if (force_poll) {
    Expect(!fixture.watcher.IsNative(),
           "watcher contract: forcing the poll fallback must not report native");
  }

  Expect(fixture.WaitIndexed("a.txt"), "watcher contract: initial batch indexes root files");
  Expect(fixture.IndexHas("sub/b.txt"), "watcher contract: initial batch indexes nested files");
  Expect(fixture.saw_initial, "watcher contract: the first population arrives as is_initial");
  Expect(!fixture.IndexHas("ignored/c.txt"),
         "watcher contract: gitignored directories stay out of the initial batch");

  WriteFile(root / "d.txt", "delta\n");
  Expect(fixture.WaitIndexed("d.txt"), "watcher contract: a created file becomes indexed");

  const std::uint64_t before = fixture.index.version();
  WriteFile(root / "a.txt", "alpha grew substantially longer\n");
  Expect(WaitUntil([&] { return fixture.index.version() != before; },
                   std::chrono::seconds(5), std::chrono::milliseconds(5),
                   [&] { fixture.Pump(); }),
         "watcher contract: a modified file makes the index a new version");

  fs::create_directories(root / "deep" / "x");
  WriteFile(root / "deep" / "x" / "y.txt", "y\n");
  Expect(fixture.WaitIndexed("deep/x/y.txt"),
         "watcher contract: files in freshly created nested directories are indexed");

  fs::rename(root / "d.txt", root / "e.txt");
  Expect(fixture.WaitIndexed("e.txt"), "watcher contract: a renamed file appears at its new path");
  Expect(fixture.WaitGone("d.txt"), "watcher contract: a renamed file leaves its old path");

  fs::create_directories(root / "movedir");
  WriteFile(root / "movedir" / "m.txt", "m\n");
  Expect(fixture.WaitIndexed("movedir/m.txt"), "watcher contract: the directory to move is indexed");
  fs::rename(root / "movedir", root / "renamed");
  Expect(fixture.WaitIndexed("renamed/m.txt"),
         "watcher contract: a renamed directory's files appear at the new path");
  Expect(fixture.WaitGone("movedir/m.txt"),
         "watcher contract: a renamed directory's files leave the old path");
  WriteFile(root / "renamed-sentinel.txt", "s\n");
  Expect(fixture.WaitIndexed("renamed-sentinel.txt"), "watcher contract: sentinel write lands");
  fixture.Pump();
  Expect(fixture.IndexHas("renamed/m.txt"),
         "watcher contract: a renamed directory's files STAY indexed after its own move event");
  WriteFile(root / "renamed" / "n.txt", "n\n");
  Expect(fixture.WaitIndexed("renamed/n.txt"),
         "watcher contract: a renamed directory is still watched at its new path");

  fs::remove(root / "sub" / "b.txt");
  Expect(fixture.WaitGone("sub/b.txt"), "watcher contract: a deleted file leaves the index");

  fs::remove_all(root / "deep");
  Expect(fixture.WaitGone("deep/x/y.txt"),
         "watcher contract: deleting a directory removes its indexed contents");

  WriteFile(root / "ignored" / "z.txt", "z\n");
  WriteFile(root / "sentinel.txt", "s\n");
  Expect(fixture.WaitIndexed("sentinel.txt"), "watcher contract: sentinel write lands");
  fixture.Pump();
  Expect(!fixture.IndexHas("ignored/z.txt"),
         "watcher contract: gitignored churn stays out of the index");
}

void RunWatcherStartupWindowContract(bool force_poll) {
  WatcherContractFixture fixture(force_poll);
  const fs::path& root = fixture.temp.path();

  for (int i = 0; i < 400; ++i) {
    WriteFile(root / ("seed-" + std::to_string(i) + ".txt"), "seed\n");
  }

  Expect(fixture.watcher.Watch(root), "startup-window contract: Watch should start");
  std::vector<std::string> racing;
  racing.reserve(64);
  for (int i = 0; i < 64; ++i) {
    const std::string name = "racing-" + std::to_string(i) + ".txt";
    WriteFile(root / name, "racing\n");
    racing.push_back(name);
  }

  const bool all_indexed = WaitUntil(
      [&] {
        for (const std::string& name : racing) {
          if (!fixture.IndexHas(name.c_str())) {
            return false;
          }
        }
        return true;
      },
      std::chrono::seconds(10), std::chrono::milliseconds(5), [&] { fixture.Pump(); });
  if (!all_indexed) {
    std::string missing;
    for (const std::string& name : racing) {
      if (!fixture.IndexHas(name.c_str())) {
        missing += name;
        missing += ' ';
      }
    }
    Expect(false, "startup-window contract: files created during watcher startup were "
                  "never indexed: " + missing);
  }
  Expect(fixture.saw_initial, "startup-window contract: an is_initial batch still arrives");
}

void RunWatcherTreeShapeContract(bool force_poll) {
  WatcherContractFixture fixture(force_poll);
  const fs::path& root = fixture.temp.path();

  WriteFile(root / "a.txt", "alpha\n");
  WriteFile(root / ".gitignore", "ignored/\n");

  Expect(fixture.watcher.Watch(root), "tree-shape contract: Watch should start");
  Expect(fixture.WaitIndexed("a.txt"), "tree-shape contract: the initial batch lands");
  Expect(!fixture.saw_tree_structure_change,
         "tree-shape contract: opening a project is not itself a shape change");

  fs::create_directories(root / "empty-dir");
  Expect(fixture.WaitTreeStructureChange(),
         "tree-shape contract: creating an empty directory reports a shape change");

  Expect(fixture.Quiesce("quiesce-create.txt"),
         "tree-shape contract: the barrier after the create drains");
  fs::remove(root / "empty-dir");
  Expect(fixture.WaitTreeStructureChange(),
         "tree-shape contract: removing an empty directory reports a shape change");

  Expect(fixture.Quiesce("quiesce-remove.txt"),
         "tree-shape contract: the barrier before the negative assertion drains");
  const int shape_batches_before = fixture.shape_change_batches;
  fs::create_directories(root / "ignored" / "nested");
  WriteFile(root / "sentinel.txt", "s\n");
  Expect(fixture.WaitIndexed("sentinel.txt"), "tree-shape contract: sentinel write lands");
  fixture.Pump();
  Expect(!fixture.saw_tree_structure_change,
         "tree-shape contract: a gitignored directory is not a shape change (shape batches "
         "before the ignored mkdir=" + std::to_string(shape_batches_before) +
             ", after=" + std::to_string(fixture.shape_change_batches) + ")");
}

void TestFileIndexWatcherContractNativeBackend() {
  RunWatcherContract(false);
}

void TestFileIndexWatcherContractPollBackend() {
  RunWatcherContract(true);
}

template <int kErrno>
int RefuseToOpenTheWatch(const char* site, std::string_view) {
  return std::string_view(site) == "watch.opening" ? kErrno : 0;
}

template <int kErrno>
int RefuseWatchesBelowTheRoot(const char* site, std::string_view directory) {
  return std::string_view(site) == "watch.adding" && fs::path(directory).filename() == "sub" ? kErrno : 0;
}

struct ArmedHook {
  explicit ArmedHook(util::CrashPointHook hook) { util::SetCrashPointHook(hook); }
  ~ArmedHook() { util::SetCrashPointHook(nullptr); }
  ArmedHook(const ArmedHook&) = delete;
  ArmedHook& operator=(const ArmedHook&) = delete;
};

void TestARefusedNativeWatchPollsInstead() {
  const ArmedHook refused(&RefuseToOpenTheWatch<EMFILE>);
  WatcherContractFixture fixture(false);
  const fs::path& root = fixture.temp.path();
  WriteFile(root / "sub" / "a.txt", "alpha\n");
  Expect(fixture.watcher.Watch(root), "a watch the system refuses still starts");
  Expect(!fixture.watcher.IsNative(), "and says it polls");
  Expect(fixture.WaitIndexed("sub/a.txt"), "the first population arrives by polling");
  WriteFile(root / "sub" / "b.txt", "beta\n");
  Expect(fixture.WaitIndexed("sub/b.txt"), "a file made later is found by polling");
  fs::remove(root / "sub" / "a.txt");
  Expect(fixture.WaitGone("sub/a.txt"), "and one deleted later is gone");
}

void TestAnExhaustedWatchLimitKeepsTheWholeIndexAndWatchesTheRest() {
  const ArmedHook refused(&RefuseWatchesBelowTheRoot<ENOSPC>);
  WatcherContractFixture fixture(false);
  const fs::path& root = fixture.temp.path();
  WriteFile(root / "sub" / "a.txt", "alpha\n");
  Expect(fixture.watcher.Watch(root), "the watch starts");
  Expect(fixture.WaitIndexed("sub/a.txt"), "a directory with no watch left for it is still indexed");
  WriteFile(root / "b.txt", "beta\n");
  Expect(fixture.WaitIndexed("b.txt"), "a watched directory is still followed");
}

void TestAProjectFolderMadeAgainIsWatchedAgain() {
  for (const bool whole_parent : {false, true}) {
    WatcherContractFixture fixture(false);
    const std::filesystem::path root = fixture.temp.path() / "parent" / "project";
    fixture.index.SetRoot(root);
    WriteFile(root / "a.txt", "a\n");
    Expect(fixture.watcher.Watch(root) && fixture.watcher.IsNative(), "the watch starts");
    Expect(fixture.WaitIndexed("a.txt"), "the project is listed");
    std::filesystem::remove_all(whole_parent ? root.parent_path() : root);
    Expect(fixture.WaitTreeStructureChange(), "its removal is told");
    WriteFile(root / "sub" / "b.txt", "b\n");
    Expect(fixture.WaitIndexed("sub/b.txt"), "a folder made again under its name is listed");
    WriteFile(root / "c.txt", "c\n");
    Expect(fixture.WaitIndexed("c.txt"), "and watched");
  }
}

}

void RegisterFileIndexWatcherContractTests(std::vector<TestCase>& tests) {
  AddTest(tests, "FileIndexWatcher/AProjectFolderMadeAgainIsWatchedAgain", TestAProjectFolderMadeAgainIsWatchedAgain);
  AddTest(tests, "FileIndexWatcherContract/ADirectoryMovedBeforeItsNewParentIsWatchedStaysWatched",
          TestADirectoryMovedBeforeItsNewParentIsWatchedStaysWatched);
  AddTest(tests, "FileIndexWatcherContract/NativeBackend",
          TestFileIndexWatcherContractNativeBackend);
  AddTest(tests, "FileIndexWatcherContract/PollBackend",
          TestFileIndexWatcherContractPollBackend);
  AddTest(tests, "FileIndexWatcherContract/ARefusedNativeWatchPollsInstead", TestARefusedNativeWatchPollsInstead);
  AddTest(tests, "FileIndexWatcherContract/AnExhaustedWatchLimitKeepsTheWholeIndexAndWatchesTheRest",
          TestAnExhaustedWatchLimitKeepsTheWholeIndexAndWatchesTheRest);
  AddTest(tests, "FileIndexWatcherContract/NativeBackendStartupWindow",
          [] { RunWatcherStartupWindowContract(false); });
  AddTest(tests, "FileIndexWatcherContract/PollBackendStartupWindow",
          [] { RunWatcherStartupWindowContract(true); });
  AddTest(tests, "FileIndexWatcherContract/NativeBackendTreeShape",
          [] { RunWatcherTreeShapeContract(false); });
  AddTest(tests, "FileIndexWatcherContract/PollBackendTreeShape",
          [] { RunWatcherTreeShapeContract(true); });
}

}
