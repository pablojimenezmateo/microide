#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "project/NoteReminderFiles.h"
#include "project/NoteReminders.h"
#include "workspace/services/NotificationService.h"

namespace microide::workspace {

inline constexpr std::string_view kNoteReminderNotificationPrefix = "note.reminder:";
inline constexpr std::string_view kNoteReminderAlarmFailedKey = "note.reminder.alarm";
inline constexpr std::string_view kTooManyNoteReminders = "Too many reminders are set: remove one first.";

struct NoteReminderServiceTestAccess;

class NoteReminderService {
 public:
  struct Reminder {
    std::string note;
    std::int64_t due = 0;
    std::optional<project::notes::ReminderRepeat> repeat;
    bool unseen = false;
    std::int64_t changed = 0;

    bool operator==(const Reminder&) const = default;
  };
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
    std::function<void(std::string note, std::optional<project::notes::ReminderRecord> record)> store;
    std::function<void(std::vector<project::notes::ReminderRingClaim> claims)> claim_rings;
    std::function<void()> changed;
  };

  NoteReminderService(std::filesystem::path notes_root, Operations operations);

  enum class LaunchRings : std::uint8_t { Now, AfterFirstSync };

  void Restore(std::vector<project::notes::ReminderFile> files, LaunchRings rings = LaunchRings::Now);
  void RingHeldLaunch(const std::vector<project::notes::ReminderFile>& on_disk);
  [[nodiscard]] bool HoldsLaunchRings() const { return launch_hold_.has_value(); }
  [[nodiscard]] bool TakeLaunchRelease();
  void Pulled(const std::string& note, std::optional<project::notes::ReminderRecord> record);
  void RingsClaimed(const std::vector<project::notes::ReminderRingOutcome>& outcomes);

  [[nodiscard]] bool Set(const std::filesystem::path& note, const Schedule& schedule);
  [[nodiscard]] std::string Remind(const std::filesystem::path& note, std::string_view when);
  bool Remove(const std::filesystem::path& note);
  bool Snooze(const std::filesystem::path& note);
  bool MarkSeen(const std::filesystem::path& note);
  void FollowRename(const std::filesystem::path& from, const std::filesystem::path& to);
  std::vector<project::notes::ReminderFile> Forget(const std::filesystem::path& path);
  void PutBack(std::vector<project::notes::ReminderFile> forgotten);
  void FireDue();

  [[nodiscard]] const Reminder* Find(const std::filesystem::path& note) const;
  [[nodiscard]] std::size_t UnseenCount() const;
  [[nodiscard]] bool Empty() const { return reminders_.empty(); }
  [[nodiscard]] const std::vector<Reminder>& Reminders() const { return reminders_; }
  [[nodiscard]] std::int64_t Now() const;

  [[nodiscard]] static std::string NotificationKey(std::string_view note_key);
  [[nodiscard]] static project::notes::ReminderRecord RecordOf(const Reminder& reminder);
  [[nodiscard]] static bool Usable(const Reminder& reminder);
  [[nodiscard]] static std::string NoteName(const std::filesystem::path& note);
  [[nodiscard]] static std::string PromptPreview(const std::filesystem::path& note, std::string_view when,
                                                 std::int64_t now);

 private:
  friend struct NoteReminderServiceTestAccess;

  [[nodiscard]] std::optional<std::string> KeyOf(const std::filesystem::path& note) const;
  [[nodiscard]] std::filesystem::path PathOf(std::string_view key) const;
  Reminder* FindKey(std::string_view key);
  void EraseKey(std::string_view key);
  void FollowFolderRename(const std::filesystem::path& from, const std::filesystem::path& to);
  [[nodiscard]] std::vector<Reminder*> RemindersUnder(std::string_view folder);
  enum class Firing : std::uint8_t { WhileRunning, AtLaunch };
  struct RingClaim {
    std::string note;
    project::notes::ReminderRecord expected;
    std::int64_t asked = 0;
    Firing firing = Firing::WhileRunning;
  };
  void Fire(Firing firing);
  [[nodiscard]] bool ClaimsRing(std::string_view note) const;
  void Announce(const Reminder& reminder, std::int64_t was_due, std::int64_t now, Firing firing);
  void Committed(const std::vector<std::string>& touched);
  [[nodiscard]] std::optional<std::int64_t> Earliest() const;
  [[nodiscard]] bool HeldAtLaunch(const Reminder& reminder) const;
  void Rearm();
  void Arm(std::optional<std::int64_t> due);
  void Store(const std::vector<std::string>& touched) const;

  std::filesystem::path notes_root_;
  Operations operations_;
  std::vector<Reminder> reminders_;
  std::optional<std::int64_t> armed_;
  struct LaunchHold {
    std::int64_t at = 0;
    bool release_taken = false;
  };
  std::optional<LaunchHold> launch_hold_;
  std::vector<RingClaim> ring_claims_;
};

}
