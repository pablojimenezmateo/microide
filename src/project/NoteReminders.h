#pragma once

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
[[nodiscard]] std::string ReminderTimeLabel(std::int64_t due, std::int64_t now);
[[nodiscard]] std::string ReminderDateLabel(std::int64_t due, std::int64_t now);
[[nodiscard]] std::string ReminderLabel(const ReminderSchedule& schedule, std::int64_t now);

[[nodiscard]] std::string_view FirstNoteLine(std::string_view note_text);

}
