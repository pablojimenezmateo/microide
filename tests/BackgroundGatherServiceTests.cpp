#include "TestSupport.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <string>
#include <vector>

#include "project/BackgroundGatherService.h"
#include "util/TaskExecutor.h"

namespace microide::tests {
namespace {

using microide::project::BackgroundGatherService;

const std::filesystem::path kProjectA = "/projects/a";
const std::filesystem::path kProjectB = "/projects/b";

void TestAGatherAppliesItsResultOnTheThreadThatDrains() {
  BackgroundGatherService gathers;
  int gathered = 0;
  int applied = 0;
  gathers.Begin(kProjectA, [&gathered](const util::CancellationToken&) { gathered = 7; },
                [&applied, &gathered]() { applied = gathered; });
  gathers.WaitForGathersForTesting();
  Expect(applied == 0 && gathers.HasCompletions(), "the result waits for the drain");
  Expect(gathers.DrainCompletions() == 1 && applied == 7, "and lands when drained");
}

void TestACancelledGatherStopsAfterTheStepItIsInAndAppliesNothing() {
  BackgroundGatherService gathers;
  std::promise<void> entered;
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  std::atomic<int> steps{0};
  bool applied = false;
  gathers.Begin(
      kProjectA,
      [&](const util::CancellationToken& cancel) {
        for (int step = 0; step < 4 && !cancel.IsCancellationRequested(); ++step) {
          if (steps.fetch_add(1) == 0) {
            entered.set_value();
            released.wait();
          }
        }
      },
      [&applied]() { applied = true; });
  entered.get_future().wait();
  gathers.Cancel(kProjectA);
  release.set_value();
  gathers.SettleForTesting();
  Expect(steps.load() == 1, "no step starts after the cancel: " + std::to_string(steps.load()));
  Expect(!applied && !gathers.HasCompletions(), "and its result is dropped");
}

void TestAResultPostedBeforeTheCancelIsDroppedAtTheDrain() {
  BackgroundGatherService gathers;
  bool applied = false;
  gathers.Begin(kProjectA, [](const util::CancellationToken&) {}, [&applied]() { applied = true; });
  gathers.WaitForGathersForTesting();
  Expect(gathers.HasCompletions(), "the gather finished and posted its result");
  gathers.Cancel(kProjectA);
  gathers.DrainCompletions();
  Expect(!applied, "a result that was waiting when the project went away applies nothing");
}

void TestCancelReturnsWithoutWaitingForTheGatherInFlight() {
  BackgroundGatherService gathers;
  std::promise<void> entered;
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  gathers.Begin(
      kProjectA,
      [&](const util::CancellationToken&) {
        entered.set_value();
        released.wait();
      },
      []() {});
  entered.get_future().wait();
  const auto started = std::chrono::steady_clock::now();
  gathers.CancelAll();
  const auto took = std::chrono::steady_clock::now() - started;
  release.set_value();
  gathers.SettleForTesting();
  Expect(took < std::chrono::seconds(1), "cancelling does not wait for the git call in flight");
}

void TestCancellingOneProjectLeavesAnothersGatherRunningAndDelivered() {
  BackgroundGatherService gathers;
  std::promise<void> entered;
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  bool applied = false;
  gathers.Begin(
      kProjectA,
      [&](const util::CancellationToken&) {
        entered.set_value();
        released.wait();
      },
      [&applied]() { applied = true; });
  entered.get_future().wait();
  gathers.Cancel(kProjectB);
  release.set_value();
  gathers.SettleForTesting();
  Expect(applied, "closing project B does not touch project A's gather");
}

void TestAGatherBegunAfterACancelStillApplies() {
  BackgroundGatherService gathers;
  gathers.Cancel(kProjectA);
  gathers.CancelAll();
  bool applied = false;
  gathers.Begin(kProjectA, [](const util::CancellationToken&) {}, [&applied]() { applied = true; });
  gathers.SettleForTesting();
  Expect(applied, "the next project's gather is not caught by the last project's cancel");
}

}

void RegisterBackgroundGatherServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "BackgroundGatherService/AGatherAppliesItsResultOnTheThreadThatDrains",
          TestAGatherAppliesItsResultOnTheThreadThatDrains);
  AddTest(tests, "BackgroundGatherService/ACancelledGatherStopsAfterTheStepItIsInAndAppliesNothing",
          TestACancelledGatherStopsAfterTheStepItIsInAndAppliesNothing);
  AddTest(tests, "BackgroundGatherService/AResultPostedBeforeTheCancelIsDroppedAtTheDrain",
          TestAResultPostedBeforeTheCancelIsDroppedAtTheDrain);
  AddTest(tests, "BackgroundGatherService/CancelReturnsWithoutWaitingForTheGatherInFlight",
          TestCancelReturnsWithoutWaitingForTheGatherInFlight);
  AddTest(tests, "BackgroundGatherService/CancellingOneProjectLeavesAnothersGatherRunningAndDelivered",
          TestCancellingOneProjectLeavesAnothersGatherRunningAndDelivered);
  AddTest(tests, "BackgroundGatherService/AGatherBegunAfterACancelStillApplies",
          TestAGatherBegunAfterACancelStillApplies);
}

}
