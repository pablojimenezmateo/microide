#include "TestSupport.h"

#include "platform/FsOps.h"
#include "project/FileWriteGate.h"
#include "util/CrashPoint.h"
#include "util/CrashPointControl.h"

#include <optional>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using microide::project::FileWriteGate;
using TreeOp = FileWriteGate::TreeOp;

FileWriteGate::TreeResult Op(TreeOp op) {
  return microide::project::LocalFileWriteGate().ApplyTreeOp(op);
}
FileWriteGate::TreeResult CreateFile(const std::filesystem::path& p) {
  return Op({.kind = TreeOp::Kind::CreateFile, .path = p});
}
FileWriteGate::TreeResult CreateDirectory(const std::filesystem::path& p) {
  return Op({.kind = TreeOp::Kind::CreateDirectory, .path = p});
}
FileWriteGate::TreeResult RenamePath(const std::filesystem::path& from,
                                     const std::filesystem::path& to) {
  return Op({.kind = TreeOp::Kind::Rename, .path = from, .new_path = to});
}
FileWriteGate::TreeResult TrashPath(const std::filesystem::path& p) {
  return Op(project::MoveToTrash(p));
}

void TestTreeOpCopy() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  WriteFile(root / "a.txt", "alpha\n");
  WriteFile(root / "dir" / "inner" / "b.txt", "beta\n");

  const auto copied = Op({.kind = TreeOp::Kind::Copy, .path = root / "a.txt", .new_path = root / "c" / "a copy.txt"});
  Expect(copied.ok, "a file copies, its new parent created: " + copied.error_message);
  Expect(ReadFile(root / "c" / "a copy.txt") == "alpha\n" && ReadFile(root / "a.txt") == "alpha\n",
         "the copy holds the source's bytes and the source stays");
  Expect(copied.resulting_path == root / "c" / "a copy.txt", "the result names the copy");

  const auto folder = Op({.kind = TreeOp::Kind::Copy, .path = root / "dir", .new_path = root / "dir2"});
  Expect(folder.ok && ReadFile(root / "dir2" / "inner" / "b.txt") == "beta\n",
         "a folder copies with everything in it");

  const auto clash = Op({.kind = TreeOp::Kind::Copy, .path = root / "a.txt", .new_path = root / "dir2" / "inner" / "b.txt"});
  Expect(!clash.ok && ReadFile(root / "dir2" / "inner" / "b.txt") == "beta\n",
         "a copy never replaces an existing path");
  const auto into_itself = Op({.kind = TreeOp::Kind::Copy, .path = root / "dir", .new_path = root / "dir" / "inner" / "dir"});
  Expect(!into_itself.ok && !std::filesystem::exists(root / "dir" / "inner" / "dir"),
         "a folder is not copied into itself");
  std::filesystem::create_directories(root / "dir" / "..cache");
  const auto into_dotdot_child =
      Op({.kind = TreeOp::Kind::Copy, .path = root / "dir", .new_path = root / "dir" / "..cache" / "dir"});
  Expect(!into_dotdot_child.ok && !std::filesystem::exists(root / "dir" / "..cache" / "dir") &&
             into_dotdot_child.error_message.find("into itself") != std::string::npos,
         "a folder is refused a copy into a child folder named ..cache: " + into_dotdot_child.error_message);
  const auto beside_dotdot =
      Op({.kind = TreeOp::Kind::Copy, .path = root / "dir" / "inner", .new_path = root / "..beside"});
  Expect(beside_dotdot.ok && ReadFile(root / "..beside" / "b.txt") == "beta\n",
         "and a folder copied to a sibling named ..beside is copied");

  const std::vector<TreeOp> batch = {
      {.kind = TreeOp::Kind::Copy, .path = root / "a.txt", .new_path = root / "rolled.txt"},
      {.kind = TreeOp::Kind::Rename, .path = root / "missing.txt", .new_path = root / "x.txt"},
  };
  const auto failed = microide::project::LocalFileWriteGate().ApplyTreeOps(batch);
  Expect(!failed.ok && !std::filesystem::exists(root / "rolled.txt"), "a failed batch removes the copy it made");
}

void TestFileOperationService() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);

  const auto created_directory = CreateDirectory(root / "nested" / "folder");
  Expect(created_directory.ok, "create directory should succeed");
  Expect(std::filesystem::is_directory(root / "nested" / "folder"),
         "created directory should exist");

  const auto created_file = CreateFile(root / "nested" / "folder" / "draft.txt");
  Expect(created_file.ok, "create file should succeed");
  Expect(std::filesystem::is_regular_file(root / "nested" / "folder" / "draft.txt"),
         "created file should exist");

  const auto renamed_file =
      RenamePath(root / "nested" / "folder" / "draft.txt",
                                       root / "nested" / "folder" / "final.txt");
  Expect(renamed_file.ok, "rename file should succeed");
  Expect(!std::filesystem::exists(root / "nested" / "folder" / "draft.txt"),
         "source file should disappear after rename");
  Expect(std::filesystem::is_regular_file(root / "nested" / "folder" / "final.txt"),
         "destination file should exist after rename");

  const auto renamed_directory =
      RenamePath(root / "nested" / "folder", root / "nested" / "renamed");
  Expect(renamed_directory.ok, "rename directory should succeed");
  Expect(!std::filesystem::exists(root / "nested" / "folder"),
         "source directory should disappear after rename");
  Expect(std::filesystem::is_directory(root / "nested" / "renamed"),
         "destination directory should exist after rename");
  Expect(std::filesystem::is_regular_file(root / "nested" / "renamed" / "final.txt"),
         "renamed directory should keep its contents");

  const auto trash_home = temp_dir.path() / "xdg-data-home";
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", trash_home.string());
  const auto trash_target = root / "trash-me.txt";
  WriteFile(trash_target, "trash me");
  const auto trashed = TrashPath(trash_target);
  Expect(trashed.ok, "trash should succeed on linux");
  Expect(!std::filesystem::exists(trash_target), "source file should disappear after trash");
  Expect(std::filesystem::is_regular_file(trashed.resulting_path),
         "trashed file should be moved into the trash");
  const auto info_path =
      trash_home / "Trash" / "info" / (trashed.resulting_path.filename().string() + ".trashinfo");
  Expect(std::filesystem::is_regular_file(info_path), "trash metadata file should exist");
}

void TestATrashOpGoesToTheFolderItCarries() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);
  const auto asked_from = temp_dir.path() / "asked-from";
  const auto applied_in = temp_dir.path() / "applied-in";
  const auto target = root / "trash-me.txt";
  WriteFile(target, "trash me");

  std::optional<ScopedEnvVar> environment;
  environment.emplace("XDG_DATA_HOME", asked_from.string());
  const TreeOp op = microide::project::MoveToTrash(target);
  environment.reset();
  environment.emplace("XDG_DATA_HOME", applied_in.string());
  const auto trashed = Op(op);
  Expect(trashed.ok, "the op is applied: " + trashed.error_message);
  Expect(std::filesystem::is_regular_file(asked_from / "Trash" / "files" / "trash-me.txt") &&
             !std::filesystem::exists(applied_in / "Trash"),
         "the file is in the trash named when the op was made, whatever the environment says where it is applied");

  WriteFile(target, "again");
  const auto unnamed = Op({.kind = TreeOp::Kind::Trash, .path = target});
  Expect(!unnamed.ok && std::filesystem::exists(target), "an op that names no trash folder moves nothing");
}

void TestCreateDirectoryClassifiesExistingTargets() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);

  const auto again = CreateDirectory(root);
  Expect(!again.ok, "creating an existing directory should fail");
  Expect(again.error_message == "The directory already exists",
         "existing directory is classified distinctly");

  const auto file_target = root / "occupied";
  WriteFile(file_target, "not a directory");
  const auto clash = CreateDirectory(file_target);
  Expect(!clash.ok, "creating a directory over a file should fail");
  Expect(clash.error_message == "A non-directory already exists at that path",
         "file clash is classified distinctly from a real create failure");
  Expect(std::filesystem::is_regular_file(file_target),
         "the pre-existing file must be left untouched");
}

void TestTrashReservationDoesNotOverwriteExistingMetadata() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);

  const auto trash_home = temp_dir.path() / "xdg-data-home";
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", trash_home.string());

  const auto info_dir = trash_home / "Trash" / "info";
  std::filesystem::create_directories(info_dir);
  const auto sentinel_info = info_dir / "trash-me.txt.trashinfo";
  WriteFile(sentinel_info, "SENTINEL");

  const auto trash_target = root / "trash-me.txt";
  WriteFile(trash_target, "trash me");
  const auto trashed = TrashPath(trash_target);

  Expect(trashed.ok, "trash should still succeed by choosing a free slot");
  Expect(!std::filesystem::exists(trash_target), "source file should disappear after trash");
  Expect(trashed.resulting_path.filename().string() == "trash-me 2.txt",
         "reserved slot should suffix past the occupied base name");
  Expect(ReadFile(sentinel_info) == "SENTINEL",
         "the pre-existing .trashinfo must not be overwritten (O_EXCL reservation)");
  const auto new_info = info_dir / "trash-me 2.txt.trashinfo";
  Expect(std::filesystem::is_regular_file(new_info),
         "the newly reserved .trashinfo should exist");
  const std::string new_contents = ReadFile(new_info);
  Expect(new_contents.find("[Trash Info]") != std::string::npos &&
             new_contents.find("trash-me.txt") != std::string::npos,
         "the new metadata should record the trashed source path");
}

void TestTrashFinalMoveRefusesExistingFilesDestination() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);

  const auto trash_home = temp_dir.path() / "xdg-data-home";
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", trash_home.string());

  const auto files_dir = trash_home / "Trash" / "files";
  std::filesystem::create_directories(files_dir);
  const auto sentinel_file = files_dir / "collide.txt";
  WriteFile(sentinel_file, "PRE-EXISTING TRASHED FILE");

  const auto trash_target = root / "collide.txt";
  WriteFile(trash_target, "new content");
  const auto trashed = TrashPath(trash_target);

  Expect(trashed.ok, "trash should succeed by choosing a free files slot");
  Expect(!std::filesystem::exists(trash_target), "source should disappear after trash");
  Expect(ReadFile(sentinel_file) == "PRE-EXISTING TRASHED FILE",
         "the pre-existing trashed file must NOT be overwritten by the final move");
  Expect(trashed.resulting_path.filename().string() == "collide 2.txt",
         "the final move must land on the next free suffix, not clobber the base slot");
  Expect(ReadFile(trashed.resulting_path) == "new content",
         "the newly trashed content lands at the retried slot");
}

void TestTrashRetriesPastADanglingSlot() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);

  const auto trash_home = temp_dir.path() / "xdg-data-home";
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", trash_home.string());

  const auto files_dir = trash_home / "Trash" / "files";
  std::filesystem::create_directories(files_dir);
  const auto dangling_slot = files_dir / "collide.txt";
  std::error_code ec;
  std::filesystem::create_symlink(files_dir / "no_such_target", dangling_slot, ec);
  Expect(!ec, "dangling trash-slot fixture created");
  Expect(!std::filesystem::exists(dangling_slot), "the slot's symlink target is absent");

  const auto trash_target = root / "collide.txt";
  WriteFile(trash_target, "new content");
  const auto trashed = TrashPath(trash_target);

  Expect(trashed.ok, "trash must succeed by retrying past the occupied slot");
  Expect(std::filesystem::symlink_status(dangling_slot).type() !=
             std::filesystem::file_type::not_found,
         "the dangling entry that occupied the slot must be left alone");
  Expect(trashed.resulting_path.filename().string() == "collide 2.txt",
         "the delete must land on the next free suffix");
  Expect(ReadFile(trashed.resulting_path) == "new content",
         "the trashed content lands at the retried slot");
}

}

void TestRenamePathRefusesToOverwriteExistingDestination() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);
  const auto source = root / "src.txt";
  const auto dest = root / "dst.txt";
  WriteFile(source, "SOURCE");
  WriteFile(dest, "DESTINATION");

  const auto result = RenamePath(source, dest);
  Expect(!result.ok, "rename onto an existing destination must fail");
  Expect(result.error_message == "The destination path already exists",
         "the failure is classified as an existing-destination clash");
  Expect(ReadFile(dest) == "DESTINATION", "the existing destination must NOT be overwritten");
  Expect(ReadFile(source) == "SOURCE", "the source must be left intact when the move is refused");
}

void TestMovePathNoOverwriteRefusesExistingDestination() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);
  const auto source = root / "a.txt";
  const auto dest = root / "b.txt";
  WriteFile(source, "A");
  WriteFile(dest, "B");

  Expect(!microide::platform::MovePathNoOverwrite(source, dest),
         "MovePathNoOverwrite must refuse to clobber an existing destination");
  Expect(ReadFile(dest) == "B", "the destination content must be preserved");
  Expect(ReadFile(source) == "A", "the source must remain when the move is refused");

  const auto fresh = root / "c.txt";
  Expect(microide::platform::MovePathNoOverwrite(source, fresh),
         "MovePathNoOverwrite must succeed onto a non-existent destination");
  Expect(!std::filesystem::exists(source), "source is gone after a successful move");
  Expect(ReadFile(fresh) == "A", "the content is at the new path");
}

void TestRenamePathRefusesToMoveAFolderIntoItself() {
  TemporaryDirectory temp_dir;
  const auto folder = temp_dir.path() / "folder";
  std::filesystem::create_directories(folder);
  WriteFile(folder / "a.txt", "A");
  const auto result = RenamePath(folder, folder / "inside");
  Expect(!result.ok && result.error_message == "A folder cannot be moved into itself",
         "the folder is refused by name: " + result.error_message);
  Expect(ReadFile(folder / "a.txt") == "A" && !std::filesystem::exists(folder / "inside"),
         "and stays as it was");
}

void TestRenamePathAcceptsDanglingSymlinkSource() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);
  const auto link = root / "broken_link";
  std::error_code ec;
  std::filesystem::create_symlink(root / "no_such_target", link, ec);
  Expect(!ec, "dangling symlink fixture created");
  Expect(!std::filesystem::exists(link), "the symlink target is absent (dangling)");

  const auto dest = root / "renamed_link";
  const auto result = RenamePath(link, dest);
  Expect(result.ok, "a dangling symlink source must be renameable, not rejected as absent");
  Expect(std::filesystem::is_symlink(std::filesystem::symlink_status(dest)),
         "the renamed node is still a symlink at the new path");
  Expect(!std::filesystem::is_symlink(std::filesystem::symlink_status(link)),
         "the original link node is gone after the rename");
}

void TestFailedMovePathLeavesADanglingDestinationSymlinkAlone() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);
  const auto dangling = root / "link";
  std::error_code ec;
  std::filesystem::create_symlink(root / "no_such_target", dangling, ec);
  Expect(!ec, "dangling symlink fixture created");
  Expect(!std::filesystem::exists(dangling), "the symlink target is absent (dangling)");

  Expect(!microide::platform::MovePathNoOverwrite(root / "does_not_exist", dangling),
         "moving a missing source must fail");
  Expect(std::filesystem::symlink_status(dangling).type() !=
             std::filesystem::file_type::not_found,
         "a failed move must not delete the destination entry it found there");
}

std::size_t CountEntries(const std::filesystem::path& dir) {
  std::size_t count = 0;
  for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator(dir)) {
    ++count;
  }
  return count;
}

void TestATreeBatchIsAllOrNothing() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);
  WriteFile(root / "keep.txt", "KEEP");
  WriteFile(root / "move.txt", "MOVE");
  WriteFile(root / "victim.txt", "VICTIM");
  WriteFile(root / "occupied.txt", "OCCUPIED");

  const std::vector<TreeOp> ops = {
      {.kind = TreeOp::Kind::CreateFile, .path = root / "deep" / "er" / "new.txt"},
      {.kind = TreeOp::Kind::Rename, .path = root / "move.txt", .new_path = root / "moved.txt"},
      {.kind = TreeOp::Kind::Delete, .path = root / "victim.txt"},
      {.kind = TreeOp::Kind::Rename, .path = root / "keep.txt",
       .new_path = root / "occupied.txt"},
  };
  const auto result = microide::project::LocalFileWriteGate().ApplyTreeOps(ops);
  Expect(!result.ok && result.failed_index == 3, "the batch fails at the clashing rename");
  Expect(!std::filesystem::exists(root / "deep"),
         "the created file AND the directory chain created for it are gone");
  Expect(ReadFile(root / "move.txt") == "MOVE" && !std::filesystem::exists(root / "moved.txt"),
         "the rename went back");
  Expect(ReadFile(root / "victim.txt") == "VICTIM", "the deleted file came back intact");
  Expect(ReadFile(root / "occupied.txt") == "OCCUPIED" && ReadFile(root / "keep.txt") == "KEEP",
         "and nothing the failing op touched was clobbered");
  Expect(CountEntries(root) == 4, "with no staging debris left behind");
}

int RefuseLinksAndExchange(const char* site, std::string_view) {
  const std::string_view name(site);
  return name == "tree-op.linking-aside" ? EPERM : name == "tree-op.exchanging" ? EINVAL : 0;
}

template <typename Body>
void WithEachWayToKeepAnOverwrittenFile(Body body) {
  body("");
  util::CrashPointControl::Install();
  std::string arm_error;
  Expect(util::CrashPointControl::Arm("fail=EPERM:tree-op.linking-aside#0", &arm_error),
         "the rule that refuses hard links arms: " + arm_error);
  body(" (hard links refused)");
  Expect(util::CrashPointControl::Read().armed_matches > 0, "the refused mode refused a hard link");
  util::CrashPointControl::Disarm();
  util::SetCrashPointHook(&RefuseLinksAndExchange);
  body(" (hard links and the exchange refused)");
  util::SetCrashPointHook(nullptr);
}

void ExpectAnOverwritingRenameLeavesNoStagingEntry(const std::string& mode) {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root);
  WriteFile(root / "a.txt", "A");
  WriteFile(root / "b.txt", "B");
  const auto result = Op({.kind = TreeOp::Kind::Rename,
                          .path = root / "a.txt",
                          .new_path = root / "b.txt",
                          .overwrite = true});
  Expect(result.ok, "an overwriting rename succeeds" + mode);
  Expect(ReadFile(root / "b.txt") == "A", "the destination holds the source's bytes" + mode);
  Expect(CountEntries(root) == 1 && result.staged_directories.empty(),
         "and the replaced file is gone, not parked under a hidden name" + mode);
}

void TestAnOverwritingRenameLeavesNoStagingEntry() {
  WithEachWayToKeepAnOverwrittenFile(ExpectAnOverwritingRenameLeavesNoStagingEntry);
}

void ExpectAFailedBatchUndoesItsOverwrites(const std::string& mode) {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  WriteFile(root / "a.txt", "A");
  WriteFile(root / "b.txt", "B");
  WriteFile(root / "c.txt", "C");
  WriteFile(root / "from" / "inner.txt", "FROM");
  WriteFile(root / "to" / "inner.txt", "TO");
  WriteFile(root / "to" / "only.txt", "ONLY");
  WriteFile(root / "occupied.txt", "OCCUPIED");
  const std::filesystem::file_time_type written = std::filesystem::last_write_time(root / "b.txt") - std::chrono::hours(1);
  std::filesystem::last_write_time(root / "b.txt", written);
  const std::vector<TreeOp> ops = {
      {.kind = TreeOp::Kind::Rename, .path = root / "a.txt", .new_path = root / "b.txt", .overwrite = true},
      {.kind = TreeOp::Kind::Rename, .path = root / "from", .new_path = root / "to", .overwrite = true},
      {.kind = TreeOp::Kind::CreateFile, .path = root / "c.txt", .overwrite = true},
      {.kind = TreeOp::Kind::Rename, .path = root / "missing.txt", .new_path = root / "occupied.txt"},
  };
  const auto result = microide::project::LocalFileWriteGate().ApplyTreeOps(ops);
  Expect(!result.ok && result.failed_index == 3, "the batch fails at its last op" + mode);
  Expect(ReadFile(root / "a.txt") == "A" && ReadFile(root / "b.txt") == "B", "the overwritten file is back" + mode);
  Expect(std::filesystem::last_write_time(root / "b.txt") == written, "as it was last written" + mode);
  Expect(ReadFile(root / "from" / "inner.txt") == "FROM" && ReadFile(root / "to" / "inner.txt") == "TO" &&
             ReadFile(root / "to" / "only.txt") == "ONLY",
         "the overwritten folder is back" + mode);
  Expect(ReadFile(root / "c.txt") == "C", "the file a create emptied is back" + mode);
  Expect(CountEntries(root) == 6, "with no staging debris left behind" + mode);
}

void TestAFailedBatchUndoesItsOverwrites() { WithEachWayToKeepAnOverwrittenFile(ExpectAFailedBatchUndoesItsOverwrites); }

void TestANonRecursiveDeleteRefusesANonEmptyDirectory() {
  TemporaryDirectory temp_dir;
  const auto root = temp_dir.path() / "workspace";
  std::filesystem::create_directories(root / "full");
  WriteFile(root / "full" / "inside.txt", "INSIDE");
  std::filesystem::create_directories(root / "empty");

  const auto refused = Op({.kind = TreeOp::Kind::Delete, .path = root / "full"});
  Expect(!refused.ok, "a directory with content is not deleted without `recursive`");
  Expect(ReadFile(root / "full" / "inside.txt") == "INSIDE", "and its content is untouched");

  Expect(Op({.kind = TreeOp::Kind::Delete, .path = root / "empty"}).ok,
         "an empty directory is");
  Expect(!std::filesystem::exists(root / "empty"), "and is gone");

  const auto recursive =
      Op({.kind = TreeOp::Kind::Delete, .path = root / "full", .recursive = true});
  Expect(recursive.ok && !std::filesystem::exists(root / "full"),
         "a recursive delete takes the tree");
  Expect(recursive.staged_directories.size() == 1,
         "handing the staged tree back for the caller to remove off-thread");
  microide::project::LocalFileWriteGate().DisposeStaged(recursive.staged_directories);
  Expect(CountEntries(root) == 0, "which disposing removes");
}

void RegisterFileTreeOpsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "Project/FileTreeOps", TestFileOperationService);
  AddTest(tests, "Project/TreeOpCopy", TestTreeOpCopy);
  AddTest(tests, "Project/ATreeBatchIsAllOrNothing", TestATreeBatchIsAllOrNothing);
  AddTest(tests, "Project/AFailedBatchUndoesItsOverwrites", TestAFailedBatchUndoesItsOverwrites);
  AddTest(tests, "Project/AnOverwritingRenameLeavesNoStagingEntry",
          TestAnOverwritingRenameLeavesNoStagingEntry);
  AddTest(tests, "Project/ANonRecursiveDeleteRefusesANonEmptyDirectory",
          TestANonRecursiveDeleteRefusesANonEmptyDirectory);
  AddTest(tests, "Project/RenamePathRefusesToOverwriteExistingDestination",
          TestRenamePathRefusesToOverwriteExistingDestination);
  AddTest(tests, "Project/RenamePathRefusesToMoveAFolderIntoItself", TestRenamePathRefusesToMoveAFolderIntoItself);
  AddTest(tests, "Project/MovePathNoOverwriteRefusesExistingDestination",
          TestMovePathNoOverwriteRefusesExistingDestination);
  AddTest(tests, "Project/CreateDirectoryClassifiesExistingTargets",
          TestCreateDirectoryClassifiesExistingTargets);
  AddTest(tests, "Project/RenamePathAcceptsDanglingSymlinkSource",
          TestRenamePathAcceptsDanglingSymlinkSource);
  AddTest(tests, "Project/FailedMovePathLeavesADanglingDestinationSymlinkAlone",
          TestFailedMovePathLeavesADanglingDestinationSymlinkAlone);
  AddTest(tests, "Project/TrashReservationDoesNotOverwriteExistingMetadata",
          TestTrashReservationDoesNotOverwriteExistingMetadata);
  AddTest(tests, "Project/TrashFinalMoveRefusesExistingFilesDestination",
          TestTrashFinalMoveRefusesExistingFilesDestination);
  AddTest(tests, "Project/TrashRetriesPastADanglingSlot", TestTrashRetriesPastADanglingSlot);
  AddTest(tests, "Project/ATrashOpGoesToTheFolderItCarries", TestATrashOpGoesToTheFolderItCarries);
}

}
