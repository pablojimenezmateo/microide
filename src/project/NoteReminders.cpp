#include "project/NoteReminders.h"

#include "util/Parse.h"
#include "util/StringUtil.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <ctime>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microide::project::notes {
namespace {

constexpr std::int64_t kSecondsPerMinute = 60;
constexpr std::int64_t kSecondsPerHour = 60 * kSecondsPerMinute;
constexpr std::int64_t kSecondsPerDay = 24 * kSecondsPerHour;
constexpr std::int64_t kMaxReminderDelay = 3660 * kSecondsPerDay;
constexpr std::int64_t kLateAfterSeconds = 60;
constexpr int kMinutesPerDay = 24 * 60;
constexpr int kDaysPerWeek = 7;
constexpr int kNearDays = 6;
constexpr std::size_t kFirstLineBudget = 200;

constexpr std::array<std::string_view, kDaysPerWeek> kWeekdayNames = {
    "sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"};
constexpr std::array<std::string_view, kDaysPerWeek> kWeekdayShort = {"Sun", "Mon", "Tue", "Wed",
                                                                      "Thu", "Fri", "Sat"};
constexpr std::array<std::string_view, 12> kMonthShort = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
constexpr std::array<int, kDaysPerWeek> kMondayFirst = {1, 2, 3, 4, 5, 6, 0};

struct CivilDate {
  int year = 0;
  int month = 0;
  int day = 0;

  bool operator==(const CivilDate&) const = default;
};

struct LocalInstant {
  std::int64_t unix = 0;
  bool exact = false;
};

std::tm LocalTm(std::int64_t unix) {
  const auto time = static_cast<std::time_t>(unix);
  std::tm tm{};
  localtime_r(&time, &tm);
  return tm;
}

CivilDate DateOf(const std::tm& tm) { return CivilDate{tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday}; }

CivilDate NormalizedDate(CivilDate date) {
  std::tm tm{};
  tm.tm_year = date.year - 1900;
  tm.tm_mon = date.month - 1;
  tm.tm_mday = date.day;
  tm.tm_hour = 12;
  tm.tm_isdst = -1;
  (void)mktime(&tm);
  return DateOf(tm);
}

CivilDate DateAfter(CivilDate date, int days) {
  date.day += days;
  return NormalizedDate(date);
}

int WeekdayOf(CivilDate date) {
  std::tm tm{};
  tm.tm_year = date.year - 1900;
  tm.tm_mon = date.month - 1;
  tm.tm_mday = date.day;
  tm.tm_hour = 12;
  tm.tm_isdst = -1;
  (void)mktime(&tm);
  return tm.tm_wday;
}

LocalInstant LocalAt(CivilDate date, int minute_of_day) {
  std::tm tm{};
  tm.tm_year = date.year - 1900;
  tm.tm_mon = date.month - 1;
  tm.tm_mday = date.day;
  tm.tm_hour = minute_of_day / 60;
  tm.tm_min = minute_of_day % 60;
  tm.tm_isdst = -1;
  const std::time_t unix = mktime(&tm);
  const bool exact = DateOf(tm) == date && tm.tm_hour * 60 + tm.tm_min == minute_of_day;
  return LocalInstant{static_cast<std::int64_t>(unix), exact};
}

int DaysBetween(CivilDate from, CivilDate to) {
  const LocalInstant a = LocalAt(from, 12 * 60);
  const LocalInstant b = LocalAt(to, 12 * 60);
  const std::int64_t delta = b.unix - a.unix;
  return static_cast<int>((delta + (delta >= 0 ? kSecondsPerDay / 2 : -kSecondsPerDay / 2)) / kSecondsPerDay);
}

std::vector<std::string> Tokens(std::string_view text) {
  std::vector<std::string> tokens;
  std::string current;
  for (const char c : text) {
    if (util::IsAsciiSpace(static_cast<unsigned char>(c)) || c == ',') {
      if (!current.empty()) {
        tokens.push_back(std::move(current));
        current.clear();
      }
      continue;
    }
    current.push_back(util::ToLowerAsciiChar(c));
  }
  if (!current.empty()) {
    tokens.push_back(std::move(current));
  }
  return tokens;
}

bool AllDigits(std::string_view text) {
  if (text.empty()) {
    return false;
  }
  for (const char c : text) {
    if (!util::IsAsciiDigit(static_cast<unsigned char>(c))) {
      return false;
    }
  }
  return true;
}

std::optional<int> WeekdayNamed(std::string_view token) {
  if (token.size() < 3) {
    return std::nullopt;
  }
  for (int day = 0; day < kDaysPerWeek; ++day) {
    if (kWeekdayNames[static_cast<std::size_t>(day)].starts_with(token)) {
      return day;
    }
  }
  return std::nullopt;
}

enum class TokenFit { No, Yes, Impossible };

struct TimeToken {
  TokenFit fit = TokenFit::No;
  int minute_of_day = 0;
};

TimeToken ReadTime(std::string_view token) {
  int meridiem_offset = -1;
  if (token.ends_with("am") || token.ends_with("pm")) {
    meridiem_offset = token.ends_with("pm") ? 12 : 0;
    token.remove_suffix(2);
  }
  std::string_view hour_text = token;
  std::string_view minute_text = "00";
  if (const std::size_t colon = token.find(':'); colon != std::string_view::npos) {
    hour_text = token.substr(0, colon);
    minute_text = token.substr(colon + 1);
    if (minute_text.size() != 2) {
      return {};
    }
  } else if (meridiem_offset < 0) {
    return {};
  }
  if (hour_text.empty() || hour_text.size() > 2 || !AllDigits(hour_text) || !AllDigits(minute_text)) {
    return {};
  }
  int hour = util::ParseInt(hour_text).value_or(-1);
  const int minute = util::ParseInt(minute_text).value_or(-1);
  if (minute > 59) {
    return TimeToken{TokenFit::Impossible};
  }
  if (meridiem_offset >= 0) {
    if (hour < 1 || hour > 12) {
      return TimeToken{TokenFit::Impossible};
    }
    hour = hour % 12 + meridiem_offset;
  } else if (hour > 23) {
    return TimeToken{TokenFit::Impossible};
  }
  return TimeToken{TokenFit::Yes, hour * 60 + minute};
}

struct DateToken {
  TokenFit fit = TokenFit::No;
  CivilDate date;
};

DateToken ReadDate(std::string_view token) {
  if (token.size() != 10 || token[4] != '-' || token[7] != '-') {
    return {};
  }
  const std::string_view year = token.substr(0, 4);
  const std::string_view month = token.substr(5, 2);
  const std::string_view day = token.substr(8, 2);
  if (!AllDigits(year) || !AllDigits(month) || !AllDigits(day)) {
    return {};
  }
  const CivilDate date{util::ParseInt(year).value_or(0), util::ParseInt(month).value_or(0),
                       util::ParseInt(day).value_or(0)};
  if (date.year < 1970 || date.month < 1 || date.month > 12 || date.day < 1 || NormalizedDate(date) != date) {
    return DateToken{TokenFit::Impossible};
  }
  return DateToken{TokenFit::Yes, date};
}

std::optional<std::int64_t> UnitSeconds(std::string_view unit) {
  struct Unit {
    std::string_view name;
    std::int64_t seconds;
  };
  static constexpr std::array<Unit, 18> kUnits = {{
      {"s", 1},
      {"sec", 1},
      {"secs", 1},
      {"second", 1},
      {"seconds", 1},
      {"m", kSecondsPerMinute},
      {"min", kSecondsPerMinute},
      {"mins", kSecondsPerMinute},
      {"minute", kSecondsPerMinute},
      {"minutes", kSecondsPerMinute},
      {"h", kSecondsPerHour},
      {"hr", kSecondsPerHour},
      {"hrs", kSecondsPerHour},
      {"hour", kSecondsPerHour},
      {"hours", kSecondsPerHour},
      {"d", kSecondsPerDay},
      {"day", kSecondsPerDay},
      {"days", kSecondsPerDay},
  }};
  const auto it = std::ranges::find(kUnits, unit, &Unit::name);
  return it != kUnits.end() ? std::optional<std::int64_t>(it->seconds) : std::nullopt;
}

struct DurationText {
  std::int64_t seconds = 0;
  bool wants_unit = false;
};

std::optional<DurationText> ReadDuration(std::string_view token) {
  DurationText read;
  std::size_t at = 0;
  while (at < token.size()) {
    const std::size_t digits_begin = at;
    while (at < token.size() && util::IsAsciiDigit(static_cast<unsigned char>(token[at]))) {
      ++at;
    }
    if (at == digits_begin || at - digits_begin > 6) {
      return std::nullopt;
    }
    const std::int64_t count = util::ParseInt64(token.substr(digits_begin, at - digits_begin)).value_or(0);
    const std::size_t unit_begin = at;
    while (at < token.size() && util::IsAsciiAlpha(static_cast<unsigned char>(token[at]))) {
      ++at;
    }
    if (unit_begin == at) {
      if (at != token.size() || digits_begin != 0) {
        return std::nullopt;
      }
      return DurationText{.seconds = count, .wants_unit = true};
    }
    const std::optional<std::int64_t> unit = UnitSeconds(token.substr(unit_begin, at - unit_begin));
    if (!unit) {
      return std::nullopt;
    }
    read.seconds += count * *unit;
  }
  return read;
}

bool IsFiller(std::string_view token) { return token == "at" || token == "on" || token == "and"; }

ParsedWhen Refused(WhenRefusal refusal) { return ParsedWhen{.refusal = refusal}; }

std::optional<ParsedWhen> ParseDuration(const std::vector<std::string>& tokens, std::int64_t now) {
  const std::size_t first = tokens.front() == "in" ? 1 : 0;
  if (first == tokens.size()) {
    return std::nullopt;
  }
  std::int64_t total = 0;
  for (std::size_t i = first; i < tokens.size(); ++i) {
    const std::optional<DurationText> read = ReadDuration(tokens[i]);
    if (!read) {
      return std::nullopt;
    }
    if (!read->wants_unit) {
      total += read->seconds;
      continue;
    }
    const std::optional<std::int64_t> unit =
        i + 1 < tokens.size() ? UnitSeconds(tokens[i + 1]) : std::optional<std::int64_t>{};
    if (!unit) {
      return std::nullopt;
    }
    total += read->seconds * *unit;
    ++i;
  }
  if (total <= 0) {
    return Refused(WhenRefusal::Past);
  }
  if (total > kMaxReminderDelay) {
    return Refused(WhenRefusal::NoSuchTime);
  }
  return ParsedWhen{.schedule = ReminderSchedule{.due = now + total}};
}

ParsedWhen ParseRecurring(const std::vector<std::string>& tokens, std::int64_t now) {
  ReminderRepeat repeat{.weekdays = 0};
  std::optional<int> minute;
  std::size_t first = 1;
  const auto names_weekdays = [](std::string_view token) { return token == "weekday" || token == "weekdays"; };
  if (tokens.front() == "daily") {
    repeat.weekdays = kReminderEveryDay;
  } else if (tokens.front() == "weekdays") {
    repeat.weekdays = kReminderWeekdays;
  } else if (tokens.size() > 1 && tokens[1] == "day") {
    repeat.weekdays = kReminderEveryDay;
    first = 2;
  } else if (tokens.size() > 1 && names_weekdays(tokens[1])) {
    repeat.weekdays = kReminderWeekdays;
    first = 2;
  }
  const bool named_days = repeat.weekdays == 0;
  for (std::size_t i = first; i < tokens.size(); ++i) {
    const std::string& token = tokens[i];
    if (IsFiller(token)) {
      continue;
    }
    if (const std::optional<int> day = WeekdayNamed(token); day && named_days) {
      repeat.weekdays = static_cast<std::uint8_t>(repeat.weekdays | (1U << *day));
      continue;
    }
    const TimeToken time = ReadTime(token);
    if (time.fit == TokenFit::Impossible) {
      return Refused(WhenRefusal::NoSuchTime);
    }
    if (time.fit == TokenFit::No || minute) {
      return Refused(WhenRefusal::Unreadable);
    }
    minute = time.minute_of_day;
  }
  if (repeat.weekdays == 0) {
    return Refused(WhenRefusal::Unreadable);
  }
  repeat.minute_of_day = static_cast<std::uint16_t>(minute.value_or(kReminderMorningMinute));
  return ParsedWhen{.schedule = ReminderSchedule{.due = NextReminderOccurrence(repeat, now), .repeat = repeat}};
}

ParsedWhen ParseAbsolute(const std::vector<std::string>& tokens, std::int64_t now) {
  enum class DayKind { None, Today, Tomorrow, Weekday, Date };
  DayKind kind = DayKind::None;
  CivilDate date;
  int weekday = 0;
  std::optional<int> minute;
  for (const std::string& token : tokens) {
    if (IsFiller(token)) {
      continue;
    }
    DayKind token_kind = DayKind::None;
    if (token == "today") {
      token_kind = DayKind::Today;
    } else if (token == "tomorrow") {
      token_kind = DayKind::Tomorrow;
    } else if (const std::optional<int> day = WeekdayNamed(token)) {
      token_kind = DayKind::Weekday;
      weekday = *day;
    } else if (const DateToken read = ReadDate(token); read.fit != TokenFit::No) {
      if (read.fit == TokenFit::Impossible) {
        return Refused(WhenRefusal::NoSuchTime);
      }
      token_kind = DayKind::Date;
      date = read.date;
    }
    if (token_kind != DayKind::None) {
      if (kind != DayKind::None) {
        return Refused(WhenRefusal::Unreadable);
      }
      kind = token_kind;
      continue;
    }
    const TimeToken time = ReadTime(token);
    if (time.fit == TokenFit::Impossible) {
      return Refused(WhenRefusal::NoSuchTime);
    }
    if (time.fit == TokenFit::No || minute) {
      return Refused(WhenRefusal::Unreadable);
    }
    minute = time.minute_of_day;
  }
  if (kind == DayKind::None && !minute) {
    return Refused(WhenRefusal::Unreadable);
  }
  const int minute_of_day = minute.value_or(kReminderMorningMinute);
  const CivilDate today = DateOf(LocalTm(now));
  bool roll_forward = false;
  switch (kind) {
    case DayKind::None:
      date = today;
      roll_forward = true;
      break;
    case DayKind::Today:
      date = today;
      break;
    case DayKind::Tomorrow:
      date = DateAfter(today, 1);
      break;
    case DayKind::Weekday:
      date = DateAfter(today, (weekday - WeekdayOf(today) + kDaysPerWeek) % kDaysPerWeek);
      roll_forward = true;
      break;
    case DayKind::Date:
      break;
  }
  LocalInstant at = LocalAt(date, minute_of_day);
  if (at.exact && at.unix <= now && roll_forward) {
    at = LocalAt(DateAfter(date, kind == DayKind::Weekday ? kDaysPerWeek : 1), minute_of_day);
  }
  if (!at.exact) {
    return Refused(WhenRefusal::NoSuchTime);
  }
  if (at.unix <= now) {
    return Refused(WhenRefusal::Past);
  }
  return ParsedWhen{.schedule = ReminderSchedule{.due = at.unix}};
}

std::string ClockText(const std::tm& tm) { return std::format("{:02}:{:02}", tm.tm_hour, tm.tm_min); }

std::string DayMonthText(const std::tm& tm, const std::tm& now) {
  std::string text = std::format("{} {}", tm.tm_mday, kMonthShort[static_cast<std::size_t>(tm.tm_mon)]);
  if (tm.tm_year != now.tm_year) {
    text += std::format(" {}", tm.tm_year + 1900);
  }
  return text;
}

}

ParsedWhen ParseReminderWhen(std::string_view text, std::int64_t now) {
  const std::vector<std::string> tokens = Tokens(text);
  if (tokens.empty()) {
    return Refused(WhenRefusal::Empty);
  }
  if (std::optional<ParsedWhen> duration = ParseDuration(tokens, now)) {
    return *duration;
  }
  if (tokens.front() == "every" || tokens.front() == "daily" || tokens.front() == "weekdays") {
    return ParseRecurring(tokens, now);
  }
  return ParseAbsolute(tokens, now);
}

std::string DescribeWhenRefusal(WhenRefusal refusal) {
  switch (refusal) {
    case WhenRefusal::None:
      return {};
    case WhenRefusal::Empty:
      return std::format("Type when to be reminded, for example {}.", kReminderWhenExamples);
    case WhenRefusal::Unreadable:
      return std::format("Can't read that time. Try {}.", kReminderWhenExamples);
    case WhenRefusal::NoSuchTime:
      return "That date or time does not exist.";
    case WhenRefusal::Past:
      return "That time has already passed.";
  }
  return {};
}

bool ValidReminderRepeat(const ReminderRepeat& repeat) {
  return repeat.weekdays != 0 && (repeat.weekdays & ~kReminderEveryDay) == 0 &&
         repeat.minute_of_day < kMinutesPerDay;
}

std::int64_t NextReminderOccurrence(const ReminderRepeat& repeat, std::int64_t after) {
  if (!ValidReminderRepeat(repeat)) {
    return 0;
  }
  const CivilDate today = DateOf(LocalTm(after));
  for (int offset = 0; offset <= kDaysPerWeek; ++offset) {
    const CivilDate date = DateAfter(today, offset);
    if ((repeat.weekdays & (1U << WeekdayOf(date))) == 0) {
      continue;
    }
    const LocalInstant at = LocalAt(date, repeat.minute_of_day);
    if (at.unix > after) {
      return at.unix;
    }
  }
  return 0;
}

std::string ReminderRepeatLabel(const ReminderRepeat& repeat) {
  const std::string clock = std::format("{:02}:{:02}", repeat.minute_of_day / 60, repeat.minute_of_day % 60);
  if (repeat.weekdays == kReminderEveryDay) {
    return "every day " + clock;
  }
  if (repeat.weekdays == kReminderWeekdays) {
    return "every weekday " + clock;
  }
  std::string label = "every ";
  bool first = true;
  for (const int day : kMondayFirst) {
    if ((repeat.weekdays & (1U << day)) == 0) {
      continue;
    }
    if (!first) {
      label += " ";
    }
    label += kWeekdayShort[static_cast<std::size_t>(day)];
    first = false;
  }
  return label + " " + clock;
}

std::string LocalTimeLabel(std::int64_t due, std::int64_t now) {
  const std::tm due_tm = LocalTm(due);
  const std::tm now_tm = LocalTm(now);
  const int days = DaysBetween(DateOf(now_tm), DateOf(due_tm));
  if (days == 0) {
    return ClockText(due_tm);
  }
  if (days > 0 && days <= kNearDays) {
    return std::format("{} {}", kWeekdayShort[static_cast<std::size_t>(due_tm.tm_wday)], ClockText(due_tm));
  }
  return std::format("{} {}", DayMonthText(due_tm, now_tm), ClockText(due_tm));
}

std::string ReminderDateLabel(std::int64_t due, std::int64_t now) {
  const std::tm due_tm = LocalTm(due);
  return std::format("{} {}, {}", kWeekdayShort[static_cast<std::size_t>(due_tm.tm_wday)],
                     DayMonthText(due_tm, LocalTm(now)), ClockText(due_tm));
}

std::string ReminderLabel(const ReminderSchedule& schedule, std::int64_t now) {
  const bool on_an_occurrence =
      schedule.repeat.has_value() && NextReminderOccurrence(*schedule.repeat, schedule.due - 1) == schedule.due;
  return on_an_occurrence ? ReminderRepeatLabel(*schedule.repeat) : LocalTimeLabel(schedule.due, now);
}

std::string ReminderPreview(std::string_view note_name, std::string_view when, std::int64_t now) {
  const ParsedWhen parsed = ParseReminderWhen(when, now);
  if (parsed.refusal != WhenRefusal::None) {
    return std::format("When should {} remind you? For example {}.", note_name, kReminderWhenExamples);
  }
  const std::string next = ReminderDateLabel(parsed.schedule.due, now);
  if (parsed.schedule.repeat.has_value()) {
    return std::format("Reminds about {} {}, next on {}.", note_name, ReminderRepeatLabel(*parsed.schedule.repeat), next);
  }
  return std::format("Reminds about {} on {}.", note_name, next);
}

bool RingsLate(std::int64_t was_due, std::int64_t now) { return now - was_due >= kLateAfterSeconds; }

std::string RingSummary(std::string_view note_name, std::int64_t was_due, std::int64_t now, bool late) {
  std::string summary = std::format("Reminder: {}", note_name);
  if (late) {
    summary += ", was due " + ReminderDateLabel(was_due, now);
  }
  return summary;
}

std::string_view FirstNoteLine(std::string_view note_text) {
  note_text = util::WithoutUtf8Bom(note_text);
  while (!note_text.empty()) {
    const std::size_t end = note_text.find('\n');
    std::string_view line = util::TrimAsciiWhitespaceView(note_text.substr(0, end));
    while (line.starts_with('#')) {
      line.remove_prefix(1);
    }
    line = util::TrimAsciiWhitespaceView(line);
    if (!line.empty()) {
      return line.substr(0, util::Utf8ByteBudgetPrefixLength(line, kFirstLineBudget));
    }
    if (end == std::string_view::npos) {
      break;
    }
    note_text.remove_prefix(end + 1);
  }
  return {};
}

}
