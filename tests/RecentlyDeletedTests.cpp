#include "TestSupport.h"
#include "support/DesktopTrash.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "platform/Trash.h"
#include "project/remote/RecentlyDeleted.h"
#include "util/DurableFile.h"

namespace microide::tests {

namespace {

using project::remote::RecentlyDeleted;

RecentlyDeleted::TimePoint At(int seconds) { return RecentlyDeleted::TimePoint(std::chrono::seconds(seconds)); }

std::filesystem::path KeepOne(RecentlyDeleted& deleted, std::string path, int seconds, bool trashed = false) {
  const std::filesystem::path aside = deleted.NextPlace();
  WriteFile(aside, path);
  deleted.Keep({.path = std::move(path), .aside = aside, .entry = {}, .at = At(seconds), .trashed = trashed});
  return aside;
}

void TestOnlyExpiredCopiesAreErased() {
  const TemporaryDirectory root;
  RecentlyDeleted deleted(root.path() / "deleted");
  const std::filesystem::path old = KeepOne(deleted, "old", 1);
  const std::filesystem::path trashed = KeepOne(deleted, "trashed", 2, true);
  const std::filesystem::path recent = KeepOne(deleted, "recent", 5);
  deleted.ExpireBefore(At(5));
  Expect(!std::filesystem::exists(old) && std::filesystem::exists(recent), "a copy is kept until its time is over");
  Expect(std::filesystem::exists(trashed), "a copy in the trash belongs to the user");
  const std::vector<RecentlyDeleted::Item> taken = deleted.TakeAll();
  Expect(taken.size() == 1 && taken.front().path == "recent" && deleted.size() == 0,
         "taking the copies back empties the list");
}

void TestLeftoversOfAnEarlierRunAreClearedOrTrashed() {
  const DesktopTrash trash;
  const TemporaryDirectory root;
  const std::filesystem::path directory = root.path() / "deleted";
  RecentlyDeleted deleted(directory);
  WriteFile(directory / "1", "one");
  deleted.TrashLeftovers(trash.files.parent_path(), root.path() / "tree");
  Expect(!std::filesystem::exists(directory) && ReadFile(trash.files / "1") == "one",
         "where deletes go to the trash, so does what an earlier run left");
  WriteFile(directory / "2", "two");
  deleted.EraseLeftovers();
  Expect(!std::filesystem::exists(directory) && !std::filesystem::exists(trash.files / "2"),
         "elsewhere it is erased");
}

void TestALeftoverThatCannotBeTrashedIsKept() {
  const TemporaryDirectory root;
  const std::filesystem::path directory = root.path() / "deleted";
  RecentlyDeleted deleted(directory);
  WriteFile(directory / "1", "one");
  WriteFile(root.path() / "not-a-folder", "");
  deleted.TrashLeftovers(root.path() / "not-a-folder", root.path() / "tree");
  Expect(ReadFile(directory / "1") == "one", "what could not be moved to the trash stays where it waited");
  const std::filesystem::path elsewhere = root.path() / "elsewhere";
  WriteFile(elsewhere / "info" / "plan.md.trashinfo", "[Trash Info]\nPath=" + (root.path() / "tree" / "plan.md").string() +
                                                          "\nDeletionDate=2020-01-01T00:00:00\n");
  const std::filesystem::path before = std::filesystem::current_path();
  std::filesystem::current_path(elsewhere);
  deleted.TrashLeftovers({}, root.path() / "tree");
  std::filesystem::current_path(before);
  Expect(ReadFile(directory / "1") == "one" && std::filesystem::exists(elsewhere / "info" / "plan.md.trashinfo"),
         "and with no trash folder at all nothing is moved, and no folder is taken for one");
}

void TestAWaitingCopyOfAFileAlreadyInTheTrashIsDropped() {
  const DesktopTrash trash;
  const TemporaryDirectory root;
  const std::filesystem::path tree = root.path() / "tree";
  const std::filesystem::path folder = trash.files.parent_path();
  const platform::TrashOperationResult place = platform::ReserveTrashPlace(folder, tree / "plan.md");
  Expect(place.ok, "a place in the trash is reserved: " + place.error_message);
  WriteFile(place.resulting_path, "the plan");
  const std::filesystem::path abandoned = trash.files / (".plan.md" + std::string(util::kTemporaryStagingMarker) + "0.7");
  const std::filesystem::path directory = root.path() / "deleted";
  WriteFile(directory / "to-trash" / "plan.md", "the plan");
  WriteFile(util::UniqueTemporaryPath(trash.files / "plan.md"), "the pl");
  WriteFile(abandoned, "the pl");
  Expect(util::TemporaryStagingIsAbandoned(abandoned.filename().native()), "a copy no program is writing any more");
  RecentlyDeleted(directory).TrashLeftovers(folder, tree);
  const std::vector<platform::TrashedPath> items = platform::ListTrashFolder(folder);
  Expect(items.size() == 1 && items.front().deleted_from == tree / "plan.md" && ReadFile(items.front().trashed) == "the plan",
         "a file that reached the trash whole is there once, under its name");
  Expect(!std::filesystem::exists(directory), "and the copy that waited for it is dropped");
  Expect(!std::filesystem::exists(abandoned), "with the part of a copy that a dead program left");
  std::size_t in_trash = 0;
  for (const auto& entry : std::filesystem::directory_iterator(trash.files)) {
    in_trash += entry.is_regular_file() ? 1 : 0;
  }
  Expect(in_trash == 2, "a copy this program may still be writing stays");
}

void TestARecordWhoseFileIsNowhereIsForgottenAtTheStart() {
  const DesktopTrash trash;
  const TemporaryDirectory root;
  const std::filesystem::path tree = root.path() / "tree";
  const std::filesystem::path folder = trash.files.parent_path();
  const auto reserved = [&](const std::filesystem::path& from) {
    const platform::TrashOperationResult place = platform::ReserveTrashPlace(folder, from);
    Expect(place.ok, "a place in the trash is reserved: " + place.error_message);
    return trash.info / (place.resulting_path.filename().string() + ".trashinfo");
  };
  const std::filesystem::path cut_short = reserved(tree / "Work" / "plan.md");
  const std::filesystem::path of_another_folder = reserved(root.path() / "elsewhere" / "letter.md");
  WriteFile(tree / "kept.md", "kept");
  Expect(platform::MovePathToTrashFolder(folder, tree / "kept.md", tree / "kept.md").ok, "a file is trashed");
  const auto now = std::chrono::system_clock::now();
  RecentlyDeleted deleted(root.path() / "deleted");
  deleted.TrashLeftovers(folder, tree, now);
  Expect(std::filesystem::exists(cut_short), "a record just written may be a move that is under way");
  deleted.TrashLeftovers(folder, tree, now + std::chrono::hours(1));
  Expect(!std::filesystem::exists(cut_short), "a record of this tree whose file is nowhere is forgotten");
  Expect(std::filesystem::exists(of_another_folder), "a record of another folder is not ours to judge");
  Expect(platform::ListTrashFolder(folder).size() == 1 && std::filesystem::exists(trash.info / "kept.md.trashinfo"),
         "and a file in the trash keeps its record");
  const platform::TrashOperationResult again = platform::ReserveTrashPlace(folder, tree / "Work" / "plan.md");
  Expect(again.ok && again.resulting_path.filename() == "plan.md", "so the name is free again");
}

}

void RegisterRecentlyDeletedTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RecentlyDeleted/OnlyExpiredCopiesAreErased", TestOnlyExpiredCopiesAreErased);
  AddTest(tests, "RecentlyDeleted/ALeftoverThatCannotBeTrashedIsKept", TestALeftoverThatCannotBeTrashedIsKept);
  AddTest(tests, "RecentlyDeleted/AWaitingCopyOfAFileAlreadyInTheTrashIsDropped",
          TestAWaitingCopyOfAFileAlreadyInTheTrashIsDropped);
  AddTest(tests, "RecentlyDeleted/ARecordWhoseFileIsNowhereIsForgottenAtTheStart",
          TestARecordWhoseFileIsNowhereIsForgottenAtTheStart);
  AddTest(tests, "RecentlyDeleted/LeftoversOfAnEarlierRunAreClearedOrTrashed",
          TestLeftoversOfAnEarlierRunAreClearedOrTrashed);
}

}
