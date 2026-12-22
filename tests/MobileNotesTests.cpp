#include "TestSupport.h"

#include <poll.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "mobile/MobileBridge.h"
#include "support/PhoneFixture.h"
#include "util/JsonValue.h"

namespace microide::tests {

namespace {

using namespace phone;

constexpr std::chrono::seconds kNotesBudget{30};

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

  JsonValue Open() {
    Close();
    return Call(mi_notes_open(fixture.hosts().c_str(), fixture.keys().c_str(), files_.path().c_str(), "Test phone",
                              XorTransform, &fixture.wrapper(), &notes_));
  }

  void Close() {
    mi_notes_close(notes_);
    notes_ = nullptr;
  }

  template <typename Reached>
  bool Wait(const Reached& reached) {
    const auto deadline = std::chrono::steady_clock::now() + kNotesBudget;
    while (true) {
      status = Call(mi_notes_status(notes_));
      seen_ += "  " + util::SerializeJson(status) + "\n";
      if (reached(status)) {
        return true;
      }
      const auto left =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      pollfd wake{.fd = mi_notes_wake_fd(notes_), .events = POLLIN, .revents = 0};
      if (left.count() <= 0 || ::poll(&wake, 1, static_cast<int>(left.count())) != 1) {
        return false;
      }
    }
  }
  bool Synced() {
    return Wait([](const JsonValue& now) { return now["state"].AsString() == "synced" && now["waiting"].AsInt() == 0; });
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
  Expect(!no_hub["ok"].AsBool() && no_hub["error"].AsString() == "No host is the notes hub" && phone.get() == nullptr,
         "without a hub nothing opens: " + no_hub["error"].AsString());
  phone.ChooseHub();
  phone.fixture.wrapper().locked = true;
  const JsonValue locked = phone.Open();
  Expect(!locked["ok"].AsBool() && locked["error"].AsString() == "The key is locked" && phone.get() == nullptr,
         "a locked background key opens nothing: " + locked["error"].AsString());
}

void TestNotesSyncBothWaysOverTheBackgroundKey() {
  PhoneNotes phone;
  phone.ChooseHub();
  WriteFile(phone.hub / "Work" / "plan.md", "plan\n");
  WriteFile(phone.notes() / "phone.md", "from the phone\n");
  const JsonValue opened = phone.Open();
  Expect(opened["ok"].AsBool(), "the notes open: " + opened["error"].AsString());
  Expect(phone.Synced(), [&] { return "the phone syncs:\n" + phone.Describe(); });
  Expect(phone.status["hub"].AsString() == "test host", "the status names the hub");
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
             phone.Wait([](const JsonValue& now) { return now["held_deletes"].AsInt() == 40; }),
         [&] { return "a mass deletion is held:\n" + phone.Describe(); });
  Expect(fs::exists(phone.notes() / "note0.md"), "and the notes stay until the user answers");
  return phone;
}

void TestAHeldMassDeleteIsDoneWhenTheUserAgrees() {
  PhoneNotes phone;
  WithHeldDeletes(phone);
  mi_notes_approve_held_deletes(phone.get());
  Expect(phone.Wait([&](const JsonValue& now) {
    return now["held_deletes"].AsInt() == 0 && !fs::exists(phone.notes() / "note0.md");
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
    return now["state"].AsString() == "synced" && now["held_deletes"].AsInt() == 0 && now["waiting"].AsInt() == 0 &&
           fs::exists(phone.hub / "note39.md") && fs::exists(phone.hub / "note0.md");
  }),
         [&] { return "the kept notes return to the hub:\n" + phone.Describe(); });
  Expect(fs::exists(phone.notes() / "note0.md"), "and stay on the phone");
}

}

void RegisterMobileNotesTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MobileNotes/NotesNeedAHubAndTheBackgroundKey", TestNotesNeedAHubAndTheBackgroundKey);
  AddTest(tests, "MobileNotes/NotesSyncBothWaysOverTheBackgroundKey", TestNotesSyncBothWaysOverTheBackgroundKey);
  AddTest(tests, "MobileNotes/TheSameLinesChangedOnBothSidesAreKeptTwice",
          TestTheSameLinesChangedOnBothSidesAreKeptTwice);
  AddTest(tests, "MobileNotes/AHeldMassDeleteIsDoneWhenTheUserAgrees", TestAHeldMassDeleteIsDoneWhenTheUserAgrees);
  AddTest(tests, "MobileNotes/AHeldMassDeleteIsUndoneWhenTheUserKeepsTheNotes",
          TestAHeldMassDeleteIsUndoneWhenTheUserKeepsTheNotes);
}

}
