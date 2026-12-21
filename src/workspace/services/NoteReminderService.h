#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "project/NoteReminders.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"
#include "workspace/services/NotificationService.h"

namespace microide::workspace {

inline constexpr std::string_view kNoteReminderNotificationPrefix = "note.reminder:";
inline constexpr std::string_view kNoteReminderAlarmFailedKey = "note.reminder.alarm";
inline constexpr std::string_view kTooManyNoteReminders = "Too many reminders are set: remove one first.";

class NoteReminderService {
 public:
  using Reminder = PersistedNoteReminder;
  using Schedule = project::notes::ReminderSchedule;

  struct DesktopNotice {
    std::filesystem::path note;
    std::string summary;
  };

  struct Operations {
    std::function<std::int64_t()> now;
    std::function<void(std::optional<std::int64_t> due)> arm;
    std::function<void(NotificationService::Request request)> notify;
    std::function<void(std::string_view key)> dismiss;
    std::function<void(DesktopNotice notice)> notify_desktop;
    std::function<void(const PersistedNoteRemindersState& state)> save;
    std::function<void()> changed;
  };

  NoteReminderService(std::filesystem::path notes_root, Operations operations);

  void Restore(PersistedNoteRemindersState state);

  [[nodiscard]] bool Set(const std::filesystem::path& note, const Schedule& schedule);
  [[nodiscard]] std::string Remind(const std::filesystem::path& note, std::string_view when);
  bool Remove(const std::filesystem::path& note);
  bool Snooze(const std::filesystem::path& note);
  bool MarkSeen(const std::filesystem::path& note);
  void FollowRename(const std::filesystem::path& from, const std::filesystem::path& to);
  void Forget(const std::filesystem::path& path);
  void FireDue();

  [[nodiscard]] const Reminder* Find(const std::filesystem::path& note) const;
  [[nodiscard]] std::size_t UnseenCount() const;
  [[nodiscard]] bool Empty() const { return reminders_.empty(); }
  [[nodiscard]] const std::vector<Reminder>& Reminders() const { return reminders_; }
  [[nodiscard]] std::int64_t Now() const;

  [[nodiscard]] static std::string NotificationKey(std::string_view note_key);
  [[nodiscard]] static std::string NoteName(const std::filesystem::path& note);
  [[nodiscard]] static std::string PromptPreview(const std::filesystem::path& note, std::string_view when,
                                                 std::int64_t now);
  [[nodiscard]] static std::optional<std::filesystem::path> TargetNote(const std::filesystem::path& notes_row,
                                                                      const std::filesystem::path& active_tab);

 private:
  [[nodiscard]] std::optional<std::string> KeyOf(const std::filesystem::path& note) const;
  [[nodiscard]] std::filesystem::path PathOf(std::string_view key) const;
  Reminder* FindKey(std::string_view key);
  void EraseKey(std::string_view key);
  void FollowFolderRename(const std::filesystem::path& from, const std::filesystem::path& to);
  [[nodiscard]] std::vector<Reminder*> RemindersUnder(std::string_view folder);
  enum class Firing : std::uint8_t { WhileRunning, AtLaunch };
  void Fire(Firing firing);
  void Announce(const Reminder& reminder, std::int64_t was_due, std::int64_t now, Firing firing);
  void Committed();
  [[nodiscard]] std::optional<std::int64_t> Earliest() const;
  void Rearm();
  void Arm(std::optional<std::int64_t> due);
  void Save() const;

  std::filesystem::path notes_root_;
  Operations operations_;
  std::vector<Reminder> reminders_;
  std::optional<std::int64_t> armed_;
};

}
