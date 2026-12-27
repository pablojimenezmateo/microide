#include "TestSupport.h"

#include "platform/DescriptorRetire.h"
#include "platform/FileWatcher.h"
#include "platform/Filesystem.h"
#include "platform/FsOps.h"
#include "util/CrashPoint.h"
#include "platform/HostIntegration.h"
#include "platform/TransientFileStore.h"
#include "platform/Trash.h"
#include "util/StringUtil.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <iostream>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

namespace fs = std::filesystem;

using microide::platform::CaptureTreeSnapshot;
using microide::platform::DirectoryEntry;
using microide::platform::FileTreeWatcher;
using microide::platform::ListDirectory;
using microide::platform::PathType;

void TestFilesystemListDirectorySortsAndClassifiesEntries() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "workspace";
  WriteFile(root / "zeta.txt", "zeta\n");
  WriteFile(root / "alpha" / "nested.txt", "nested\n");
  WriteFile(root / "beta.lua", "return {}\n");

  const std::vector<DirectoryEntry> entries = ListDirectory(root);
  Expect(entries.size() == 3, "filesystem directory listing should include direct child entries");
  Expect(entries[0].path.filename() == "alpha" && entries[0].type == PathType::Directory,
         "filesystem directory listing should classify directories");
  Expect(entries[1].path.filename() == "beta.lua" && entries[1].type == PathType::RegularFile,
         "filesystem directory listing should sort files lexically");
  Expect(entries[2].path.filename() == "zeta.txt" && entries[2].type == PathType::RegularFile,
         "filesystem directory listing should keep later entries in lexical order");
}

void TestFileWatcherDetectsNestedCreatesUpdatesAndDeletes() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "plugins";
  std::filesystem::create_directories(root);

  FileTreeWatcher watcher(std::chrono::milliseconds::zero());
  watcher.SetRoots({root});
  Expect(!watcher.Poll(), "fresh file watcher roots should not report changes immediately");

  WriteFile(root / "reloadable" / "init.lua", "return 1\n");
  Expect(watcher.Poll(), "file watcher should detect nested file creation");
  Expect(!watcher.Poll(), "file watcher should clear the change flag after polling");

  WriteFile(root / "reloadable" / "init.lua", "return 1, 2, 3\n");
  Expect(watcher.Poll(), "file watcher should detect nested file updates");

  std::filesystem::remove(root / "reloadable" / "init.lua");
  Expect(watcher.Poll(), "file watcher should detect nested file deletions");
}

void TestFileWatcherDetectsCreationOfMissingRoots() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path missing_root = temp_dir.path() / "config" / "microide" / "plugins";

  FileTreeWatcher watcher(std::chrono::milliseconds::zero());
  watcher.SetRoots({missing_root});
  Expect(!watcher.Poll(),
         "watching a missing root should not report a change before the root exists");

  WriteFile(missing_root / "dynamic" / "init.lua", "return true\n");
  Expect(watcher.Poll(), "file watcher should detect when a previously missing root appears");
}

void TestFileWatcherEntryFilterSkipsIgnoredDirectories() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root / "node_modules" / "pkg");
  std::filesystem::create_directories(root / "src");
  WriteFile(root / "node_modules" / "pkg" / "index.js", "module.exports = 1;\n");
  WriteFile(root / "src" / "main.ts", "export const main = 1;\n");

  FileTreeWatcher watcher(std::chrono::milliseconds::zero());
  watcher.SetEntryFilter([&root](const std::filesystem::path& path, PathType) {
    if (path == root) {
      return true;
    }

    const std::filesystem::path relative = path.lexically_relative(root);
    if (relative.empty()) {
      return true;
    }

    for (const auto& component : relative) {
      if (component == "node_modules") {
        return false;
      }
    }
    return true;
  });
  watcher.SetRoots({root});
  Expect(!watcher.Poll(), "filtered watcher roots should start clean");

  WriteFile(root / "node_modules" / "pkg" / "index.js", "module.exports = 2;\n");
  Expect(!watcher.Poll(), "entry filters should suppress changes under ignored directories");

  WriteFile(root / "src" / "main.ts", "export const main = 2;\nexport {};\n");
  Expect(watcher.Poll(), "entry filters should still allow visible project changes");
}

void TestCaptureTreeSnapshotRespectsEntryBudget() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "tree";
  for (int i = 0; i < 12; ++i) {
    WriteFile(root / ("file_" + std::to_string(i) + ".txt"), "x\n");
  }

  bool truncated = true;
  const auto full = CaptureTreeSnapshot({root}, {}, 0, &truncated);
  Expect(full.size() == 12, "unbounded snapshot should capture every file");
  Expect(!truncated, "unbounded snapshot should not report truncation");

  truncated = false;
  const auto bounded = CaptureTreeSnapshot({root}, {}, 5, &truncated);
  Expect(truncated, "snapshot should report truncation when the entry budget is exceeded");
  Expect(bounded.size() <= 5, "snapshot should not exceed the entry budget");
}

void TestReadFileMetadataMatchesStdFilesystem() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "meta";
  const std::filesystem::path file = root / "sized.txt";
  WriteFile(file, "0123456789\n");
  std::filesystem::create_directories(root / "sub");

  const std::optional<platform::FileMetadata> metadata = platform::ReadFileMetadata(file);
  Expect(metadata.has_value(), "ReadFileMetadata should succeed for an existing regular file");
  Expect(metadata->type == PathType::RegularFile, "ReadFileMetadata should classify a regular file");
  std::error_code error;
  Expect(metadata->size == std::filesystem::file_size(file, error) && !error,
         "ReadFileMetadata size should match std::filesystem::file_size");
  Expect(metadata->mtime == std::filesystem::last_write_time(file, error) && !error,
         "ReadFileMetadata mtime should be bit-identical to std::filesystem::last_write_time");

  const std::optional<platform::FileMetadata> directory =
      platform::ReadFileMetadata(root / "sub");
  Expect(directory.has_value() && directory->type == PathType::Directory,
         "ReadFileMetadata should classify a directory");
  Expect(directory->size == 0, "ReadFileMetadata should report no size for a directory");

  Expect(!platform::ReadFileMetadata(root / "absent.txt").has_value(),
         "ReadFileMetadata should report nullopt for a missing path");
  Expect(!platform::ReadFileMetadata({}).has_value(),
         "ReadFileMetadata should report nullopt for an empty path");

  std::error_code link_error;
  std::filesystem::create_symlink(file, root / "link.txt", link_error);
  if (!link_error) {
    const std::optional<platform::FileMetadata> linked =
        platform::ReadFileMetadata(root / "link.txt");
    Expect(linked.has_value() && linked->type == PathType::RegularFile,
           "ReadFileMetadata should follow a symlink to its target's type");
    Expect(linked->size == metadata->size,
           "ReadFileMetadata should report the target's size through a symlink");
    std::filesystem::create_symlink(root / "absent.txt", root / "dangling.txt", link_error);
    if (!link_error) {
      Expect(!platform::ReadFileMetadata(root / "dangling.txt").has_value(),
             "ReadFileMetadata should report nullopt for a dangling symlink");
    }
  }
}

void TestFileWatcherTreeTooLargeSuppressesPolling() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "huge";
  std::filesystem::create_directories(root);
  for (int i = 0; i < 12; ++i) {
    WriteFile(root / ("dir_" + std::to_string(i)) / "f.txt", "x\n");
  }

  FileTreeWatcher watcher(std::chrono::milliseconds(500));
  watcher.SetEntryBudget(4);
  watcher.SetRoots({root});
  Expect(watcher.TreeTooLarge(), "watcher should flag a tree that exceeds the entry budget");
  Expect(!watcher.NextPollDelay().has_value(),
         "a too-large watcher should never schedule a periodic poll");
  Expect(!watcher.Poll(), "a too-large watcher should not report spurious changes");

  watcher.Clear();
  Expect(!watcher.TreeTooLarge(), "Clear should reset the too-large flag");
}

void TestFileWatcherSaysWhetherItWatchesNatively() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path present = temp_dir.path() / "present";
  std::filesystem::create_directories(present);
  FileTreeWatcher watcher(std::chrono::milliseconds(500));
  Expect(!watcher.WatchesNatively(), "a watcher without roots watches nothing");
  watcher.SetRoots({present});
  Expect(watcher.WatchesNatively(), "an existing folder is watched natively");
  watcher.SetRoots({present, temp_dir.path() / "missing"});
  Expect(!watcher.WatchesNatively(), "a missing root needs polling, so the watch is not wholly native");
  watcher.SetRoots({present});
  watcher.Clear();
  Expect(!watcher.WatchesNatively(), "a cleared watcher watches nothing");
}

void TestFileWatcherWakeCallbackSignalsNestedChanges() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "plugins";
  std::filesystem::create_directories(root);

  std::mutex mutex;
  std::condition_variable condition;
  bool notified = false;
  FileTreeWatcher watcher(std::chrono::milliseconds(500));
  watcher.SetWakeCallback([&]() {
    {
      std::lock_guard lock(mutex);
      notified = true;
    }
    condition.notify_one();
  });
  watcher.SetRoots({root});

  WriteFile(root / "reloadable" / "init.lua", "return 1\n");

  std::unique_lock lock(mutex);
  const bool woke = condition.wait_for(lock, std::chrono::seconds(2), [&]() { return notified; });
  Expect(woke, "native file watcher should notify when nested files change");
  lock.unlock();
  Expect(watcher.Poll(),
         "file watcher wake notifications should correspond to detectable tree changes");
  watcher.SetWakeCallback({});
  watcher.Clear();
}

void TestFileWatcherNativeWakeDoesNotForceZeroDelayPoll() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "plugins";
  std::filesystem::create_directories(root);

  std::mutex mutex;
  std::condition_variable condition;
  bool notified = false;
  FileTreeWatcher watcher(std::chrono::milliseconds(500));
  watcher.SetWakeCallback([&]() {
    {
      std::lock_guard lock(mutex);
      notified = true;
    }
    condition.notify_one();
  });
  watcher.SetRoots({root});

  WriteFile(root / "reloadable" / "init.lua", "return 1\n");

  std::unique_lock lock(mutex);
  const bool woke = condition.wait_for(lock, std::chrono::seconds(2), [&]() { return notified; });
  Expect(woke, "native file watcher should signal a wake for nested changes");
  lock.unlock();

  Expect(!watcher.NextPollDelay().has_value(),
         "native wake-backed watchers should stay blocked instead of arming a zero-delay poll");
  Expect(watcher.Poll(), "polling after the wake should still consume the detected change");
  watcher.SetWakeCallback({});
  watcher.Clear();
}

void TestCopyPathPreservesSymlinksAndDoesNotThrow() {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path base = fs::temp_directory_path(ec) / "microide_copypath_test";
  fs::remove_all(base, ec);
  const fs::path source = base / "src";
  const fs::path outside = base / "outside";
  fs::create_directories(source / "sub", ec);
  fs::create_directories(outside, ec);
  { std::ofstream(source / "file.txt") << "hello"; }
  { std::ofstream(outside / "target.txt") << "external"; }
  fs::create_symlink(outside / "target.txt", source / "link.txt", ec);
  Expect(!ec, "symlink fixture created");

  const fs::path destination = base / "dst";
  const bool ok = microide::platform::CopyPath(source, destination);
  Expect(ok, "CopyPath copies a directory containing a symlink without throwing");
  Expect(fs::exists(destination / "file.txt"), "regular file copied");
  Expect(fs::exists(destination / "sub"), "subdirectory copied");
  Expect(fs::is_symlink(destination / "link.txt"),
         "symlink is copied as a symlink, not dereferenced into a real file");

  fs::remove_all(base, ec);
}

void TestCopyPathPreservesTopLevelFileSymlink() {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path base = fs::temp_directory_path(ec) / "microide_copypath_toplevel_link";
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  const fs::path target = base / "target.txt";
  { std::ofstream(target) << "external"; }
  const fs::path link = base / "link.txt";
  fs::create_symlink(target, link, ec);
  Expect(!ec, "top-level file symlink fixture created");

  const fs::path destination = base / "copied_link.txt";
  const bool ok = microide::platform::CopyPath(link, destination);
  Expect(ok, "CopyPath copies a top-level file symlink");
  Expect(fs::is_symlink(fs::symlink_status(destination)),
         "a top-level file symlink is copied as a symlink, not dereferenced into a real file");
  Expect(fs::read_symlink(destination, ec) == target, "the copied symlink keeps its target");

  fs::remove_all(base, ec);
}

void TestMovePathNoOverwriteRefusesDanglingDestinationSymlink() {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path base = fs::temp_directory_path(ec) / "microide_move_nooverwrite_link";
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  const fs::path source = base / "source.txt";
  { std::ofstream(source) << "payload"; }
  const fs::path destination = base / "dest_link";
  fs::create_symlink(base / "no_such_target", destination, ec);
  Expect(!ec, "dangling destination symlink fixture created");
  Expect(!fs::exists(destination), "the destination symlink target is absent (dangling)");

  const bool moved = microide::platform::MovePathNoOverwrite(source, destination);
  Expect(!moved, "a dangling destination symlink must block a no-overwrite move");
  Expect(fs::is_symlink(fs::symlink_status(destination)),
         "the pre-existing destination link node is left intact");
  Expect(fs::exists(source), "the source is left in place when the move is refused");

  fs::remove_all(base, ec);
}

void TestCopyPathAcceptsBareFilenameDestination() {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path previous_cwd = fs::current_path(ec);
  TemporaryDirectory temp_dir;
  const fs::path source = temp_dir.path() / "source.txt";
  WriteFile(source, "bare filename copy");

  fs::current_path(temp_dir.path(), ec);
  Expect(!ec, "should be able to chdir into the temp dir");
  const bool ok = microide::platform::CopyPath(source, fs::path("copy.txt"));
  const bool copied_exists = fs::exists(temp_dir.path() / "copy.txt", ec);
  const std::string copied = copied_exists ? ReadFile(temp_dir.path() / "copy.txt") : std::string();
  fs::current_path(previous_cwd, ec);

  Expect(ok, "CopyPath should succeed for a bare-filename destination");
  Expect(copied_exists, "the bare-filename copy should exist in the cwd");
  Expect(copied == "bare filename copy", "the bare-filename copy should hold the source bytes");
}

void TestTrashAcceptsDanglingSymlink() {
  namespace fs = std::filesystem;
  TemporaryDirectory temp_dir;
  const fs::path data_home = temp_dir.path() / "xdg_data";
  std::error_code ec;
  fs::create_directories(data_home, ec);
  ScopedEnvVar data_home_env("XDG_DATA_HOME", data_home.string());

  const fs::path link = temp_dir.path() / "broken_link";
  fs::create_symlink(temp_dir.path() / "no_such_target", link, ec);
  Expect(!ec, "dangling symlink fixture should be created");
  Expect(fs::is_symlink(fs::symlink_status(link)), "fixture should be a symlink");
  Expect(!fs::exists(link), "the symlink target should be absent (dangling)");

  const microide::platform::TrashOperationResult result = microide::platform::MovePathToTrashFolder(microide::platform::SystemTrashFolder(), link, link);
  Expect(result.ok, "a dangling symlink should be accepted for trashing, not rejected as absent");
  Expect(!fs::is_symlink(fs::symlink_status(link)),
         "the dangling symlink should be removed from its original location");
}

void TestANewTrashFolderIsThePersonsOwn() {
  TemporaryDirectory temp_dir;
  const ScopedEnvVar scoped_data("XDG_DATA_HOME", (temp_dir.path() / "data").string());
  WriteFile(temp_dir.path() / "secret.txt", "secret\n");
  const mode_t before = ::umask(0);
  const fs::path secret = temp_dir.path() / "secret.txt";
  const bool trashed =
      microide::platform::MovePathToTrashFolder(microide::platform::SystemTrashFolder(), secret, secret).ok;
  ::umask(before);
  Expect(trashed, "the file is trashed");
  for (const char* part : {"", "files", "info"}) {
    const fs::path folder = temp_dir.path() / "data" / "Trash" / part;
    Expect((fs::status(folder).permissions() & fs::perms::mask) == fs::perms::owner_all,
           "a trash folder made for the first deletion is closed to others: " + folder.string());
  }
}

void TestTrashOfAnUncopyableFolderAcrossDevicesFailsOnce() {
  namespace fs = std::filesystem;
  TemporaryDirectory temp_dir;
  std::error_code ec;
  const fs::path shm("/dev/shm");
  struct stat temp_stat {};
  struct stat shm_stat {};
  if (::stat(temp_dir.path().c_str(), &temp_stat) != 0 || ::stat(shm.c_str(), &shm_stat) != 0 ||
      temp_stat.st_dev == shm_stat.st_dev) {
    SkipHere("no second filesystem at /dev/shm");
    return;
  }
  const fs::path data_home = shm / ("microide-trash-test-" + std::to_string(::getpid()));
  const RemovedAtTheEnd remove_data_home{data_home};
  fs::create_directories(data_home, ec);
  Expect(!ec, "the data home on the second filesystem should be created");
  ScopedEnvVar data_home_env("XDG_DATA_HOME", data_home.string());

  const fs::path folder = temp_dir.path() / "folder";
  fs::create_directories(folder / "sub", ec);
  WriteFile(folder / "a.txt", "a");
  WriteFile(folder / "sub" / "b.txt", "b");
  const fs::path unreadable = folder / "unreadable.txt";
  WriteFile(unreadable, "secret");
  fs::permissions(unreadable, fs::perms::none, ec);
  if (std::FILE* probe = std::fopen(unreadable.c_str(), "rb"); probe != nullptr) {
    std::fclose(probe);
    SkipHere("an unreadable file is readable here");
    return;
  }

  const microide::platform::TrashOperationResult result =
      microide::platform::MovePathToTrashFolder(microide::platform::SystemTrashFolder(), folder, folder);
  Expect(!result.ok, "a folder the trash cannot copy is not trashed");
  Expect(result.error_message == "Failed to move the path to trash",
         "the trash fails on its first attempt, not after exhausting its slots: " +
             result.error_message);
  Expect(fs::exists(folder / "a.txt") && fs::exists(folder / "sub" / "b.txt"),
         "the folder stays where it was");
  std::size_t left = 0;
  for (const fs::path& dir : {data_home / "Trash" / "files", data_home / "Trash" / "info"}) {
    for (const fs::directory_entry& entry : fs::directory_iterator(dir, ec)) {
      ++left;
      std::cerr << "left in the trash: " << entry.path() << "\n";
    }
  }
  Expect(left == 0, "a failed trash leaves nothing in the trash");
}

void TestMovePathOfAnUncopyableFolderAcrossDevicesLeavesNoCopy() {
  namespace fs = std::filesystem;
  TemporaryDirectory temp_dir;
  std::error_code ec;
  const fs::path shm("/dev/shm");
  struct stat temp_stat {};
  struct stat shm_stat {};
  if (::stat(temp_dir.path().c_str(), &temp_stat) != 0 || ::stat(shm.c_str(), &shm_stat) != 0 ||
      temp_stat.st_dev == shm_stat.st_dev) {
    SkipHere("no second filesystem at /dev/shm");
    return;
  }
  const fs::path folder = temp_dir.path() / "folder";
  fs::create_directories(folder / "sub", ec);
  WriteFile(folder / "a.txt", "a");
  WriteFile(folder / "sub" / "b.txt", "b");
  const fs::path unreadable = folder / "zz-unreadable.txt";
  WriteFile(unreadable, "secret");
  fs::permissions(unreadable, fs::perms::none, ec);
  if (std::FILE* probe = std::fopen(unreadable.c_str(), "rb"); probe != nullptr) {
    std::fclose(probe);
    SkipHere("an unreadable file is readable here");
    return;
  }
  const fs::path destination = shm / ("microide-move-test-" + std::to_string(::getpid()));
  const RemovedAtTheEnd remove_destination{destination};
  fs::remove_all(destination, ec);
  Expect(!microide::platform::MovePathNoOverwrite(folder, destination),
         "a folder that cannot be copied is not moved");
  const bool left = fs::symlink_status(destination, ec).type() != fs::file_type::not_found;
  Expect(!left, "the failed move leaves no partial copy at the destination");
  Expect(fs::exists(folder / "a.txt"), "the folder stays where it was");
}

void TestAMoveToAnotherDiskThatCannotDeleteTheOriginalLosesNothing() {
  namespace fs = std::filesystem;
  std::error_code ec;
  TemporaryDirectory temp_dir;
  const fs::path shm("/dev/shm");
  struct stat temp_stat {};
  struct stat shm_stat {};
  if (::geteuid() == 0 || ::stat(temp_dir.path().c_str(), &temp_stat) != 0 ||
      ::stat(shm.c_str(), &shm_stat) != 0 || temp_stat.st_dev == shm_stat.st_dev) {
    SkipHere("running as root, or no second filesystem at /dev/shm");
    return;
  }
  const fs::path locked = temp_dir.path() / "locked";
  const fs::path folder = locked / "folder";
  fs::create_directories(folder, ec);
  WriteFile(folder / "a.txt", "a");
  fs::permissions(locked, fs::perms::owner_read | fs::perms::owner_exec, ec);
  const fs::path destination = shm / ("microide-locked-move-test-" + std::to_string(::getpid()));
  const RemovedAtTheEnd remove_destination{destination};
  const bool moved = microide::platform::MovePathNoOverwrite(folder, destination);
  fs::permissions(locked, fs::perms::owner_all, ec);
  Expect(!moved, "a folder whose parent lets nothing go is not moved");
  Expect(fs::exists(folder / "a.txt"), "and its files are still there");
  Expect(!fs::exists(destination), "with no second copy left behind");
}

struct CopySync {
  std::filesystem::path original;
  std::filesystem::path destination;
  bool fails = false;
  bool original_was_there = false;
  bool destination_was_there = true;
};

CopySync* g_copy_sync = nullptr;

int WatchACopySync(const char* site, std::string_view) {
  if (std::string_view(site) != "fs.copy-syncing") {
    return 0;
  }
  CopySync& sync = *g_copy_sync;
  std::error_code ignored;
  sync.original_was_there = std::filesystem::exists(sync.original, ignored);
  sync.destination_was_there = std::filesystem::exists(sync.destination, ignored);
  return sync.fails ? EIO : 0;
}

void TestAMoveToAnotherFilesystemGivesUpTheOriginalOnlyOnceTheCopyIsOnDisk() {
  namespace fs = std::filesystem;
  const TemporaryDirectory here;
  const std::optional<fs::path> elsewhere = DirectoryOnAnotherFilesystem(here.path());
  if (!elsewhere.has_value()) {
    SkipHere("no writable directory on a second filesystem (/dev/shm, XDG_RUNTIME_DIR)");
    return;
  }
  const RemovedAtTheEnd other{*elsewhere / here.path().filename()};
  fs::create_directories(other.path);
  CopySync sync{.original = here.path() / "plan.md", .destination = other.path / "plan.md", .fails = true};
  WriteFile(sync.original, "the plan");
  g_copy_sync = &sync;
  microide::util::SetCrashPointHook(&WatchACopySync);
  const bool moved_unsynced = microide::platform::MovePathNoOverwrite(sync.original, sync.destination);
  const bool nothing_left = fs::is_empty(other.path);
  sync.fails = false;
  const bool moved = microide::platform::MovePathNoOverwrite(sync.original, sync.destination);
  microide::util::SetCrashPointHook(nullptr);
  g_copy_sync = nullptr;
  Expect(!moved_unsynced && nothing_left, "a copy that cannot be put on disk is no move, and is taken away");
  Expect(sync.original_was_there && !sync.destination_was_there,
         "until the copy is on disk the original is there and nothing has its name on the other side");
  Expect(moved && !fs::exists(sync.original) && ReadFile(sync.destination) == "the plan",
         "then it is put under its name whole, and the original goes");
  std::size_t entries = 0;
  for (const auto& entry : fs::directory_iterator(other.path)) {
    entries += entry.exists() ? 1 : 0;
  }
  Expect(entries == 1, "with nothing else left beside it");
}

struct FakeDesktop {
  TemporaryDirectory temp;
  fs::path bin = temp.path() / "bin";
  fs::path release = temp.path() / "release";
  fs::path told = temp.path() / "told";
  ScopedEnvVar path;
  int release_fd = -1;
  int told_fd = -1;

  explicit FakeDesktop(const std::string& script)
      : path("PATH", (temp.path() / "bin").string() + ":" + std::getenv("PATH")) {
    WriteFile(bin / "xdg-open", "#!/bin/sh\ncd \"$(dirname \"$0\")\"\n" + script);
    fs::permissions(bin / "xdg-open", fs::perms::owner_all);
    Expect(::mkfifo(release.c_str(), 0600) == 0 && ::mkfifo(told.c_str(), 0600) == 0, "the fixture's pipes");
    release_fd = ::open(release.c_str(), O_RDWR | O_CLOEXEC);
    told_fd = ::open(told.c_str(), O_RDWR | O_CLOEXEC);
    Expect(release_fd >= 0 && told_fd >= 0, "the fixture's pipes open");
  }
  ~FakeDesktop() {
    ::close(release_fd);
    ::close(told_fd);
  }

  void Release() const { Expect(::write(release_fd, "go\n", 3) == 3, "the program is let go on"); }
  std::string Told() const {
    std::string line;
    pollfd ready{.fd = told_fd, .events = POLLIN, .revents = 0};
    char c = 0;
    while (::poll(&ready, 1, 5000) == 1 && ::read(told_fd, &c, 1) == 1 && c != '\n') {
      line.push_back(c);
    }
    return line;
  }
};

void TestOpeningAFileDoesNotWaitForTheProgramThatShowsIt() {
  FakeDesktop desktop("read go < ../release\necho \"$1\" > ../told\n");
  WriteFile(desktop.temp.path() / "shown.txt", "text\n");
  const microide::platform::HostIntegrationResult opened =
      microide::platform::OpenWithDesktop(desktop.temp.path() / "shown.txt");
  Expect(opened.ok, "an opener that is itself the program counts as opened while it runs: " + opened.error_message);
  if (!opened.ok) {
    return;
  }
  desktop.Release();
  Expect(desktop.Told() == (desktop.temp.path() / "shown.txt").string(), "and it runs on, with the file");
}

void TestAProgramOpenedForTheUserMayWriteToItsErrorStream() {
  FakeDesktop desktop("(read go < ../release; echo warning >&2; echo alive > ../told) &\n");
  WriteFile(desktop.temp.path() / "shown.txt", "text\n");
  Expect(microide::platform::OpenWithDesktop(desktop.temp.path() / "shown.txt").ok, "the file is opened");
  desktop.Release();
  Expect(desktop.Told() == "alive", "a warning on its error stream does not end the program");
}

void TestOpeningWithNoOpenerInstalledFails() {
  TemporaryDirectory empty;
  WriteFile(empty.path() / "shown.txt", "text\n");
  const ScopedEnvVar path("PATH", empty.path().string());
  Expect(!microide::platform::OpenWithDesktop(empty.path() / "shown.txt").ok, "a desktop with no xdg-open says so");
}

void TestOpenUrlRejectsUnsafeSchemesAndOverlongInput() {
  Expect(!microide::platform::OpenUrl("").ok, "an empty URL is refused");
  Expect(!microide::platform::OpenUrl("javascript:alert(1)").ok,
         "a javascript: URL is refused");
  Expect(!microide::platform::OpenUrl("file:///etc/passwd").ok, "a file: URL is refused");
  Expect(!microide::platform::OpenUrl("data:text/html,<script>").ok, "a data: URL is refused");
  Expect(!microide::platform::OpenUrl("customscheme://x").ok, "an unknown scheme is refused");
  Expect(!microide::platform::OpenUrl("no-scheme-here").ok, "a schemeless string is refused");
  const std::string overlong = "https://example.com/" + std::string(9000, 'a');
  Expect(!microide::platform::OpenUrl(overlong).ok, "an over-long URL is refused");
}

void TestDesktopNotificationCommandSanitizesTerminalText() {
  using microide::platform::DesktopNotificationCommand;
  const std::vector<std::string> plain = DesktopNotificationCommand("alpha \xe2\x80\x94 claude", "needs your input");
  Expect(plain.size() >= 3 && plain.front() == "notify-send", "the freedesktop tool posts it");
  Expect(plain[plain.size() - 3] == "--", "options end before the text, so a leading dash is text");
  Expect(plain[plain.size() - 2] == "alpha \xe2\x80\x94 claude" && plain.back() == "needs your input",
         "plain text passes through");

  const std::vector<std::string> hostile =
      DesktopNotificationCommand("-x\x1b[31m\nsecond", "<b>bold</b> & <a href=\"x\">link</a>\x07");
  Expect(hostile[hostile.size() - 2] == "-x [31m second", "control bytes in the summary become spaces: " +
                                                              hostile[hostile.size() - 2]);
  Expect(hostile.back() == "&lt;b&gt;bold&lt;/b&gt; &amp; &lt;a href=\"x\"&gt;link&lt;/a&gt; ",
         "the body's markup is escaped: " + hostile.back());

  const std::vector<std::string> empty = DesktopNotificationCommand(" \n", "");
  Expect(empty.back() == "MicroIDE", "an empty summary falls back to the application's name, with no body");

  std::string wide;
  for (int i = 0; i < 200; ++i) {
    wide += "\xc3\xa9";
  }
  const std::vector<std::string> capped = DesktopNotificationCommand(wide, wide + wide + wide);
  Expect(capped[capped.size() - 2].size() == 160 && capped.back().size() == 480,
         "both are cut to their byte budgets");
  Expect(microide::util::IsValidUtf8(capped[capped.size() - 2]) && microide::util::IsValidUtf8(capped.back()),
         "and never mid-character");
}

void TestTransientFileStoreKeepsFilesApartAndPrivate() {
  namespace fs = std::filesystem;
  using microide::platform::StoreTransientFile;
  TemporaryDirectory temp;
  const fs::path root = temp.path() / "store";
  std::string error;
  const std::optional<fs::path> first = StoreTransientFile(root, "shot.png", "one", &error);
  const std::optional<fs::path> second = StoreTransientFile(root, "shot.png", "two", &error);
  Expect(first.has_value() && second.has_value(), "both are stored: " + error);
  if (!first.has_value() || !second.has_value()) {
    return;
  }
  Expect(*first != *second && first->filename() == "shot.png" && second->filename() == "shot.png",
         "two files of one name keep the name and do not overwrite each other");
  Expect(ReadFile(*first) == "one" && ReadFile(*second) == "two", "each holds its own bytes");
  struct stat info {};
  Expect(::stat(root.c_str(), &info) == 0 && (info.st_mode & 0777) == 0700, "the root is private");
  Expect(::stat(first->c_str(), &info) == 0 && (info.st_mode & 0777) == 0600, "and so is the file");

  std::error_code ec;
  fs::last_write_time(first->parent_path(), fs::file_time_type::clock::now() - std::chrono::hours(25), ec);
  Expect(!ec && StoreTransientFile(root, "new.png", "three", &error).has_value(), "a later store succeeds");
  Expect(!fs::exists(*first) && fs::exists(*second), "the day-old entry is swept, the fresh one kept");

  const fs::path planted = temp.path() / "planted";
  fs::create_directory_symlink(root, planted, ec);
  Expect(!ec && !StoreTransientFile(planted, "x.png", "x", &error).has_value(),
         "a root that is a link is refused");
}

void TestRetireDescriptorAsyncEventuallyCloses() {
  microide::platform::RetireDescriptorAsync(-1);

  int fds[2] = {-1, -1};
  Expect(::pipe(fds) == 0, "test needs a pipe");
  microide::platform::RetireDescriptorAsync(fds[1]);

  pollfd waiter{.fd = fds[0], .events = POLLIN, .revents = 0};
  const int ready = ::poll(&waiter, 1, 5000);
  Expect(ready == 1, "the retired write end should be closed within the timeout");

  char byte = 0;
  Expect(::read(fds[0], &byte, 1) == 0,
         "the read end should see EOF, which happens only once the retired "
         "descriptor is actually closed");
  ::close(fds[0]);
}

}

void RegisterFilesystemTests(std::vector<TestCase>& tests) {
  AddTest(tests, "Platform/RetireDescriptorAsyncEventuallyCloses",
          TestRetireDescriptorAsyncEventuallyCloses);
  AddTest(tests, "Filesystem/OpeningAFileDoesNotWaitForTheProgramThatShowsIt",
          TestOpeningAFileDoesNotWaitForTheProgramThatShowsIt);
  AddTest(tests, "Filesystem/AProgramOpenedForTheUserMayWriteToItsErrorStream",
          TestAProgramOpenedForTheUserMayWriteToItsErrorStream);
  AddTest(tests, "Filesystem/OpeningWithNoOpenerInstalledFails",
          TestOpeningWithNoOpenerInstalledFails);
  AddTest(tests, "Platform/OpenUrlRejectsUnsafeSchemesAndOverlongInput",
          TestOpenUrlRejectsUnsafeSchemesAndOverlongInput);
  AddTest(tests, "Platform/DesktopNotificationCommandSanitizesTerminalText",
          TestDesktopNotificationCommandSanitizesTerminalText);
  AddTest(tests, "Platform/TransientFileStoreKeepsFilesApartAndPrivate",
          TestTransientFileStoreKeepsFilesApartAndPrivate);
  AddTest(tests, "Filesystem/CopyPathAcceptsBareFilenameDestination",
          TestCopyPathAcceptsBareFilenameDestination);
  AddTest(tests, "Trash/ANewTrashFolderIsThePersonsOwn",
          TestANewTrashFolderIsThePersonsOwn);
  AddTest(tests, "Trash/AcceptsDanglingSymlink", TestTrashAcceptsDanglingSymlink);
  AddTest(tests, "Trash/AnUncopyableFolderAcrossDevicesFailsOnce",
          TestTrashOfAnUncopyableFolderAcrossDevicesFailsOnce);
  AddTest(tests, "FsOps/MovePathOfAnUncopyableFolderAcrossDevicesLeavesNoCopy",
          TestMovePathOfAnUncopyableFolderAcrossDevicesLeavesNoCopy);
  AddTest(tests, "Filesystem/CopyPathPreservesSymlinksAndDoesNotThrow",
          TestCopyPathPreservesSymlinksAndDoesNotThrow);
  AddTest(tests, "Filesystem/CopyPathPreservesTopLevelFileSymlink",
          TestCopyPathPreservesTopLevelFileSymlink);
  AddTest(tests, "Filesystem/AMoveToAnotherFilesystemGivesUpTheOriginalOnlyOnceTheCopyIsOnDisk",
          TestAMoveToAnotherFilesystemGivesUpTheOriginalOnlyOnceTheCopyIsOnDisk);
  AddTest(tests, "Filesystem/AMoveToAnotherDiskThatCannotDeleteTheOriginalLosesNothing",
          TestAMoveToAnotherDiskThatCannotDeleteTheOriginalLosesNothing);
  AddTest(tests, "Filesystem/MovePathNoOverwriteRefusesDanglingDestinationSymlink",
          TestMovePathNoOverwriteRefusesDanglingDestinationSymlink);
  AddTest(tests, "Filesystem/ListDirectorySortsAndClassifiesEntries",
          TestFilesystemListDirectorySortsAndClassifiesEntries);
  AddTest(tests, "FileWatcher/DetectsNestedCreatesUpdatesAndDeletes",
          TestFileWatcherDetectsNestedCreatesUpdatesAndDeletes);
  AddTest(tests, "FileWatcher/DetectsCreationOfMissingRoots",
          TestFileWatcherDetectsCreationOfMissingRoots);
  AddTest(tests, "FileWatcher/EntryFilterSkipsIgnoredDirectories",
          TestFileWatcherEntryFilterSkipsIgnoredDirectories);
  AddTest(tests, "Filesystem/CaptureTreeSnapshotRespectsEntryBudget",
          TestCaptureTreeSnapshotRespectsEntryBudget);
  AddTest(tests, "Filesystem/ReadFileMetadataMatchesStdFilesystem",
          TestReadFileMetadataMatchesStdFilesystem);
  AddTest(tests, "FileWatcher/TreeTooLargeSuppressesPolling",
          TestFileWatcherTreeTooLargeSuppressesPolling);
  AddTest(tests, "FileWatcher/SaysWhetherItWatchesNatively", TestFileWatcherSaysWhetherItWatchesNatively);
  AddTest(tests, "FileWatcher/WakeCallbackSignalsNestedChanges",
          TestFileWatcherWakeCallbackSignalsNestedChanges);
  AddTest(tests, "FileWatcher/NativeWakeDoesNotForceZeroDelayPoll",
          TestFileWatcherNativeWakeDoesNotForceZeroDelayPoll);
}

}
