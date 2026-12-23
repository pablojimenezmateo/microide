#include "TestSupport.h"

#include "project/remote/MirrorPullSchedule.h"

#include <string>
#include <vector>

namespace microide::tests {
namespace {

using project::remote::MirrorPullSchedule;
using Item = MirrorPullSchedule::Item;
using End = MirrorPullSchedule::End;

constexpr MirrorPullSchedule::Limits kLimits{.batch_files = 2, .batch_bytes = 100, .large_file_bytes = 1000};

Item Pull(std::string path, std::string_view content, std::uint64_t size = 10) {
  return Item{.path = std::move(path), .size = size, .want = util::HashContent(content)};
}

MirrorPullSchedule::RunPtr Started(MirrorPullSchedule& pulls, std::vector<Item> items,
                                   std::function<void()> on_drained = {}) {
  const MirrorPullSchedule::RunPtr run = pulls.Open(items, std::move(on_drained));
  pulls.Start(*run, std::move(items));
  return run;
}

MirrorPullSchedule::Batch Launch(MirrorPullSchedule& pulls, MirrorPullSchedule::Run& run) {
  MirrorPullSchedule::Batch batch = pulls.Take(run);
  pulls.Launched(run, batch.large);
  return batch;
}

void TestPullsGoInBatchesAndLargeFilesLastAndAlone() {
  MirrorPullSchedule pulls(kLimits);
  const auto run = Started(pulls, {Pull("big", "big", 5000), Pull("a", "a"), Pull("b", "b"), Pull("c", "c", 95),
                                   Pull("d", "d")});
  const auto first = Launch(pulls, *run);
  const auto second = Launch(pulls, *run);
  const auto third = Launch(pulls, *run);
  Expect(first.paths == std::vector<std::string>{"a", "b"}, "a batch ends at its count of files");
  Expect(second.paths == std::vector<std::string>{"c"} && third.paths == std::vector<std::string>{"d"},
         "and at its count of bytes");
  Expect(!pulls.CanTake(*run), "a large file waits until the small ones are here");
  for (const auto* batch : {&first, &second, &third}) {
    Expect(pulls.Release(batch->claims, End::Answered).empty(), "no one waited for them");
    pulls.Arrived(*run);
  }
  Expect(pulls.CanTake(*run) && pulls.NextLarge(*run) != nullptr, "then it is next");
  const auto large = Launch(pulls, *run);
  Expect(large.large && large.paths == std::vector<std::string>{"big"}, "and travels alone");
}

void TestARunWaitsForAPathAnotherRunFetches() {
  MirrorPullSchedule pulls(kLimits);
  int drained = 0;
  const auto first = Started(pulls, {Pull("a", "a")});
  const auto batch = Launch(pulls, *first);
  const auto second = Started(pulls, {Pull("a", "a")}, [&] { ++drained; });
  Expect(!pulls.CanTake(*second) && !pulls.Finish(*second).has_value(),
         "the second run asks for nothing and is not done");
  Expect(pulls.Release(batch.claims, End::Answered) == std::vector{second}, "the answer resumes it");
  auto on_drained = pulls.Finish(*second);
  Expect(on_drained.has_value(), "and it is done");
  (*on_drained)();
  Expect(drained == 1 && !pulls.Finish(*second).has_value(), "once");
  pulls.Arrived(*first);
  Expect(!pulls.idle() && pulls.Finish(*first).has_value() && pulls.idle() && pulls.nothing_underway(),
         "nothing is open when both are done");
}

void TestAFailedFetchIsTakenOverByTheRunThatWaited() {
  MirrorPullSchedule pulls(kLimits);
  const auto first = Started(pulls, {Pull("a", "a")});
  const auto batch = Launch(pulls, *first);
  const auto second = Started(pulls, {Pull("a", "a")});
  const auto third = Started(pulls, {Pull("a", "a")});
  Expect(pulls.Release(batch.claims, End::Failed) == std::vector{second}, "one of the two takes it over");
  const auto again = Launch(pulls, *second);
  Expect(again.paths == std::vector<std::string>{"a"} && !pulls.CanTake(*third), "the other goes on waiting");
  Expect(pulls.Release(again.claims, End::Answered) == std::vector{third}, "until it is here");
}

void TestANewerVersionIsNotWaitedForButFetched() {
  MirrorPullSchedule pulls(kLimits);
  const auto first = Started(pulls, {Pull("a", "old")});
  const auto old = Launch(pulls, *first);
  const auto second = Started(pulls, {Pull("a", "new")});
  Expect(pulls.CanTake(*second), "the version on its way is not the one wanted");
  Expect(pulls.Release(old.claims, End::Answered).empty() && !pulls.nothing_underway(),
         "the older answer does not end the newer claim");
}

}

void RegisterMirrorPullScheduleTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MirrorPullSchedule/PullsGoInBatchesAndLargeFilesLastAndAlone",
          TestPullsGoInBatchesAndLargeFilesLastAndAlone);
  AddTest(tests, "MirrorPullSchedule/ARunWaitsForAPathAnotherRunFetches", TestARunWaitsForAPathAnotherRunFetches);
  AddTest(tests, "MirrorPullSchedule/AFailedFetchIsTakenOverByTheRunThatWaited",
          TestAFailedFetchIsTakenOverByTheRunThatWaited);
  AddTest(tests, "MirrorPullSchedule/ANewerVersionIsNotWaitedForButFetched",
          TestANewerVersionIsNotWaitedForButFetched);
}

}
