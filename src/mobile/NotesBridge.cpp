#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "mobile/BridgeSupport.h"
#include "mobile/HostsStore.h"
#include "mobile/MobileBridge.h"
#include "mobile/PhoneNotes.h"
#include "project/NoteReminders.h"
#include "project/remote/NotesHubOverStream.h"
#include "util/JsonValue.h"
#include "util/WakePipe.h"

namespace {

namespace mobile = microide::mobile;
namespace remote = microide::project::remote;
using microide::util::JsonArray;
using microide::util::JsonObject;
using mobile::PhoneNotes;
using mobile::Text;

constexpr std::chrono::days kKeepDeletedFor{30};

std::string_view StateName(PhoneNotes::Link::State state) {
  switch (state) {
    case PhoneNotes::Link::State::Syncing:
      return "syncing";
    case PhoneNotes::Link::State::Synced:
      return "synced";
    case PhoneNotes::Link::State::Offline:
      return "offline";
    case PhoneNotes::Link::State::Stopped:
      break;
  }
  return "stopped";
}

std::int64_t UnixMillis(std::chrono::system_clock::time_point time) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count();
}

std::int64_t UnixMillis(std::filesystem::file_time_type time) {
  return UnixMillis(std::chrono::time_point_cast<std::chrono::system_clock::duration>(
      std::chrono::file_clock::to_sys(time)));
}

std::int64_t InTheZoneOfToday(long long now) {
  ::tzset();
  return now;
}

char* Outcome(const PhoneNotes::Problem& problem) {
  return problem.has_value() ? mobile::Refuse(*problem) : mobile::Done();
}

JsonObject StatusJson(const std::string& hub, const PhoneNotes::Link::Status& status) {
  JsonArray blocked;
  for (const PhoneNotes::Link::Blocked& save : status.blocked) {
    blocked.push_back(JsonObject{{"path", save.path}, {"reason", save.reason}});
  }
  return JsonObject{{"state", std::string(StateName(status.state))},
                    {"reason", status.reason},
                    {"hub", hub},
                    {"waiting", static_cast<std::int64_t>(status.waiting)},
                    {"held_deletes", static_cast<std::int64_t>(status.held_deletes)},
                    {"trash_error", status.trash_error},
                    {"unkept_versions", static_cast<std::int64_t>(status.unkept_versions)},
                    {"unkept_version_error", status.unkept_version_error},
                    {"unreadable", static_cast<std::int64_t>(status.unreadable)},
                    {"first_unreadable", status.first_unreadable},
                    {"refused_hub_paths", static_cast<std::int64_t>(status.refused_hub_paths)},
                    {"first_refused_hub_path", status.first_refused_hub_path},
                    {"state_set_aside", status.state_set_aside},
                    {"other_hub_set_aside", status.other_hub_set_aside},
                    {"changes_refused", status.changes_refused},
                    {"blocked", std::move(blocked)}};
}

}

struct MiNotes {
  MiNotes(const std::filesystem::path& files, std::string device_name)
      : phone(files, std::move(device_name), [this] { wake.Wake(); }) {
    wake.Open();
  }

  microide::util::WakePipe wake;
  PhoneNotes phone;
};

namespace {

void OnLink(const MiNotes* notes, void (PhoneNotes::Link::*act)()) {
  if (const std::shared_ptr<PhoneNotes::Link> link = notes->phone.link()) {
    (link.get()->*act)();
  }
}

}

extern "C" {

char* mi_notes_open(MiText files_dir, MiText device_name, MiNotes** notes) {
  *notes = nullptr;
  auto opened = std::make_unique<MiNotes>(std::filesystem::path(Text(files_dir)), std::string(Text(device_name)));
  if (opened->wake.read_fd() < 0) {
    return mobile::Refuse("The notes could not make their wake pipe");
  }
  if (const PhoneNotes::Problem problem = opened->phone.Prepare()) {
    return mobile::Refuse(*problem);
  }
  opened->phone.RemoveDeletedBefore(std::chrono::system_clock::now() - kKeepDeletedFor);
  *notes = opened.release();
  return mobile::Done();
}

char* mi_notes_link(MiNotes* notes, MiText hosts_path, MiText keys_dir,
                    MiTransform unwrap, void* unwrap_context) {
  notes->phone.StopSync();
  std::string error;
  const std::optional<mobile::HostsList> list = mobile::LoadHosts(Text(hosts_path), &error);
  if (!list.has_value()) {
    return mobile::Refuse(error);
  }
  const auto hub = std::ranges::find_if(list->hosts, &mobile::Host::notes_hub);
  if (hub == list->hosts.end()) {
    return mobile::Refuse("No host is the notes hub");
  }
  std::optional<mobile::SecretBytes> key =
      mobile::UnlockedKey(Text(keys_dir), "background", unwrap, unwrap_context, &error);
  if (!key.has_value()) {
    return mobile::Refuse(error);
  }
  notes->phone.SyncWith(PhoneNotes::Hub{
      .name = hub->name.empty() ? hub->target.address : hub->name,
      .connect = remote::NotesHubOverStream(remote::RemoteStreamLink::Config{
          .opener = mobile::OpenerForSavedHost(std::string(Text(hosts_path)), hub->id, std::move(*key)),
          .hello = remote::MobileHello(MICROIDE_VERSION)})});
  return mobile::Done();
}

void mi_notes_unlink(MiNotes* notes) { notes->phone.StopSync(); }

void mi_notes_close(MiNotes* notes) { delete notes; }

int mi_notes_wake_fd(MiNotes* notes) { return notes->wake.read_fd(); }

char* mi_notes_status(MiNotes* notes) {
  notes->wake.Drain();
  PhoneNotes::News news = notes->phone.TakeNews();
  JsonArray copies;
  for (PhoneNotes::KeptTwice& kept : news.kept_twice) {
    copies.push_back(JsonObject{{"path", std::move(kept.path)}, {"copy", std::move(kept.copy)}});
  }
  microide::util::JsonValue sync(nullptr);
  if (news.sync.has_value()) {
    sync = StatusJson(news.hub, *news.sync);
  }
  return mobile::Done(JsonObject{{"sync", std::move(sync)},
                                 {"kept_twice", std::move(copies)},
                                 {"revision", static_cast<std::int64_t>(news.revision)}});
}

void mi_notes_sync(MiNotes* notes) { OnLink(notes, &PhoneNotes::Link::SyncNow); }

void mi_notes_sync_under(MiNotes* notes, int in_background, int on_wifi) {
  notes->phone.SyncUnder(PhoneNotes::SyncConditions{.in_background = in_background != 0, .on_wifi = on_wifi != 0});
}

void mi_notes_keep_held_deletes(MiNotes* notes) { OnLink(notes, &PhoneNotes::Link::KeepHeldDeletes); }

void mi_notes_approve_held_deletes(MiNotes* notes) { OnLink(notes, &PhoneNotes::Link::ApproveHeldDeletes); }

char* mi_notes_list(MiNotes* notes, MiText folder) {
  const microide::project::notes::FolderListing listing = notes->phone.List(Text(folder));
  JsonArray folders;
  for (const microide::project::notes::FolderEntry& entry : listing.folders) {
    folders.push_back(entry.name);
  }
  JsonArray listed;
  for (const microide::project::notes::NoteEntry& note : listing.notes) {
    listed.push_back(JsonObject{{"name", note.name}, {"modified_ms", UnixMillis(note.modified)}});
  }
  return mobile::Done(JsonObject{{"folders", std::move(folders)}, {"notes", std::move(listed)}});
}

char* mi_notes_folders(MiNotes* notes) {
  JsonArray folders;
  for (std::string& folder : notes->phone.Folders()) {
    folders.push_back(std::move(folder));
  }
  return mobile::Done(JsonObject{{"folders", std::move(folders)}});
}

char* mi_notes_find(MiNotes* notes, MiText query) {
  JsonArray found;
  for (microide::project::notes::TreeMatch& match : notes->phone.Find(Text(query))) {
    found.push_back(JsonObject{{"folder", std::move(match.folder)},
                               {"name", std::move(match.name)},
                               {"modified_ms", UnixMillis(match.modified)},
                               {"line", match.line.value_or(std::string())}});
  }
  return mobile::Done(JsonObject{{"notes", std::move(found)}});
}

char* mi_notes_create(MiNotes* notes, MiText folder, MiText name) {
  return Outcome(notes->phone.CreateNote(Text(folder), Text(name)));
}

char* mi_notes_create_folder(MiNotes* notes, MiText parent, MiText name) {
  return Outcome(notes->phone.CreateFolder(Text(parent), Text(name)));
}

char* mi_notes_rename(MiNotes* notes, MiText path, MiText new_name) {
  return Outcome(notes->phone.Rename(Text(path), Text(new_name)));
}

char* mi_notes_move(MiNotes* notes, MiText path, MiText destination) {
  return Outcome(notes->phone.Move(Text(path), Text(destination)));
}

char* mi_notes_delete(MiNotes* notes, MiText path) { return Outcome(notes->phone.Delete(Text(path))); }

char* mi_notes_deleted(MiNotes* notes) {
  JsonArray deleted;
  for (PhoneNotes::Deleted& item : notes->phone.RecentlyDeleted()) {
    deleted.push_back(JsonObject{
        {"id", std::move(item.id)},
        {"name", std::move(item.name)},
        {"folder", std::move(item.folder)},
        {"is_folder", item.is_folder},
        {"deleted_ms", UnixMillis(item.at)}});
  }
  return mobile::Done(JsonObject{{"deleted", std::move(deleted)}});
}

char* mi_notes_restore(MiNotes* notes, MiText id) { return Outcome(notes->phone.Restore(Text(id))); }

char* mi_notes_read(MiNotes* notes, MiText path) {
  std::optional<PhoneNotes::Reading> note = notes->phone.Read(Text(path));
  if (!note.has_value()) {
    return mobile::Refuse("The note could not be read.");
  }
  return mobile::Done(JsonObject{{"text", std::move(note->text)}, {"blocks", std::move(note->blocks)}});
}

char* mi_notes_attach(MiNotes* notes, MiText note, MiText source, MiText name) {
  PhoneNotes::Attached attached = notes->phone.Attach(Text(note), std::filesystem::path(Text(source)), Text(name));
  if (attached.problem.has_value()) {
    return mobile::Refuse(*attached.problem);
  }
  return mobile::Done(JsonObject{{"link", std::move(attached.link)}});
}

char* mi_notes_append(MiNotes* notes, MiText path, MiText text) {
  return Outcome(notes->phone.Append(Text(path), Text(text)));
}

char* mi_notes_save(MiNotes* notes, MiText path, MiText base, MiText text) {
  PhoneNotes::Saved saved = notes->phone.Save(Text(path), std::string(Text(base)), std::string(Text(text)));
  if (saved.problem.has_value()) {
    return mobile::Refuse(*saved.problem);
  }
  return mobile::Done(JsonObject{{"text", std::move(saved.text)}, {"copy", std::move(saved.copy)}});
}

int mi_notes_was_saved(MiNotes* notes, MiText path, MiText base, MiText text) {
  return notes->phone.WasSaved(Text(path), Text(base), Text(text)) ? 1 : 0;
}

char* mi_notes_toggle_task(MiNotes* notes, MiText path, int line, MiText shown) {
  return Outcome(notes->phone.ToggleTask(Text(path), static_cast<std::uint32_t>(line), Text(shown)));
}

char* mi_reminder_choices(void) {
  JsonArray choices;
  for (const auto& [label, when] : microide::project::notes::kReminderChoices) {
    choices.push_back(JsonObject{{"label", std::string(label)}, {"when", std::string(when)}});
  }
  return mobile::Done(JsonObject{{"choices", std::move(choices)}});
}

char* mi_reminder_preview(MiText note, MiText when, long long now) {
  const std::string name = std::filesystem::path(Text(note)).stem().string();
  return mobile::Done(
      JsonObject{{"text", microide::project::notes::ReminderPreview(name, Text(when), InTheZoneOfToday(now))}});
}

char* mi_notes_reminders(MiNotes* notes, long long now) {
  const std::int64_t at = InTheZoneOfToday(now);
  JsonArray reminders;
  for (const auto& [note, record] : notes->phone.Reminders()) {
    std::string label;
    if (record.due != 0) {
      label = microide::project::notes::ReminderLabel({.due = record.due, .repeat = record.repeat}, at);
    }
    reminders.push_back(JsonObject{{"note", note}, {"label", std::move(label)}, {"unseen", record.unseen}});
  }
  return mobile::Done(JsonObject{{"reminders", std::move(reminders)}});
}

char* mi_notes_remind(MiNotes* notes, MiText path, MiText when, long long now) {
  return Outcome(notes->phone.Remind(Text(path), Text(when), InTheZoneOfToday(now)));
}

char* mi_notes_remove_reminder(MiNotes* notes, MiText path, long long now) {
  return Outcome(notes->phone.RemoveReminder(Text(path), now));
}

char* mi_notes_snooze_reminder(MiNotes* notes, MiText path, long long now) {
  return Outcome(notes->phone.SnoozeReminder(Text(path), now));
}

char* mi_notes_see_reminder(MiNotes* notes, MiText path, long long now) {
  return Outcome(notes->phone.SeeReminder(Text(path), now));
}

char* mi_notes_ring_due(MiNotes* notes, long long now) {
  PhoneNotes::ReminderRound round = notes->phone.RingDue(InTheZoneOfToday(now));
  JsonArray unseen;
  for (PhoneNotes::UnseenReminder& reminder : round.unseen) {
    unseen.push_back(JsonObject{{"note", std::move(reminder.note)},
                                {"title", std::move(reminder.title)},
                                {"line", std::move(reminder.line)},
                                {"rings", reminder.rings}});
  }
  return mobile::Done(JsonObject{{"unseen", std::move(unseen)}, {"next_due", round.next_due.value_or(0)}});
}

}
