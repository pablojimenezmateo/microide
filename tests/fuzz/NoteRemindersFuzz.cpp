#include "project/NoteReminders.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace notes = microide::project::notes;
namespace workspace = microide::workspace;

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

void DecodeRecord(std::span<const std::byte> bytes) {
  workspace::PersistedNoteRemindersState state;
  if (!workspace::DecodeNoteRemindersRecord(bytes, &state)) {
    return;
  }
  Require(state.reminders.size() <= workspace::kMaxPersistedNoteReminders);
  for (const workspace::PersistedNoteReminder& reminder : state.reminders) {
    Require(workspace::UsableNoteReminder(reminder));
  }
  std::vector<std::byte> encoded;
  Require(workspace::EncodeNoteRemindersRecord(state, &encoded));
  workspace::PersistedNoteRemindersState again;
  Require(workspace::DecodeNoteRemindersRecord(encoded, &again) && again.reminders == state.reminders);
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (data == nullptr) {
    return 0;
  }
  ParseWhen(std::string_view(reinterpret_cast<const char*>(data), size));
  std::vector<std::byte> bytes(size);
  for (std::size_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<std::byte>(data[i]);
  }
  DecodeRecord(bytes);
  return 0;
}
