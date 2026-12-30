#include "TestSupport.h"

#include "workspace/state/CrashSafetyFlushSchedule.h"

namespace microide::tests {
namespace {

using workspace::CrashSafetyFlushSchedule;
constexpr std::uint64_t kQuiet = CrashSafetyFlushSchedule::kQuietMs;
constexpr std::uint64_t kMax = CrashSafetyFlushSchedule::kMaxWaitMs;

void TestAQuietPauseFlushes() {
  CrashSafetyFlushSchedule schedule;
  Expect(!schedule.armed() && !schedule.DelayMs(0).has_value(), "nothing owed, nothing scheduled");
  schedule.Note(1000);
  Expect(schedule.DelayMs(1000) == kQuiet, "one edit: due a quiet window later");
  Expect(!schedule.Due(1000 + kQuiet - 1) && schedule.Due(1000 + kQuiet), "and not a tick before");
  schedule.Disarm();
  Expect(!schedule.Due(1000 + kQuiet), "flushed, it is owed nothing");
}

void TestSteadyTypingStillFlushesWithinTheMaximumWait() {
  CrashSafetyFlushSchedule schedule;
  std::uint64_t now = 5000;
  schedule.Note(now);
  bool flushed = false;
  for (int key = 0; key < 600 && !flushed; ++key) {
    now += 1000;
    schedule.Note(now);
    flushed = schedule.Due(now);
  }
  Expect(flushed && now - 5000 <= kMax, "steady typing flushes by the maximum wait: " + std::to_string(now - 5000));
  schedule.Disarm();
  schedule.Note(now + 1);
  Expect(schedule.DelayMs(now + 1) == kQuiet, "the next edit starts a fresh window");
}

void TestCleanBuffersOnlyExtendAnArmedSchedule() {
  CrashSafetyFlushSchedule schedule;
  schedule.NoteBuffers(100, false);
  Expect(!schedule.armed(), "a change that leaves nothing unsaved does not arm it");
  schedule.Note(100);
  schedule.NoteBuffers(2000, false);
  Expect(schedule.DelayMs(2000) == kQuiet, "but restarts the quiet window of one that is armed");
}

void TestTheLastUnsavedTextGoingAwayIsOwedOneFlush() {
  CrashSafetyFlushSchedule schedule;
  schedule.NoteBuffers(100, true);
  schedule.Disarm();
  schedule.NoteBuffers(5000, false);
  Expect(schedule.DelayMs(5000) == kQuiet, "what was flushed still holds the text taken back since");
  schedule.Disarm();
  schedule.NoteBuffers(9000, false);
  Expect(!schedule.armed(), "once it is flushed away, clean buffers owe nothing");
}

}

void RegisterCrashSafetyFlushScheduleTests(std::vector<TestCase>& tests) {
  AddTest(tests, "CrashSafetyFlushSchedule/AQuietPauseFlushes", TestAQuietPauseFlushes);
  AddTest(tests, "CrashSafetyFlushSchedule/SteadyTypingStillFlushesWithinTheMaximumWait",
          TestSteadyTypingStillFlushesWithinTheMaximumWait);
  AddTest(tests, "CrashSafetyFlushSchedule/CleanBuffersOnlyExtendAnArmedSchedule",
          TestCleanBuffersOnlyExtendAnArmedSchedule);
  AddTest(tests, "CrashSafetyFlushSchedule/TheLastUnsavedTextGoingAwayIsOwedOneFlush",
          TestTheLastUnsavedTextGoingAwayIsOwedOneFlush);
}

}
