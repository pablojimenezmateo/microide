#include "TestSupport.h"

#include "project/remote/HostRemovals.h"

namespace microide::tests {

namespace {

using project::remote::HostRemovals;

void TestAnOlderListingDoesNotBringARemovedPathBack() {
  HostRemovals removals;
  removals.Note("a/b.txt", 7);
  removals.Note("a/b.txt", 5);
  Expect(removals.RemovedAsOf("a/b.txt", 7), "a listing made by the removal is not newer than it");
  Expect(!removals.RemovedAsOf("a/b.txt", 8), "a later listing counts");
  Expect(!removals.RemovedAsOf("a/b.txt.bak", 7), "another name is not removed");
}

void TestARemovedFolderCoversWhatWasInIt() {
  HostRemovals removals;
  removals.Note("a", 3);
  Expect(removals.RemovedAsOf("a/deep/file.txt", 3), "everything below a removed folder is removed");
  Expect(!removals.RemovedAsOf("ab/file.txt", 3), "a folder whose name only starts the same is not");
}

void TestRemovalsOlderThanEveryListingAreForgotten() {
  HostRemovals removals;
  removals.Note("old", 3);
  removals.Note("new", 9);
  removals.ForgetListedBefore(9);
  Expect(!removals.RemovedAsOf("old", 3) && removals.RemovedAsOf("new", 9),
         "only the removals the listing already shows are dropped");
}

}

void RegisterHostRemovalsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "HostRemovals/AnOlderListingDoesNotBringARemovedPathBack",
          TestAnOlderListingDoesNotBringARemovedPathBack);
  AddTest(tests, "HostRemovals/ARemovedFolderCoversWhatWasInIt", TestARemovedFolderCoversWhatWasInIt);
  AddTest(tests, "HostRemovals/RemovalsOlderThanEveryListingAreForgotten",
          TestRemovalsOlderThanEveryListingAreForgotten);
}

}
