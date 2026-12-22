#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "mobile/BridgeSupport.h"
#include "mobile/HostsStore.h"
#include "mobile/MobileBridge.h"
#include "project/remote/NotesHubConnection.h"
#include "project/remote/NotesSyncLink.h"
#include "util/JsonValue.h"
#include "util/WakePipe.h"

namespace {

namespace mobile = microide::mobile;
namespace remote = microide::project::remote;
using microide::util::JsonArray;
using microide::util::JsonObject;
using remote::NotesSyncLink;

struct KeptTwice {
  std::string path;
  std::string copy;
};

std::string_view StateName(NotesSyncLink::State state) {
  switch (state) {
    case NotesSyncLink::State::Syncing:
      return "syncing";
    case NotesSyncLink::State::Synced:
      return "synced";
    case NotesSyncLink::State::Offline:
      return "offline";
    case NotesSyncLink::State::Stopped:
      break;
  }
  return "stopped";
}

}

struct MiNotes {
  microide::util::WakePipe wake;
  std::mutex mutex;
  std::vector<KeptTwice> kept_twice;
  std::unique_ptr<NotesSyncLink> link;
};

extern "C" {

char* mi_notes_open(const char* hosts_path, const char* keys_dir, const char* files_dir, const char* device_name,
                    MiTransform unwrap, void* unwrap_context, MiNotes** notes) {
  *notes = nullptr;
  std::string error;
  const std::optional<mobile::HostsList> list = mobile::LoadHosts(mobile::Text(hosts_path), &error);
  if (!list.has_value()) {
    return mobile::Refuse(error);
  }
  const auto hub = std::ranges::find_if(list->hosts, &mobile::Host::notes_hub);
  if (hub == list->hosts.end()) {
    return mobile::Refuse("No host is the notes hub");
  }
  std::optional<mobile::SecretBytes> key =
      mobile::UnlockedKey(mobile::Text(keys_dir), "background", unwrap, unwrap_context, &error);
  if (!key.has_value()) {
    return mobile::Refuse(error);
  }
  const std::filesystem::path files(mobile::Text(files_dir));
  std::error_code made;
  std::filesystem::create_directories(files / "notes", made);
  if (made) {
    return mobile::Refuse("The notes folder could not be made: " + made.message());
  }
  auto opened = std::make_unique<MiNotes>();
  opened->wake.Open();
  if (opened->wake.read_fd() < 0) {
    return mobile::Refuse("The notes could not make their wake pipe");
  }
  opened->link = std::make_unique<NotesSyncLink>(
      NotesSyncLink::Config{
          .host = hub->name.empty() ? hub->target.address : hub->name,
          .connect_hub = remote::NotesHubOverStream(remote::RemoteStreamLink::Config{
              .opener = mobile::OpenerForSavedHost(std::string(mobile::Text(hosts_path)), hub->id, std::move(*key)),
              .hello = remote::MobileHello(MICROIDE_VERSION)}),
          .notes = files / "notes",
          .trash = files / "recently-deleted",
          .machine_name = std::string(mobile::Text(device_name))},
      NotesSyncLink::Callbacks{
          .changed = [notes = opened.get()] { notes->wake.Wake(); },
          .materialized = {},
          .kept_twice =
              [notes = opened.get()](const std::string& path, const std::string& copy) {
                {
                  std::lock_guard lock(notes->mutex);
                  notes->kept_twice.push_back(KeptTwice{.path = path, .copy = copy});
                }
                notes->wake.Wake();
              }});
  opened->link->Start();
  *notes = opened.release();
  return mobile::Done();
}

void mi_notes_close(MiNotes* notes) { delete notes; }

int mi_notes_wake_fd(MiNotes* notes) { return notes->wake.read_fd(); }

char* mi_notes_status(MiNotes* notes) {
  notes->wake.Drain();
  const NotesSyncLink::Status status = notes->link->status();
  std::vector<KeptTwice> kept_twice;
  {
    std::lock_guard lock(notes->mutex);
    kept_twice.swap(notes->kept_twice);
  }
  JsonArray copies;
  for (KeptTwice& kept : kept_twice) {
    copies.push_back(JsonObject{{"path", std::move(kept.path)}, {"copy", std::move(kept.copy)}});
  }
  JsonArray blocked;
  for (const NotesSyncLink::Blocked& save : status.blocked) {
    blocked.push_back(JsonObject{{"path", save.path}, {"reason", save.reason}});
  }
  return mobile::Done(JsonObject{{"state", std::string(StateName(status.state))},
                                 {"reason", status.reason},
                                 {"hub", notes->link->host()},
                                 {"waiting", static_cast<std::int64_t>(status.waiting)},
                                 {"held_deletes", static_cast<std::int64_t>(status.held_deletes)},
                                 {"trash_error", status.trash_error},
                                 {"unreadable", static_cast<std::int64_t>(status.unreadable)},
                                 {"first_unreadable", status.first_unreadable},
                                 {"refused_hub_paths", static_cast<std::int64_t>(status.refused_hub_paths)},
                                 {"first_refused_hub_path", status.first_refused_hub_path},
                                 {"state_set_aside", status.state_set_aside},
                                 {"other_hub_set_aside", status.other_hub_set_aside},
                                 {"blocked", std::move(blocked)},
                                 {"kept_twice", std::move(copies)}});
}

void mi_notes_sync(MiNotes* notes) { notes->link->SyncNow(); }

void mi_notes_keep_held_deletes(MiNotes* notes) { notes->link->KeepHeldDeletes(); }

void mi_notes_approve_held_deletes(MiNotes* notes) { notes->link->ApproveHeldDeletes(); }

}
