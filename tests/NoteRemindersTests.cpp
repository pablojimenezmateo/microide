#include "TestRunner.h"
#include "TestSupport.h"

#include "persistence/PersistedRecord.h"
#include "project/FileWriteGate.h"
#include "project/NoteReminderFiles.h"
#include "project/NoteReminders.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <latch>
#include <optional>
#include <ctime>
#include <string>
#include <string_view>
#include <thread>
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
  ExpectLabel(notes::LocalTimeLabel(Local(2026, 12, 17, 14, 30), Now()), "14:30");
  ExpectLabel(notes::LocalTimeLabel(Local(2026, 12, 18, 9, 0), Now()), "Fri 09:00");
  ExpectLabel(notes::LocalTimeLabel(Local(2026, 12, 23, 9, 0), Now()), "Wed 09:00");
  ExpectLabel(notes::LocalTimeLabel(Local(2026, 12, 24, 9, 0), Now()), "24 Dec 09:00");
  ExpectLabel(notes::LocalTimeLabel(Local(2027, 1, 5, 9, 0), Now()), "5 Jan 2027 09:00");
  ExpectLabel(notes::LocalTimeLabel(Local(2026, 12, 16, 9, 0), Now()), "16 Dec 09:00");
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

notes::ReminderRecord Pending(std::int64_t changed) {
  return notes::ReminderRecord{.due = 1'900'000'000, .repeat = ReminderRepeat{}, .unseen = false, .changed = changed};
}

struct ReminderField {
  std::uint16_t tag = 0;
  std::int64_t value = 0;
};

std::string ReminderFileOf(const std::vector<ReminderField>& fields) {
  std::vector<std::byte> body;
  for (const ReminderField& field : fields) {
    Expect(persistence::AppendTaggedRecordWith(field.tag, &body,
                                               [&] {
                                                 persistence::PrimitiveWriter writer(&body);
                                                 return field.tag == 1 ? writer.WriteU32(1) : writer.WriteI64(field.value);
                                               }),
           "the field is written");
  }
  std::vector<std::byte> file;
  Expect(persistence::BuildPersistedRecordFile(body, 0, &file), "the file is framed");
  return std::string(reinterpret_cast<const char*>(file.data()), file.size());
}

void TestAReminderFileNeedsItsDueAndChangeTimes() {
  constexpr ReminderField kSchema{.tag = 1};
  constexpr ReminderField kDue{.tag = 2, .value = 1'900'000'000};
  constexpr ReminderField kChanged{.tag = 5, .value = 1'800'000'000};
  const std::optional<notes::ReminderRecord> whole = notes::DecodeReminderFile(ReminderFileOf({kSchema, kDue, kChanged}));
  Expect(whole.has_value() && whole->due == kDue.value && whole->changed == kChanged.value,
         "a file with its schema, due time and change time is a reminder");
  Expect(!notes::DecodeReminderFile(ReminderFileOf({kSchema, kChanged})).has_value(),
         "a file without its due time is no reminder");
  Expect(!notes::DecodeReminderFile(ReminderFileOf({kSchema, kDue})).has_value(),
         "a file without its change time is no reminder, so no later change can lose to it by default");
  Expect(notes::DecodeReminderFile(ReminderFileOf({kSchema, kDue, ReminderField{.tag = 40, .value = 7}, kChanged})) == whole,
         "a field a later version adds is skipped");
}

void TestAReminderFileRoundTripsAndRefusesDamage() {
  const notes::ReminderRecord rung{.due = 0, .repeat = std::nullopt, .unseen = true, .changed = 1'800'000'000};
  for (const notes::ReminderRecord& record : {Pending(1'800'000'100), rung}) {
    const std::string bytes = notes::EncodeReminderFile(record);
    Expect(!bytes.empty() && notes::DecodeReminderFile(bytes) == record, "a reminder file reads back as written");
    for (std::size_t cut = 0; cut < bytes.size(); ++cut) {
      Expect(!notes::DecodeReminderFile(std::string_view(bytes).substr(0, cut)).has_value(),
             "a truncated file is no reminder: " + std::to_string(cut));
    }
    std::string flipped = bytes;
    flipped.back() = static_cast<char>(flipped.back() ^ 0x40);
    Expect(!notes::DecodeReminderFile(flipped).has_value(), "a changed byte fails the checksum");
  }
  Expect(notes::EncodeReminderFile(rung) == notes::EncodeReminderFile(rung),
         "two machines that ring one reminder write the same bytes");
  const auto refused = [](notes::ReminderRecord record) {
    return !notes::DecodeReminderFile(notes::EncodeReminderFile(record)).has_value();
  };
  Expect(refused({.due = -5, .unseen = true}) && refused({.due = 0, .unseen = false}) &&
             refused({.due = 1'900'000'000, .repeat = ReminderRepeat{.weekdays = 0}}) &&
             refused({.due = 0, .repeat = ReminderRepeat{}, .unseen = true}) &&
             refused({.due = 1'900'000'000, .changed = -1}),
         "a negative due time, a spent one-shot that is not unseen, an invalid repeat and a negative change time are "
         "no reminder");
  Expect(!notes::DecodeReminderFile(std::string(notes::kMaxReminderFileBytes + 1, 'x')).has_value(),
         "an oversized file is no reminder");
}

void TestReminderPathsNameANoteInsideTheNotes() {
  Expect(notes::ReminderFilePath("General/ideas.md") == ".reminders/General/ideas.md" &&
             notes::ReminderNoteOf(".reminders/General/ideas.md") == "General/ideas.md" &&
             notes::ReminderNoteOf(".reminders/plan.md") == "plan.md",
         "a reminder file sits under .reminders at its note's path");
  for (const std::string_view refused :
       {".reminders/../plan.md", ".reminders/General/../../x.md", ".reminders/.sync/x.md", ".reminders/General/a.txt",
        ".reminders/", ".reminders", "General/ideas.md", ".remindersX/plan.md", ".reminders//plan.md",
        ".reminders/General/.hidden.md"}) {
    Expect(!notes::ReminderNoteOf(refused).has_value(), "not a reminder file: " + std::string(refused));
  }
}

void TestReminderFilesAreReadOneByOne() {
  TemporaryDirectory root;
  const std::filesystem::path notes_root = root.path();
  project::FileWriteGate& gate = project::LocalFileWriteGate();
  WriteFile(notes_root / "General" / "ideas.md", "ideas\n");
  WriteFile(notes_root / "General" / "todo.md", "todo\n");
  Expect(notes::StoreReminderFile(gate, notes_root, "General/ideas.md", Pending(1)) &&
             notes::StoreReminderFile(gate, notes_root, "General/todo.md", Pending(2)) &&
             notes::StoreReminderFile(gate, notes_root, "General/gone.md", Pending(3)),
         "three reminder files are written");
  const std::filesystem::path todo = notes_root / notes::ReminderFilePath("General/todo.md");
  const std::string whole = ReadFile(todo);
  WriteFile(todo, whole.substr(0, whole.size() - 3));
  WriteFile(notes_root / ".reminders" / ".sync" / "x.md", notes::EncodeReminderFile(Pending(4)));
  WriteFile(notes_root / ".reminders" / "General" / "notes.txt", notes::EncodeReminderFile(Pending(5)));
  std::filesystem::create_symlink(notes_root / notes::ReminderFilePath("General/ideas.md"),
                                  notes_root / ".reminders" / "General" / "link.md");
  WriteFile(notes_root / "General" / "link.md", "link\n");
  const notes::ReminderFolder folder = notes::ReadReminderFolder(notes_root);
  Expect(folder.reminders.size() == 1 && folder.reminders[0].note == "General/ideas.md" &&
             folder.reminders[0].record == Pending(1),
         "ideas is restored; the truncated todo, a hidden folder, a file that is not a note's and a link are not");
  Expect(folder.orphans == std::vector<std::string>{"General/gone.md"}, "the reminder of a deleted note is named");
  Expect(notes::StoreReminderFile(gate, notes_root, "General/gone.md", std::nullopt) &&
             !std::filesystem::exists(notes_root / notes::ReminderFilePath("General/gone.md")) &&
             notes::StoreReminderFile(gate, notes_root, "General/gone.md", std::nullopt),
         "removing a reminder file deletes it, and removing it again is no failure");
  Expect(!notes::StoreReminderFile(gate, notes_root, "../escape.md", Pending(6)) &&
             !std::filesystem::exists(notes_root.parent_path() / "escape.md"),
         "a reminder is never written outside the notes folder");
}

void TestAtMost256ReminderFilesAreRead() {
  TemporaryDirectory root;
  for (int i = 0; i < 300; ++i) {
    const std::string note = "n" + std::to_string(i) + ".md";
    WriteFile(root.path() / note, "x\n");
    WriteFile(root.path() / notes::ReminderFilePath(note), notes::EncodeReminderFile(Pending(i)));
  }
  const notes::ReminderFolder folder = notes::ReadReminderFolder(root.path());
  Expect(folder.reminders.size() == notes::kMaxReminderFiles, "at most 256 reminder files are read");
}

void TestOneClaimOfADueReminderWins() {
  TemporaryDirectory root;
  const std::filesystem::path notes_root = root.path();
  project::FileWriteGate& gate = project::LocalFileWriteGate();
  WriteFile(notes_root / "plan.md", "plan\n");
  const notes::ReminderRecord due{.due = 100, .repeat = std::nullopt, .unseen = false, .changed = 50};
  const notes::ReminderRecord rung = notes::RungReminder(due, 150);
  Expect(rung.unseen && rung.due == 0 && rung.changed == due.due, "a rung one-time reminder is unseen and no longer due");
  Expect(notes::ClaimReminderRings(gate, notes_root, {}).empty() &&
             !std::filesystem::exists(notes_root / ".sync" / "reminders.lock"),
         "nothing to claim takes no lock");
  Expect(notes::StoreReminderFile(gate, notes_root, "plan.md", due), "the reminder is on disk");
  const std::vector<notes::ReminderRingClaim> claim = {{.note = "plan.md", .expected = due, .rung = rung}};
  const std::filesystem::path file = notes_root / notes::ReminderFilePath("plan.md");

  const std::vector<notes::ReminderRingOutcome> first = notes::ClaimReminderRings(gate, notes_root, claim);
  Expect(first.size() == 1 && first[0].won && first[0].on_disk == rung && notes::ReadReminderFile(file) == rung,
         "the first claim wins and the rung reminder is what the file holds");
  const std::vector<notes::ReminderRingOutcome> second = notes::ClaimReminderRings(gate, notes_root, claim);
  Expect(second.size() == 1 && !second[0].won && second[0].on_disk == rung,
         "a second claim of the same ring loses and is told what the file holds");

  Expect(notes::StoreReminderFile(gate, notes_root, "plan.md", std::nullopt), "the reminder is removed");
  const std::vector<notes::ReminderRingOutcome> gone = notes::ClaimReminderRings(gate, notes_root, claim);
  Expect(gone.size() == 1 && !gone[0].won && !gone[0].on_disk.has_value() && !std::filesystem::exists(file),
         "a claim of a reminder removed meanwhile loses and writes nothing");
}

void TestClaimsRacingFromManyThreadsRingOnce() {
  TemporaryDirectory root;
  const std::filesystem::path notes_root = root.path();
  project::FileWriteGate& gate = project::LocalFileWriteGate();
  WriteFile(notes_root / "plan.md", "plan\n");
  const notes::ReminderRecord due{.due = 100, .repeat = std::nullopt, .unseen = false, .changed = 50};
  constexpr int kWindows = 8;
  for (int round = 0; round < 20; ++round) {
    Expect(notes::StoreReminderFile(gate, notes_root, "plan.md", due), "the reminder is due again");
    std::latch start(1);
    std::atomic<int> won{0};
    {
      std::vector<std::jthread> windows;
      for (int window = 0; window < kWindows; ++window) {
        windows.emplace_back([&] {
          const std::vector<notes::ReminderRingClaim> claim = {
              {.note = "plan.md", .expected = due, .rung = notes::RungReminder(due, 150)}};
          start.wait();
          for (const notes::ReminderRingOutcome& outcome : notes::ClaimReminderRings(gate, notes_root, claim)) {
            won.fetch_add(outcome.won ? 1 : 0);
          }
        });
      }
      start.count_down();
    }
    Expect(won.load() == 1, "of " + std::to_string(kWindows) + " claims at once exactly one wins, not " +
                                std::to_string(won.load()));
  }
}

void TestWhatAReminderBecomesWhenItIsChanged() {
  const ReminderRepeat daily;
  const notes::ReminderRecord pending{.due = 500, .repeat = daily, .unseen = false, .changed = 50};
  const notes::ReminderRecord rung{.due = 500, .repeat = daily, .unseen = true, .changed = 100};
  const notes::ReminderRecord spent{.due = 0, .repeat = std::nullopt, .unseen = true, .changed = 100};
  Expect(notes::NewReminder({.due = 500, .repeat = daily}, 50) == pending, "a new reminder is pending from now on");
  Expect(!notes::RemovedReminder(pending, 200).has_value(), "a removed reminder is gone");
  Expect(notes::RemovedReminder(rung, 200) ==
             notes::ReminderRecord{.due = 0, .repeat = std::nullopt, .unseen = true, .changed = 200},
         "one that rang stays unseen until it is seen");
  Expect(notes::SnoozedReminder(rung, 200) ==
             notes::ReminderRecord{
                 .due = 200 + notes::kReminderSnoozeSeconds, .repeat = daily, .unseen = false, .changed = 200},
         "a snooze delays the occurrence that rang and keeps the schedule");
  Expect(notes::SeenReminder(rung, 200) ==
             notes::ReminderRecord{.due = 500, .repeat = daily, .unseen = false, .changed = 200},
         "a repeating reminder that was seen is pending again");
  Expect(!notes::SeenReminder(spent, 200).has_value(), "a spent one is forgotten");
}

void TestThePreviewAndTheRingSayWhen() {
  ScopedTimeZone zone(kBerlin);
  ExpectLabel(notes::ReminderPreview("plan", "2026-12-24 9:00", Now()), "Reminds about plan on Thu 24 Dec, 09:00.");
  ExpectLabel(notes::ReminderPreview("plan", "every weekday 9:00", Now()),
              "Reminds about plan every weekday 09:00, next on Fri 18 Dec, 09:00.");
  ExpectLabel(notes::ReminderPreview("plan", "soonish", Now()),
              "When should plan remind you? For example " + std::string(notes::kReminderWhenExamples) + ".");
  Expect(!notes::RingsLate(Now(), Now() + 59) && notes::RingsLate(Now(), Now() + 60), "late begins a minute after");
  ExpectLabel(notes::RingSummary("plan", Now(), Now(), false), "Reminder: plan");
  ExpectLabel(notes::RingSummary("plan", Now(), Now() + kHour, true), "Reminder: plan, was due Thu 17 Dec, 10:00");
}

void TestAReminderFileIsWrittenOnlyWhenItChanges() {
  TemporaryDirectory root;
  project::FileWriteGate& gate = project::LocalFileWriteGate();
  const std::filesystem::path file = root.path() / notes::ReminderFilePath("plan.md");
  const auto keep = [](const std::optional<notes::ReminderRecord>& held) { return held; };
  Expect(notes::ChangeReminderFile(gate, root.path(), "plan.md", keep) && !std::filesystem::exists(file),
         "a note without a reminder stays without one");
  Expect(notes::ChangeReminderFile(gate, root.path(), "plan.md", [](const auto&) { return std::optional(Pending(7)); }) &&
             notes::ReadReminderFile(file) == Pending(7),
         "a change is stored");
  std::filesystem::permissions(file.parent_path(), std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
  Expect(notes::ChangeReminderFile(gate, root.path(), "plan.md", keep), "a change to the same writes nothing");
  std::filesystem::permissions(file.parent_path(), std::filesystem::perms::owner_all);
  Expect(notes::ChangeReminderFile(gate, root.path(), "plan.md", [](const auto&) { return std::nullopt; }) &&
             !std::filesystem::exists(file),
         "and a removed one leaves no file");
  Expect(!notes::ChangeReminderFile(gate, root.path(), "../plan.md", [](const auto&) { return std::optional(Pending(7)); }),
         "nothing outside the notes is written");
}

void TestRemindersAreCarriedWithTheirNotes() {
  TemporaryDirectory root;
  const std::filesystem::path& notes_root = root.path();
  Expect(notes::CarryReminders(notes_root, notes_root / "a.md", notes_root / "b.md").empty() &&
             std::filesystem::is_empty(notes_root),
         "without a reminder nothing is made");
  const auto file = [&](std::string_view note) { return notes_root / notes::ReminderFilePath(note); };
  const auto put = [&](std::string_view note, std::int64_t due) {
    WriteFile(file(note), notes::EncodeReminderFile(Pending(due)));
  };
  put("a.md", 1);
  put("Work/b.md", 2);
  Expect(notes::CarryReminders(notes_root, notes_root / "a.md", notes_root / "Work" / "b.md").size() == 2 &&
             notes::ReadReminderFile(file("Work/b.md")) == Pending(1) && !std::filesystem::exists(file("a.md")),
         "a note's reminder replaces the one left at its new place");
  put("Office/old.md", 3);
  Expect(notes::CarryReminders(notes_root, notes_root / "Work", notes_root / "Office").size() == 2 &&
             notes::ReadReminderFile(file("Office/b.md")) == Pending(1) &&
             !std::filesystem::exists(file("Office/old.md")) && !std::filesystem::exists(file("Work/b.md")),
         "and a folder takes the reminders of its notes along");
  put("Office/gone.md", 4);
  Expect(notes::CarryReminders(notes_root, notes_root / "plain.md", notes_root / "Office" / "gone.md").size() == 1 &&
             !std::filesystem::exists(file("Office/gone.md")),
         "a note without a reminder takes over none");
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
  AddTest(tests, "NoteReminders/WhatAReminderBecomesWhenItIsChanged", TestWhatAReminderBecomesWhenItIsChanged);
  AddTest(tests, "NoteReminders/ThePreviewAndTheRingSayWhen", TestThePreviewAndTheRingSayWhen);
  AddTest(tests, "NoteReminders/AReminderFileIsWrittenOnlyWhenItChanges", TestAReminderFileIsWrittenOnlyWhenItChanges);
  AddTest(tests, "NoteReminders/RemindersAreCarriedWithTheirNotes", TestRemindersAreCarriedWithTheirNotes);
  AddTest(tests, "NoteReminders/FirstNoteLine", TestFirstNoteLine);
  AddTest(tests, "NoteReminders/ReminderPathsNameANoteInsideTheNotes", TestReminderPathsNameANoteInsideTheNotes);
  AddTest(tests, "PersistedState/AReminderFileRoundTripsAndRefusesDamage", TestAReminderFileRoundTripsAndRefusesDamage);
  AddTest(tests, "PersistedState/AReminderFileNeedsItsDueAndChangeTimes", TestAReminderFileNeedsItsDueAndChangeTimes);
  AddTest(tests, "PersistedState/ReminderFilesAreReadOneByOne", TestReminderFilesAreReadOneByOne);
  AddTest(tests, "PersistedState/AtMost256ReminderFilesAreRead", TestAtMost256ReminderFilesAreRead);
  AddTest(tests, "NoteReminders/OneClaimOfADueReminderWins", TestOneClaimOfADueReminderWins);
  AddTest(tests, "NoteReminders/ClaimsRacingFromManyThreadsRingOnce", TestClaimsRacingFromManyThreadsRingOnce);
}

}
