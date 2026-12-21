#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "project/FileWriteGate.h"
#include "project/NoteReminders.h"

namespace microide::project::notes {

inline constexpr std::string_view kRemindersFolder = ".reminders";
inline constexpr std::size_t kMaxReminderFileBytes = 4096;

struct ReminderRecord {
  std::int64_t due = 0;
  std::optional<ReminderRepeat> repeat;
  bool unseen = false;
  std::int64_t changed = 0;

  bool operator==(const ReminderRecord&) const = default;
};

struct ReminderFile {
  std::string note;
  ReminderRecord record;
};

struct ReminderFolder {
  std::vector<ReminderFile> reminders;
  std::vector<std::string> orphans;
};

[[nodiscard]] bool NamesANote(std::string_view note);
[[nodiscard]] bool UsableReminderRecord(const ReminderRecord& record);
[[nodiscard]] std::string EncodeReminderFile(const ReminderRecord& record);
[[nodiscard]] std::optional<ReminderRecord> DecodeReminderFile(std::string_view bytes);

[[nodiscard]] std::string ReminderFilePath(std::string_view note);
[[nodiscard]] std::optional<std::string> ReminderNoteOf(std::string_view relative);

[[nodiscard]] std::optional<ReminderRecord> ReadReminderFile(const std::filesystem::path& file);
[[nodiscard]] ReminderFolder ReadReminderFolder(const std::filesystem::path& notes_root);
[[nodiscard]] bool StoreReminderFile(FileWriteGate& gate, const std::filesystem::path& notes_root,
                                     std::string_view note, const std::optional<ReminderRecord>& record);

}
