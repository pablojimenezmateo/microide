#include "TestRunner.h"
#include "TestSupport.h"

#include "platform/WallClockAlarm.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

using platform::WallClockAlarm;

std::int64_t WallNow() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void TestNeverArmedStartsNothing() {
  std::atomic<int> fired{0};
  WallClockAlarm alarm([&] { ++fired; });
  Expect(alarm.Arm(std::nullopt), "disarming an alarm that never ran succeeds");
  Expect(!alarm.Started(), "an alarm never armed with a time has no thread and no descriptors");
}

void TestAPastDueFiresAtOnce() {
  std::atomic<int> fired{0};
  WallClockAlarm alarm([&] { ++fired; });
  Expect(alarm.Arm(WallNow() - 3600), "arming starts the alarm");
  Expect(alarm.Started(), "the first armed time starts the thread");
  Expect(WaitUntil([&] { return fired.load() == 1; }), "a due time already past fires at once");
  Expect(alarm.Arm(WallNow() - 3600), "arming again succeeds");
  Expect(WaitUntil([&] { return fired.load() >= 2; }), "and fires again");
  Expect(fired.load() == 2, "a one-shot alarm fires once for each time it is armed");
}

void TestANearDueFires() {
  std::atomic<int> fired{0};
  WallClockAlarm alarm([&] { ++fired; });
  Expect(alarm.Arm(WallNow() + 1), "arming a near time succeeds");
  Expect(WaitUntil([&] { return fired.load() == 1; }, std::chrono::seconds(4)), "a near due time fires");
}

void TestRearmReplacesTheDueTime() {
  std::atomic<int> fired{0};
  WallClockAlarm alarm([&] { ++fired; });
  Expect(alarm.Arm(WallNow() + 3600), "arming far ahead succeeds");
  Expect(alarm.Arm(WallNow() - 1), "re-arming to the past succeeds");
  Expect(WaitUntil([&] { return fired.load() == 1; }), "the re-armed time replaces the far one");
  Expect(alarm.Arm(WallNow() - 1), "arming again after it fired succeeds");
  Expect(WaitUntil([&] { return fired.load() == 2; }), "the alarm fires again after re-arming");
}

void TestDisarmStopsAPendingTime() {
  std::atomic<int> fired{0};
  std::atomic<int> later_fired{0};
  WallClockAlarm alarm([&] { ++fired; });
  WallClockAlarm later([&] { ++later_fired; });
  const std::int64_t due = WallNow() + 1;
  Expect(alarm.Arm(due), "arming succeeds");
  Expect(alarm.Arm(std::nullopt), "disarming succeeds");
  Expect(later.Arm(due + 1), "another alarm is armed for a later time");
  Expect(WaitUntil([&] { return later_fired.load() == 1; }, std::chrono::seconds(20)), "the later alarm fires");
  Expect(fired.load() == 0, "a disarmed alarm does not fire at its old time");
}

void TestDestructionStopsAnArmedAlarm() {
  std::atomic<int> fired{0};
  const auto started = std::chrono::steady_clock::now();
  {
    WallClockAlarm alarm([&] { ++fired; });
    Expect(alarm.Arm(WallNow() + 3600), "arming far ahead succeeds");
  }
  Expect(std::chrono::steady_clock::now() - started < std::chrono::seconds(2) && fired.load() == 0,
         "destroying an armed alarm stops its thread promptly without firing");
}

}

void RegisterWallClockAlarmTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WallClockAlarm/NeverArmedStartsNothing", TestNeverArmedStartsNothing);
  AddTest(tests, "WallClockAlarm/APastDueFiresAtOnce", TestAPastDueFiresAtOnce);
  AddTest(tests, "WallClockAlarm/ANearDueFires", TestANearDueFires);
  AddTest(tests, "WallClockAlarm/RearmReplacesTheDueTime", TestRearmReplacesTheDueTime);
  AddTest(tests, "WallClockAlarm/DisarmStopsAPendingTime", TestDisarmStopsAPendingTime);
  AddTest(tests, "WallClockAlarm/DestructionStopsAnArmedAlarm", TestDestructionStopsAnArmedAlarm);
}

}
