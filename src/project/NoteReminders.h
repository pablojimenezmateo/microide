#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace microide::project::notes {

inline constexpr std::uint16_t kReminderMorningMinute = 9 * 60;
inline constexpr std::uint8_t kReminderEveryDay = 0x7F;
inline constexpr std::uint8_t kReminderWeekdays = 0x3E;
inline constexpr std::int64_t kReminderSnoozeSeconds = 15 * 60;
inline constexpr std::size_t kMaxReminderFiles = 256;
inline constexpr std::string_view kReminderWhenExamples = "14:30, tomorrow 9:00, 2h, 2026-12-24 9:00, every mon 9:00";
inline constexpr std::string_view kTooManyReminders = "Too many reminders are set: remove one first.";

struct ReminderChoice {
  std::string_view label;
  std::string_view when;
};
inline constexpr std::array<ReminderChoice, 3> kReminderChoices = {{
    {.label = "Remind in 15 Minutes", .when = "15m"},
    {.label = "Remind in 1 Hour", .when = "1h"},
    {.label = "Remind Tomorrow at 9:00", .when = "tomorrow 9:00"},
}};

struct ReminderRepeat {
  std::uint8_t weekdays = kReminderEveryDay;
  std::uint16_t minute_of_day = kReminderMorningMinute;

  bool operator==(const ReminderRepeat&) const = default;
};

struct ReminderSchedule {
  std::int64_t due = 0;
  std::optional<ReminderRepeat> repeat;

  bool operator==(const ReminderSchedule&) const = default;
};

enum class WhenRefusal { None, Empty, Unreadable, NoSuchTime, Past };

struct ParsedWhen {
  ReminderSchedule schedule;
  WhenRefusal refusal = WhenRefusal::None;
};

[[nodiscard]] ParsedWhen ParseReminderWhen(std::string_view text, std::int64_t now);
[[nodiscard]] std::string DescribeWhenRefusal(WhenRefusal refusal);

[[nodiscard]] bool ValidReminderRepeat(const ReminderRepeat& repeat);
[[nodiscard]] std::int64_t NextReminderOccurrence(const ReminderRepeat& repeat, std::int64_t after);

[[nodiscard]] std::string ReminderRepeatLabel(const ReminderRepeat& repeat);
[[nodiscard]] std::string LocalTimeLabel(std::int64_t due, std::int64_t now);
[[nodiscard]] std::string ReminderDateLabel(std::int64_t due, std::int64_t now);
[[nodiscard]] std::string ReminderLabel(const ReminderSchedule& schedule, std::int64_t now);
[[nodiscard]] std::string ReminderPreview(std::string_view note_name, std::string_view when, std::int64_t now);
[[nodiscard]] bool RingsLate(std::int64_t was_due, std::int64_t now);
[[nodiscard]] std::string RingSummary(std::string_view note_name, std::int64_t was_due, std::int64_t now, bool late);

[[nodiscard]] std::string_view FirstNoteLine(std::string_view note_text);

}
