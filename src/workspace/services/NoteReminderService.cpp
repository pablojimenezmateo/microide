#include "workspace/services/NoteReminderService.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "project/NotesLibrary.h"

namespace microide::workspace {
namespace {

namespace notes = project::notes;

constexpr std::int64_t kOverdueAfterSeconds = 60;

}

NoteReminderService::NoteReminderService(std::filesystem::path notes_root, Operations operations)
    : notes_root_(std::move(notes_root).lexically_normal()), operations_(std::move(operations)) {}

std::int64_t NoteReminderService::Now() const { return operations_.now ? operations_.now() : 0; }

std::string NoteReminderService::NotificationKey(std::string_view note_key) {
  return std::string(kNoteReminderNotificationPrefix).append(note_key);
}

std::string NoteReminderService::NoteName(const std::filesystem::path& note) { return note.stem().string(); }

std::optional<std::string> NoteReminderService::KeyOf(const std::filesystem::path& note) const {
  if (!notes::IsNote(note, notes_root_)) {
    return std::nullopt;
  }
  const std::filesystem::path relative = note.lexically_normal().lexically_relative(notes_root_);
  if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") {
    return std::nullopt;
  }
  return relative.generic_string();
}

std::filesystem::path NoteReminderService::PathOf(std::string_view key) const {
  return notes_root_ / std::filesystem::path(key);
}

void NoteReminderService::EraseKey(std::string_view key) {
  std::erase_if(reminders_, [key](const Reminder& reminder) { return reminder.note == key; });
}

NoteReminderService::Reminder* NoteReminderService::FindKey(std::string_view key) {
  const auto it = std::ranges::find(reminders_, key, &Reminder::note);
  return it != reminders_.end() ? &*it : nullptr;
}

const NoteReminderService::Reminder* NoteReminderService::Find(const std::filesystem::path& note) const {
  if (reminders_.empty()) {
    return nullptr;
  }
  const std::optional<std::string> key = KeyOf(note);
  if (!key.has_value()) {
    return nullptr;
  }
  const auto it = std::ranges::find(reminders_, *key, &Reminder::note);
  return it != reminders_.end() ? &*it : nullptr;
}

std::size_t NoteReminderService::UnseenCount() const {
  return static_cast<std::size_t>(std::ranges::count(reminders_, true, &Reminder::unseen));
}

void NoteReminderService::Restore(PersistedNoteRemindersState state) {
  reminders_ = std::move(state.reminders);
  std::erase_if(reminders_, [](const Reminder& reminder) { return !UsableNoteReminder(reminder); });
  Fire(Firing::AtLaunch);
  Rearm();
}

bool NoteReminderService::Set(const std::filesystem::path& note, const Schedule& schedule) {
  const std::optional<std::string> key = KeyOf(note);
  if (!key.has_value() || schedule.due <= 0 ||
      (schedule.repeat.has_value() && !notes::ValidReminderRepeat(*schedule.repeat))) {
    return false;
  }
  Reminder* reminder = FindKey(*key);
  if (reminder == nullptr) {
    if (reminders_.size() >= kMaxPersistedNoteReminders) {
      return false;
    }
    reminder = &reminders_.emplace_back(Reminder{.note = *key});
  }
  reminder->due = schedule.due;
  reminder->repeat = schedule.repeat;
  reminder->unseen = false;
  if (operations_.dismiss) {
    operations_.dismiss(NotificationKey(*key));
  }
  Committed();
  return true;
}

std::string NoteReminderService::Remind(const std::filesystem::path& note, std::string_view when) {
  const notes::ParsedWhen parsed = notes::ParseReminderWhen(when, Now());
  if (parsed.refusal != notes::WhenRefusal::None) {
    return notes::DescribeWhenRefusal(parsed.refusal);
  }
  if (!Set(note, parsed.schedule)) {
    return KeyOf(note).has_value() ? std::string(kTooManyNoteReminders) : "Only a note can have a reminder.";
  }
  return {};
}

std::string NoteReminderService::PromptPreview(const std::filesystem::path& note, std::string_view when,
                                               std::int64_t now) {
  const notes::ParsedWhen parsed = notes::ParseReminderWhen(when, now);
  const std::string name = NoteName(note);
  if (parsed.refusal != notes::WhenRefusal::None) {
    return "When should " + name + " remind you? For example " + std::string(notes::kReminderWhenExamples) + ".";
  }
  const std::string next = notes::ReminderDateLabel(parsed.schedule.due, now);
  if (parsed.schedule.repeat.has_value()) {
    return "Reminds about " + name + " " + notes::ReminderRepeatLabel(*parsed.schedule.repeat) + ", next on " +
           next + ".";
  }
  return "Reminds about " + name + " on " + next + ".";
}

std::optional<std::filesystem::path> NoteReminderService::TargetNote(const std::filesystem::path& notes_row,
                                                                     const std::filesystem::path& active_tab) {
  if (!notes_row.empty()) {
    return notes_row;
  }
  if (!active_tab.empty() && notes::IsNote(active_tab)) {
    return active_tab;
  }
  return std::nullopt;
}

bool NoteReminderService::Remove(const std::filesystem::path& note) {
  const std::optional<std::string> key = KeyOf(note);
  Reminder* reminder = key.has_value() ? FindKey(*key) : nullptr;
  if (reminder == nullptr || reminder->due == 0) {
    return false;
  }
  reminder->due = 0;
  reminder->repeat.reset();
  if (!reminder->unseen) {
    EraseKey(*key);
  }
  Committed();
  return true;
}

bool NoteReminderService::Snooze(const std::filesystem::path& note) {
  const std::optional<std::string> key = KeyOf(note);
  Reminder* reminder = key.has_value() ? FindKey(*key) : nullptr;
  if (reminder == nullptr || !reminder->unseen) {
    return false;
  }
  reminder->due = Now() + notes::kReminderSnoozeSeconds;
  reminder->unseen = false;
  if (operations_.dismiss) {
    operations_.dismiss(NotificationKey(*key));
  }
  Committed();
  return true;
}

bool NoteReminderService::MarkSeen(const std::filesystem::path& note) {
  if (reminders_.empty()) {
    return false;
  }
  const std::optional<std::string> key = KeyOf(note);
  Reminder* reminder = key.has_value() ? FindKey(*key) : nullptr;
  if (reminder == nullptr || !reminder->unseen) {
    return false;
  }
  reminder->unseen = false;
  if (operations_.dismiss) {
    operations_.dismiss(NotificationKey(*key));
  }
  if (reminder->due == 0) {
    EraseKey(*key);
  }
  Committed();
  return true;
}

std::vector<NoteReminderService::Reminder*> NoteReminderService::RemindersUnder(std::string_view folder) {
  std::vector<Reminder*> inside;
  for (Reminder& reminder : reminders_) {
    if (reminder.note.size() > folder.size() + 1 && reminder.note.starts_with(folder) &&
        reminder.note[folder.size()] == '/') {
      inside.push_back(&reminder);
    }
  }
  return inside;
}

void NoteReminderService::FollowRename(const std::filesystem::path& from, const std::filesystem::path& to) {
  if (reminders_.empty()) {
    return;
  }
  const std::optional<std::string> from_key = KeyOf(from);
  if (!from_key.has_value()) {
    FollowFolderRename(from, to);
    return;
  }
  const std::optional<std::string> to_key = KeyOf(to);
  Reminder* reminder = FindKey(*from_key);
  if (reminder == nullptr || from_key == to_key) {
    return;
  }
  if (operations_.dismiss) {
    operations_.dismiss(NotificationKey(*from_key));
  }
  if (!to_key.has_value()) {
    EraseKey(*from_key);
  } else {
    std::erase_if(reminders_, [&](const Reminder& other) { return other.note == *to_key; });
    FindKey(*from_key)->note = *to_key;
  }
  Committed();
}

void NoteReminderService::FollowFolderRename(const std::filesystem::path& from, const std::filesystem::path& to) {
  const std::optional<std::string> from_folder = notes::NotesFolderOf(from, notes_root_);
  const std::optional<std::string> to_folder = notes::NotesFolderOf(to, notes_root_);
  if (!from_folder.has_value() || from_folder->empty() || !to_folder.has_value() || to_folder->empty() ||
      from_folder == to_folder) {
    return;
  }
  const std::vector<Reminder*> inside = RemindersUnder(*from_folder);
  if (inside.empty()) {
    return;
  }
  for (Reminder* reminder : inside) {
    if (operations_.dismiss) {
      operations_.dismiss(NotificationKey(reminder->note));
    }
    reminder->note = *to_folder + reminder->note.substr(from_folder->size());
  }
  Committed();
}

void NoteReminderService::Forget(const std::filesystem::path& path) {
  if (reminders_.empty()) {
    return;
  }
  const std::optional<std::string> key = KeyOf(path);
  if (!key.has_value()) {
    const std::optional<std::string> folder = notes::NotesFolderOf(path, notes_root_);
    if (!folder.has_value() || folder->empty()) {
      return;
    }
    std::vector<std::string> forgotten;
    for (const Reminder* reminder : RemindersUnder(*folder)) {
      forgotten.push_back(reminder->note);
    }
    if (forgotten.empty()) {
      return;
    }
    for (const std::string& note : forgotten) {
      EraseKey(note);
      if (operations_.dismiss) {
        operations_.dismiss(NotificationKey(note));
      }
    }
    Committed();
    return;
  }
  Reminder* reminder = FindKey(*key);
  if (reminder == nullptr) {
    return;
  }
  EraseKey(*key);
  if (operations_.dismiss) {
    operations_.dismiss(NotificationKey(*key));
  }
  Committed();
}

void NoteReminderService::FireDue() { Fire(Firing::WhileRunning); }

void NoteReminderService::Fire(Firing firing) {
  if (reminders_.empty()) {
    return;
  }
  const std::int64_t now = Now();
  bool fired = false;
  for (Reminder& reminder : reminders_) {
    if (reminder.due == 0 || reminder.due > now) {
      continue;
    }
    const std::int64_t was_due = reminder.due;
    reminder.unseen = true;
    reminder.due = reminder.repeat.has_value() ? notes::NextReminderOccurrence(*reminder.repeat, now) : 0;
    if (reminder.due == 0) {
      reminder.repeat.reset();
    }
    Announce(reminder, was_due, now, firing);
    fired = true;
  }
  if (fired) {
    Committed();
  } else if (const std::optional<std::int64_t> earliest = Earliest(); earliest.has_value()) {
    Arm(earliest);
  }
}

void NoteReminderService::Announce(const Reminder& reminder, std::int64_t was_due, std::int64_t now,
                                   Firing firing) {
  const std::filesystem::path note = PathOf(reminder.note);
  const std::string name = NoteName(note);
  std::string summary = "Reminder: " + name;
  if (firing == Firing::AtLaunch || now - was_due >= kOverdueAfterSeconds) {
    summary += ", was due " + notes::ReminderDateLabel(was_due, now);
  }
  if (operations_.notify) {
    const std::string path = note.string();
    operations_.notify(NotificationService::Request{
        .tone = NotificationService::Tone::Info,
        .key = NotificationKey(reminder.note),
        .message = summary,
        .sticky = true,
        .actions = {NotificationAction{.label = "Snooze 15 min", .id = ActionId::SnoozeNoteReminder, .args = {path}},
                    NotificationAction{.label = "Open Note", .id = ActionId::OpenNote, .args = {path}}},
        .on_dismiss = NotificationAction{.label = "Dismiss", .id = ActionId::AcknowledgeNoteReminder, .args = {path}},
    });
  }
  if (operations_.notify_desktop) {
    operations_.notify_desktop(DesktopNotice{.note = note, .summary = std::move(summary)});
  }
}

void NoteReminderService::Committed() {
  Save();
  Rearm();
  if (operations_.changed) {
    operations_.changed();
  }
}

std::optional<std::int64_t> NoteReminderService::Earliest() const {
  std::optional<std::int64_t> earliest;
  for (const Reminder& reminder : reminders_) {
    if (reminder.due != 0 && (!earliest.has_value() || reminder.due < *earliest)) {
      earliest = reminder.due;
    }
  }
  return earliest;
}

void NoteReminderService::Rearm() {
  if (const std::optional<std::int64_t> earliest = Earliest(); earliest != armed_) {
    Arm(earliest);
  }
}

void NoteReminderService::Arm(std::optional<std::int64_t> due) {
  armed_ = due;
  if (operations_.arm) {
    operations_.arm(due);
  }
}

void NoteReminderService::Save() const {
  if (operations_.save) {
    operations_.save(PersistedNoteRemindersState{.reminders = reminders_});
  }
}

}
