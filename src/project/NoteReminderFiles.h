#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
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

struct ReminderRingClaim {
  std::string note;
  ReminderRecord expected;
  ReminderRecord rung;
};

struct ReminderRingOutcome {
  std::string note;
  bool won = false;
  std::optional<ReminderRecord> on_disk;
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

[[nodiscard]] ReminderRecord NewReminder(const ReminderSchedule& schedule, std::int64_t now);
[[nodiscard]] std::optional<ReminderRecord> RemovedReminder(ReminderRecord held, std::int64_t now);
[[nodiscard]] ReminderRecord SnoozedReminder(ReminderRecord held, std::int64_t now);
[[nodiscard]] std::optional<ReminderRecord> SeenReminder(ReminderRecord held, std::int64_t now);

using ReminderChange = std::function<std::optional<ReminderRecord>(const std::optional<ReminderRecord>& held)>;
[[nodiscard]] bool ChangeReminderFile(FileWriteGate& gate, const std::filesystem::path& notes_root,
                                      std::string_view note, const ReminderChange& change);
[[nodiscard]] std::filesystem::path ReminderPlace(const std::filesystem::path& notes_root,
                                                  const std::filesystem::path& note_or_folder);
[[nodiscard]] std::vector<FileWriteGate::TreeOp> CarryReminders(const std::filesystem::path& notes_root,
                                                                const std::filesystem::path& from,
                                                                const std::filesystem::path& to);

[[nodiscard]] ReminderRecord RungReminder(const ReminderRecord& due, std::int64_t now);
[[nodiscard]] std::vector<ReminderRingOutcome> ClaimReminderRings(FileWriteGate& gate,
                                                                  const std::filesystem::path& notes_root,
                                                                  std::span<const ReminderRingClaim> claims);

}
