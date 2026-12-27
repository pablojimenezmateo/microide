#include "workspace/services/NoteReminderService.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "project/NotesLibrary.h"
#include "util/InvokeIfSet.h"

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

project::notes::ReminderRecord NoteReminderService::RecordOf(const Reminder& reminder) {
  return notes::ReminderRecord{
      .due = reminder.due, .repeat = reminder.repeat, .unseen = reminder.unseen, .changed = reminder.changed};
}

bool NoteReminderService::Usable(const Reminder& reminder) {
  return notes::NamesANote(reminder.note) && notes::UsableReminderRecord(RecordOf(reminder));
}

namespace {

NoteReminderService::Reminder ReminderOf(std::string note, const notes::ReminderRecord& record) {
  return NoteReminderService::Reminder{
      .note = std::move(note), .due = record.due, .repeat = record.repeat, .unseen = record.unseen,
      .changed = record.changed};
}

}

void NoteReminderService::Restore(std::vector<project::notes::ReminderFile> files, LaunchRings rings) {
  const std::size_t held_before = reminders_.size();
  for (notes::ReminderFile& file : files) {
    Reminder reminder = ReminderOf(std::move(file.note), file.record);
    if (Usable(reminder) && FindKey(reminder.note) == nullptr &&
        reminders_.size() < notes::kMaxReminderFiles) {
      reminders_.push_back(std::move(reminder));
    }
  }
  const std::int64_t now = Now();
  if (rings == LaunchRings::AfterFirstSync &&
      std::ranges::any_of(reminders_, [now](const Reminder& reminder) { return reminder.due != 0 && reminder.due <= now; })) {
    launch_hold_ = LaunchHold{.at = now};
  } else {
    Fire(Firing::AtLaunch);
  }
  Rearm();
  if (reminders_.size() != held_before) {
    util::InvokeIfSet(operations_.changed);
  }
}

bool NoteReminderService::HeldAtLaunch(const Reminder& reminder) const {
  return launch_hold_.has_value() && reminder.due != 0 && reminder.due <= launch_hold_->at;
}

bool NoteReminderService::TakeLaunchRelease() {
  if (!launch_hold_.has_value() || launch_hold_->release_taken) {
    return false;
  }
  launch_hold_->release_taken = true;
  return true;
}

void NoteReminderService::RingHeldLaunch(const std::vector<project::notes::ReminderFile>& on_disk) {
  if (!launch_hold_.has_value()) {
    return;
  }
  std::vector<std::string> held;
  for (const Reminder& reminder : reminders_) {
    if (HeldAtLaunch(reminder)) {
      held.push_back(reminder.note);
    }
  }
  for (const std::string& note : held) {
    const auto file = std::ranges::find(on_disk, note, &notes::ReminderFile::note);
    Pulled(note, file != on_disk.end() ? std::optional(file->record) : std::nullopt);
  }
  launch_hold_.reset();
  Fire(Firing::AtLaunch);
  Rearm();
}

void NoteReminderService::Pulled(const std::string& note, std::optional<project::notes::ReminderRecord> record) {
  Reminder* held = FindKey(note);
  if (!record.has_value()) {
    if (held == nullptr) {
      return;
    }
    EraseKey(note);
    util::InvokeIfSet(operations_.dismiss, NotificationKey(note));
  } else {
    Reminder pulled = ReminderOf(note, *record);
    if (!Usable(pulled) || (held != nullptr && *held == pulled)) {
      return;
    }
    const bool rang_elsewhere = pulled.unseen && (held == nullptr || !held->unseen);
    if (held == nullptr) {
      if (reminders_.size() >= notes::kMaxReminderFiles) {
        return;
      }
      held = &reminders_.emplace_back(std::move(pulled));
    } else {
      *held = std::move(pulled);
    }
    if (rang_elsewhere) {
      Announce(*held, held->changed, Now(), Firing::WhileRunning);
    } else if (!held->unseen) {
      util::InvokeIfSet(operations_.dismiss, NotificationKey(note));
    }
  }
  Rearm();
  util::InvokeIfSet(operations_.changed);
}

bool NoteReminderService::Set(const std::filesystem::path& note, const Schedule& schedule) {
  const std::optional<std::string> key = KeyOf(note);
  if (!key.has_value() || schedule.due <= 0 ||
      (schedule.repeat.has_value() && !notes::ValidReminderRepeat(*schedule.repeat))) {
    return false;
  }
  Reminder* reminder = FindKey(*key);
  if (reminder == nullptr) {
    if (reminders_.size() >= notes::kMaxReminderFiles) {
      return false;
    }
    reminder = &reminders_.emplace_back(Reminder{.note = *key});
  }
  reminder->due = schedule.due;
  reminder->repeat = schedule.repeat;
  reminder->unseen = false;
  reminder->changed = Now();
  if (operations_.dismiss) {
    operations_.dismiss(NotificationKey(*key));
  }
  Committed({*key});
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

bool NoteReminderService::Remove(const std::filesystem::path& note) {
  const std::optional<std::string> key = KeyOf(note);
  Reminder* reminder = key.has_value() ? FindKey(*key) : nullptr;
  if (reminder == nullptr || reminder->due == 0) {
    return false;
  }
  reminder->due = 0;
  reminder->repeat.reset();
  reminder->changed = Now();
  if (!reminder->unseen) {
    EraseKey(*key);
  }
  Committed({*key});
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
  reminder->changed = Now();
  if (operations_.dismiss) {
    operations_.dismiss(NotificationKey(*key));
  }
  Committed({*key});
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
  reminder->changed = Now();
  if (operations_.dismiss) {
    operations_.dismiss(NotificationKey(*key));
  }
  if (reminder->due == 0) {
    EraseKey(*key);
  }
  Committed({*key});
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
    Committed({*from_key});
    return;
  }
  std::erase_if(reminders_, [&](const Reminder& other) { return other.note == *to_key; });
  FindKey(*from_key)->note = *to_key;
  Committed({*from_key, *to_key});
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
  std::vector<std::string> touched;
  for (Reminder* reminder : inside) {
    if (operations_.dismiss) {
      operations_.dismiss(NotificationKey(reminder->note));
    }
    touched.push_back(reminder->note);
    reminder->note = *to_folder + reminder->note.substr(from_folder->size());
    touched.push_back(reminder->note);
  }
  Committed(touched);
}

std::vector<notes::ReminderFile> NoteReminderService::Forget(const std::filesystem::path& path) {
  std::vector<std::string> gone;
  if (const std::optional<std::string> key = KeyOf(path)) {
    if (FindKey(*key) != nullptr) {
      gone.push_back(*key);
    }
  } else if (const std::optional<std::string> folder = notes::NotesFolderOf(path, notes_root_);
             folder.has_value() && !folder->empty()) {
    for (const Reminder* reminder : RemindersUnder(*folder)) {
      gone.push_back(reminder->note);
    }
  }
  std::vector<notes::ReminderFile> forgotten;
  for (const std::string& note : gone) {
    forgotten.push_back(notes::ReminderFile{.note = note, .record = RecordOf(*FindKey(note))});
    EraseKey(note);
    if (operations_.dismiss) {
      operations_.dismiss(NotificationKey(note));
    }
  }
  if (!gone.empty()) {
    Committed(gone);
  }
  return forgotten;
}

void NoteReminderService::PutBack(std::vector<notes::ReminderFile> forgotten) {
  std::vector<std::string> back;
  for (notes::ReminderFile& file : forgotten) {
    Reminder reminder = ReminderOf(std::move(file.note), file.record);
    if (Usable(reminder) && FindKey(reminder.note) == nullptr && reminders_.size() < notes::kMaxReminderFiles) {
      back.push_back(reminder.note);
      reminders_.push_back(std::move(reminder));
    }
  }
  if (!back.empty()) {
    Committed(back);
  }
}

void NoteReminderService::FireDue() { Fire(Firing::WhileRunning); }

bool NoteReminderService::ClaimsRing(std::string_view note) const {
  return std::ranges::find(ring_claims_, note, &RingClaim::note) != ring_claims_.end();
}

void NoteReminderService::Fire(Firing firing) {
  if (reminders_.empty()) {
    return;
  }
  const std::int64_t now = Now();
  std::vector<notes::ReminderRingClaim> claims;
  for (const Reminder& reminder : reminders_) {
    if (reminder.due == 0 || reminder.due > now || HeldAtLaunch(reminder) || ClaimsRing(reminder.note)) {
      continue;
    }
    const notes::ReminderRecord expected = RecordOf(reminder);
    ring_claims_.push_back(RingClaim{.note = reminder.note, .expected = expected, .asked = now, .firing = firing});
    claims.push_back(notes::ReminderRingClaim{
        .note = reminder.note, .expected = expected, .rung = notes::RungReminder(expected, now)});
  }
  if (!claims.empty()) {
    operations_.claim_rings(std::move(claims));
  } else if (const std::optional<std::int64_t> earliest = Earliest(); earliest.has_value()) {
    Arm(earliest);
  }
}

void NoteReminderService::RingsClaimed(const std::vector<notes::ReminderRingOutcome>& outcomes) {
  for (const notes::ReminderRingOutcome& outcome : outcomes) {
    const auto asked = std::ranges::find(ring_claims_, outcome.note, &RingClaim::note);
    if (asked == ring_claims_.end()) {
      continue;
    }
    const RingClaim claim = std::move(*asked);
    ring_claims_.erase(asked);
    Reminder* held = FindKey(outcome.note);
    if (held == nullptr || RecordOf(*held) != claim.expected) {
      continue;
    }
    if (!outcome.on_disk.has_value()) {
      EraseKey(outcome.note);
      continue;
    }
    *held = ReminderOf(outcome.note, *outcome.on_disk);
    if (outcome.won) {
      Announce(*held, claim.expected.due, claim.asked, claim.firing);
    }
  }
  Rearm();
  util::InvokeIfSet(operations_.changed);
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

void NoteReminderService::Committed(const std::vector<std::string>& touched) {
  Store(touched);
  Rearm();
  if (operations_.changed) {
    operations_.changed();
  }
}

std::optional<std::int64_t> NoteReminderService::Earliest() const {
  std::optional<std::int64_t> earliest;
  for (const Reminder& reminder : reminders_) {
    if (reminder.due != 0 && !HeldAtLaunch(reminder) && !ClaimsRing(reminder.note) &&
        (!earliest.has_value() || reminder.due < *earliest)) {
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

void NoteReminderService::Store(const std::vector<std::string>& touched) const {
  if (!operations_.store) {
    return;
  }
  for (const std::string& note : touched) {
    const auto it = std::ranges::find(reminders_, note, &Reminder::note);
    operations_.store(note, it != reminders_.end() ? std::optional(RecordOf(*it)) : std::nullopt);
  }
}

}
