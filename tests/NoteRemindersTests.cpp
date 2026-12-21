#include "TestRunner.h"
#include "TestSupport.h"

#include "project/NoteReminders.h"

#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using notes::ParsedWhen;
using notes::ReminderRepeat;
using notes::ReminderSchedule;
using notes::WhenRefusal;

constexpr std::string_view kBerlin = "CET-1CEST,M3.5.0,M10.5.0/3";
constexpr std::int64_t kMinute = 60;
constexpr std::int64_t kHour = 60 * kMinute;

struct TzsetOnExit {
  TzsetOnExit() = default;
  TzsetOnExit(const TzsetOnExit&) = delete;
  TzsetOnExit& operator=(const TzsetOnExit&) = delete;
  ~TzsetOnExit() { tzset(); }
};

class ScopedTimeZone {
 public:
  explicit ScopedTimeZone(std::string_view zone) : env_("TZ", std::string(zone)) { tzset(); }

 private:
  TzsetOnExit tzset_on_exit_;
  ScopedEnvVar env_;
};

std::int64_t Local(int year, int month, int day, int hour, int minute) {
  std::tm tm{};
  tm.tm_year = year - 1900;
  tm.tm_mon = month - 1;
  tm.tm_mday = day;
  tm.tm_hour = hour;
  tm.tm_min = minute;
  tm.tm_isdst = -1;
  return static_cast<std::int64_t>(mktime(&tm));
}

std::int64_t Now() { return Local(2026, 12, 17, 10, 0); }

ReminderRepeat Days(std::uint8_t mask, int hour = 9, int minute = 0) {
  return ReminderRepeat{.weekdays = mask, .minute_of_day = static_cast<std::uint16_t>(hour * 60 + minute)};
}

constexpr std::uint8_t Bit(int weekday) { return static_cast<std::uint8_t>(1U << weekday); }

void ExpectDue(std::string_view text, std::int64_t due) {
  const ParsedWhen parsed = notes::ParseReminderWhen(text, Now());
  Expect(parsed.refusal == WhenRefusal::None && parsed.schedule.due == due && !parsed.schedule.repeat, [&] {
    return "'" + std::string(text) + "' due " + std::to_string(parsed.schedule.due) + " refusal " +
           std::to_string(static_cast<int>(parsed.refusal)) + ", wanted " + std::to_string(due);
  });
}

void ExpectRepeat(std::string_view text, ReminderRepeat repeat, std::int64_t due) {
  const ParsedWhen parsed = notes::ParseReminderWhen(text, Now());
  Expect(parsed.refusal == WhenRefusal::None && parsed.schedule.repeat == repeat && parsed.schedule.due == due,
         [&] {
           return "'" + std::string(text) + "' should repeat on mask " + std::to_string(repeat.weekdays) +
                  " at minute " + std::to_string(repeat.minute_of_day) + " first due " + std::to_string(due) +
                  ", got due " + std::to_string(parsed.schedule.due) + " refusal " +
                  std::to_string(static_cast<int>(parsed.refusal));
         });
}

void ExpectRefusal(std::string_view text, WhenRefusal refusal) {
  const ParsedWhen parsed = notes::ParseReminderWhen(text, Now());
  Expect(parsed.refusal == refusal, [&] {
    return "'" + std::string(text) + "' should be refused as " + std::to_string(static_cast<int>(refusal)) +
           ", got " + std::to_string(static_cast<int>(parsed.refusal));
  });
}

void TestClockTimesAndDays() {
  ScopedTimeZone zone(kBerlin);
  ExpectDue("14:30", Local(2026, 12, 17, 14, 30));
  ExpectDue("8:00", Local(2026, 12, 18, 8, 0));
  ExpectDue("2pm", Local(2026, 12, 17, 14, 0));
  ExpectDue("12am", Local(2026, 12, 18, 0, 0));
  ExpectDue("today 23:59", Local(2026, 12, 17, 23, 59));
  ExpectDue("tomorrow", Local(2026, 12, 18, 9, 0));
  ExpectDue("Tomorrow 9:00", Local(2026, 12, 18, 9, 0));
  ExpectDue("9:00 tomorrow", Local(2026, 12, 18, 9, 0));
  ExpectDue("tomorrow at 7:15", Local(2026, 12, 18, 7, 15));
  ExpectDue("mon 9:00", Local(2026, 12, 21, 9, 0));
  ExpectDue("monday", Local(2026, 12, 21, 9, 0));
  ExpectDue("thu 11:00", Local(2026, 12, 17, 11, 0));
  ExpectDue("thu 9:00", Local(2026, 12, 24, 9, 0));
  ExpectDue("2026-12-24 09:00", Local(2026, 12, 24, 9, 0));
  ExpectDue("2026-12-24", Local(2026, 12, 24, 9, 0));
}

void TestDurations() {
  ScopedTimeZone zone(kBerlin);
  ExpectDue("45m", Now() + 45 * kMinute);
  ExpectDue("2h", Now() + 2 * kHour);
  ExpectDue("1h 30m", Now() + 90 * kMinute);
  ExpectDue("1h30m", Now() + 90 * kMinute);
  ExpectDue("in 2h", Now() + 2 * kHour);
  ExpectDue("3s", Now() + 3);
  ExpectDue("2d", Now() + 48 * kHour);
  ExpectDue("15 min", Now() + 15 * kMinute);
  ExpectDue("15min", Now() + 15 * kMinute);
  ExpectDue("15 minutes", Now() + 15 * kMinute);
  ExpectDue("2 hours", Now() + 2 * kHour);
  ExpectDue("in 90 sec", Now() + 90);
  ExpectDue("3 days", Now() + 72 * kHour);
  ExpectDue("1 hr 30 mins", Now() + 90 * kMinute);
  ExpectDue("1hour30min", Now() + 90 * kMinute);
}

void TestRecurringSchedules() {
  ScopedTimeZone zone(kBerlin);
  ExpectRepeat("every day 9:00", Days(notes::kReminderEveryDay), Local(2026, 12, 18, 9, 0));
  ExpectRepeat("daily", Days(notes::kReminderEveryDay), Local(2026, 12, 18, 9, 0));
  ExpectRepeat("daily 18:00", Days(notes::kReminderEveryDay, 18), Local(2026, 12, 17, 18, 0));
  ExpectRepeat("every weekday 9:00", Days(notes::kReminderWeekdays), Local(2026, 12, 18, 9, 0));
  ExpectRepeat("every weekdays 9:00", Days(notes::kReminderWeekdays), Local(2026, 12, 18, 9, 0));
  ExpectRepeat("weekdays", Days(notes::kReminderWeekdays), Local(2026, 12, 18, 9, 0));
  ExpectRepeat("weekdays 7:30", Days(notes::kReminderWeekdays, 7, 30), Local(2026, 12, 18, 7, 30));
  ExpectRepeat("every mon wed 9:00", Days(Bit(1) | Bit(3)), Local(2026, 12, 21, 9, 0));
  ExpectRepeat("every Mon, Wed 9:00", Days(Bit(1) | Bit(3)), Local(2026, 12, 21, 9, 0));
  ExpectRepeat("every sat and sun", Days(Bit(6) | Bit(0)), Local(2026, 12, 19, 9, 0));
}

void TestRefusals() {
  ScopedTimeZone zone(kBerlin);
  ExpectRefusal("", WhenRefusal::Empty);
  ExpectRefusal("   ", WhenRefusal::Empty);
  ExpectRefusal("soon", WhenRefusal::Unreadable);
  ExpectRefusal("9", WhenRefusal::Unreadable);
  ExpectRefusal("in", WhenRefusal::Unreadable);
  ExpectRefusal("9:00 10:00", WhenRefusal::Unreadable);
  ExpectRefusal("mon tue 9:00", WhenRefusal::Unreadable);
  ExpectRefusal("tomorrow 2h", WhenRefusal::Unreadable);
  ExpectRefusal("every", WhenRefusal::Unreadable);
  ExpectRefusal("every 9:00", WhenRefusal::Unreadable);
  ExpectRefusal("every month", WhenRefusal::Unreadable);
  ExpectRefusal("every 2h", WhenRefusal::Unreadable);
  ExpectRefusal("daily mon", WhenRefusal::Unreadable);
  ExpectRefusal("25:00", WhenRefusal::NoSuchTime);
  ExpectRefusal("9:60", WhenRefusal::NoSuchTime);
  ExpectRefusal("13pm", WhenRefusal::NoSuchTime);
  ExpectRefusal("2026-02-30", WhenRefusal::NoSuchTime);
  ExpectRefusal("2026-13-01 9:00", WhenRefusal::NoSuchTime);
  ExpectRefusal("every day 24:00", WhenRefusal::NoSuchTime);
  ExpectRefusal("today 8:00", WhenRefusal::Past);
  ExpectRefusal("2025-01-01 9:00", WhenRefusal::Past);
  ExpectRefusal("0m", WhenRefusal::Past);
  ExpectRefusal("15", WhenRefusal::Unreadable);
  ExpectRefusal("15 parsecs", WhenRefusal::Unreadable);
  ExpectRefusal("15mon", WhenRefusal::Unreadable);
  ExpectRefusal("min 15", WhenRefusal::Unreadable);
  ExpectRefusal("weekdays mon", WhenRefusal::Unreadable);
  Expect(notes::DescribeWhenRefusal(WhenRefusal::None).empty(), "no refusal has no sentence");
  for (const WhenRefusal refusal :
       {WhenRefusal::Empty, WhenRefusal::Unreadable, WhenRefusal::NoSuchTime, WhenRefusal::Past}) {
    Expect(!notes::DescribeWhenRefusal(refusal).empty(), "every refusal has a sentence");
  }
}

void TestDaylightSavingTransitions() {
  ScopedTimeZone zone(kBerlin);
  const std::int64_t before_spring = Local(2027, 3, 27, 10, 0);
  Expect(notes::ParseReminderWhen("2027-03-28 02:30", before_spring).refusal == WhenRefusal::NoSuchTime,
         "a time the clocks skip does not exist");
  Expect(notes::ParseReminderWhen("2027-03-28 03:30", before_spring).schedule.due == Local(2027, 3, 28, 3, 30),
         "the hour after the skip exists");

  const ReminderRepeat morning = Days(notes::kReminderEveryDay);
  const std::int64_t saturday_morning = Local(2027, 3, 27, 9, 0);
  const std::int64_t sunday_morning = notes::NextReminderOccurrence(morning, saturday_morning);
  Expect(sunday_morning == Local(2027, 3, 28, 9, 0) && sunday_morning - saturday_morning == 23 * kHour,
         "a daily 9:00 stays at 9:00 local over the spring change, 23 hours later");
  const std::int64_t autumn_saturday = Local(2027, 10, 30, 9, 0);
  Expect(notes::NextReminderOccurrence(morning, autumn_saturday) - autumn_saturday == 25 * kHour,
         "and 25 hours later over the autumn change");

  const ReminderRepeat skipped = Days(notes::kReminderEveryDay, 2, 30);
  const std::int64_t on_the_day = notes::NextReminderOccurrence(skipped, before_spring);
  Expect(on_the_day > before_spring && on_the_day < Local(2027, 3, 28, 12, 0),
         "a daily time the clocks skip still fires on that day");
  Expect(notes::NextReminderOccurrence(skipped, on_the_day) == Local(2027, 3, 29, 2, 30),
         "and is back at its time the day after");
}

void TestNextOccurrence() {
  ScopedTimeZone zone(kBerlin);
  const ReminderRepeat daily = Days(notes::kReminderEveryDay);
  Expect(notes::NextReminderOccurrence(daily, Local(2026, 12, 17, 8, 59)) == Local(2026, 12, 17, 9, 0),
         "later today when today's time is still ahead");
  Expect(notes::NextReminderOccurrence(daily, Local(2026, 12, 17, 9, 0)) == Local(2026, 12, 18, 9, 0),
         "strictly after: the occurrence that just fired is not next");
  Expect(notes::NextReminderOccurrence(daily, Local(2026, 12, 20, 10, 0)) == Local(2026, 12, 21, 9, 0),
         "after several missed days the next occurrence is the coming one, not a missed one");
  const ReminderRepeat weekdays = Days(notes::kReminderWeekdays);
  Expect(notes::NextReminderOccurrence(weekdays, Local(2026, 12, 18, 10, 0)) == Local(2026, 12, 21, 9, 0),
         "a weekday schedule skips the weekend");
  const ReminderRepeat thursdays = Days(Bit(4));
  Expect(notes::NextReminderOccurrence(thursdays, Local(2026, 12, 17, 10, 0)) == Local(2026, 12, 24, 9, 0),
         "a single weekday already past today is a week away");
  Expect(notes::NextReminderOccurrence(Days(0), Now()) == 0, "an invalid repeat has no occurrence");
}

void TestValidRepeat() {
  Expect(notes::ValidReminderRepeat(Days(notes::kReminderEveryDay, 23, 59)), "every day at 23:59 is valid");
  Expect(!notes::ValidReminderRepeat(Days(0)), "no weekdays is invalid");
  Expect(!notes::ValidReminderRepeat(ReminderRepeat{.weekdays = 0x80}), "a bit past Saturday is invalid");
  Expect(!notes::ValidReminderRepeat(ReminderRepeat{.weekdays = 1, .minute_of_day = 24 * 60}),
         "a minute past the day is invalid");
}

void ExpectLabel(const std::string& got, std::string_view wanted) {
  Expect(got == wanted, [&] { return "label '" + got + "', wanted '" + std::string(wanted) + "'"; });
}

void TestLabels() {
  ScopedTimeZone zone(kBerlin);
  ExpectLabel(notes::ReminderTimeLabel(Local(2026, 12, 17, 14, 30), Now()), "14:30");
  ExpectLabel(notes::ReminderTimeLabel(Local(2026, 12, 18, 9, 0), Now()), "Fri 09:00");
  ExpectLabel(notes::ReminderTimeLabel(Local(2026, 12, 23, 9, 0), Now()), "Wed 09:00");
  ExpectLabel(notes::ReminderTimeLabel(Local(2026, 12, 24, 9, 0), Now()), "24 Dec 09:00");
  ExpectLabel(notes::ReminderTimeLabel(Local(2027, 1, 5, 9, 0), Now()), "5 Jan 2027 09:00");
  ExpectLabel(notes::ReminderTimeLabel(Local(2026, 12, 16, 9, 0), Now()), "16 Dec 09:00");
  ExpectLabel(notes::ReminderDateLabel(Local(2026, 12, 24, 9, 0), Now()), "Thu 24 Dec, 09:00");
  ExpectLabel(notes::ReminderDateLabel(Local(2027, 1, 5, 9, 0), Now()), "Tue 5 Jan 2027, 09:00");
  ExpectLabel(notes::ReminderRepeatLabel(Days(notes::kReminderEveryDay)), "every day 09:00");
  ExpectLabel(notes::ReminderRepeatLabel(Days(notes::kReminderWeekdays, 8, 5)), "every weekday 08:05");
  ExpectLabel(notes::ReminderRepeatLabel(Days(Bit(0) | Bit(1) | Bit(3))), "every Mon Wed Sun 09:00");
  ExpectLabel(notes::ReminderLabel(ReminderSchedule{.due = Local(2026, 12, 17, 14, 30)}, Now()), "14:30");
  ExpectLabel(notes::ReminderLabel(ReminderSchedule{.due = Local(2026, 12, 18, 9, 0),
                                                    .repeat = Days(notes::kReminderEveryDay)},
                                   Now()),
              "every day 09:00");
  ExpectLabel(notes::ReminderLabel(ReminderSchedule{.due = Local(2026, 12, 18, 9, 15),
                                                    .repeat = Days(notes::kReminderEveryDay)},
                                   Now()),
              "Fri 09:15");
}

void TestFirstNoteLine() {
  Expect(notes::FirstNoteLine("\n\n  # Plan the release  \nbody\n") == "Plan the release",
         "the first non-empty line, trimmed, without heading marks");
  Expect(notes::FirstNoteLine("\xEF\xBB\xBFhello") == "hello", "a byte order mark is not part of the line");
  Expect(notes::FirstNoteLine("\r\n#\n  \nsecond\r\n") == "second", "blank and bare heading lines are skipped");
  Expect(notes::FirstNoteLine("").empty() && notes::FirstNoteLine(" \n\t\n").empty(), "a blank note has no line");
  const std::string long_line(500, 'x');
  Expect(notes::FirstNoteLine(long_line).size() == 200, "a long line is cut to the notification budget");
}

}

void RegisterNoteRemindersTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NoteReminders/ClockTimesAndDays", TestClockTimesAndDays);
  AddTest(tests, "NoteReminders/Durations", TestDurations);
  AddTest(tests, "NoteReminders/RecurringSchedules", TestRecurringSchedules);
  AddTest(tests, "NoteReminders/Refusals", TestRefusals);
  AddTest(tests, "NoteReminders/DaylightSavingTransitions", TestDaylightSavingTransitions);
  AddTest(tests, "NoteReminders/NextOccurrence", TestNextOccurrence);
  AddTest(tests, "NoteReminders/ValidRepeat", TestValidRepeat);
  AddTest(tests, "NoteReminders/Labels", TestLabels);
  AddTest(tests, "NoteReminders/FirstNoteLine", TestFirstNoteLine);
}

}
