#include "TestSupport.h"
#include "RemoteServerTestSupport.h"

#include "project/NotesLibrary.h"
#include "platform/HostPlatform.h"
#include "project/remote/NotesSyncLink.h"
#include "project/remote/RemoteManifest.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace microide::tests {

namespace {

namespace remote = project::remote;
using remote::NotesSyncLink;
using remote::PushDebounce;
using namespace std::chrono_literals;

struct LinkedMachine : FakeSshHost {
  TemporaryDirectory local;
  std::filesystem::path notes = local.path() / "notes";
  std::filesystem::path hub = MakeNotesHub();
  std::atomic<int> changes{0};
  std::unique_ptr<NotesSyncLink> link;

  LinkedMachine() { std::filesystem::create_directories(notes); }

  NotesSyncLink::Config Config() const {
    NotesSyncLink::Config config;
    config.session.target = *remote::ParseRemoteHostTarget("dev@fake-host", nullptr);
    config.session.ssh = SshArgv();
    config.session.control_dir = dir.scratch() / "c";
    config.session.server_binary = [](std::string_view) { return std::filesystem::path(MICROIDE_SERVER_BINARY); };
    config.session.release = "test";
    config.session.min_backoff = 50ms;
    config.notes = notes;
    config.machine_name = "laptop";
    config.machine_id = [] { return platform::MachineId(); };
    config.push_delay = 300ms;
    return config;
  }

  void Start(NotesSyncLink::Config config) {
    link = std::make_unique<NotesSyncLink>(std::move(config),
                                           NotesSyncLink::Callbacks{.changed = [this]() { ++changes; }});
    link->Start();
  }

  bool Reaches(NotesSyncLink::State state, std::chrono::milliseconds timeout = 20s) const {
    return WaitUntil([&]() { return link->status().state == state; }, timeout);
  }

  bool Linked() const { return std::filesystem::is_directory(notes / project::notes::kSyncFolderName); }
};

void TestADebouncedPathIsDueOnlyAfterItsLastWrite() {
  PushDebounce debounce(5000ms);
  const auto start = PushDebounce::Clock::time_point{} + 1h;
  debounce.Note("a.md", start);
  debounce.Note("b.md", start + 2s);
  Expect(debounce.Due(start + 4s).empty(), "nothing is due before five seconds");
  debounce.Note("a.md", start + 4s);
  Expect(debounce.Next() == start + 7s, "the next deadline is b's");
  Expect(debounce.Due(start + 7s) == std::vector<std::string>{"b.md"}, "b is due five seconds after its write");
  Expect(debounce.Due(start + 8s).empty(), "a written again waits five seconds from that write");
  Expect(debounce.TakeAll() == std::vector<std::string>{"a.md"} && debounce.size() == 0,
         "taking all empties the debounce");
  Expect(!debounce.Next().has_value(), "an empty debounce has no deadline");
}

void TestLinkingPushesTheMachinesNotes() {
  LinkedMachine machine;
  WriteFile(machine.notes / "Work" / "plan.md", "plan\n");
  machine.Start(machine.Config());
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "the link reaches Synced");
  Expect(machine.Linked(), "the first link makes the sync state");
  Expect(WaitUntil([&]() { return std::filesystem::exists(machine.hub / "Work" / "plan.md"); }, 10s),
         "the machine's note reaches the hub");
  Expect(machine.changes.load() > 0, "the link reported its changes");
}

void TestNamingThisMachineAsTheHubWritesNothing() {
  LinkedMachine machine;
  WriteFile(machine.hub / "todo.md", "todo\n");
  NotesSyncLink::Config config = machine.Config();
  config.notes = machine.hub;
  machine.Start(std::move(config));
  Expect(machine.Reaches(NotesSyncLink::State::Stopped), "the link stops");
  Expect(machine.link->status().reason == "This machine is the hub: its notes are the hub's notes.",
         "the reason says this machine is the hub: " + machine.link->status().reason);
  Expect(!std::filesystem::exists(machine.hub / project::notes::kSyncFolderName), "no sync state is made");
  Expect(ReadFile(machine.hub / "todo.md") == "todo\n", "the note is untouched");
}

void TestAHubInTheOldLayoutWritesNothing() {
  LinkedMachine machine;
  WriteFile(machine.hub / "general" / "ideas.md", "idea\n");
  WriteFile(machine.notes / "plan.md", "plan\n");
  machine.Start(machine.Config());
  Expect(machine.Reaches(NotesSyncLink::State::Stopped), "the link stops");
  Expect(machine.link->status().reason.find("old layout") != std::string::npos,
         "the reason names the old layout: " + machine.link->status().reason);
  Expect(!machine.Linked(), "no sync state is made here");
  Expect(!std::filesystem::exists(machine.hub / "plan.md") && !std::filesystem::exists(machine.notes / "general"),
         "nothing moved either way");
}

void TestASaveWaitsForThePushDelay() {
  LinkedMachine machine;
  machine.Start(machine.Config());
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "the link reaches Synced");
  const auto saved = std::chrono::steady_clock::now();
  Expect(machine.link->gate().WriteText(machine.notes / "draft.md", "draft\n").ok, "the save lands");
  Expect(ReadFile(machine.notes / "draft.md") == "draft\n", "the note is on disk at once");
  Expect(machine.link->status().waiting == 1, "the save waits to be pushed");
  Expect(WaitUntil([&]() { return std::filesystem::exists(machine.hub / "draft.md"); }, 10s),
         "the save reaches the hub");
  Expect(std::chrono::steady_clock::now() - saved >= 300ms, "not before the push delay");
  Expect(machine.Reaches(NotesSyncLink::State::Synced) && machine.link->status().waiting == 0,
         "nothing waits once pushed");
}

void TestPushingWaitingSavesSkipsTheDelay() {
  LinkedMachine machine;
  NotesSyncLink::Config config = machine.Config();
  config.push_delay = 60s;
  machine.Start(std::move(config));
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "the link reaches Synced");
  Expect(machine.link->gate().WriteText(machine.notes / "draft.md", "draft\n").ok, "the save lands");
  machine.link->PushWaiting();
  Expect(WaitUntil([&]() { return std::filesystem::exists(machine.hub / "draft.md"); }, 10s),
         "a focus loss pushes the save now");
}

void TestARescanRightAfterADeleteDoesNotBringTheNoteBack() {
  LinkedMachine machine;
  constexpr int kNotes = 12;
  for (int index = 0; index < kNotes; ++index) {
    WriteFile(machine.notes / ("n" + std::to_string(index) + ".md"), "note\n");
  }
  machine.Start(machine.Config());
  Expect(machine.Reaches(NotesSyncLink::State::Synced) &&
             WaitUntil([&]() { return std::filesystem::exists(machine.hub / "n11.md"); }, 10s),
         "the notes are on the hub");
  for (int index = 0; index < kNotes; ++index) {
    const std::filesystem::path note = machine.notes / ("n" + std::to_string(index) + ".md");
    machine.link->ExpectChanges({note});
    machine.link->Rescan();
    std::filesystem::remove(note);
    machine.link->Rescan();
    const std::vector<project::FileWriteGate::TreeOp> ops{
        {.kind = project::FileWriteGate::TreeOp::Kind::Trash, .path = note}};
    machine.link->Applied(ops);
    machine.link->SettleChanges({note});
    machine.link->Rescan();
  }
  Expect(WaitUntil([&]() {
           for (int index = 0; index < kNotes; ++index) {
             if (std::filesystem::exists(machine.hub / ("n" + std::to_string(index) + ".md"))) {
               return false;
             }
           }
           return machine.link->status().state == NotesSyncLink::State::Synced;
         }, 20s),
         [&] {
           std::string left;
           for (int index = 0; index < kNotes; ++index) {
             const std::string name = "n" + std::to_string(index) + ".md";
             if (std::filesystem::exists(machine.hub / name)) {
               left += " " + name + (std::filesystem::exists(machine.notes / name) ? "(here too)" : "");
             }
           }
           const NotesSyncLink::Status status = machine.link->status();
           return "every delete reaches the hub; still there:" + left + " state " +
                  std::to_string(static_cast<int>(status.state)) + " waiting " + std::to_string(status.waiting) +
                  " reason " + status.reason + " held " + std::to_string(status.held_deletes);
         });
  std::vector<std::string> back;
  for (int index = 0; index < kNotes; ++index) {
    if (std::filesystem::exists(machine.notes / ("n" + std::to_string(index) + ".md"))) {
      back.push_back("n" + std::to_string(index));
    }
  }
  Expect(back.empty(), "no deleted note comes back here: " + std::to_string(back.size()));
}

void TestQuittingOnADeadLinkKeepsWhatWaits() {
  LinkedMachine machine;
  machine.Start(machine.Config());
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "the first link succeeds");
  machine.link.reset();
  NotesSyncLink::Config dead = machine.Config();
  dead.session.ssh = {"false"};
  machine.Start(dead);
  Expect(machine.Reaches(NotesSyncLink::State::Offline), "an unreachable hub is offline");
  for (const char* name : {"one.md", "two.md", "three.md"}) {
    Expect(machine.link->gate().WriteText(machine.notes / name, "text\n").ok, "a save lands offline");
  }
  Expect(WaitUntil([&]() { return machine.link->status().waiting == 3; }, 5s),
         [&] { return "three changes wait: " + std::to_string(machine.link->status().waiting); });
  const auto quitting = std::chrono::steady_clock::now();
  machine.link.reset();
  Expect(std::chrono::steady_clock::now() - quitting < 2500ms, "quitting takes at most the quit budget");
  machine.Start(machine.Config());
  Expect(WaitUntil([&]() {
           return std::filesystem::exists(machine.hub / "one.md") && std::filesystem::exists(machine.hub / "two.md") &&
                  std::filesystem::exists(machine.hub / "three.md");
         },
                   20s),
         "the waiting changes reach the hub after the next start");
}

void TestLinkingWithAnotherHubSetsTheOldStateAside() {
  LinkedMachine machine;
  WriteFile(machine.notes / "plan.md", "plan\n");
  machine.Start(machine.Config());
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "the first hub links");
  Expect(WaitUntil([&]() { return std::filesystem::exists(machine.hub / "plan.md"); }, 10s), "plan reaches hub A");
  machine.link.reset();
  machine.Start(machine.Config());
  Expect(machine.Reaches(NotesSyncLink::State::Synced) && machine.link->status().other_hub_set_aside.empty(),
         "the same hub again sets nothing aside");
  machine.link.reset();

  FakeSshHost other;
  const std::filesystem::path other_hub = other.MakeNotesHub();
  NotesSyncLink::Config config = machine.Config();
  config.session.ssh = other.SshArgv();
  config.session.control_dir = other.dir.scratch() / "c";
  machine.Start(std::move(config));
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "the second hub links");
  const std::string aside = machine.link->status().other_hub_set_aside;
  Expect(aside.find("other-hub-") != std::string::npos && std::filesystem::is_directory(aside),
         "the first hub's state is set aside: " + aside);
  Expect(ReadFile(machine.notes / "plan.md") == "plan\n", "the note stays here");
  Expect(WaitUntil([&]() { return std::filesystem::exists(other_hub / "plan.md"); }, 10s),
         "the note reaches the second hub as new");
}

void TestAPathOutsideTheRootIsNamed() {
  for (const std::string_view outside :
       {std::string_view("../../.ssh/authorized_keys"), std::string_view("/etc/passwd"),
        std::string_view("Work/../../escape.md")}) {
    std::string bytes;
    remote::EncodeManifestRows(std::vector<remote::ManifestRow>{remote::ManifestRow{.path = std::string(outside)}},
                               bytes);
    std::vector<remote::ManifestRow> rows;
    bool outside_root = false;
    Expect(!remote::DecodeManifestRows(bytes, rows, &outside_root) && outside_root,
           "a listing naming " + std::string(outside) + " is refused as outside the root");
    const std::string name(outside);
    const std::string* deleted[] = {&name};
    std::string delta;
    remote::EncodeWatchDelta(deleted, 1, nullptr, 0, delta);
    std::vector<std::string> gone;
    outside_root = false;
    Expect(!remote::DecodeWatchDelta(delta, gone, &outside_root, rows) && outside_root,
           "a change report naming " + std::string(outside) + " is refused as outside the root");
  }
  std::string safe;
  remote::EncodeManifestRows(std::vector<remote::ManifestRow>{remote::ManifestRow{.path = "Work/plan.md"}}, safe);
  const std::string malformed = safe.substr(0, safe.size() - 1);
  std::vector<remote::ManifestRow> rows;
  bool outside_root = false;
  Expect(!remote::DecodeManifestRows(malformed, rows, &outside_root) && !outside_root,
         "a cut listing is malformed, not a path outside the root");
}

}

void RegisterNotesSyncLinkTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesSyncLink/ADebouncedPathIsDueOnlyAfterItsLastWrite",
          TestADebouncedPathIsDueOnlyAfterItsLastWrite);
  AddTest(tests, "NotesSyncLink/LinkingPushesTheMachinesNotes", TestLinkingPushesTheMachinesNotes);
  AddTest(tests, "NotesSyncLink/NamingThisMachineAsTheHubWritesNothing", TestNamingThisMachineAsTheHubWritesNothing);
  AddTest(tests, "NotesSyncLink/AHubInTheOldLayoutWritesNothing", TestAHubInTheOldLayoutWritesNothing);
  AddTest(tests, "NotesSyncLink/ASaveWaitsForThePushDelay", TestASaveWaitsForThePushDelay);
  AddTest(tests, "NotesSyncLink/PushingWaitingSavesSkipsTheDelay", TestPushingWaitingSavesSkipsTheDelay);
  AddTest(tests, "NotesSyncLink/ARescanRightAfterADeleteDoesNotBringTheNoteBack",
          TestARescanRightAfterADeleteDoesNotBringTheNoteBack);
  AddTest(tests, "NotesSyncLink/QuittingOnADeadLinkKeepsWhatWaits", TestQuittingOnADeadLinkKeepsWhatWaits);
  AddTest(tests, "NotesSyncLink/APathOutsideTheRootIsNamed", TestAPathOutsideTheRootIsNamed);
  AddTest(tests, "NotesSyncLink/LinkingWithAnotherHubSetsTheOldStateAside",
          TestLinkingWithAnotherHubSetsTheOldStateAside);
}

}
