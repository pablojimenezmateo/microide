#include "TestSupport.h"
#include "support/CounterDelta.h"
#include "support/JoinArgv.h"
#include "RemoteServerTestSupport.h"

#include "project/NotesLibrary.h"
#include "platform/HostPlatform.h"
#include "platform/UnixSocket.h"
#include "project/remote/MirrorLock.h"
#include "project/remote/NotesSyncLink.h"
#include "project/remote/RemoteManifest.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerPaths.h"
#include "support/TestPaths.h"
#include "util/PosixFd.h"

#include <atomic>
#include <csignal>
#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>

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
    config.session.server_binary = [](std::string_view) { return std::filesystem::path(ServerBinary()); };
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

  std::filesystem::path SyncFolder() const { return notes / project::notes::kSyncFolderName; }

  bool Refused() const {
    const NotesSyncLink::Status status = link->status();
    return status.state == NotesSyncLink::State::Offline && status.held &&
           status.reason == NotesSyncLink::kSyncedElsewhere;
  }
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
  Expect(debounce.TakeAll() == std::vector<std::string>{"a.md"} && debounce.Paths().empty(),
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

void TestASaveWaitsForThePushDelay() {
  LinkedMachine machine;
  machine.Start(machine.Config());
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "the link reaches Synced");
  const auto saved = std::chrono::steady_clock::now();
  Expect(machine.link->gate().WriteText(machine.notes / "draft.md", "draft\n").ok, "the save lands");
  Expect(WaitUntil([&]() { return std::filesystem::exists(machine.hub / "draft.md"); }, 10s),
         "the save reaches the hub");
  Expect(std::chrono::steady_clock::now() - saved >= 300ms, "not before the push delay");
  Expect(machine.Reaches(NotesSyncLink::State::Synced) && machine.link->status().waiting == 0,
         "nothing waits once pushed");
}

void TestPushingWaitingSavesSkipsTheDelay() {
  LinkedMachine machine;
  NotesSyncLink::Config config = machine.Config();
  config.push_delay = 1h;
  machine.Start(std::move(config));
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "the link reaches Synced");
  Expect(machine.link->gate().WriteText(machine.notes / "draft.md", "draft\n").ok, "the save lands");
  Expect(ReadFile(machine.notes / "draft.md") == "draft\n", "the note is on disk at once");
  Expect(machine.link->status().waiting == 1, "the save waits to be pushed");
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
  dead.quit_budget = 1h;
  machine.Start(std::move(dead));
  Expect(machine.Reaches(NotesSyncLink::State::Offline), "an unreachable hub is offline");
  for (const char* name : {"one.md", "two.md", "three.md"}) {
    Expect(machine.link->gate().WriteText(machine.notes / name, "text\n").ok, "a save lands offline");
  }
  Expect(WaitUntil([&]() { return machine.link->status().waiting == 3; }, 5s),
         [&] { return "three changes wait: " + std::to_string(machine.link->status().waiting); });
  machine.link.reset();
  machine.Start(machine.Config());
  Expect(WaitUntil([&]() {
           return std::filesystem::exists(machine.hub / "one.md") && std::filesystem::exists(machine.hub / "two.md") &&
                  std::filesystem::exists(machine.hub / "three.md");
         },
                   20s),
         "the waiting changes reach the hub after the next start");
}

class SilentServer {
 public:
  explicit SilentServer(pid_t server) : server_(server) { ::kill(server_, SIGSTOP); }
  ~SilentServer() { ::kill(server_, SIGCONT); }
  SilentServer(const SilentServer&) = delete;
  SilentServer& operator=(const SilentServer&) = delete;

 private:
  pid_t server_;
};

void TestQuittingWithAPushStuckOnASilentHubKeepsToTheBudget() {
  LinkedMachine machine;
  NotesSyncLink::Config config = machine.Config();
  config.quit_budget = 1ms;
  config.session.heartbeat.max_missed = 1'000'000;
  machine.Start(std::move(config));
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "the first link succeeds");
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(machine.server_dir()));
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(fd >= 0 && client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test"}, &error), error);
  const std::optional<remote::ServerStatus> status = client->Status(&error);
  const pid_t server = static_cast<pid_t>(status.has_value() ? status->pid.value_or(0) : 0);
  client.reset();
  Expect(server > 0, "the hub's server pid is known: " + error);
  const SilentServer silent(server);
  const CounterDelta sent(util::PerfCounterId::RemoteFramesSent);
  Expect(machine.link->gate().WriteText(machine.notes / "late.md", "text\n").ok, "a save lands here");
  machine.link->PushWaiting();
  Expect(WaitUntil([&]() { return sent() > 0; }, 10s), "the push is on its way");
  machine.link->Quit();
  const NotesSyncLink::Status quit = machine.link->status();
  Expect(quit.state == NotesSyncLink::State::Syncing && quit.waiting == 1,
         "the quit gives up at its budget, with the push still waiting and the hub not yet given up on: " + quit.reason);
  machine.link.reset();
  Expect(!std::filesystem::exists(machine.hub / "late.md"), "and the link closes while the hub is still silent");
}

void TestAHubThatNeverAnswersEndsTheFirstOutcomeAtTheMasterTimeout() {
  LinkedMachine machine;
  const std::filesystem::path ssh = machine.local.path() / "ssh";
  WriteFile(ssh, "#!/bin/sh\nfor word in \"$@\"; do [ \"$word\" = -O ] && exit 255; done\nexec sleep 600\n");
  std::filesystem::permissions(ssh, std::filesystem::perms::owner_all);
  NotesSyncLink::Config config = machine.Config();
  config.session.ssh = {ssh.string()};
  config.session.master_start_timeout = 1s;
  machine.Start(std::move(config));
  Expect(machine.Reaches(NotesSyncLink::State::Offline),
         "a hub whose ssh never answers leaves Syncing once the master's start times out");
}

void TestANoteCreatedWhileTheHubWasUnreachableTravelsAtTheConnect() {
  LinkedMachine machine;
  machine.Start(machine.Config());
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "the first link succeeds");
  machine.link.reset();
  const std::filesystem::path unreachable = machine.local.path() / "unreachable";
  const std::filesystem::path ssh = machine.local.path() / "ssh";
  WriteFile(unreachable, "");
  WriteFile(ssh, "#!/bin/sh\nif [ -e " + unreachable.string() + " ]; then exit 255; fi\nexec " +
                     JoinArgv(machine.SshArgv()) + " \"$@\"\n");
  std::filesystem::permissions(ssh, std::filesystem::perms::owner_all);
  NotesSyncLink::Config config = machine.Config();
  config.session.ssh = {ssh.string()};
  machine.Start(std::move(config));
  Expect(machine.Reaches(NotesSyncLink::State::Offline), "the hub cannot be reached at the start");
  WriteFile(machine.notes / "imported.md", "written by another program\n");
  std::filesystem::remove(unreachable);
  Expect(WaitUntil([&]() { return std::filesystem::exists(machine.hub / "imported.md"); }, 20s),
         "a note another program created while the hub was unreachable reaches it when the link connects");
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

void TestASecondWindowOnTheSameNotesStartsNoEngineAndWritesNothing() {
  LinkedMachine machine;
  project::remote::MirrorLock first_window(machine.SyncFolder());
  std::string error;
  Expect(first_window.Take(&error) == project::remote::MirrorLock::Result::Held, "the first window holds: " + error);
  WriteFile(machine.SyncFolder() / "incoming" / "pull-in-flight", "half a fetch");
  WriteFile(machine.notes / "plan.md", "plan\n");
  const std::map<std::string, FileStamp> before = StampsUnder(machine.SyncFolder());
  machine.Start(machine.Config());
  Expect(WaitUntil([&]() { return machine.Refused(); }, 10s),
         [&] { return "the second window is Offline because another syncs: " + machine.link->status().reason; });
  Expect(!machine.link->HubLists("plan.md").has_value(), "it started no engine");
  Expect(machine.link->gate().WriteText(machine.notes / "draft.md", "draft\n").ok &&
             ReadFile(machine.notes / "draft.md") == "draft\n",
         "its notes stay usable on disk");
  machine.link->Quit();
  Expect(machine.Refused(), "it stays refused to its end");
  Expect(StampsUnder(machine.SyncFolder()) == before, "it wrote nothing under .sync, the other's fetch included");
  Expect(!std::filesystem::exists(machine.hub / "plan.md") && !std::filesystem::exists(machine.hub / "draft.md"),
         "it pushed nothing to the hub");
}

void TestARefusedLinkTakesOverWhenTheHolderCloses() {
  LinkedMachine machine;
  auto first_window = std::make_unique<project::remote::MirrorLock>(machine.SyncFolder());
  std::string error;
  Expect(first_window->Take(&error) == project::remote::MirrorLock::Result::Held, "the first window holds: " + error);
  WriteFile(machine.notes / "plan.md", "plan\n");
  machine.Start(machine.Config());
  Expect(WaitUntil([&]() { return machine.Refused(); }, 10s), "the second window is refused");
  first_window.reset();
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "it syncs once the first window closes, with no Sync now");
  Expect(WaitUntil([&]() { return std::filesystem::exists(machine.hub / "plan.md"); }, 10s),
         "and its note reaches the hub");
}

void TestATakeOverWithTheHubUnreachableStillCountsWhatWaits() {
  LinkedMachine machine;
  auto first_window = std::make_unique<project::remote::MirrorLock>(machine.SyncFolder());
  std::string error;
  Expect(first_window->Take(&error) == project::remote::MirrorLock::Result::Held, "the first window holds: " + error);
  NotesSyncLink::Config config = machine.Config();
  config.session.ssh = {"false"};
  machine.Start(std::move(config));
  Expect(WaitUntil([&]() { return machine.Refused(); }, 10s), "the second window is refused");
  first_window.reset();
  Expect(WaitUntil([&]() { return !machine.link->status().held; }, 10s), "it takes the lock once the first closes");
  Expect(machine.Reaches(NotesSyncLink::State::Offline), "and is offline, the hub being unreachable");
  Expect(machine.link->gate().WriteText(machine.notes / "draft.md", "draft\n").ok, "a save lands");
  Expect(WaitUntil([&]() { return machine.link->status().waiting == 1; }, 10s),
         [&] { return "its engine counts the save as waiting: " + std::to_string(machine.link->status().waiting); });
}

void TestARefusedLinkActsOnlyWhenTheLockFileIsTouched() {
  LinkedMachine machine;
  project::remote::MirrorLock first_window(machine.SyncFolder());
  std::string error;
  Expect(first_window.Take(&error) == project::remote::MirrorLock::Result::Held, "the first window holds: " + error);
  const CounterDelta jobs(util::PerfCounterId::NotesSyncLinkJobs);
  machine.Start(machine.Config());
  Expect(WaitUntil([&]() { return machine.Refused() && jobs() > 0; }, 10s), "the second window is refused");
  std::uint64_t touches = 0;
  const auto another_window_tries = [&] {
    ++touches;
    project::remote::MirrorLock third_window(machine.SyncFolder());
    (void)third_window.Take(&error);
  };
  for (int round = 0; round < 20; ++round) {
    const std::uint64_t before = jobs();
    Expect(WaitUntil([&]() {
             another_window_tries();
             return jobs() > before;
           }, 10s),
           "a touched lock file wakes the refused link");
  }
  machine.link->Quit();
  Expect(jobs() <= 1 + touches, "its own look at the lock never wakes it again: " + std::to_string(jobs()) +
                                    " jobs for " + std::to_string(touches) + " touches");
}

class LockThatLeavesNoTouch {
 public:
  explicit LockThatLeavesNoTouch(const std::filesystem::path& file) {
    WriteFile(file, "");
    fd_.Reset(::open(file.c_str(), O_RDONLY | O_CLOEXEC));
    Expect(fd_.IsValid() && ::flock(fd_.Get(), LOCK_EX | LOCK_NB) == 0, "another window holds the lock");
  }
  void Release() { fd_.Reset(); }

 private:
  util::UniqueFd fd_;
};

void TestALinkThatSyncsKeepsItsEngineWhenTheLockFileIsTouched() {
  LinkedMachine machine;
  LockThatLeavesNoTouch first_window(machine.SyncFolder() / "lock");
  const CounterDelta jobs(util::PerfCounterId::NotesSyncLinkJobs);
  std::atomic<std::thread::id> worker;
  std::atomic<int> worker_changes{0};
  NotesSyncLink::Config config = machine.Config();
  config.machine_id = [&worker] {
    worker = std::this_thread::get_id();
    return platform::MachineId();
  };
  machine.link = std::make_unique<NotesSyncLink>(std::move(config), NotesSyncLink::Callbacks{.changed = [&] {
                                                   if (std::this_thread::get_id() == worker.load()) {
                                                     ++worker_changes;
                                                   }
                                                 }});
  machine.link->Start();
  Expect(WaitUntil([&]() { return machine.Refused() && worker_changes >= 2; }, 10s),
         "the second window is refused and watches the lock");
  first_window.Release();
  Expect(machine.Refused(), "a lock let go without a touch wakes nobody");
  machine.link->SyncNow();
  Expect(machine.Reaches(NotesSyncLink::State::Synced), "Sync now takes the free lock and syncs");

  const std::uint64_t before = jobs();
  {
    std::string error;
    project::remote::MirrorLock third_window(machine.SyncFolder());
    Expect(third_window.Take(&error) == project::remote::MirrorLock::Result::HeldElsewhere, "a third window is refused");
  }
  Expect(WaitUntil([&]() { return jobs() >= before + 2; }, 10s), "the touch makes the link look at the lock again");
  for (const char* name : {"first.md", "second.md"}) {
    WriteFile(machine.hub / name, "from the hub\n");
    Expect(WaitUntil([&]() { return std::filesystem::exists(machine.notes / name); }, 20s),
           [&] { return "a later change on the hub still arrives: " + std::string(name); });
  }
  machine.link.reset();
}

}

void RegisterNotesSyncLinkTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesSyncLink/ASecondWindowOnTheSameNotesStartsNoEngineAndWritesNothing",
          TestASecondWindowOnTheSameNotesStartsNoEngineAndWritesNothing);
  AddTest(tests, "NotesSyncLink/ALinkThatSyncsKeepsItsEngineWhenTheLockFileIsTouched",
          TestALinkThatSyncsKeepsItsEngineWhenTheLockFileIsTouched);
  AddTest(tests, "NotesSyncLink/ARefusedLinkTakesOverWhenTheHolderCloses", TestARefusedLinkTakesOverWhenTheHolderCloses);
  AddTest(tests, "NotesSyncLink/ARefusedLinkActsOnlyWhenTheLockFileIsTouched",
          TestARefusedLinkActsOnlyWhenTheLockFileIsTouched);
  AddTest(tests, "NotesSyncLink/ATakeOverWithTheHubUnreachableStillCountsWhatWaits",
          TestATakeOverWithTheHubUnreachableStillCountsWhatWaits);
  AddTest(tests, "NotesSyncLink/ADebouncedPathIsDueOnlyAfterItsLastWrite",
          TestADebouncedPathIsDueOnlyAfterItsLastWrite);
  AddTest(tests, "NotesSyncLink/LinkingPushesTheMachinesNotes", TestLinkingPushesTheMachinesNotes);
  AddTest(tests, "NotesSyncLink/NamingThisMachineAsTheHubWritesNothing", TestNamingThisMachineAsTheHubWritesNothing);
  AddTest(tests, "NotesSyncLink/ASaveWaitsForThePushDelay", TestASaveWaitsForThePushDelay);
  AddTest(tests, "NotesSyncLink/PushingWaitingSavesSkipsTheDelay", TestPushingWaitingSavesSkipsTheDelay);
  AddTest(tests, "NotesSyncLink/ARescanRightAfterADeleteDoesNotBringTheNoteBack",
          TestARescanRightAfterADeleteDoesNotBringTheNoteBack);
  AddTest(tests, "NotesSyncLink/QuittingOnADeadLinkKeepsWhatWaits", TestQuittingOnADeadLinkKeepsWhatWaits);
  AddTest(tests, "NotesSyncLink/AHubThatNeverAnswersEndsTheFirstOutcomeAtTheMasterTimeout",
          TestAHubThatNeverAnswersEndsTheFirstOutcomeAtTheMasterTimeout);
  AddTest(tests, "NotesSyncLink/QuittingWithAPushStuckOnASilentHubKeepsToTheBudget",
          TestQuittingWithAPushStuckOnASilentHubKeepsToTheBudget);
  AddTest(tests, "NotesSyncLink/ANoteCreatedWhileTheHubWasUnreachableTravelsAtTheConnect",
          TestANoteCreatedWhileTheHubWasUnreachableTravelsAtTheConnect);
  AddTest(tests, "NotesSyncLink/APathOutsideTheRootIsNamed", TestAPathOutsideTheRootIsNamed);
  AddTest(tests, "NotesSyncLink/LinkingWithAnotherHubSetsTheOldStateAside",
          TestLinkingWithAnotherHubSetsTheOldStateAside);
}

}
