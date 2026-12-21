#include "workspace/persistence/WorkspacePersistenceBinaryInternal.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace microide::workspace {

namespace {

bool EncodeReminder(const PersistedNoteReminder& reminder, std::vector<std::byte>* out) {
  out->clear();
  if (!AppendRecord(NoteReminderEntryTag::Note, [&](PrimitiveWriter& w) { return w.WriteString(reminder.note); },
                    out)) {
    return false;
  }
  if (reminder.due != 0 &&
      !AppendRecord(NoteReminderEntryTag::Due, [&](PrimitiveWriter& w) { return w.WriteI64(reminder.due); }, out)) {
    return false;
  }
  if (reminder.repeat.has_value() &&
      !AppendRecord(NoteReminderEntryTag::Repeat,
                    [&](PrimitiveWriter& w) {
                      return w.WriteU8(reminder.repeat->weekdays) && w.WriteU16(reminder.repeat->minute_of_day);
                    },
                    out)) {
    return false;
  }
  return !reminder.unseen ||
         AppendRecord(NoteReminderEntryTag::Unseen, [](PrimitiveWriter& w) { return w.WriteBool(true); }, out);
}

bool DecodeReminder(std::span<const std::byte> input, PersistedNoteReminder* reminder) {
  *reminder = PersistedNoteReminder{};
  return ParseRecordStream<NoteReminderEntryTag>(
      input, [&](NoteReminderEntryTag tag, std::span<const std::byte> payload) {
        PrimitiveReader reader(payload);
        switch (tag) {
          case NoteReminderEntryTag::Note:
            return reader.ReadString(&reminder->note) && reader.remaining() == 0;
          case NoteReminderEntryTag::Due:
            return reader.ReadI64(&reminder->due) && reader.remaining() == 0;
          case NoteReminderEntryTag::Repeat: {
            project::notes::ReminderRepeat repeat;
            if (!reader.ReadU8(&repeat.weekdays) || !reader.ReadU16(&repeat.minute_of_day) ||
                reader.remaining() != 0) {
              return false;
            }
            reminder->repeat = repeat;
            return true;
          }
          case NoteReminderEntryTag::Unseen:
            return reader.ReadBool(&reminder->unseen) && reader.remaining() == 0;
        }
        return true;
      });
}

bool NamesANoteInsideTheRoot(const std::string& note) {
  if (note.empty()) {
    return false;
  }
  const std::filesystem::path path(note);
  return path.is_relative() && std::ranges::none_of(path, [](const std::filesystem::path& part) {
           return part == ".." || part == ".";
         });
}

}

bool UsableNoteReminder(const PersistedNoteReminder& reminder) {
  return NamesANoteInsideTheRoot(reminder.note) && reminder.due >= 0 &&
         (!reminder.repeat.has_value() ||
          (project::notes::ValidReminderRepeat(*reminder.repeat) && reminder.due > 0)) &&
         (reminder.due > 0 || reminder.unseen);
}

bool EncodeNoteRemindersRecord(const PersistedNoteRemindersState& state, std::vector<std::byte>* out) {
  if (out == nullptr) {
    return false;
  }
  out->clear();
  if (!AppendRecord(NoteRemindersStateTag::Schema, [](PrimitiveWriter& w) { return w.WriteU32(kSchemaVersion); },
                    out)) {
    return false;
  }
  std::vector<std::byte> payload;
  for (const PersistedNoteReminder& reminder : state.reminders) {
    if (!EncodeReminder(reminder, &payload) ||
        !AppendTaggedRecord(static_cast<std::uint16_t>(NoteRemindersStateTag::Reminder), payload, out)) {
      return false;
    }
  }
  return true;
}

bool DecodeNoteRemindersRecord(std::span<const std::byte> input, PersistedNoteRemindersState* state) {
  if (state == nullptr) {
    return false;
  }
  *state = PersistedNoteRemindersState{};
  bool seen_schema = false;
  return ParseRecordStream<NoteRemindersStateTag>(
             input,
             [&](NoteRemindersStateTag tag, std::span<const std::byte> payload) {
               switch (tag) {
                 case NoteRemindersStateTag::Schema: {
                   PrimitiveReader reader(payload);
                   std::uint32_t schema = 0;
                   if (!reader.ReadU32(&schema) || reader.remaining() != 0 || schema != kSchemaVersion) {
                     return false;
                   }
                   seen_schema = true;
                   return true;
                 }
                 case NoteRemindersStateTag::Reminder: {
                   PersistedNoteReminder reminder;
                   if (!DecodeReminder(payload, &reminder)) {
                     return false;
                   }
                   const bool duplicate = std::ranges::any_of(
                       state->reminders, [&](const PersistedNoteReminder& kept) { return kept.note == reminder.note; });
                   if (UsableNoteReminder(reminder) && !duplicate &&
                       state->reminders.size() < kMaxPersistedNoteReminders) {
                     state->reminders.push_back(std::move(reminder));
                   }
                   return true;
                 }
               }
               return true;
             }) &&
         seen_schema;
}

}
