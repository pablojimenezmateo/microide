#include "project/NoteReminderFiles.h"
#include "project/NoteReminders.h"
#include "util/PathMatch.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace {

namespace notes = microide::project::notes;

constexpr std::int64_t kNow = 1'800'000'000;

void Require(bool condition) {
  if (!condition) {
    std::abort();
  }
}

void ParseWhen(std::string_view text) {
  const notes::ParsedWhen parsed = notes::ParseReminderWhen(text, kNow);
  if (parsed.refusal != notes::WhenRefusal::None) {
    Require(!notes::DescribeWhenRefusal(parsed.refusal).empty());
    return;
  }
  Require(parsed.schedule.due > kNow);
  if (parsed.schedule.repeat.has_value()) {
    Require(notes::ValidReminderRepeat(*parsed.schedule.repeat));
    Require(notes::NextReminderOccurrence(*parsed.schedule.repeat, kNow) == parsed.schedule.due);
  }
  Require(!notes::ReminderLabel(parsed.schedule, kNow).empty());
}

void DecodeFile(std::string_view bytes) {
  const std::optional<notes::ReminderRecord> record = notes::DecodeReminderFile(bytes);
  if (!record.has_value()) {
    return;
  }
  Require(notes::UsableReminderRecord(*record));
  Require(notes::DecodeReminderFile(notes::EncodeReminderFile(*record)) == record);
}

void NameNote(std::string_view relative) {
  const std::optional<std::string> note = notes::ReminderNoteOf(relative);
  if (!note.has_value()) {
    return;
  }
  Require(microide::util::IsPortableRelativePath(*note, notes::kMaxReminderFileBytes));
  Require(!note->starts_with('/') && notes::ReminderNoteOf(notes::ReminderFilePath(*note)) == note);
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (data == nullptr) {
    return 0;
  }
  const std::string_view text(reinterpret_cast<const char*>(data), size);
  ParseWhen(text);
  DecodeFile(text);
  NameNote(text);
  return 0;
}
