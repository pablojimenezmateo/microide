#include "TestSupport.h"
#include "support/DesktopTrash.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "project/remote/RecentlyDeleted.h"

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
  deleted.ClearLeftovers(RecentlyDeleted::Leftovers::Trash);
  Expect(!std::filesystem::exists(directory) && ReadFile(trash.files / "1") == "one",
         "where deletes go to the trash, so does what an earlier run left");
  WriteFile(directory / "2", "two");
  deleted.ClearLeftovers(RecentlyDeleted::Leftovers::Erase);
  Expect(!std::filesystem::exists(directory) && !std::filesystem::exists(trash.files / "2"),
         "elsewhere it is erased");
}

}

void RegisterRecentlyDeletedTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RecentlyDeleted/OnlyExpiredCopiesAreErased", TestOnlyExpiredCopiesAreErased);
  AddTest(tests, "RecentlyDeleted/LeftoversOfAnEarlierRunAreClearedOrTrashed",
          TestLeftoversOfAnEarlierRunAreClearedOrTrashed);
}

}
