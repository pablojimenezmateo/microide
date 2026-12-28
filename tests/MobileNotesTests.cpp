#include "TestSupport.h"

#include <poll.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "mobile/MobileBridge.h"
#include "mobile/BridgeSupport.h"
#include "mobile/NoteRewrite.h"
#include "mobile/PhoneNotes.h"
#include "mobile/ShownText.h"
#include "platform/Trash.h"
#include "project/NoteHistory.h"
#include "project/NoteReminderFiles.h"
#include "project/NoteReminders.h"
#include "project/FileWriteGate.h"
#include "project/NotesSyncPolicy.h"
#include "project/remote/NotesHubConnection.h"
#include "project/remote/NotesHubOverStream.h"
#include "project/remote/NotesSyncLink.h"
#include "project/remote/RemoteProtocol.h"
#include "support/PhoneFixture.h"
#include "util/JsonValue.h"

namespace microide::tests {

namespace {

using namespace phone;

class PhoneNotes {
 public:
  PhoneNotes() : host_id_(fixture.AddHost(false)) {
    Expect(fixture.Pin(host_id_, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
    hub = MakeOwnerOnlyDirectories(fixture.target().home(), ".local/share/microide/notes");
  }
  ~PhoneNotes() { Close(); }
  PhoneNotes(const PhoneNotes&) = delete;
  PhoneNotes& operator=(const PhoneNotes&) = delete;

  void ChooseHub() const {
    JsonValue listed = Call(mi_hosts_list(fixture.hosts().c_str()));
    util::JsonObject host = listed["hosts"].AsArray().front().AsObject();
    host["notes_hub"] = true;
    const JsonValue saved = Call(mi_hosts_put(fixture.hosts().c_str(), util::SerializeJson(host).c_str()));
    Expect(saved["ok"].AsBool(), "the host becomes the notes hub: " + saved["error"].AsString());
  }

  JsonValue OpenFiles() {
    Close();
    return Call(mi_notes_open(files_.path().c_str(), "Test phone", &notes_));
  }
  JsonValue Open() {
    if (JsonValue opened = OpenFiles(); !opened["ok"].AsBool()) {
      return opened;
    }
    return Link();
  }
  JsonValue OpenUnder(bool in_background, bool on_wifi) {
    if (JsonValue opened = OpenFiles(); !opened["ok"].AsBool()) {
      return opened;
    }
    mi_notes_sync_under(notes_, in_background ? 1 : 0, on_wifi ? 1 : 0);
    return Link();
  }
  bool SyncedButForWhatWaits() {
    return Wait([](const JsonValue& now) { return now["sync"]["state"].AsString() == "synced"; });
  }
  JsonValue Link() {
    return Call(mi_notes_link(notes_, fixture.hosts().c_str(), fixture.keys().c_str(), XorTransform,
                              &fixture.wrapper()));
  }

  void Close() {
    mi_notes_close(notes_);
    notes_ = nullptr;
  }

  template <typename Reached>
  bool Wait(const Reached& reached) {
    while (true) {
      status = Call(mi_notes_status(notes_));
      seen_ += "  " + util::SerializeJson(status) + "\n";
      if (reached(status)) {
        SetAwaited({});
        return true;
      }
      SetAwaited(seen_);
      pollfd wake{.fd = mi_notes_wake_fd(notes_), .events = POLLIN, .revents = 0};
      if (::poll(&wake, 1, -1) != 1 && errno != EINTR) {
        return false;
      }
    }
  }
  bool Synced() {
    return Wait([](const JsonValue& now) { return now["sync"]["state"].AsString() == "synced" && now["sync"]["waiting"].AsInt() == 0; });
  }

  MiNotes* get() const { return notes_; }
  const std::string& Describe() const { return seen_; }
  fs::path notes() const { return files_.path() / "notes"; }
  fs::path deleted() const { return files_.path() / "recently-deleted" / "files"; }

  Fixture fixture;
  fs::path hub;
  JsonValue status;

 private:
  TemporaryDirectory files_;
  std::string host_id_;
  std::string seen_;
  MiNotes* notes_ = nullptr;
};

void TestNotesNeedAHubAndTheBackgroundKey() {
  PhoneNotes phone;
  const JsonValue no_hub = phone.Open();
  Expect(!no_hub["ok"].AsBool() && no_hub["error"].AsString() == "No host is the notes hub",
         "without a hub nothing syncs: " + no_hub["error"].AsString());
  phone.ChooseHub();
  phone.fixture.wrapper().locked = true;
  const JsonValue locked = phone.Open();
  Expect(!locked["ok"].AsBool() && locked["error"].AsString() == "The key is locked",
         "a locked background key syncs nothing: " + locked["error"].AsString());
  Expect(Call(mi_notes_status(phone.get()))["sync"].IsNull(), "the status says there is no sync");
  Expect(Call(mi_notes_create(phone.get(), "", "offline"))["ok"].AsBool() && fs::exists(phone.notes() / "offline.md"),
         "and the notes are there all the same");
}

void TestNotesSyncBothWaysOverTheBackgroundKey() {
  PhoneNotes phone;
  phone.ChooseHub();
  WriteFile(phone.hub / "Work" / "plan.md", "plan\n");
  WriteFile(phone.notes() / "phone.md", "from the phone\n");
  const JsonValue opened = phone.Open();
  Expect(opened["ok"].AsBool(), "the notes open: " + opened["error"].AsString());
  Expect(phone.Synced(), [&] { return "the phone syncs:\n" + phone.Describe(); });
  Expect(phone.status["sync"]["hub"].AsString() == "test host", "the status names the hub");
  Expect(ReadFile(phone.notes() / "Work" / "plan.md") == "plan\n", "the hub's note is on the phone");
  Expect(ReadFile(phone.hub / "phone.md") == "from the phone\n", "the phone's note is on the hub");
}

void TestTheSameLinesChangedOnBothSidesAreKeptTwice() {
  PhoneNotes phone;
  phone.ChooseHub();
  WriteFile(phone.hub / "a.md", "first\n");
  Expect(phone.Open()["ok"].AsBool() && phone.Synced(), [&] { return "the phone syncs:\n" + phone.Describe(); });
  phone.Close();
  WriteFile(phone.hub / "a.md", "the hub's\n");
  WriteFile(phone.notes() / "a.md", "the phone's\n");
  JsonValue kept;
  Expect(phone.Open()["ok"].AsBool() && phone.Wait([&](const JsonValue& now) {
    if (!now["kept_twice"].AsArray().empty()) {
      kept = now["kept_twice"].AsArray().front();
    }
    return !kept.IsNull();
  }),
         [&] { return "the overlap is reported:\n" + phone.Describe(); });
  Expect(kept["path"].AsString() == "a.md" && kept["copy"].AsString().find("Test phone") != std::string::npos,
         "with the note and a copy named after the device: " + util::SerializeJson(kept));
  Expect(phone.Synced(), [&] { return "the phone settles:\n" + phone.Describe(); });
  Expect(ReadFile(phone.notes() / "a.md") == "the hub's\n", "the note holds the hub's text");
  Expect(ReadFile(phone.notes() / kept["copy"].AsString()) == "the phone's\n", "the copy holds the phone's");
}

void TestANoteWhoseTextCannotBeKeptIsLeftAndToldUntilItCan() {
  PhoneNotes phone;
  phone.ChooseHub();
  WriteFile(phone.hub / "plan.md", "plan\n");
  Expect(phone.Open()["ok"].AsBool() && phone.Synced(), [&] { return "the phone syncs:\n" + phone.Describe(); });
  Expect(phone.status["sync"]["unkept_versions"].IsInt() && phone.status["sync"]["unkept_versions"].AsInt() == 0 &&
             phone.status["sync"]["unkept_version_error"].AsString().empty(),
         [&] { return "a healthy link has no note it could not keep:\n" + phone.Describe(); });
  const fs::path versions = project::notes::HistoryRoot(phone.notes()) / "plan.md";
  WriteFile(versions, "a file where the versions of plan should be");
  WriteFile(phone.hub / "plan.md", "plan, edited on the hub\n");
  mi_notes_sync(phone.get());
  Expect(phone.Wait([](const JsonValue& now) { return now["sync"]["unkept_versions"].AsInt() == 1; }),
         [&] { return "the note that was not updated is counted:\n" + phone.Describe(); });
  const std::string told = phone.status["sync"]["unkept_version_error"].AsString();
  Expect(told.starts_with("plan.md: "), "with the note and the reason: " + told);
  Expect(ReadFile(phone.notes() / "plan.md") == "plan\n", "and the note is left as it is");
  fs::remove(versions);
  mi_notes_sync(phone.get());
  Expect(phone.Wait([&](const JsonValue& now) {
    return now["sync"]["unkept_versions"].AsInt() == 0 && now["sync"]["unkept_version_error"].AsString().empty() &&
           ReadFile(phone.notes() / "plan.md") == "plan, edited on the hub\n";
  }),
         [&] { return "once its text can be kept the note is updated and nothing is told:\n" + phone.Describe(); });
}

PhoneNotes& WithHeldDeletes(PhoneNotes& phone) {
  phone.ChooseHub();
  for (int i = 0; i < 40; ++i) {
    WriteFile(phone.hub / ("note" + std::to_string(i) + ".md"), "note\n");
  }
  Expect(phone.Open()["ok"].AsBool() && phone.Synced(), [&] { return "the phone syncs:\n" + phone.Describe(); });
  phone.Close();
  for (int i = 0; i < 40; ++i) {
    fs::remove(phone.hub / ("note" + std::to_string(i) + ".md"));
  }
  Expect(phone.Open()["ok"].AsBool() &&
             phone.Wait([](const JsonValue& now) { return now["sync"]["held_deletes"].AsInt() == 40; }),
         [&] { return "a mass deletion is held:\n" + phone.Describe(); });
  Expect(fs::exists(phone.notes() / "note0.md"), "and the notes stay until the user answers");
  return phone;
}

constexpr std::size_t kFiveMegabytes = std::size_t{5} * 1024 * 1024;

struct LargeAttachments {
  explicit LargeAttachments(const PhoneNotes& phone)
      : on_hub(phone.hub / "attachments" / "from-hub.bin"),
        on_phone(phone.notes() / "attachments" / "from-phone.bin"),
        to_phone(phone.notes() / "attachments" / "from-hub.bin"),
        to_hub(phone.hub / "attachments" / "from-phone.bin") {
    WriteFile(on_hub, std::string(kFiveMegabytes + 1, 'h'));
    WriteFile(on_phone, std::string(kFiveMegabytes + 1, 'p'));
  }
  bool NeitherMoved() const { return !fs::exists(to_phone) && !fs::exists(to_hub); }
  bool BothMoved() const {
    std::error_code error;
    return fs::file_size(to_phone, error) == kFiveMegabytes + 1 && fs::file_size(to_hub, error) == kFiveMegabytes + 1;
  }

  fs::path on_hub;
  fs::path on_phone;
  fs::path to_phone;
  fs::path to_hub;
};

void TestInTheBackgroundOffWifiALargeAttachmentWaitsForWifi() {
  PhoneNotes phone;
  phone.ChooseHub();
  const LargeAttachments large(phone);
  WriteFile(phone.hub / "attachments" / "at-the-limit.bin", std::string(kFiveMegabytes, 'l'));
  WriteFile(phone.hub / "briefing.md", "written overnight\n");
  WriteFile(phone.notes() / "phone.md", "from the phone\n");
  Expect(phone.OpenUnder(true, false)["ok"].AsBool() && phone.SyncedButForWhatWaits(),
         [&] { return "the phone syncs in the background:\n" + phone.Describe(); });
  Expect(ReadFile(phone.notes() / "briefing.md") == "written overnight\n" &&
             ReadFile(phone.hub / "phone.md") == "from the phone\n",
         "notes sync both ways on any network");
  Expect(fs::exists(phone.notes() / "attachments" / "at-the-limit.bin"), "an attachment of 5 MB syncs on any network");
  Expect(large.NeitherMoved(), "an attachment over 5 MB waits, to the phone and from it");

  mi_notes_sync_under(phone.get(), 1, 1);
  Expect(phone.Wait([&](const JsonValue&) { return large.BothMoved(); }),
         [&] { return "on Wi-Fi the attachments that waited sync:\n" + phone.Describe(); });
}

void TestALargeAttachmentSyncs(bool in_background, bool on_wifi) {
  PhoneNotes phone;
  phone.ChooseHub();
  const LargeAttachments large(phone);
  Expect(phone.OpenUnder(in_background, on_wifi)["ok"].AsBool() && phone.Synced(),
         [&] { return "the phone syncs:\n" + phone.Describe(); });
  Expect(large.BothMoved(), "an attachment over 5 MB syncs both ways");
}

void TestAWaitingAttachmentSyncsWhenTheAppIsOpened() {
  PhoneNotes phone;
  phone.ChooseHub();
  const LargeAttachments large(phone);
  Expect(phone.OpenUnder(true, false)["ok"].AsBool() && phone.SyncedButForWhatWaits() && large.NeitherMoved(),
         [&] { return "the attachments wait in the background:\n" + phone.Describe(); });
  mi_notes_sync_under(phone.get(), 0, 0);
  Expect(phone.Wait([&](const JsonValue&) { return large.BothMoved(); }),
         [&] { return "with the app open they sync on any network:\n" + phone.Describe(); });
}

void TestUnlinkingEndsTheLinkAndLosesNoChange() {
  PhoneNotes phone;
  phone.ChooseHub();
  Expect(phone.Open()["ok"].AsBool() && phone.Synced(), [&] { return "the phone syncs:\n" + phone.Describe(); });
  Expect(Call(mi_notes_create(phone.get(), "", "left"))["ok"].AsBool(), "a note is made as the app is left");
  mi_notes_unlink(phone.get());
  Expect(Call(mi_notes_status(phone.get()))["sync"].IsNull(), "unlinked, the notes hold no link");
  Expect(fs::exists(phone.notes() / "left.md"), "the note is here");
  Expect(phone.Link()["ok"].AsBool() && phone.Wait([&](const JsonValue&) { return fs::exists(phone.hub / "left.md"); }),
         [&] { return "and it is on the hub once the notes are linked again:\n" + phone.Describe(); });
}

bool HasGone(project::remote::NotesSyncLink::Departure& departure) {
  std::stop_source asked_once;
  asked_once.request_stop();
  return departure.AwaitUnless(asked_once.get_token());
}

void TestANewLinkStartsOnlyOnceTheOneBeforeItHasGone() {
  PhoneNotes saved;
  saved.ChooseHub();
  const TemporaryDirectory files;
  mobile::PhoneNotes phone(files.path(), "Test phone", [] {});
  Expect(!phone.Prepare().has_value(), "the notes folder is made");
  const std::string hub_id = Call(mi_hosts_list(saved.fixture.hosts().c_str()))["hosts"].AsArray().front()["id"].AsString();
  std::shared_ptr<project::remote::NotesSyncLink::Departure> first_gone;
  std::atomic<int> gone_when_the_next_connected{-1};
  const auto hub = [&] {
    project::remote::NotesHubConnector connect = project::remote::NotesHubOverStream(
        {.opener = mobile::OpenerForSavedHost(saved.fixture.hosts(), hub_id, saved.fixture.UnwrappedKey("background")),
         .hello = project::remote::MobileHello("test")});
    return mobile::PhoneNotes::Hub{
        .name = "hub",
        .connect = [&, connect = std::move(connect)](project::remote::NotesHubConnection::Listener listener) {
          if (first_gone != nullptr) {
            gone_when_the_next_connected = HasGone(*first_gone) ? 1 : 0;
          }
          return connect(std::move(listener));
        }};
  };
  phone.SyncWith(hub());
  std::shared_ptr<mobile::PhoneNotes::Link> in_use = phone.link();
  first_gone = in_use->Gone();
  std::thread linking_again([&] { phone.SyncWith(hub()); });
  const mobile::PhoneNotes::Link* first = in_use.get();
  Await([&] { return phone.link().get() != first; }, "the notes let go of their first link");
  in_use.reset();
  linking_again.join();
  Expect(gone_when_the_next_connected == 1,
         "a call that still used the first link kept it alive, and the next link waited for it to go");
  phone.StopSync();
  Expect(phone.link() == nullptr, "unlinked, the notes hold no link");
}

void TestANoteDeletedOnTheHubIsRecentlyDeletedAndComesBack() {
  PhoneNotes phone;
  phone.ChooseHub();
  WriteFile(phone.hub / "Work" / "plan.md", "plan\n");
  WriteFile(phone.hub / "Work" / "other.md", "other\n");
  Expect(phone.Open()["ok"].AsBool() && phone.Synced(), [&] { return "the phone syncs:\n" + phone.Describe(); });
  const auto before = std::chrono::system_clock::now() - std::chrono::minutes(1);
  fs::remove(phone.hub / "Work" / "plan.md");
  mi_notes_sync(phone.get());
  Expect(phone.Wait([&](const JsonValue&) { return !fs::exists(phone.notes() / "Work" / "plan.md"); }),
         [&] { return "the hub's delete reaches the phone:\n" + phone.Describe(); });
  const JsonValue listed = Call(mi_notes_deleted(phone.get()));
  const auto& deleted = listed["deleted"].AsArray();
  Expect(deleted.size() == 1, "the note is in Recently deleted: " + util::SerializeJson(listed));
  if (deleted.size() != 1) {
    return;
  }
  Expect(deleted[0]["name"].AsString() == "plan" && deleted[0]["folder"].AsString() == "Work" &&
             !deleted[0]["is_folder"].AsBool(),
         "with its name and the folder it was in: " + util::SerializeJson(listed));
  Expect(deleted[0]["deleted_ms"].AsInt() >=
             std::chrono::duration_cast<std::chrono::milliseconds>(before.time_since_epoch()).count(),
         "and the day it was deleted");
  Expect(Call(mi_notes_restore(phone.get(), deleted[0]["id"].AsString().c_str()))["ok"].AsBool(), "it is restored");
  Expect(ReadFile(phone.notes() / "Work" / "plan.md") == "plan\n", "at its path, with its text");
  Expect(phone.Wait([&](const JsonValue&) { return fs::exists(phone.hub / "Work" / "plan.md"); }),
         [&] { return "and it returns to the hub:\n" + phone.Describe(); });
  Expect(ReadFile(phone.hub / "Work" / "other.md") == "other\n", "the folder's other note was never touched");
}

void TestAHeldMassDeleteIsDoneWhenTheUserAgrees() {
  PhoneNotes phone;
  WithHeldDeletes(phone);
  mi_notes_approve_held_deletes(phone.get());
  Expect(phone.Wait([&](const JsonValue& now) {
    return now["sync"]["held_deletes"].AsInt() == 0 && !fs::exists(phone.notes() / "note0.md");
  }),
         [&] { return "the agreed deletion is done:\n" + phone.Describe(); });
  Expect(phone.Synced(), [&] { return "the phone settles:\n" + phone.Describe(); });
  Expect(fs::exists(phone.deleted() / "note0.md"), "the notes are among the recently deleted");
}

void TestAHeldMassDeleteIsUndoneWhenTheUserKeepsTheNotes() {
  PhoneNotes phone;
  WithHeldDeletes(phone);
  mi_notes_keep_held_deletes(phone.get());
  Expect(phone.Wait([&](const JsonValue& now) {
    return now["sync"]["state"].AsString() == "synced" && now["sync"]["held_deletes"].AsInt() == 0 && now["sync"]["waiting"].AsInt() == 0 &&
           fs::exists(phone.hub / "note39.md") && fs::exists(phone.hub / "note0.md");
  }),
         [&] { return "the kept notes return to the hub:\n" + phone.Describe(); });
  Expect(fs::exists(phone.notes() / "note0.md"), "and stay on the phone");
}

struct Files {
  TemporaryDirectory dir;
  MiNotes* notes = nullptr;
  fs::path root = dir.path() / "notes";
  fs::path deleted = dir.path() / "recently-deleted" / "files";

  Files() { Expect(Call(mi_notes_open(dir.path().c_str(), "Test phone", &notes))["ok"].AsBool(), "the notes open"); }
  ~Files() { mi_notes_close(notes); }
  Files(const Files&) = delete;
  Files& operator=(const Files&) = delete;

  std::string List(const char* folder) const {
    const JsonValue listing = Call(mi_notes_list(notes, folder));
    std::string text;
    for (const JsonValue& entry : listing["folders"].AsArray()) {
      text += entry.AsString() + "/ ";
    }
    for (const JsonValue& entry : listing["notes"].AsArray()) {
      text += entry["name"].AsString() + " ";
    }
    return text;
  }
};

void ExpectDone(const JsonValue& answer, const std::string& what) {
  Expect(answer["ok"].AsBool(), what + ": " + answer["error"].AsString());
}

void ExpectRefused(const JsonValue& answer, std::string_view why) {
  Expect(!answer["ok"].AsBool() && answer["error"].AsString() == why, "refused with the desktop's reason: " + answer["error"].AsString());
}

void TestFoldersComeByNameAndThenNotesNewestFirst() {
  Files files;
  const auto now = fs::file_time_type::clock::now();
  for (const auto& [name, age] : {std::pair{"old", 3}, std::pair{"new", 1}, std::pair{"middle", 2}}) {
    WriteFile(files.root / (std::string(name) + ".md"), "x\n");
    fs::last_write_time(files.root / (std::string(name) + ".md"), now - std::chrono::hours(age));
  }
  fs::create_directories(files.root / "Work");
  fs::create_directories(files.root / "home");
  fs::create_directories(files.root / "attachments");
  Expect(files.List("") == "home/ Work/ new middle old ", "the desktop's order: " + files.List(""));
  Expect(files.List("../..").empty(), "nothing outside the notes is listed");
}

void TestTheFilterSearchesNamesAndTextOfTheWholeTree() {
  Files files;
  WriteFile(files.root / "Work" / "plan.md", "call the plumber\n");
  WriteFile(files.root / "plumbing.md", "pipes\n");
  WriteFile(files.root / "other.md", "nothing\n");
  const JsonValue found = Call(mi_notes_find(files.notes, "PLUMB"));
  std::map<std::string, std::string> lines;
  for (const JsonValue& note : found["notes"].AsArray()) {
    lines[note["folder"].AsString() + "/" + note["name"].AsString()] = note["line"].AsString();
  }
  Expect(lines == std::map<std::string, std::string>{{"Work/plan", "call the plumber"}, {"/plumbing", ""}},
         "a match by text shows its line: " + util::SerializeJson(found));
}

void TestNotesAndFoldersAreMadeRenamedAndMoved() {
  Files files;
  ExpectDone(Call(mi_notes_create_folder(files.notes, "", "Work")), "a folder is made");
  ExpectDone(Call(mi_notes_create(files.notes, "Work", "plan")), "a note is made in it");
  ExpectDone(Call(mi_notes_rename(files.notes, "Work/plan.md", "roadmap")), "the note is renamed");
  Expect(files.List("Work") == "roadmap ", "under its new name: " + files.List("Work"));
  WriteFile(files.root / "Work" / "attachments" / "a.png", "png");
  WriteFile(files.root / "Work" / "roadmap.md", "![](attachments/a.png)\n");
  ExpectDone(Call(mi_notes_move(files.notes, "Work/roadmap.md", "")), "the note is moved");
  Expect(fs::exists(files.root / "roadmap.md") && fs::exists(files.root / "attachments" / "a.png"),
         "with its attachment");
  ExpectDone(Call(mi_notes_create_folder(files.notes, "", "Home")), "a second folder is made");
  ExpectDone(Call(mi_notes_move(files.notes, "Home", "Work")), "a folder is moved");
  ExpectDone(Call(mi_notes_rename(files.notes, "Work", "Office")), "a folder with folders is renamed");
  Expect(Call(mi_notes_folders(files.notes))["folders"].AsArray().size() == 2 &&
             fs::is_directory(files.root / "Office" / "Home"),
         "and takes them along");
}

void TestTheDesktopsNameRulesHold() {
  Files files;
  WriteFile(files.root / "plan.md", "x\n");
  fs::create_directories(files.root / "Work" / "Deep");
  ExpectRefused(Call(mi_notes_create(files.notes, "", "plan")), "A note named “plan” already exists here.");
  ExpectRefused(Call(mi_notes_create(files.notes, "", "a/b")), "A note's name cannot contain a slash.");
  ExpectRefused(Call(mi_notes_create(files.notes, "", "")), "Type a name for the note.");
  const std::string with_nul("cut\0here", 8);
  Expect(!Call(mi_notes_create(files.notes, "", with_nul))["ok"].AsBool() && !fs::exists(files.root / "cut.md"),
         "a name with a NUL character is refused, not cut at it");
  Expect(!Call(mi_notes_create_folder(files.notes, "", with_nul))["ok"].AsBool() && !fs::exists(files.root / "cut"),
         "and so is a folder's");
  ExpectRefused(Call(mi_notes_create_folder(files.notes, "", "attachments")),
                "A folder cannot be named “attachments”: that name holds a folder's attachments.");
  ExpectRefused(Call(mi_notes_move(files.notes, "Work", "Work/Deep")), "A folder cannot be moved into itself.");
  ExpectRefused(Call(mi_notes_move(files.notes, "plan.md", "")), "“plan” is already in Notes.");
  WriteFile(files.dir.path() / "outside.md", "x\n");
  ExpectRefused(Call(mi_notes_delete(files.notes, "../outside.md")), "It is not there any more.");
  ExpectRefused(Call(mi_notes_delete(files.notes, "")), "It is not there any more.");
  Expect(fs::exists(files.dir.path() / "outside.md"), "and nothing outside the notes is touched");
}

void TestADeletedNoteGoesToRecentlyDeletedWithItsOwnAttachments() {
  Files files;
  WriteFile(files.root / "attachments" / "own.png", "png");
  WriteFile(files.root / "attachments" / "shared.png", "png");
  WriteFile(files.root / "a.md", "![](attachments/own.png) ![](attachments/shared.png)\n");
  WriteFile(files.root / "b.md", "![](attachments/shared.png)\n");
  WriteFile(files.root / "Work" / "c.md", "c\n");
  ExpectDone(Call(mi_notes_delete(files.notes, "a.md")), "the note is deleted");
  Expect(fs::exists(files.deleted / "a.md") && fs::exists(files.deleted / "own.png"), "both can be restored");
  Expect(fs::exists(files.root / "attachments" / "shared.png"), "an attachment another note uses stays");
  ExpectDone(Call(mi_notes_delete(files.notes, "Work")), "a folder is deleted");
  Expect(fs::exists(files.deleted / "Work" / "c.md") && files.List("") == "b ", "with its notes: " + files.List(""));
}

void TestANoteIsRenderedWithItsImagesAndTasks() {
  Files files;
  WriteFile(files.root / "attachments" / "a.png", "png");
  WriteFile(files.dir.path() / "outside.png", "png");
  WriteFile(files.root / "n.md",
            "# Title\n\nplain **bold** [site](https://example.org)\n\n- [ ] one\n- [x] two\n\n"
            "![pic](attachments/a.png)\n\n![no](../outside.png)\n\n|a|b|\n|:-:|--:|\n|1|2|\n");
  const JsonValue note = Call(mi_notes_read(files.notes, "n.md"));
  const auto& blocks = note["blocks"].AsArray();
  Expect(blocks.size() == 7, "every block is there: " + util::SerializeJson(note));
  Expect(blocks[0]["kind"].AsString() == "heading" && blocks[0]["level"].AsInt() == 1, "the heading");
  const auto& runs = blocks[1]["lines"].AsArray().front().AsArray();
  Expect(runs.size() == 4 && runs[1]["strong"].AsBool() && runs[3]["link"].AsString() == "https://example.org",
         "the styles and the link: " + util::SerializeJson(blocks[1]));
  Expect(blocks[2]["marker"].AsString() == "task_open" && blocks[2]["source_text"].AsString() == "- [ ] one" &&
             blocks[3]["marker"].AsString() == "task_done",
         "the tasks");
  Expect(blocks[4]["image"].AsString() == (files.root / "attachments" / "a.png").string() &&
             blocks[5]["image"].AsString().empty(),
         "an image inside the notes and none outside them");
  Expect(blocks[6]["aligns"].AsArray().size() == 2 && blocks[6]["lines"].AsArray().size() == 4, "the table's cells");
  Expect(!Call(mi_notes_read(files.notes, "../outside.png"))["ok"].AsBool(), "nothing outside is read");
}

void TestATaskIsTickedOnlyWhereItStillIs() {
  Files files;
  const fs::path note = files.root / "n.md";
  const std::string head = "[a] first\r\n\r\n> - [ ] quoted [x]\r\n1. [X] done\r\n";
  WriteFile(note, head + "```\n- [ ] code\n```\n");
  const auto toggle = [&](int line, const char* shown) {
    return Call(mi_notes_toggle_task(files.notes, "n.md", line, std::string_view(shown)));
  };
  ExpectDone(toggle(2, "> - [ ] quoted [x]"), "a quoted task is ticked");
  ExpectDone(toggle(3, "1. [X] done"), "a numbered task is unticked");
  Expect(ReadFile(note) == "[a] first\r\n\r\n> - [x] quoted [x]\r\n1. [ ] done\r\n```\n- [ ] code\n```\n",
         "only the two marks changed: " + ReadFile(note));
  ExpectRefused(toggle(2, "> - [ ] quoted [x]"), "The note changed. Try again.");
  ExpectRefused(toggle(5, "- [ ] code"), "The note changed. Try again.");
  ExpectRefused(toggle(99, ""), "The note changed. Try again.");
  ExpectRefused(toggle(-1, ""), "The note changed. Try again.");
  ExpectRefused(toggle(-1, "[a] first"), "The note changed. Try again.");
}

void TestASaveMergesWhatChangedMeanwhile() {
  Files files;
  const fs::path note = files.root / "n.md";
  const auto save = [&](const char* base, const char* text) {
    return Call(mi_notes_save(files.notes, "n.md", std::string_view(base), std::string_view(text)));
  };
  WriteFile(note, "one\ntwo\nthree\n");
  Expect(save("one\ntwo\nthree\n", "ONE\ntwo\nthree\n")["text"].AsString() == "ONE\ntwo\nthree\n", "a plain save");
  WriteFile(note, "ONE\ntwo\nTHREE\n");
  const JsonValue merged = save("ONE\ntwo\nthree\n", "ONE!\ntwo\nthree\n");
  Expect(merged["text"].AsString() == "ONE!\ntwo\nTHREE\n" && ReadFile(note) == "ONE!\ntwo\nTHREE\n",
         "a change elsewhere is merged and told: " + util::SerializeJson(merged));
  fs::remove(note);
  ExpectDone(save("ONE!\ntwo\nTHREE\n", "still mine\n"), "a note removed meanwhile is written again");
  Expect(ReadFile(note) == "still mine\n", "with the text being edited");
  Expect(!Call(mi_notes_save(files.notes, "../x.md", std::string_view(""), std::string_view("x")))["ok"].AsBool() && !fs::exists(files.dir.path() / "x.md"),
         "nothing outside the notes is written");
}

void TestASaveThatLandedIsKnownAfterTheNoteChangedAgain() {
  Files files;
  const fs::path note = files.root / "n.md";
  const auto was_saved = [&](const char* base, const char* text) {
    return mi_notes_was_saved(files.notes, "n.md", std::string_view(base), std::string_view(text)) != 0;
  };
  const auto sync = project::notes::NotesSyncOptions("Test phone", files.root, files.dir.path() / "trash");
  const auto pull = [&](const std::string& text) {
    Expect(sync.policy.before_replace("n.md", note).empty(), "a pull keeps the version it replaces");
    WriteFile(note, text);
  };
  WriteFile(note, "first\n");
  Expect(!was_saved("first\n", "mine\n"), "a save that never landed is not there");
  WriteFile(note, "mine\n");
  Expect(was_saved("first\n", "mine\n"), "the note holds the saved text");
  pull("theirs\n");
  Expect(was_saved("first\n", "mine\n"), "the version the pull replaced is the saved text");
  Expect(!was_saved("theirs\n", "mine\n"), "going back to an older text is an edit that is not saved yet");
  pull("theirs again\n");
  Expect(!was_saved("theirs\n", "mine\n"), "also when the note changed after the edit began");
  Expect(!was_saved("first\n", "other\n"), "a text no version holds was never saved");
  Expect(mi_notes_was_saved(files.notes, "../x.md", std::string_view(""), std::string_view("x")) == 0,
         "nothing outside the notes is read");
}

void TestANoteWithBytesThatAreNotTextIsSavedWhereItWasEdited() {
  Files files;
  const fs::path note = files.root / "n.md";
  WriteFile(note, "caf\xE9\nsecond\n");
  const std::string shown = mobile::ShownText(Call(mi_notes_read(files.notes, "n.md"))["text"].AsString());
  Expect(shown == "caf\xEF\xBF\xBD\nsecond\n", "the byte that is no text is shown as the replacement character");
  JsonValue saved = Call(mi_notes_save(files.notes, "n.md", std::string_view(shown), std::string_view("caf\xEF\xBF\xBD\nSECOND\n")));
  Expect(saved["copy"].AsString().empty() && ReadFile(note) == "caf\xE9\nSECOND\n",
         "an edit elsewhere keeps the line as it is on disk: " + util::SerializeJson(saved));
  const std::string again = mobile::ShownText(saved["text"].AsString());
  saved = Call(mi_notes_save(files.notes, "n.md", std::string_view(again), std::string_view("caf\xC3\xA9\nSECOND\n")));
  Expect(saved["copy"].AsString().empty() && ReadFile(note) == "caf\xC3\xA9\nSECOND\n",
         "an edit of that line is saved, not kept as a conflict: " + util::SerializeJson(saved));
  WriteFile(note, "- [ ] caf\xE9\n");
  ExpectDone(Call(mi_notes_toggle_task(files.notes, "n.md", 0, std::string_view("- [ ] caf\xEF\xBF\xBD"))), "its task is ticked");
  Expect(ReadFile(note) == "- [x] caf\xE9\n", "and only the box changes");
}

void TestANoteWithANulByteIsSavedWhole() {
  Files files;
  const fs::path note = files.root / "n.md";
  using namespace std::string_literals;
  WriteFile(note, "a\0b\nsecond\n- [ ] c\0d\n"s);
  const std::string shown = Call(mi_notes_read(files.notes, "n.md"))["text"].AsString();
  Expect(shown == "a\0b\nsecond\n- [ ] c\0d\n"s, "the note is read with its NUL bytes");
  const std::string edited = "a\0b\nSECOND\n- [ ] c\0d\n"s;
  const JsonValue saved = Call(mi_notes_save(files.notes, "n.md", std::string_view(shown), std::string_view(edited)));
  Expect(saved["copy"].AsString().empty() && ReadFile(note) == edited,
         "the text after a NUL byte is saved: " + util::SerializeJson(saved));
  const std::string task = "- [ ] c\0d"s;
  ExpectDone(Call(mi_notes_toggle_task(files.notes, "n.md", 2, std::string_view(task))), "a task with one is ticked");
  ExpectDone(Call(mi_notes_append(files.notes, "n.md", std::string_view(task))), "and text with one is added");
  Expect(ReadFile(note) == "a\0b\nSECOND\n- [x] c\0d\n\n- [ ] c\0d\n"s, "whole");
}

void TestAnEditOfShownTextChangesOnlyTheBytesItTouched() {
  const std::string bytes = "\xE9t\xC3\xA9 \xFF\xFE fin";
  const std::string shown = mobile::ShownText(bytes);
  Expect(shown == "\xEF\xBF\xBDt\xC3\xA9 \xEF\xBF\xBD\xEF\xBF\xBD fin", "each byte that is no text is shown replaced");
  const auto edited = [&](const std::string& text) { return mobile::WithShownEdit(bytes, shown, text); };
  Expect(edited(shown) == bytes, "no edit changes nothing");
  Expect(edited(shown + "!") == bytes + "!", "text is added at the end");
  Expect(edited("> " + shown) == "> " + bytes, "and at the start");
  Expect(edited("\xEF\xBF\xBDt\xC3\xA8 \xEF\xBF\xBD\xEF\xBF\xBD fin") == "\xE9t\xC3\xA8 \xFF\xFE fin",
         "a letter that shares its first byte with the one before is replaced whole");
  Expect(edited("\xEF\xBF\xBDt\xC3\xA9 \xEF\xBF\xBD fin") == "\xE9t\xC3\xA9 \xFF fin",
         "one of two replaced bytes is removed");
  Expect(edited("ete \xEF\xBF\xBD\xEF\xBF\xBD fin") == "ete \xFF\xFE fin", "a replaced byte is typed over");
  Expect(edited("") == "" && mobile::WithShownEdit("", "", "new") == "new", "everything is removed or added");
}

void TestASaveThatClashesKeepsBothTexts() {
  Files files;
  fs::create_directories(files.root / "Work");
  const fs::path note = files.root / "Work" / "n.md";
  std::vector<std::string> copies;
  for (const char* mine : {"mine\n", "mine too\n"}) {
    WriteFile(note, "theirs\n");
    const JsonValue saved = Call(mi_notes_save(files.notes, "Work/n.md", std::string_view("first\n"), std::string_view(mine)));
    Expect(saved["text"].AsString() == "theirs\n" && ReadFile(note) == "theirs\n",
           "the note holds the other text: " + util::SerializeJson(saved));
    copies.push_back(saved["copy"].AsString());
    Expect(ReadFile(files.root / copies.back()) == mine, "the copy holds this phone's");
  }
  Expect(copies[0].starts_with("Work/n (conflict, Test phone, ") && copies[0] != copies[1],
         "named as sync names them: " + copies[0] + ", " + copies[1]);
}

void TestADeletedNoteComesBackWithItsAttachments() {
  Files files;
  WriteFile(files.root / "Work" / "attachments" / "a b.png", "png");
  WriteFile(files.root / "Work" / "n ä.md", "![](attachments/a%20b.png)\n");
  WriteFile(files.root / "Old" / "Deep" / "d.md", "d\n");
  ExpectDone(Call(mi_notes_delete(files.notes, "Work/n ä.md")), "the note is deleted");
  ExpectDone(Call(mi_notes_delete(files.notes, "Old")), "and a folder");
  const JsonValue answer = Call(mi_notes_deleted(files.notes));
  std::map<std::string, std::string> places;
  for (const JsonValue& item : answer["deleted"].AsArray()) {
    places[item["name"].AsString()] = item["folder"].AsString() + (item["is_folder"].AsBool() ? "/" : "");
    ExpectDone(Call(mi_notes_restore(files.notes, item["id"].AsString().c_str())), "it is restored");
  }
  Expect(places == std::map<std::string, std::string>{{"n ä", "Work"}, {"Old", "/"}},
         "the list names both and not the attachment: " + util::SerializeJson(answer));
  Expect(fs::exists(files.root / "Work" / "n ä.md") && fs::exists(files.root / "Work" / "attachments" / "a b.png") &&
             fs::exists(files.root / "Old" / "Deep" / "d.md"),
         "everything is back");
  Expect(Call(mi_notes_deleted(files.notes))["deleted"].AsArray().empty() && fs::is_empty(files.deleted),
         "and nothing is left in the list");
  ExpectRefused(Call(mi_notes_restore(files.notes, "../../notes")), "It is not there any more.");
}

void TestARestoredNoteDoesNotReplaceAnother() {
  Files files;
  WriteFile(files.root / "n.md", "old\n");
  ExpectDone(Call(mi_notes_delete(files.notes, "n.md")), "the note is deleted");
  WriteFile(files.root / "n.md", "new\n");
  ExpectDone(Call(mi_notes_restore(files.notes, "n.md")), "and restored");
  Expect(ReadFile(files.root / "n.md") == "new\n" && ReadFile(files.root / "n 2.md") == "old\n", "under a free name");
}

void PutInTrash(const Files& files, const std::string& id, const fs::path& deleted_from,
                const std::string& year = "2126") {
  WriteFile(files.deleted / id, "old\n");
  WriteFile(files.deleted.parent_path() / "info" / (id + ".trashinfo"),
            "[Trash Info]\nPath=" + deleted_from.string() + "\nDeletionDate=" + year + "-01-02T03:04:05\n");
}

void TestANoteWithTheLongestNameIsRestoredUnderAShorterOne() {
  Files files;
  const std::string a_umlaut = "\xC3\xA4";
  std::string stem;
  while (stem.size() < 252) {
    stem += a_umlaut;
  }
  WriteFile(files.root / (stem + ".md"), "new\n");
  PutInTrash(files, "long.md", files.root / (stem + ".md"));
  ExpectDone(Call(mi_notes_restore(files.notes, "long.md")), "the note is restored");
  Expect(ReadFile(files.root / (stem + ".md")) == "new\n", "the other note is kept");
  Expect(ReadFile(files.root / (stem.substr(0, 250) + " 2.md")) == "old\n", "the name is cut between two letters");
}

void TestANoteWithTheLongestNameIsDeletedAndRestored() {
  const Files files;
  const std::string name = std::string(250, 'n') + "\xC3\xA4.md";
  WriteFile(files.root / name, "one\n");
  ExpectDone(Call(mi_notes_delete(files.notes, name.c_str())), "the note is deleted");
  WriteFile(files.root / name, "two\n");
  ExpectDone(Call(mi_notes_delete(files.notes, name.c_str())), "and another of the same name");
  std::vector<std::string> restored;
  const JsonValue listed = Call(mi_notes_deleted(files.notes));
  for (const JsonValue& item : listed["deleted"].AsArray()) {
    Expect(item["name"].AsString() + ".md" == name, "the list shows the whole name: " + item["name"].AsString());
    ExpectDone(Call(mi_notes_restore(files.notes, item["id"].AsString().c_str())), "it is restored");
  }
  Expect(fs::exists(files.root / name) && fs::exists(files.root / (std::string(250, 'n') + " 2.md")),
         "the first under its whole name, the second under one that fits: " + files.List(""));
}

void TestARestoreThatCannotReadItsFolderSaysWhy() {
  Files files;
  fs::create_directory_symlink("loop", files.root / "loop");
  PutInTrash(files, "n.md", files.root / "loop" / "n.md");
  const JsonValue answer = Call(mi_notes_restore(files.notes, "n.md"));
  Expect(!answer["ok"].AsBool() && answer["error"].AsString().starts_with("Could not restore"),
         "the restore ends and is refused: " + util::SerializeJson(answer));
  Expect(ReadFile(files.deleted / "n.md") == "old\n", "the note stays in Recently deleted");
}

void TestARestoredFolderKeepsItsWholeName() {
  Files files;
  WriteFile(files.root / "Release 1.2" / "n.md", "old\n");
  ExpectDone(Call(mi_notes_delete(files.notes, "Release 1.2")), "the folder is deleted");
  fs::create_directories(files.root / "Release 1.2");
  ExpectDone(Call(mi_notes_restore(files.notes, "Release 1.2")), "and restored");
  Expect(ReadFile(files.root / "Release 1.2 2" / "n.md") == "old\n", "the number follows its whole name");
}

void TestDeletedNotesAreKeptForThirtyDays() {
  TemporaryDirectory dir;
  const fs::path trash = dir.path() / "recently-deleted";
  WriteFile(trash / "files" / "old.md", "old\n");
  WriteFile(trash / "info" / "old.md.trashinfo", "[Trash Info]\nPath=" + (dir.path() / "notes" / "old.md").string() +
                                                     "\nDeletionDate=2020-01-02T03:04:05\n");
  WriteFile(dir.path() / "notes" / "new.md", "new\n");
  Expect(platform::MovePathToTrashFolder(trash, dir.path() / "notes" / "new.md", dir.path() / "notes" / "new.md").ok,
         "a note is deleted now");
  MiNotes* notes = nullptr;
  Expect(Call(mi_notes_open(dir.path().c_str(), "Test phone", &notes))["ok"].AsBool(), "the notes open");
  mi_notes_close(notes);
  Expect(!fs::exists(trash / "files" / "old.md") && !fs::exists(trash / "info" / "old.md.trashinfo"),
         "the old one is gone for good");
  Expect(fs::exists(trash / "files" / "new.md"), "the new one is kept");
}

void TestASharedTextAndPictureLandInANote() {
  Files files;
  WriteFile(files.dir.path() / "incoming", "png");
  const auto attach = [&](const char* note, const char* name) {
    return Call(mi_notes_attach(files.notes, note, (files.dir.path() / "incoming").c_str(), name));
  };
  ExpectDone(Call(mi_notes_append(files.notes, "notes.md", std::string_view("first"))), "the quick note is made when it is missing");
  const JsonValue first = attach("notes.md", "my photo.png");
  const JsonValue second = attach("notes.md", "my photo.png");
  ExpectDone(first, "a picture is stored");
  ExpectDone(second, "and another of the same name");
  ExpectDone(Call(mi_notes_append(files.notes, "notes.md", std::string_view(first["link"].AsString()))), "its link is added");
  Expect(ReadFile(files.root / "notes.md") == "first\n\n" + first["link"].AsString() + "\n",
         "each in its own paragraph: " + ReadFile(files.root / "notes.md"));
  Expect(first["link"].AsString() != second["link"].AsString() &&
             fs::exists(files.root / "attachments" / "my photo.png"),
         "neither picture replaces the other");
  const JsonValue shown = Call(mi_notes_read(files.notes, "notes.md"));
  Expect(shown["blocks"].AsArray().back()["image"].AsString() ==
             (files.root / "attachments" / "my photo.png").string(),
         "and the note shows it: " + util::SerializeJson(shown));
  ExpectDone(attach("notes.md", "../../escaped.png"), "a name with folders in it is stored");
  Expect(!fs::exists(files.dir.path() / "escaped.png") && !fs::exists(files.root / "escaped.png"),
         "only among the attachments");
  ExpectRefused(attach("../x.md", "a.png"), "It is not there any more.");
  ExpectRefused(Call(mi_notes_append(files.notes, "../x.md", std::string_view("t"))), "It is not there any more.");
}

mobile::NoteRewrite AddLineWhile(const fs::path& note, const std::function<void(int)>& meanwhile) {
  int reads = 0;
  return mobile::RewriteNote(project::LocalFileWriteGate(), note, [&](const std::optional<std::string>& current) {
    meanwhile(++reads);
    return std::optional(current.value_or("") + "mine\n");
  });
}

void TestAChangeThatArrivesWhileANoteIsWrittenIsKept() {
  const Files files;
  const fs::path note = files.root / "n.md";
  WriteFile(note, "- [ ] a\n");
  const mobile::NoteRewrite pulled = AddLineWhile(note, [&](int read) {
    if (read == 1) {
      WriteFile(note, "- [x] a\n");
    }
  });
  Expect(pulled.outcome == mobile::NoteRewrite::Outcome::Saved && ReadFile(note) == "- [x] a\nmine\n",
         "a change of the same length is read again: " + ReadFile(note));

  const fs::path made = files.root / "Work" / "made.md";
  const mobile::NoteRewrite created = AddLineWhile(made, [&](int read) {
    if (read == 1) {
      WriteFile(made, "theirs\n");
    }
  });
  Expect(created.outcome == mobile::NoteRewrite::Outcome::Saved && ReadFile(made) == "theirs\nmine\n",
         "and so is a note made meanwhile: " + ReadFile(made));

  const mobile::NoteRewrite endless =
      AddLineWhile(note, [&](int read) { WriteFile(note, std::to_string(read) + "\n"); });
  Expect(endless.outcome == mobile::NoteRewrite::Outcome::Failed && endless.error == project::ChangedUnseenError() &&
             ReadFile(note) != endless.text,
         "a note that never holds still is left alone");
}

void TestChangesMadeInTheAppReachTheHub() {
  PhoneNotes phone;
  phone.ChooseHub();
  WriteFile(phone.hub / "old.md", "old\n");
  WriteFile(phone.hub / "gone.md", "gone\n");
  Expect(phone.Open()["ok"].AsBool() && phone.Synced(), [&] { return "the phone syncs:\n" + phone.Describe(); });
  Expect(phone.status["revision"].AsInt() > 0, "the app is told that the notes on the phone changed");
  ExpectDone(Call(mi_notes_create_folder(phone.get(), "", "Work")), "a folder is made");
  ExpectDone(Call(mi_notes_create(phone.get(), "Work", "new")), "a note is made");
  ExpectDone(Call(mi_notes_move(phone.get(), "old.md", "Work")), "a note is moved");
  ExpectDone(Call(mi_notes_delete(phone.get(), "gone.md")), "a note is deleted");
  mi_notes_sync(phone.get());
  Expect(phone.Wait([&](const JsonValue& now) {
    return now["sync"]["state"].AsString() == "synced" && now["sync"]["waiting"].AsInt() == 0 &&
           fs::exists(phone.hub / "Work" / "new.md") && fs::exists(phone.hub / "Work" / "old.md") &&
           !fs::exists(phone.hub / "old.md") && !fs::exists(phone.hub / "gone.md");
  }),
         [&] { return "the hub has all four changes:\n" + phone.Describe(); });
}

namespace notes = project::notes;

constexpr long long kThursdayAtTen = 1'797'501'600;
constexpr long long kHour = 60 * 60;

class InTimeZone {
 public:
  explicit InTimeZone(const char* zone) : env_("TZ", zone) {}

 private:
  struct ReadAgain {
    ReadAgain() = default;
    ReadAgain(const ReadAgain&) = delete;
    ReadAgain& operator=(const ReadAgain&) = delete;
    ~ReadAgain() { ::tzset(); }
  };
  ReadAgain read_again_;
  ScopedEnvVar env_;
};

fs::path ReminderFile(const fs::path& root, std::string_view note) { return root / notes::ReminderFilePath(note); }

std::optional<notes::ReminderRecord> ReminderAt(const fs::path& root, std::string_view note) {
  return notes::ReadReminderFile(ReminderFile(root, note));
}

void PutReminder(const fs::path& root, std::string_view note, const notes::ReminderRecord& record) {
  Expect(notes::StoreReminderFile(project::LocalFileWriteGate(), root, note, record), "the reminder is on disk");
}

notes::ReminderRecord DueAt(long long due) {
  return notes::ReminderRecord{.due = due, .repeat = std::nullopt, .unseen = false, .changed = due - kHour};
}

std::string Listed(const Files& files, long long now) {
  std::string text;
  const JsonValue answer = Call(mi_notes_reminders(files.notes, now));
  for (const JsonValue& reminder : answer["reminders"].AsArray()) {
    text += reminder["note"].AsString() + (reminder["unseen"].AsBool() ? "! " : " ") + reminder["label"].AsString() + "\n";
  }
  return text;
}

struct Round {
  std::string unseen;
  long long next_due = 0;

  bool operator==(const Round&) const = default;
};

Round RingDue(MiNotes* notes, long long now) {
  const JsonValue answer = Call(mi_notes_ring_due(notes, now));
  Round round{.unseen = {}, .next_due = answer["next_due"].AsInt()};
  for (const JsonValue& reminder : answer["unseen"].AsArray()) {
    round.unseen += (reminder["rings"].AsBool() ? "rings " : "stays ") + reminder["note"].AsString() + "|" +
                    reminder["title"].AsString() + "|" + reminder["line"].AsString() + "\n";
  }
  return round;
}

void ExpectRound(const Round& got, const Round& wanted, const std::string& what) {
  Expect(got == wanted, what + ", not\n" + got.unseen + "next " + std::to_string(got.next_due));
}

void TestAReminderIsSetChangedAndRemoved() {
  const InTimeZone utc("UTC0");
  const Files files;
  WriteFile(files.root / "Work" / "plan.md", "plan\n");
  ExpectDone(Call(mi_notes_remind(files.notes, "Work/plan.md", "2h", kThursdayAtTen)), "a reminder is set");
  Expect(Listed(files, kThursdayAtTen) == "Work/plan.md 12:00\n", "it is pending: " + Listed(files, kThursdayAtTen));
  ExpectDone(Call(mi_notes_remind(files.notes, "Work/plan.md", "every weekday 9:00", kThursdayAtTen)), "and changed");
  Expect(Listed(files, kThursdayAtTen) == "Work/plan.md every weekday 09:00\n",
         "a note has one reminder: " + Listed(files, kThursdayAtTen));
  ExpectRefused(Call(mi_notes_remind(files.notes, "Work/plan.md", "today 9:00", kThursdayAtTen)),
                "That time has already passed.");
  ExpectRefused(Call(mi_notes_remind(files.notes, "Work/plan.md", " ", kThursdayAtTen)),
                notes::DescribeWhenRefusal(notes::WhenRefusal::Empty));
  ExpectRefused(Call(mi_notes_remind(files.notes, "Work", "2h", kThursdayAtTen)), "It is not there any more.");
  ExpectRefused(Call(mi_notes_remind(files.notes, "../plan.md", "2h", kThursdayAtTen)), "It is not there any more.");
  Expect(Listed(files, kThursdayAtTen) == "Work/plan.md every weekday 09:00\n", "a refusal changes nothing");
  ExpectDone(Call(mi_notes_remove_reminder(files.notes, "Work/plan.md", kThursdayAtTen)), "it is removed");
  Expect(Listed(files, kThursdayAtTen).empty() && !fs::exists(ReminderFile(files.root, "Work/plan.md")),
         "and leaves no file");
}

void TestTheChoicesAndThePreviewAreTheDesktops() {
  const InTimeZone utc("UTC0");
  const JsonValue answer = Call(mi_reminder_choices());
  const auto& choices = answer["choices"].AsArray();
  Expect(choices.size() == notes::kReminderChoices.size(), "every choice of the desktop's menu is offered");
  for (std::size_t i = 0; i < choices.size(); ++i) {
    Expect(choices[i]["label"].AsString() == notes::kReminderChoices[i].label &&
               notes::ParseReminderWhen(choices[i]["when"].AsString(), kThursdayAtTen).refusal == notes::WhenRefusal::None,
           "with a time that can be set: " + util::SerializeJson(choices[i]));
  }
  Expect(Call(mi_reminder_preview("Work/plan.md", "tomorrow 9:00", kThursdayAtTen))["text"].AsString() ==
             "Reminds about plan on Fri 18 Dec, 09:00.",
         "a time is previewed for the note");
  Expect(Call(mi_reminder_preview("Work/plan.md", "tomo", kThursdayAtTen))["text"].AsString().starts_with(
             "When should plan remind you? For example "),
         "and a time that is not read yet shows the examples");
}

void TestATooManiethReminderIsRefused() {
  const Files files;
  for (std::size_t i = 0; i <= notes::kMaxReminderFiles; ++i) {
    WriteFile(files.root / ("n" + std::to_string(i) + ".md"), "x\n");
  }
  for (std::size_t i = 0; i < notes::kMaxReminderFiles; ++i) {
    PutReminder(files.root, "n" + std::to_string(i) + ".md", DueAt(kThursdayAtTen + kHour));
  }
  const std::string one_more = "n" + std::to_string(notes::kMaxReminderFiles) + ".md";
  ExpectRefused(Call(mi_notes_remind(files.notes, one_more, "2h", kThursdayAtTen)), notes::kTooManyReminders);
  ExpectDone(Call(mi_notes_remind(files.notes, "n0.md", "2h", kThursdayAtTen)), "one that is set can be changed");
}

void TestADueReminderRingsOnceAndTheNextIsArmed() {
  const InTimeZone utc("UTC0");
  const Files files;
  WriteFile(files.root / "plan.md", "\n# Ship the release\n");
  WriteFile(files.root / "later.md", "later\n");
  ExpectRound(RingDue(files.notes, kThursdayAtTen), {}, "without a reminder there is nothing to arm");
  Expect(!fs::exists(files.root / ".sync"), "and nothing is written");
  PutReminder(files.root, "plan.md", DueAt(kThursdayAtTen));
  PutReminder(files.root, "later.md", DueAt(kThursdayAtTen + kHour));
  ExpectRound(RingDue(files.notes, kThursdayAtTen - 1), {.unseen = {}, .next_due = kThursdayAtTen},
              "before its time it is what is armed");
  ExpectRound(RingDue(files.notes, kThursdayAtTen),
              {.unseen = "rings plan.md|Reminder: plan|Ship the release\n", .next_due = kThursdayAtTen + kHour},
              "at its time it rings and the next one is armed");
  ExpectRound(RingDue(files.notes, kThursdayAtTen + 1),
              {.unseen = "stays plan.md|Reminder: plan|Ship the release\n", .next_due = kThursdayAtTen + kHour},
              "it stays until it is seen and does not ring again");
  Expect(Listed(files, kThursdayAtTen) == "later.md 11:00\nplan.md! \n" ||
             Listed(files, kThursdayAtTen) == "plan.md! \nlater.md 11:00\n",
         "the list says which one rang: " + Listed(files, kThursdayAtTen));
}

void TestAnOverdueReminderRingsOnceAndSaysWhenItWasDue() {
  const InTimeZone utc("UTC0");
  const Files files;
  WriteFile(files.root / "plan.md", "plan\n");
  PutReminder(files.root, "plan.md",
              {.due = kThursdayAtTen - kHour, .repeat = notes::ReminderRepeat{}, .unseen = false, .changed = 1});
  const long long tomorrow_at_nine = kThursdayAtTen + 23 * kHour;
  ExpectRound(RingDue(files.notes, kThursdayAtTen + 48 * kHour),
              {.unseen = "rings plan.md|Reminder: plan, was due Thu 17 Dec, 09:00|plan\n",
               .next_due = tomorrow_at_nine + 48 * kHour},
              "the phone was off for two days: one ring, and the missed ones are skipped");
}

void TestASnoozeAndASeenReminderAreWritten() {
  const Files files;
  WriteFile(files.root / "plan.md", "plan\n");
  const long long now = kThursdayAtTen + 60;
  ExpectDone(Call(mi_notes_snooze_reminder(files.notes, "plan.md", now)), "nothing rang, nothing is snoozed");
  Expect(!ReminderAt(files.root, "plan.md").has_value(), "and nothing is written");
  PutReminder(files.root, "plan.md", DueAt(kThursdayAtTen));
  ExpectDone(Call(mi_notes_see_reminder(files.notes, "plan.md", kThursdayAtTen - 1)), "the note is opened before its time");
  Expect(ReminderAt(files.root, "plan.md") == DueAt(kThursdayAtTen), "which keeps the pending reminder");
  (void)RingDue(files.notes, kThursdayAtTen);
  ExpectDone(Call(mi_notes_snooze_reminder(files.notes, "plan.md", now)), "the ring is snoozed");
  Expect(ReminderAt(files.root, "plan.md") == notes::ReminderRecord{.due = now + notes::kReminderSnoozeSeconds,
                                                                    .repeat = std::nullopt,
                                                                    .unseen = false,
                                                                    .changed = now},
         "for 15 minutes");
  ExpectRound(RingDue(files.notes, now), {.unseen = {}, .next_due = now + notes::kReminderSnoozeSeconds},
              "its notification goes and the snooze is armed");
  Expect(RingDue(files.notes, now + notes::kReminderSnoozeSeconds).unseen.starts_with("rings plan.md"), "it rings again");
  ExpectDone(Call(mi_notes_see_reminder(files.notes, "plan.md", now + kHour)), "and is seen");
  Expect(!fs::exists(ReminderFile(files.root, "plan.md")), "which forgets a reminder that is spent");
  ExpectRound(RingDue(files.notes, now + kHour), {}, "nothing is left to show or to arm");
}

void TestAReminderFollowsItsNote() {
  const InTimeZone utc("UTC0");
  const Files files;
  WriteFile(files.root / "plan.md", "plan\n");
  WriteFile(files.root / "Work" / "other.md", "other\n");
  const notes::ReminderRecord reminder = DueAt(kThursdayAtTen + kHour);
  PutReminder(files.root, "plan.md", reminder);
  ExpectDone(Call(mi_notes_rename(files.notes, "plan.md", "release")), "the note is renamed");
  ExpectDone(Call(mi_notes_move(files.notes, "release.md", "Work")), "and moved");
  ExpectDone(Call(mi_notes_rename(files.notes, "Work", "Office")), "and its folder is renamed");
  Expect(Listed(files, kThursdayAtTen) == "Office/release.md 11:00\n", "its reminder went along: " + Listed(files, kThursdayAtTen));
  ExpectDone(Call(mi_notes_delete(files.notes, "Office/release.md")), "the note is deleted");
  Expect(!fs::exists(ReminderFile(files.root, "Office/release.md")), "with its reminder");
  Expect(Call(mi_notes_deleted(files.notes))["deleted"].AsArray().size() == 1, "which Recently deleted does not list");
  ExpectRound(RingDue(files.notes, kThursdayAtTen + kHour), {}, "a deleted note does not ring");
  ExpectDone(Call(mi_notes_restore(files.notes, "release.md")), "the note is restored");
  Expect(ReminderAt(files.root, "Office/release.md") == reminder, "with its reminder");
  ExpectDone(Call(mi_notes_delete(files.notes, "Office")), "its folder is deleted");
  Expect(!fs::exists(files.root / notes::kRemindersFolder / "Office"), "with the reminders in it");
  ExpectDone(Call(mi_notes_restore(files.notes, "Office")), "and restored");
  Expect(ReminderAt(files.root, "Office/release.md") == reminder, "with them");
}

void TestARestoredNoteTakesNoReminderOfAnotherOne() {
  const Files files;
  WriteFile(files.root / "plan.md", "first\n");
  PutReminder(files.root, "plan.md", DueAt(kThursdayAtTen));
  ExpectDone(Call(mi_notes_delete(files.notes, "plan.md")), "a note with a reminder is deleted");
  PutInTrash(files, "plan later.md", files.root / "plan.md");
  ExpectDone(Call(mi_notes_restore(files.notes, "plan later.md")), "another of the same name is restored");
  Expect(!ReminderAt(files.root, "plan.md").has_value(), "the first one's reminder stays with the first");
  fs::remove(files.root / "plan.md");
  PutInTrash(files, "plan earlier.md", files.root / "plan.md", "2001");
  ExpectDone(Call(mi_notes_restore(files.notes, "plan earlier.md")), "and one that was deleted before both");
  Expect(!ReminderAt(files.root, "plan.md").has_value(), "takes no reminder of a later one");
  fs::remove(files.root / "plan.md");
  ExpectDone(Call(mi_notes_restore(files.notes, "plan.md")), "the first one is restored");
  Expect(ReminderAt(files.root, "plan.md") == DueAt(kThursdayAtTen), "with its own");
}

void TestReminderTimesFollowTheZoneThePhoneMovedTo() {
  const Files files;
  WriteFile(files.root / "plan.md", "plan\n");
  PutReminder(files.root, "plan.md", DueAt(kThursdayAtTen + kHour));
  {
    const InTimeZone utc("UTC0");
    Expect(Listed(files, kThursdayAtTen) == "plan.md 11:00\n", "in UTC: " + Listed(files, kThursdayAtTen));
  }
  const InTimeZone berlin("CET-1");
  Expect(::setenv("TZ", "JST-9", 1) == 0, "the phone lands in Tokyo while the app runs");
  const std::string there = Listed(files, kThursdayAtTen);
  Expect(there == "plan.md 20:00\n", "the same moment there: " + there);
  ExpectDone(Call(mi_notes_remind(files.notes, "plan.md", "21:00", kThursdayAtTen)), "a time is typed there");
  Expect(ReminderAt(files.root, "plan.md")->due == kThursdayAtTen + 2 * kHour, "and read there");
}

void TestRemindersTravelBothWays() {
  PhoneNotes phone;
  phone.ChooseHub();
  for (const char* name : {"set.md", "rang.md", "phone.md"}) {
    WriteFile(phone.hub / name, "text\n");
  }
  PutReminder(phone.hub, "set.md", DueAt(kThursdayAtTen));
  const notes::ReminderRecord rang = notes::RungReminder(DueAt(kThursdayAtTen - 1), kThursdayAtTen);
  PutReminder(phone.hub, "rang.md", rang);
  Expect(phone.Open()["ok"].AsBool() && phone.Synced(), [&] { return "the phone syncs:\n" + phone.Describe(); });
  const std::string first = RingDue(phone.get(), kThursdayAtTen).unseen;
  Expect(first.find("rings set.md") != std::string::npos, "a reminder set on the PC rings on the phone: " + first);
  Expect(first.find("rings rang.md") != std::string::npos, "and so does one the PC rang before the sync: " + first);
  Expect(RingDue(phone.get(), kThursdayAtTen + 1).unseen.find("rings") == std::string::npos, "each once");

  const auto on_hub = [&](std::string_view note) { return ReminderAt(phone.hub, note); };
  ExpectDone(Call(mi_notes_snooze_reminder(phone.get(), "set.md", kThursdayAtTen + 5)), "the phone snoozes");
  ExpectDone(Call(mi_notes_remind(phone.get(), "phone.md", "1h", kThursdayAtTen)), "and sets one");
  mi_notes_sync(phone.get());
  Expect(phone.Wait([&](const JsonValue&) {
    return on_hub("set.md") == notes::SnoozedReminder(notes::RungReminder(DueAt(kThursdayAtTen), kThursdayAtTen), kThursdayAtTen + 5) &&
           on_hub("phone.md").has_value();
  }),
         [&] { return "the PC follows both:\n" + phone.Describe(); });

  Expect(phone.Synced(), [&] { return "the phone settles:\n" + phone.Describe(); });
  fs::remove(ReminderFile(phone.hub, "rang.md"));
  mi_notes_sync(phone.get());
  Expect(phone.Wait([&](const JsonValue&) { return !fs::exists(ReminderFile(phone.notes(), "rang.md")); }),
         [&] { return "the PC saw its reminder:\n" + phone.Describe(); });
  Expect(RingDue(phone.get(), kThursdayAtTen + 6).unseen.empty(), "and the phone has none left to show");

  ExpectDone(Call(mi_notes_rename(phone.get(), "phone.md", "renamed")), "a note is renamed on the phone");
  ExpectDone(Call(mi_notes_delete(phone.get(), "set.md")), "and another deleted");
  mi_notes_sync(phone.get());
  Expect(phone.Wait([&](const JsonValue&) {
    return on_hub("renamed.md").has_value() && !fs::exists(ReminderFile(phone.hub, "phone.md")) &&
           !fs::exists(ReminderFile(phone.hub, "set.md"));
  }),
         [&] { return "their reminders follow on the hub:\n" + phone.Describe(); });
}

}

void RegisterMobileNotesTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MobileNotes/NotesNeedAHubAndTheBackgroundKey", TestNotesNeedAHubAndTheBackgroundKey);
  AddTest(tests, "MobileNotes/NotesSyncBothWaysOverTheBackgroundKey", TestNotesSyncBothWaysOverTheBackgroundKey);
  AddTest(tests, "MobileNotes/TheSameLinesChangedOnBothSidesAreKeptTwice",
          TestTheSameLinesChangedOnBothSidesAreKeptTwice);
  AddTest(tests, "MobileNotes/ANoteWhoseTextCannotBeKeptIsLeftAndToldUntilItCan",
          TestANoteWhoseTextCannotBeKeptIsLeftAndToldUntilItCan);
  AddTest(tests, "MobileNotes/InTheBackgroundOffWifiALargeAttachmentWaitsForWifi",
          TestInTheBackgroundOffWifiALargeAttachmentWaitsForWifi);
  AddTest(tests, "MobileNotes/InTheBackgroundOnWifiALargeAttachmentSyncs", [] { TestALargeAttachmentSyncs(true, true); });
  AddTest(tests, "MobileNotes/WithTheAppOpenALargeAttachmentSyncsOffWifi", [] { TestALargeAttachmentSyncs(false, false); });
  AddTest(tests, "MobileNotes/AWaitingAttachmentSyncsWhenTheAppIsOpened", TestAWaitingAttachmentSyncsWhenTheAppIsOpened);
  AddTest(tests, "MobileNotes/ANewLinkStartsOnlyOnceTheOneBeforeItHasGone",
          TestANewLinkStartsOnlyOnceTheOneBeforeItHasGone);
  AddTest(tests, "MobileNotes/UnlinkingEndsTheLinkAndLosesNoChange", TestUnlinkingEndsTheLinkAndLosesNoChange);
  AddTest(tests, "MobileNotes/ANoteDeletedOnTheHubIsRecentlyDeletedAndComesBack",
          TestANoteDeletedOnTheHubIsRecentlyDeletedAndComesBack);
  AddTest(tests, "MobileNotes/AHeldMassDeleteIsDoneWhenTheUserAgrees", TestAHeldMassDeleteIsDoneWhenTheUserAgrees);
  AddTest(tests, "MobileNotes/AHeldMassDeleteIsUndoneWhenTheUserKeepsTheNotes",
          TestAHeldMassDeleteIsUndoneWhenTheUserKeepsTheNotes);
  AddTest(tests, "MobileNotes/FoldersComeByNameAndThenNotesNewestFirst", TestFoldersComeByNameAndThenNotesNewestFirst);
  AddTest(tests, "MobileNotes/TheFilterSearchesNamesAndTextOfTheWholeTree", TestTheFilterSearchesNamesAndTextOfTheWholeTree);
  AddTest(tests, "MobileNotes/NotesAndFoldersAreMadeRenamedAndMoved", TestNotesAndFoldersAreMadeRenamedAndMoved);
  AddTest(tests, "MobileNotes/TheDesktopsNameRulesHold", TestTheDesktopsNameRulesHold);
  AddTest(tests, "MobileNotes/ADeletedNoteGoesToRecentlyDeletedWithItsOwnAttachments", TestADeletedNoteGoesToRecentlyDeletedWithItsOwnAttachments);
  AddTest(tests, "MobileNotes/ANoteIsRenderedWithItsImagesAndTasks", TestANoteIsRenderedWithItsImagesAndTasks);
  AddTest(tests, "MobileNotes/ATaskIsTickedOnlyWhereItStillIs", TestATaskIsTickedOnlyWhereItStillIs);
  AddTest(tests, "MobileNotes/ASaveMergesWhatChangedMeanwhile", TestASaveMergesWhatChangedMeanwhile);
  AddTest(tests, "MobileNotes/ASaveThatLandedIsKnownAfterTheNoteChangedAgain",
          TestASaveThatLandedIsKnownAfterTheNoteChangedAgain);
  AddTest(tests, "MobileNotes/ANoteWithBytesThatAreNotTextIsSavedWhereItWasEdited",
          TestANoteWithBytesThatAreNotTextIsSavedWhereItWasEdited);
  AddTest(tests, "MobileNotes/AnEditOfShownTextChangesOnlyTheBytesItTouched",
          TestAnEditOfShownTextChangesOnlyTheBytesItTouched);
  AddTest(tests, "MobileNotes/ANoteWithANulByteIsSavedWhole", TestANoteWithANulByteIsSavedWhole);
  AddTest(tests, "MobileNotes/ASaveThatClashesKeepsBothTexts", TestASaveThatClashesKeepsBothTexts);
  AddTest(tests, "MobileNotes/ADeletedNoteComesBackWithItsAttachments", TestADeletedNoteComesBackWithItsAttachments);
  AddTest(tests, "MobileNotes/ARestoredNoteDoesNotReplaceAnother", TestARestoredNoteDoesNotReplaceAnother);
  AddTest(tests, "MobileNotes/ANoteWithTheLongestNameIsRestoredUnderAShorterOne",
          TestANoteWithTheLongestNameIsRestoredUnderAShorterOne);
  AddTest(tests, "MobileNotes/ANoteWithTheLongestNameIsDeletedAndRestored",
          TestANoteWithTheLongestNameIsDeletedAndRestored);
  AddTest(tests, "MobileNotes/ARestoreThatCannotReadItsFolderSaysWhy", TestARestoreThatCannotReadItsFolderSaysWhy);
  AddTest(tests, "MobileNotes/ARestoredFolderKeepsItsWholeName", TestARestoredFolderKeepsItsWholeName);
  AddTest(tests, "MobileNotes/DeletedNotesAreKeptForThirtyDays", TestDeletedNotesAreKeptForThirtyDays);
  AddTest(tests, "MobileNotes/ASharedTextAndPictureLandInANote", TestASharedTextAndPictureLandInANote);
  AddTest(tests, "MobileNotes/AChangeThatArrivesWhileANoteIsWrittenIsKept",
          TestAChangeThatArrivesWhileANoteIsWrittenIsKept);
  AddTest(tests, "MobileNotes/ChangesMadeInTheAppReachTheHub", TestChangesMadeInTheAppReachTheHub);
  AddTest(tests, "MobileNotes/AReminderIsSetChangedAndRemoved", TestAReminderIsSetChangedAndRemoved);
  AddTest(tests, "MobileNotes/TheReminderChoicesAndThePreviewAreTheDesktops", TestTheChoicesAndThePreviewAreTheDesktops);
  AddTest(tests, "MobileNotes/ATooManiethReminderIsRefused", TestATooManiethReminderIsRefused);
  AddTest(tests, "MobileNotes/ADueReminderRingsOnceAndTheNextIsArmed", TestADueReminderRingsOnceAndTheNextIsArmed);
  AddTest(tests, "MobileNotes/AnOverdueReminderRingsOnceAndSaysWhenItWasDue",
          TestAnOverdueReminderRingsOnceAndSaysWhenItWasDue);
  AddTest(tests, "MobileNotes/ASnoozeAndASeenReminderAreWritten", TestASnoozeAndASeenReminderAreWritten);
  AddTest(tests, "MobileNotes/AReminderFollowsItsNote", TestAReminderFollowsItsNote);
  AddTest(tests, "MobileNotes/ARestoredNoteTakesNoReminderOfAnotherOne", TestARestoredNoteTakesNoReminderOfAnotherOne);
  AddTest(tests, "MobileNotes/ReminderTimesFollowTheZoneThePhoneMovedTo", TestReminderTimesFollowTheZoneThePhoneMovedTo);
  AddTest(tests, "MobileNotes/RemindersTravelBothWays", TestRemindersTravelBothWays);
}

}
