#include "TestSupport.h"
#include "support/UserGroups.h"

#include "project/remote/TreeFiles.h"
#include "util/DurableFile.h"

#include "util/CrashPoint.h"
#include <cerrno>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using project::remote::Precondition;
using project::remote::FileOpResult;
using util::HashContent;

void TestTreeFilesWriteIsCompareAndSwap() {
  TemporaryDirectory temp;
  const auto root = temp.path();
  FileOpResult created =
      project::remote::WriteTreeFile(root, "src/new.txt", "one", Precondition::NotThere(), std::nullopt);
  Expect(created.ok() && created.current == HashContent("one"), "a create lands: " + created.error);
  Expect(ReadFile(root / "src/new.txt") == "one", "with the bytes");
  Expect((std::filesystem::status(root / "src/new.txt").permissions() & std::filesystem::perms::owner_write) !=
             std::filesystem::perms::none,
         "a new file is writable");

  const FileOpResult again =
      project::remote::WriteTreeFile(root, "src/new.txt", "two", Precondition::NotThere(), std::nullopt);
  Expect(again.status == FileOpResult::Status::Conflict && again.current == HashContent("one"),
         "create over an existing file conflicts");
  Expect(ReadFile(root / "src/new.txt") == "one", "and writes nothing");

  const FileOpResult update = project::remote::WriteTreeFile(
      root, "src/new.txt", "two", Precondition::Of(HashContent("one")), std::nullopt);
  Expect(update.ok() && ReadFile(root / "src/new.txt") == "two", "an update on its base lands");
  const FileOpResult stale = project::remote::WriteTreeFile(
      root, "src/new.txt", "three", Precondition::Of(HashContent("one")), std::nullopt);
  Expect(stale.status == FileOpResult::Status::Conflict && stale.current == HashContent("two") &&
             ReadFile(root / "src/new.txt") == "two",
         "an update on a stale base conflicts and writes nothing");
  const FileOpResult forced =
      project::remote::WriteTreeFile(root, "src/new.txt", "three", Precondition::Anything(), std::nullopt);
  Expect(forced.ok() && ReadFile(root / "src/new.txt") == "three", "Any overwrites");

  Expect(project::remote::WriteTreeFile(root, "run.sh", "#!/bin/sh\n", Precondition::NotThere(), 0755).ok(),
         "an executable is created");
  Expect(project::remote::WriteTreeFile(root, "run.sh", "#!/bin/sh\necho\n",
                                    Precondition::Of(HashContent("#!/bin/sh\n")), std::nullopt)
             .ok(),
         "and updated");
  Expect((std::filesystem::status(root / "run.sh").permissions() & std::filesystem::perms::owner_exec) !=
             std::filesystem::perms::none,
         "an update keeps the exec bit");
}

void TestTreeFilesAnUpdateKeepsTheGroup() {
  const std::optional<gid_t> group = AnotherGroupOfThisUser();
  if (!group.has_value()) {
    return;
  }
  TemporaryDirectory temp;
  const auto root = temp.path();
  WriteFile(root / "shared.txt", "one");
  Expect(::chown((root / "shared.txt").c_str(), static_cast<uid_t>(-1), *group) == 0, "a file of a shared group");
  Expect(project::remote::WriteTreeFile(root, "shared.txt", "two", Precondition::Of(HashContent("one")), 0660).ok(),
         "an update lands");
  const util::FilePermissions kept = util::CaptureFilePermissions(root / "shared.txt");
  Expect(kept.gid == *group && kept.mode == 0660, "and the group keeps the file");
}

void TestTreeFilesARefusedPathIsBlockedAndReplaceTakesALinksPlace() {
  TemporaryDirectory temp;
  const auto root = temp.path() / "root";
  std::filesystem::create_directories(root / "dir");
  std::filesystem::create_symlink("/nonexistent-qa/target", root / "dangling");
  const FileOpResult onto_link =
      project::remote::WriteTreeFile(root, "dangling", "x", Precondition::NotThere(), std::nullopt);
  Expect(onto_link.status == FileOpResult::Status::Error && onto_link.blocked,
         "a write onto a link is refused, and blocked: " + onto_link.error);
  const FileOpResult onto_dir =
      project::remote::WriteTreeFile(root, "dir", "x", Precondition::Replacing(), std::nullopt);
  Expect(onto_dir.status == FileOpResult::Status::Error && onto_dir.blocked &&
             std::filesystem::is_directory(root / "dir"),
         "replace does not take a directory's place: " + onto_dir.error);
  const FileOpResult replaced =
      project::remote::WriteTreeFile(root, "dangling", "mine", Precondition::Replacing(), std::nullopt);
  Expect(replaced.ok() && !std::filesystem::is_symlink(root / "dangling") && ReadFile(root / "dangling") == "mine",
         "replace puts the file where the link was: " + replaced.error);
  if (::geteuid() != 0) {
    WriteFile(root / "locked.txt", "base");
    std::filesystem::permissions(root / "locked.txt", std::filesystem::perms::none);
    const FileOpResult unreadable = project::remote::WriteTreeFile(
        root, "locked.txt", "x", Precondition::Of(util::HashContent("base")), std::nullopt);
    Expect(unreadable.status == FileOpResult::Status::Error && unreadable.blocked,
           "an update of a file the host cannot read is blocked: " + unreadable.error);
    const FileOpResult over_unreadable =
        project::remote::WriteTreeFile(root, "locked.txt", "mine", Precondition::Replacing(), std::nullopt);
    Expect(over_unreadable.ok() && ::access((root / "locked.txt").c_str(), R_OK | W_OK) == 0 &&
               ReadFile(root / "locked.txt") == "mine",
           "replace leaves the file it puts there readable: " + over_unreadable.error);
    std::filesystem::permissions(root / "locked.txt", std::filesystem::perms::owner_all);
  }
}

void TestTreeFilesStayUnderTheRoot() {
  TemporaryDirectory temp;
  const auto root = temp.path() / "root";
  std::filesystem::create_directories(root);
  std::filesystem::create_directories(temp.path() / "outside");
  std::filesystem::create_directory_symlink("../outside", root / "escape");
  const FileOpResult through_link = project::remote::WriteTreeFile(
      root, "escape/planted.txt", "x", Precondition::NotThere(), std::nullopt);
  Expect(through_link.status == FileOpResult::Status::Error &&
             !std::filesystem::exists(temp.path() / "outside/planted.txt"),
         "a parent that is a link is not followed");
  for (const char* path : {"../x", "/etc/x", "a/../../x"}) {
    Expect(project::remote::WriteTreeFile(root, path, "x", Precondition::NotThere(), std::nullopt).status ==
               FileOpResult::Status::Error,
           std::string("an unsafe path is refused: ") + path);
  }
  WriteFile(temp.path() / "outside/target.txt", "secret");
  std::filesystem::create_symlink("../outside/target.txt", root / "link.txt");
  Expect(project::remote::WriteTreeFile(root, "link.txt", "x", Precondition::Anything(), std::nullopt).status ==
             FileOpResult::Status::Error,
         "a link at the path is refused rather than replaced");
  Expect(ReadFile(temp.path() / "outside/target.txt") == "secret", "its target is untouched");
}

void TestTreeFilesRead() {
  TemporaryDirectory temp;
  const auto root = temp.path();
  const std::string content(200 * 1024 + 5, 'q');
  WriteFile(root / "big.bin", content);
  std::string received;
  const FileOpResult read = project::remote::ReadTreeFile(
      root, "big.bin", 1 << 20, [&](std::string_view chunk) { received.append(chunk); });
  Expect(read.ok() && read.current == HashContent(content) && received == content,
         "a read streams the bytes and hashes exactly them");
  std::size_t taken = 0;
  const FileOpResult stopped = project::remote::ReadTreeFile(
      root, "big.bin", 1 << 20, [&](std::string_view chunk) { taken += chunk.size(); }, [&] { return taken > 0; });
  Expect(stopped.status == FileOpResult::Status::Error && taken > 0 && taken < content.size(),
         "a read nobody takes any more ends without reading the rest");
  Expect(project::remote::ReadTreeFile(root, "big.bin", 1024, {}).status == FileOpResult::Status::Error,
         "a file over the limit is refused");
  Expect(project::remote::ReadTreeFile(root, "missing", 1024, {}).status ==
             FileOpResult::Status::Conflict,
         "a missing file reads as a conflict with nothing there");
}

void TestTreeFilesTreeOps() {
  TemporaryDirectory temp;
  const auto root = temp.path();
  WriteFile(root / "a.txt", "a");
  WriteFile(root / "b.txt", "b");
  Expect(project::remote::MakeTreeDirectory(root, "dir/sub").ok() &&
             std::filesystem::is_directory(root / "dir/sub"),
         "mkdir creates parents");
  Expect(project::remote::MakeTreeDirectory(root, "dir/sub").ok(), "mkdir of an existing dir is fine");
  const FileOpResult onto =
      project::remote::RenameTreeEntry(root, "a.txt", "b.txt", Precondition::Of(HashContent("a")));
  Expect(onto.status == FileOpResult::Status::Conflict && onto.current == HashContent("b") &&
             ReadFile(root / "b.txt") == "b",
         "a rename never clobbers its destination");
  Expect(project::remote::RenameTreeEntry(root, "a.txt", "moved/a.txt", Precondition::Of(HashContent("x")))
                 .status == FileOpResult::Status::Conflict,
         "a rename on a stale source conflicts");
  Expect(project::remote::RenameTreeEntry(root, "a.txt", "moved/a.txt", Precondition::Of(HashContent("a")))
                 .ok() &&
             ReadFile(root / "moved/a.txt") == "a" && !std::filesystem::exists(root / "a.txt"),
         "a rename on its base moves the file, creating the destination's parents");
  Expect(project::remote::DeleteTreeEntry(root, "b.txt", Precondition::Of(HashContent("x"))).status ==
                 FileOpResult::Status::Conflict &&
             std::filesystem::exists(root / "b.txt"),
         "a delete on a stale base conflicts");
  Expect(project::remote::DeleteTreeEntry(root, "b.txt", Precondition::Of(HashContent("b"))).ok() &&
             !std::filesystem::exists(root / "b.txt"),
         "a delete on its base removes the file");
  Expect(project::remote::DeleteTreeEntry(root, "dir/sub", Precondition::Anything()).ok() &&
             !std::filesystem::exists(root / "dir/sub"),
         "an empty directory is deleted under Any");
}

int RefuseRenamesThatNeverReplaceAsNfsDoes(const char* site, std::string_view) {
  return std::string_view(site) == "durable.renaming-exclusively" ? EINVAL : 0;
}

void TestAFolderIsRenamedWhereTheFilesystemHasNoExclusiveRename() {
  struct ScopedHook {
    ScopedHook() { util::SetCrashPointHook(&RefuseRenamesThatNeverReplaceAsNfsDoes); }
    ~ScopedHook() { util::SetCrashPointHook(nullptr); }
  } hook;
  TemporaryDirectory temp;
  const auto root = temp.path();
  WriteFile(root / "folder/a.txt", "a");
  WriteFile(root / "taken/b.txt", "b");
  WriteFile(root / "file.txt", "f");
  const FileOpResult renamed =
      project::remote::RenameTreeEntry(root, "folder", "renamed", Precondition::Anything());
  Expect(renamed.ok() && ReadFile(root / "renamed/a.txt") == "a" && !std::filesystem::exists(root / "folder"),
         "a folder of a remote project is renamed: " + renamed.error);
  std::error_code error;
  Expect(util::RenameNoReplace(root / "renamed", root / "again", &error) && ReadFile(root / "again/a.txt") == "a",
         "and so is a folder of notes: " + error.message());
  std::filesystem::create_directories(root / "empty");
  for (const char* occupied : {"taken", "empty", "file.txt"}) {
    Expect(!util::RenameNoReplace(root / "again", root / occupied, &error) && error == std::errc::file_exists,
           std::string("nothing is replaced: ") + occupied);
  }
  Expect(util::RenameNoReplace(root / "file.txt", root / "moved.txt", &error) && ReadFile(root / "moved.txt") == "f",
         "a file is renamed as before");
}

void TestTreeFilesAMissingDirectoryIsNothingThere() {
  TemporaryDirectory temp;
  const auto root = temp.path();
  using Status = FileOpResult::Status;
  const FileOpResult read = project::remote::ReadTreeFile(root, "gone/deeper/a.txt", 1024, {});
  Expect(read.status == Status::Conflict && !read.current.has_value(),
         "a read under a missing directory finds nothing: " + read.error);
  Expect(project::remote::DeleteTreeEntry(root, "gone/a.txt", Precondition::Anything()).ok(),
         "a delete under a missing directory is done already");
  Expect(project::remote::DeleteTreeEntry(root, "gone/a.txt", Precondition::Of(HashContent("a"))).status ==
             Status::Conflict,
         "unless it named bytes, which are not there");
  bool moved = true;
  Expect(project::remote::SetAsideTreeEntry(root, "gone/a.txt", Precondition::Anything(),
                                            root / "aside", &moved)
                 .ok() &&
             !moved,
         "a set-aside under a missing directory moves nothing");
  const FileOpResult rename =
      project::remote::RenameTreeEntry(root, "gone/a.txt", "here/a.txt", Precondition::Anything());
  Expect(rename.status == Status::Conflict && !rename.current.has_value() &&
             !std::filesystem::exists(root / "here"),
         "a rename from a missing directory has nothing to move, and makes no destination");
  const FileOpResult update = project::remote::WriteTreeFile(root, "gone/a.txt", "new",
                                                             Precondition::Of(HashContent("a")), std::nullopt);
  Expect(update.status == Status::Conflict && !update.current.has_value() &&
             !std::filesystem::exists(root / "gone"),
         "an update under a missing directory conflicts and creates no directory");
  Expect(project::remote::WriteTreeFile(root, "made/a.txt", "new", Precondition::NotThere(), std::nullopt).ok() &&
             ReadFile(root / "made/a.txt") == "new",
         "a create still makes its parents");
  WriteFile(root / "file", "x");
  Expect(project::remote::ReadTreeFile(root, "file/a.txt", 1024, {}).status == Status::Error,
         "a file in a parent position is still an error");
}

}

void TestTreeFilesWriteTemporaries() {
  using project::remote::TreeWriteTemporaryIsAbandoned;
  using project::remote::TreeWriteTemporaryOwner;
  Expect(TreeWriteTemporaryOwner(".a.txt.microide-123-4.tmp") == std::optional<std::int64_t>(123), "a temp");
  Expect(TreeWriteTemporaryOwner(".x.y.microide-9-0.tmp") == std::optional<std::int64_t>(9), "dots in the name");
  for (const char* other : {"a.txt", "a.txt.microide-1-0.tmp", ".microide-1-0.tmp", ".a.microide-1a-0.tmp",
                            ".a.microide--0.tmp", ".a.microide-1-.tmp", ".a.microide-1-0.tmpx", ".a.tmp"}) {
    Expect(!TreeWriteTemporaryOwner(other).has_value(), std::string("not a temp: ") + other);
  }
  Expect(!TreeWriteTemporaryIsAbandoned(".a.microide-" + std::to_string(::getpid()) + "-0.tmp"),
         "this process's own is not abandoned");
  Expect(TreeWriteTemporaryIsAbandoned(".a.microide-2147483646-0.tmp"), "a dead writer's is");
  Expect(!TreeWriteTemporaryIsAbandoned("a.txt"), "a file is not a temporary at all");

  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "tree";
  const std::filesystem::path staging = temp.path() / "staging";
  std::filesystem::create_directories(root);
  std::filesystem::create_directories(staging);
  const FileOpResult written = project::remote::WriteTreeFile(
      root, "dir/a.txt", "staged\n", Precondition::NotThere(), std::nullopt, std::nullopt,
      project::remote::Durability::Synced, staging);
  Expect(written.ok() && ReadFile(root / "dir/a.txt") == "staged\n", "the staged write lands: " + written.error);
  Expect(std::filesystem::is_empty(staging), "and leaves nothing in the staging directory");
  Expect(std::filesystem::directory_iterator(root / "dir") != std::filesystem::directory_iterator() &&
             std::next(std::filesystem::directory_iterator(root / "dir")) == std::filesystem::directory_iterator(),
         "nor beside the file");
}

void RegisterTreeFilesTests(std::vector<TestCase>& tests) {
  AddTest(tests, "TreeFiles/AFolderIsRenamedWhereTheFilesystemHasNoExclusiveRename",
          TestAFolderIsRenamedWhereTheFilesystemHasNoExclusiveRename);
  AddTest(tests, "TreeFiles/WriteIsCompareAndSwap", TestTreeFilesWriteIsCompareAndSwap);
  AddTest(tests, "TreeFiles/AnUpdateKeepsTheGroup", TestTreeFilesAnUpdateKeepsTheGroup);
  AddTest(tests, "TreeFiles/ARefusedPathIsBlockedAndReplaceTakesALinksPlace",
          TestTreeFilesARefusedPathIsBlockedAndReplaceTakesALinksPlace);
  AddTest(tests, "TreeFiles/StayUnderTheRoot", TestTreeFilesStayUnderTheRoot);
  AddTest(tests, "TreeFiles/Read", TestTreeFilesRead);
  AddTest(tests, "TreeFiles/WriteTemporaries", TestTreeFilesWriteTemporaries);
  AddTest(tests, "TreeFiles/TreeOps", TestTreeFilesTreeOps);
  AddTest(tests, "TreeFiles/AMissingDirectoryIsNothingThere", TestTreeFilesAMissingDirectoryIsNothingThere);
}

}
