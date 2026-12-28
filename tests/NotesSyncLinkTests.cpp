#include "TestSupport.h"
#include "support/CounterDelta.h"
#include "support/JoinArgv.h"
#include "support/StoppedProcess.h"
#include "RemoteServerTestSupport.h"
#include "support/LocalStreamHost.h"
#include "support/NotesHubSessionConfig.h"

#include "project/NotesLibrary.h"
#include "platform/HostPlatform.h"
#include "platform/UnixSocket.h"
#include "project/remote/MirrorLock.h"
#include "project/remote/NotesHubOverStream.h"
#include "project/remote/NotesSyncLink.h"
#include "project/remote/RemoteManifest.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerCommand.h"
#include "project/remote/RemoteServerPaths.h"
#include "support/TestPaths.h"
#include "util/CrashPoint.h"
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
  std::filesystem::path trash = local.path() / "trash";
  std::filesystem::path hub = MakeNotesHub();
  std::atomic<int> changes{0};
  std::unique_ptr<NotesSyncLink> link;

  LinkedMachine() { std::filesystem::create_directories(notes); }

  remote::RemoteHostSession::Config Session() const { return NotesHubSessionConfig(*this); }

  NotesSyncLink::Config Config() const { return Config(Session()); }

  NotesSyncLink::Config Config(remote::RemoteHostSession::Config session) const {
    return Config(session.target.Display(), remote::NotesHubOverHostSession(std::move(session)));
  }

  NotesSyncLink::Config Config(std::string host, remote::NotesHubConnector connect_hub) const {
    NotesSyncLink::Config config;
    config.host = std::move(host);
    config.connect_hub = std::move(connect_hub);
    config.notes = notes;
    config.trash = trash;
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

  void Reaches(NotesSyncLink::State state, std::string_view what) const {
    Await([&]() { return link->status().state == state; }, what);
  }

  void LinkAndClose() {
    Start(Config());
    Reaches(NotesSyncLink::State::Synced, "the notes are linked to the hub");
    link.reset();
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
  Expect(debounce.Holds("a.md") && !debounce.Holds("b.md"), "a path is held until it is due");
  Expect(debounce.Due(start + 8s).empty(), "a written again waits five seconds from that write");
  Expect(debounce.TakeAll() == std::vector<std::string>{"a.md"} && debounce.Paths().empty(),
         "taking all empties the debounce");
  Expect(!debounce.Next().has_value(), "an empty debounce has no deadline");
}

void TestLinkingPushesTheMachinesNotes() {
  LinkedMachine machine;
  WriteFile(machine.notes / "Work" / "plan.md", "plan\n");
  machine.Start(machine.Config());
  machine.Reaches(NotesSyncLink::State::Synced, "the link reaches Synced");
  Expect(machine.Linked(), "the first link makes the sync state");
  Await([&]() { return std::filesystem::exists(machine.hub / "Work" / "plan.md"); },
        "the machine's note reaches the hub");
  Expect(machine.changes.load() > 0, "the link reported its changes");
}

struct PhoneLink {
  LocalStreamHost host;
  TemporaryDirectory phone;
  std::filesystem::path hub = host.fake.MakeNotesHub();
  std::filesystem::path notes = phone.path() / "notes";
  std::filesystem::path trash = phone.path() / "recently-deleted";
  std::unique_ptr<NotesSyncLink> link;

  PhoneLink() { std::filesystem::create_directories(notes); }

  void Start() {
    remote::RemoteStreamLink::Config stream = host.Config();
    stream.hello = remote::MobileHello("test");
    stream.opener = [open = std::move(stream.opener)](std::string_view,
                                                      const std::shared_ptr<remote::StreamCancel>& cancel) {
      return open(remote::ServerChainCommand("attach --scope background"), cancel);
    };
    link = std::make_unique<NotesSyncLink>(
        NotesSyncLink::Config{.host = "desk",
                              .connect_hub = remote::NotesHubOverStream(std::move(stream)),
                              .notes = notes,
                              .trash = trash,
                              .machine_name = "phone",
                              .push_delay = 50ms},
        NotesSyncLink::Callbacks{});
    link->Start();
  }

  void Reaches(NotesSyncLink::State state, const std::function<std::string()>& describe) const {
    Await([&] { return link->status().state == state; }, describe);
  }
  std::string Describe() const {
    const NotesSyncLink::Status status = link->status();
    return "state " + std::to_string(static_cast<int>(status.state)) + ": " + status.reason + status.trash_error;
  }
};

void TestAPhoneSyncsNotesOverItsBackgroundLink() {
  const TemporaryDirectory data;
  const ScopedEnvVar data_home("XDG_DATA_HOME", data.path().string());
  PhoneLink phone;
  phone.host.InstallServer();
  WriteFile(phone.hub / "Work" / "plan.md", "plan\n");
  WriteFile(phone.hub / "a.md", "a\n");
  WriteFile(phone.hub / "b.md", "b\n");
  WriteFile(phone.notes / "phone.md", "from the phone\n");
  phone.Start();
  phone.Reaches(NotesSyncLink::State::Synced,
      [&] { return "the phone syncs: " + phone.Describe(); });
  Expect(ReadFile(phone.notes / "Work" / "plan.md") == "plan\n", "the hub's note is on the phone");
  Expect(ReadFile(phone.hub / "phone.md") == "from the phone\n", "the phone's note is on the hub");
  Expect(phone.link->gate().WriteText(phone.notes / "a.md", "a, edited on the phone\n",
                                      project::WriteExpectation::Anything()).ok, "an edit is saved");
  Await([&] { return ReadFile(phone.hub / "a.md") == "a, edited on the phone\n"; },
        [&] { return "the edit reaches the hub: " + phone.Describe(); });

  std::filesystem::remove(phone.hub / "Work" / "plan.md");
  Await([&] { return std::filesystem::exists(phone.trash / "files" / "plan.md"); },
        [&] { return "a note deleted on the hub moves to the folder the phone named: " + phone.Describe(); });
  Expect(!std::filesystem::exists(phone.notes / "Work" / "plan.md"), "it leaves the phone's notes");
  Expect(ReadFile(phone.trash / "info" / "plan.md.trashinfo").find("Path=" + (phone.notes / "Work" / "plan.md").string()) !=
             std::string::npos,
         "the folder keeps where the note was");
  Expect(!std::filesystem::exists(data.path() / "Trash"), "the system trash is not used");
}

void TestAHostWithNoServerNeedsTheUser() {
  PhoneLink phone;
  std::filesystem::create_symlink("/bin/sh", MakeOwnerOnlyDirectories(phone.host.fake.home, "bin") / "sh");
  phone.Start();
  phone.Reaches(NotesSyncLink::State::Stopped,
      [&] { return "the link stops: " + phone.Describe(); });
  Expect(phone.link->status().reason.find("has no microide server") != std::string::npos,
         [&] { return "the reason says what is missing: " + phone.Describe(); });
}

void TestNamingThisMachineAsTheHubWritesNothing() {
  LinkedMachine machine;
  WriteFile(machine.hub / "todo.md", "todo\n");
  NotesSyncLink::Config config = machine.Config();
  config.notes = machine.hub;
  machine.Start(std::move(config));
  machine.Reaches(NotesSyncLink::State::Stopped, "the link stops");
  Expect(machine.link->status().reason == "This machine is the hub: its notes are the hub's notes.",
         "the reason says this machine is the hub: " + machine.link->status().reason);
  Expect(!std::filesystem::exists(machine.hub / project::notes::kSyncFolderName), "no sync state is made");
  Expect(ReadFile(machine.hub / "todo.md") == "todo\n", "the note is untouched");
}

void TestASaveWaitsForThePushDelay() {
  LinkedMachine machine;
  machine.Start(machine.Config());
  machine.Reaches(NotesSyncLink::State::Synced, "the link reaches Synced");
  const auto saved = std::chrono::steady_clock::now();
  Expect(machine.link->gate().WriteText(machine.notes / "draft.md", "draft\n", project::WriteExpectation::Anything()).ok, "the save lands");
  Await([&]() { return std::filesystem::exists(machine.hub / "draft.md"); },
        "the save reaches the hub");
  Expect(std::chrono::steady_clock::now() - saved >= 300ms, "not before the push delay");
  machine.Reaches(NotesSyncLink::State::Synced, "the link is synced once pushed");
  Expect(machine.link->status().waiting == 0, "nothing waits once pushed");
}

void TestPushingWaitingSavesSkipsTheDelay() {
  LinkedMachine machine;
  NotesSyncLink::Config config = machine.Config();
  config.push_delay = 1h;
  machine.Start(std::move(config));
  machine.Reaches(NotesSyncLink::State::Synced, "the link reaches Synced");
  Expect(machine.link->gate().WriteText(machine.notes / "draft.md", "draft\n", project::WriteExpectation::Anything()).ok, "the save lands");
  Expect(ReadFile(machine.notes / "draft.md") == "draft\n", "the note is on disk at once");
  Expect(machine.link->status().waiting == 1, "the save waits to be pushed");
  machine.link->PushWaiting();
  Await([&]() { return std::filesystem::exists(machine.hub / "draft.md"); },
        "a focus loss pushes the save now");
}

void TestARescanLeavesASaveToItsPushDelay() {
  LinkedMachine machine;
  WriteFile(machine.notes / "plan.md", "plan\n");
  NotesSyncLink::Config config = machine.Config();
  config.push_delay = 1h;
  machine.Start(std::move(config));
  machine.Reaches(NotesSyncLink::State::Synced, "the link reaches Synced");
  for (const char* name : {"plan.md", "draft.md"}) {
    Expect(machine.link->gate().WriteText(machine.notes / name, "saved\n", project::WriteExpectation::Anything()).ok,
           "a save lands");
  }
  WriteFile(machine.notes / "z-outside.md", "written by another program\n");
  machine.link->Rescan();
  Await([&]() { return std::filesystem::exists(machine.hub / "z-outside.md"); },
        "a rescan pushes what another program wrote");
  Expect(ReadFile(machine.hub / "plan.md") == "plan\n", "an edited note still waits for the push delay");
  Expect(!std::filesystem::exists(machine.hub / "draft.md"), "and so does a new one");
  Await([&]() { return machine.link->status().waiting == 2; },
        [&] { return "both are counted as waiting: " + std::to_string(machine.link->status().waiting); });

  machine.link->PushWaiting();
  Await([&]() { return ReadFile(machine.hub / "plan.md") == "saved\n" &&
                                  std::filesystem::exists(machine.hub / "draft.md"); },
        "both are pushed once the delay ends");
}

void TestARescanRightAfterADeleteDoesNotBringTheNoteBack() {
  LinkedMachine machine;
  constexpr int kNotes = 12;
  for (int index = 0; index < kNotes; ++index) {
    WriteFile(machine.notes / ("n" + std::to_string(index) + ".md"), "note\n");
  }
  machine.Start(machine.Config());
  machine.Reaches(NotesSyncLink::State::Synced, "the link syncs");
  Await([&]() { return std::filesystem::exists(machine.hub / "n11.md"); }, "the notes are on the hub");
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
  Await([&]() {
           for (int index = 0; index < kNotes; ++index) {
             if (std::filesystem::exists(machine.hub / ("n" + std::to_string(index) + ".md"))) {
               return false;
             }
           }
           return machine.link->status().state == NotesSyncLink::State::Synced;
         },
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
  machine.Reaches(NotesSyncLink::State::Synced, "the first link succeeds");
  machine.link.reset();
  remote::RemoteHostSession::Config unreachable = machine.Session();
  unreachable.ssh = {"false"};
  NotesSyncLink::Config dead = machine.Config(std::move(unreachable));
  dead.quit_budget = 1h;
  machine.Start(std::move(dead));
  machine.Reaches(NotesSyncLink::State::Offline, "an unreachable hub is offline");
  for (const char* name : {"one.md", "two.md", "three.md"}) {
    Expect(machine.link->gate().WriteText(machine.notes / name, "text\n", project::WriteExpectation::Anything()).ok, "a save lands offline");
  }
  Await([&]() { return machine.link->status().waiting == 3; },
        [&] { return "three changes wait: " + std::to_string(machine.link->status().waiting); });
  machine.link.reset();
  machine.Start(machine.Config());
  Await([&]() {
           return std::filesystem::exists(machine.hub / "one.md") && std::filesystem::exists(machine.hub / "two.md") &&
                  std::filesystem::exists(machine.hub / "three.md");
         },
        "the waiting changes reach the hub after the next start");
}

void TestQuittingWithAPushStuckOnASilentHubKeepsToTheBudget() {
  LinkedMachine machine;
  remote::RemoteHostSession::Config patient = machine.Session();
  patient.heartbeat.max_missed = 1'000'000;
  NotesSyncLink::Config config = machine.Config(std::move(patient));
  config.quit_budget = 1ms;
  machine.Start(std::move(config));
  machine.Reaches(NotesSyncLink::State::Synced, "the first link succeeds");
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(machine.server_dir()));
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(fd >= 0 && client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test"}, &error), error);
  const std::optional<remote::ServerStatus> status = client->Status(&error);
  const pid_t server = static_cast<pid_t>(status.has_value() ? status->pid.value_or(0) : 0);
  client.reset();
  Expect(server > 0, "the hub's server pid is known: " + error);
  const StoppedProcess silent(server);
  const CounterDelta sent(util::PerfCounterId::RemoteFramesSent);
  Expect(machine.link->gate().WriteText(machine.notes / "late.md", "text\n", project::WriteExpectation::Anything()).ok, "a save lands here");
  machine.link->PushWaiting();
  Await([&]() { return sent() > 0; },
        "the push is on its way");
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
  remote::RemoteHostSession::Config session = machine.Session();
  session.ssh = {ssh.string()};
  session.master_start_timeout = 1s;
  machine.Start(machine.Config(std::move(session)));
  machine.Reaches(NotesSyncLink::State::Offline,
      "a hub whose ssh never answers leaves Syncing once the master's start times out");
}

void TestANoteCreatedWhileTheHubWasUnreachableTravelsAtTheConnect() {
  LinkedMachine machine;
  machine.Start(machine.Config());
  machine.Reaches(NotesSyncLink::State::Synced, "the first link succeeds");
  machine.link.reset();
  const std::filesystem::path unreachable = machine.local.path() / "unreachable";
  const std::filesystem::path ssh = machine.local.path() / "ssh";
  WriteFile(unreachable, "");
  WriteFile(ssh, "#!/bin/sh\nif [ -e " + unreachable.string() + " ]; then exit 255; fi\nexec " +
                     JoinArgv(machine.SshArgv()) + " \"$@\"\n");
  std::filesystem::permissions(ssh, std::filesystem::perms::owner_all);
  remote::RemoteHostSession::Config session = machine.Session();
  session.ssh = {ssh.string()};
  machine.Start(machine.Config(std::move(session)));
  machine.Reaches(NotesSyncLink::State::Offline, "the hub cannot be reached at the start");
  WriteFile(machine.notes / "imported.md", "written by another program\n");
  std::filesystem::remove(unreachable);
  Await([&]() { return std::filesystem::exists(machine.hub / "imported.md"); },
        "a note another program created while the hub was unreachable reaches it when the link connects");
}

void TestLinkingWithAnotherHubSetsTheOldStateAside() {
  LinkedMachine machine;
  WriteFile(machine.notes / "plan.md", "plan\n");
  machine.Start(machine.Config());
  machine.Reaches(NotesSyncLink::State::Synced, "the first hub links");
  Await([&]() { return std::filesystem::exists(machine.hub / "plan.md"); },
        "plan reaches hub A");
  machine.link.reset();
  machine.Start(machine.Config());
  machine.Reaches(NotesSyncLink::State::Synced, "the same hub links again");
  Expect(machine.link->status().other_hub_set_aside.empty(), "the same hub again sets nothing aside");
  machine.link.reset();

  FakeSshHost other;
  const std::filesystem::path other_hub = other.MakeNotesHub();
  remote::RemoteHostSession::Config session = machine.Session();
  session.ssh = other.SshArgv();
  session.control_dir = other.dir.scratch() / "c";
  machine.Start(machine.Config(std::move(session)));
  machine.Reaches(NotesSyncLink::State::Synced, "the second hub links");
  const std::string aside = machine.link->status().other_hub_set_aside;
  Expect(aside.find("other-hub-") != std::string::npos && std::filesystem::is_directory(aside),
         "the first hub's state is set aside: " + aside);
  Expect(ReadFile(machine.notes / "plan.md") == "plan\n", "the note stays here");
  Await([&]() { return std::filesystem::exists(other_hub / "plan.md"); },
        "the note reaches the second hub as new");
}

void TestAnotherHubSetsAsideAStateThatCouldNotBeOpenedBefore() {
  LinkedMachine machine;
  WriteFile(machine.notes / "plan.md", "plan\n");
  machine.LinkAndClose();
  const std::filesystem::path staging = machine.SyncFolder() / "staging";
  std::filesystem::remove_all(staging);
  WriteFile(staging, "in the way\n");

  FakeSshHost other;
  const std::filesystem::path other_hub = other.MakeNotesHub();
  remote::RemoteHostSession::Config session = machine.Session();
  session.ssh = other.SshArgv();
  session.control_dir = other.dir.scratch() / "c";
  machine.Start(machine.Config(std::move(session)));
  machine.Reaches(NotesSyncLink::State::Stopped, "the sync folder cannot be used");
  std::filesystem::remove(staging);
  machine.link->SyncNow();
  machine.Reaches(NotesSyncLink::State::Synced, "Sync now links the second hub");
  const std::string aside = machine.link->status().other_hub_set_aside;
  Expect(aside.find("other-hub-") != std::string::npos && std::filesystem::is_directory(aside),
         "the first hub's state is not used against the second's: '" + aside + "'");
  Expect(ReadFile(machine.notes / "plan.md") == "plan\n", "the note stays here");
  Await([&]() { return std::filesystem::exists(other_hub / "plan.md"); }, "the note reaches the second hub as new");
}

remote::RemoteHostSession::Config SessionWhoseServerRefuses(const LinkedMachine& machine, std::string_view method) {
  const std::filesystem::path rules = machine.dir.scratch() / "answers.json";
  WriteFile(rules, "[{\"method\": \"" + std::string(method) + "\", \"error\": \"no more room\"}]");
  remote::RemoteHostSession::Config session = machine.Session();
  session.server_command = JoinArgv({"python3", (TestRoot().parent_path() / "tools" / "qa" / "altered_server.py").string(),
                                     rules.string(), ServerBinary()});
  return session;
}

void TestAFirstSyncThatFailsSaysWhy() {
  LinkedMachine machine;
  machine.Start(machine.Config(SessionWhoseServerRefuses(machine, "tree/manifest")));
  machine.Reaches(NotesSyncLink::State::Stopped, "a link whose first sync failed does not say it is syncing");
  const std::string reason = machine.link->status().reason;
  Expect(reason.find("no more room") != std::string::npos, "and it says why: '" + reason + "'");
}

void TestAHubThatRefusesToReportChangesIsTold() {
  LinkedMachine machine;
  machine.Start(machine.Config(SessionWhoseServerRefuses(machine, "watch/subscribe")));
  machine.Reaches(NotesSyncLink::State::Synced, "the notes sync all the same");
  const std::string refused = machine.link->status().changes_refused;
  Expect(refused.find("no more room") != std::string::npos, "the refusal is told: '" + refused + "'");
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
  Await([&]() { return machine.Refused(); },
        [&] { return "the second window is Offline because another syncs: " + machine.link->status().reason; });
  Expect(!machine.link->HubLists("plan.md").has_value(), "it started no engine");
  Expect(machine.link->gate().WriteText(machine.notes / "draft.md", "draft\n", project::WriteExpectation::Anything()).ok &&
             ReadFile(machine.notes / "draft.md") == "draft\n",
         "its notes stay usable on disk");
  machine.link->Quit();
  Expect(machine.Refused(), "it stays refused to its end");
  Expect(StampsUnder(machine.SyncFolder()) == before, "it wrote nothing under .sync, the other's fetch included");
  Expect(!std::filesystem::exists(machine.hub / "plan.md") && !std::filesystem::exists(machine.hub / "draft.md"),
         "it pushed nothing to the hub");
}

std::atomic<bool> g_link_is_quitting{false};
std::atomic<int> g_lock_watches_started_by_a_quit{0};

int NoteWhatAQuittingLinkStarts(const char* site, std::string_view) {
  const std::string_view reached(site);
  if (reached == "notes-link.quitting") {
    g_link_is_quitting.store(true);
    g_link_is_quitting.notify_all();
  } else if (reached == "notes-link.sync-lock-watched" && g_link_is_quitting.load()) {
    ++g_lock_watches_started_by_a_quit;
  }
  return 0;
}

void TestALinkThatQuitsStartsNoWatchOnTheSyncLock() {
  LinkedMachine machine;
  machine.LinkAndClose();
  project::remote::MirrorLock first_window(machine.SyncFolder());
  std::string error;
  Expect(first_window.Take(&error) == project::remote::MirrorLock::Result::Held, "the first window holds: " + error);
  g_link_is_quitting.store(false);
  g_lock_watches_started_by_a_quit.store(0);
  util::SetCrashPointHook(NoteWhatAQuittingLinkStarts);
  std::atomic<bool> worker_is_held{false};
  machine.link = std::make_unique<NotesSyncLink>(machine.Config(), NotesSyncLink::Callbacks{.changed = [&]() {
                                                   worker_is_held.store(true);
                                                   g_link_is_quitting.wait(false);
                                                 }});
  machine.link->Start();
  Await([&]() { return worker_is_held.load(); },
        "the worker reports the refusal, the watch it asked for still waiting behind it");
  Expect(machine.Refused(), [&] { return "the second window is refused: " + machine.link->status().reason; });
  machine.link->Quit();
  util::SetCrashPointHook(nullptr);
  Expect(g_lock_watches_started_by_a_quit.load() == 0,
         "a link that quits runs what was waiting but starts no watcher whose worker would post into it as it dies");
  machine.link.reset();
}

void TestACopyKeptWhileTheLinkQuitsIsStillReported() {
  LinkedMachine machine;
  WriteFile(machine.notes / "plan.md", "a\nb\nc\n");
  machine.Start(machine.Config());
  machine.Reaches(NotesSyncLink::State::Synced, "the notes are linked to the hub");
  Await([&]() { return std::filesystem::exists(machine.hub / "plan.md"); }, "plan is on the hub");
  machine.link.reset();
  WriteFile(machine.notes / "plan.md", "a\nb here\nc\n");
  WriteFile(machine.hub / "plan.md", "a\nb there\nc\n");
  g_link_is_quitting.store(false);
  util::SetCrashPointHook(NoteWhatAQuittingLinkStarts);
  std::atomic<bool> copy_is_written{false};
  std::atomic<int> reported{0};
  NotesSyncLink::Callbacks callbacks;
  callbacks.materialized = [&](const std::vector<std::string>& paths) {
    if (std::ranges::any_of(paths, [](const std::string& path) { return path.starts_with("plan (conflict"); })) {
      copy_is_written.store(true);
      g_link_is_quitting.wait(false);
    }
  };
  callbacks.kept_twice = [&](const std::string&, const std::string&) { ++reported; };
  machine.link = std::make_unique<NotesSyncLink>(machine.Config(), std::move(callbacks));
  machine.link->Start();
  Await([&]() { return copy_is_written.load(); },
        "the engine wrote the copy and is held before it says so");
  machine.link->Quit();
  machine.link.reset();
  util::SetCrashPointHook(nullptr);
  Expect(reported.load() == 1,
         [&] { return "a copy that was kept while the link quit is reported: " + std::to_string(reported.load()); });
  Expect(ReadFile(machine.notes / "plan.md") == "a\nb there\nc\n", "and the note took the hub's text");
}

void TestARefusedLinkTakesOverWhenTheHolderCloses() {
  LinkedMachine machine;
  auto first_window = std::make_unique<project::remote::MirrorLock>(machine.SyncFolder());
  std::string error;
  Expect(first_window->Take(&error) == project::remote::MirrorLock::Result::Held, "the first window holds: " + error);
  WriteFile(machine.notes / "plan.md", "plan\n");
  machine.Start(machine.Config());
  Await([&]() { return machine.Refused(); },
        "the second window is refused");
  first_window.reset();
  machine.Reaches(NotesSyncLink::State::Synced,
      "it syncs once the first window closes, with no Sync now");
  Await([&]() { return std::filesystem::exists(machine.hub / "plan.md"); },
        "and its note reaches the hub");
}

void TestATakeOverWithTheHubUnreachableStillCountsWhatWaits() {
  LinkedMachine machine;
  machine.LinkAndClose();
  auto first_window = std::make_unique<project::remote::MirrorLock>(machine.SyncFolder());
  std::string error;
  Expect(first_window->Take(&error) == project::remote::MirrorLock::Result::Held, "the first window holds: " + error);
  remote::RemoteHostSession::Config session = machine.Session();
  session.ssh = {"false"};
  machine.Start(machine.Config(std::move(session)));
  Await([&]() { return machine.Refused(); },
        "the second window is refused");
  first_window.reset();
  Await([&]() { return !machine.link->status().held; },
        "it takes the lock once the first closes");
  machine.Reaches(NotesSyncLink::State::Offline, "and is offline, the hub being unreachable");
  Expect(machine.link->gate().WriteText(machine.notes / "draft.md", "draft\n", project::WriteExpectation::Anything()).ok, "a save lands");
  Await([&]() { return machine.link->status().waiting == 1; },
        [&] { return "its engine counts the save as waiting: " + std::to_string(machine.link->status().waiting); });
}

void TestARefusedLinkActsOnlyWhenTheLockFileIsTouched() {
  LinkedMachine machine;
  project::remote::MirrorLock first_window(machine.SyncFolder());
  std::string error;
  Expect(first_window.Take(&error) == project::remote::MirrorLock::Result::Held, "the first window holds: " + error);
  const CounterDelta jobs(util::PerfCounterId::NotesSyncLinkJobs);
  machine.Start(machine.Config());
  Await([&]() { return machine.Refused() && jobs() > 0; },
        "the second window is refused");
  std::uint64_t touches = 0;
  const auto another_window_tries = [&] {
    ++touches;
    project::remote::MirrorLock third_window(machine.SyncFolder());
    (void)third_window.Take(&error);
  };
  for (int round = 0; round < 20; ++round) {
    const std::uint64_t before = jobs();
    Await([&]() {
             another_window_tries();
             return jobs() > before;
           },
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
  machine.LinkAndClose();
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
  Await([&]() { return machine.Refused() && worker_changes >= 2; },
        "the second window is refused and watches the lock");
  first_window.Release();
  Expect(machine.Refused(), "a lock let go without a touch wakes nobody");
  machine.link->SyncNow();
  machine.Reaches(NotesSyncLink::State::Synced, "Sync now takes the free lock and syncs");

  const std::uint64_t before = jobs();
  {
    std::string error;
    project::remote::MirrorLock third_window(machine.SyncFolder());
    Expect(third_window.Take(&error) == project::remote::MirrorLock::Result::HeldElsewhere, "a third window is refused");
  }
  Await([&]() { return jobs() >= before + 2; },
        "the touch makes the link look at the lock again");
  for (const char* name : {"first.md", "second.md"}) {
    WriteFile(machine.hub / name, "from the hub\n");
    Await([&]() { return std::filesystem::exists(machine.notes / name); },
          [&] { return "a later change on the hub still arrives: " + std::string(name); });
  }
  machine.link.reset();
}

}

void RegisterNotesSyncLinkTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesSyncLink/ASecondWindowOnTheSameNotesStartsNoEngineAndWritesNothing",
          TestASecondWindowOnTheSameNotesStartsNoEngineAndWritesNothing);
  AddTest(tests, "NotesSyncLink/ALinkThatQuitsStartsNoWatchOnTheSyncLock", TestALinkThatQuitsStartsNoWatchOnTheSyncLock);
  AddTest(tests, "NotesSyncLink/ACopyKeptWhileTheLinkQuitsIsStillReported", TestACopyKeptWhileTheLinkQuitsIsStillReported);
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
  AddTest(tests, "NotesSyncLink/ARescanLeavesASaveToItsPushDelay", TestARescanLeavesASaveToItsPushDelay);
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
  AddTest(tests, "NotesSyncLink/APhoneSyncsNotesOverItsBackgroundLink", TestAPhoneSyncsNotesOverItsBackgroundLink);
  AddTest(tests, "NotesSyncLink/AHostWithNoServerNeedsTheUser", TestAHostWithNoServerNeedsTheUser);
  AddTest(tests, "NotesSyncLink/AFirstSyncThatFailsSaysWhy", TestAFirstSyncThatFailsSaysWhy);
  AddTest(tests, "NotesSyncLink/AHubThatRefusesToReportChangesIsTold", TestAHubThatRefusesToReportChangesIsTold);
  AddTest(tests, "NotesSyncLink/APathOutsideTheRootIsNamed", TestAPathOutsideTheRootIsNamed);
  AddTest(tests, "NotesSyncLink/AnotherHubSetsAsideAStateThatCouldNotBeOpenedBefore",
          TestAnotherHubSetsAsideAStateThatCouldNotBeOpenedBefore);
  AddTest(tests, "NotesSyncLink/LinkingWithAnotherHubSetsTheOldStateAside",
          TestLinkingWithAnotherHubSetsTheOldStateAside);
}

}
