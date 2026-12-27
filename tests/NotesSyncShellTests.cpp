#include "TestRunner.h"
#include "TestSupport.h"
#include "support/NotesHubSessionConfig.h"
#include "RemoteServerTestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/CounterDelta.h"
#include "support/FlowFixture.h"
#include "support/JoinArgv.h"

#include "persistence/PersistedRecordWriter.h"
#include "project/FileWriteGate.h"
#include "project/NoteHistory.h"
#include "project/NoteReminderFiles.h"
#include "util/JsonValue.h"
#include "util/PerformanceCounters.h"
#include "project/NotesLibrary.h"
#include "project/remote/MirrorLock.h"
#include "project/remote/NotesHubRecord.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerPaths.h"
#include "platform/HostPlatform.h"
#include "platform/UnixSocket.h"
#include "support/TestPaths.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/services/RemoteHostService.h"

#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::workspace {

struct NoteReminderServiceTestAccess {
  static void LiveInThePast(NoteReminderService& reminders, std::chrono::seconds ago) {
    reminders.operations_.now = [now = std::move(reminders.operations_.now), ago] { return now() - ago.count(); };
    reminders.operations_.arm = [](std::optional<std::int64_t>) {};
  }
};

struct NotesSyncServiceTestAccess {
  static std::weak_ptr<NotesSyncService::Link> CurrentLink(const NotesSyncService& sync) { return sync.link_; }
  static void HoldSaves(NotesSyncService& sync) {
    sync.operations_.link_config = [make = std::move(sync.operations_.link_config)](
                                       const project::remote::RemoteHostTarget& hub) {
      std::optional<NotesSyncService::Link::Config> config = make(hub);
      if (config.has_value()) {
        config->push_delay = std::chrono::hours(1);
        config->quit_budget = std::chrono::hours(1);
      }
      return config;
    };
  }
};

}

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NotesService;
using microide::workspace::NotesFolderRowId;
using microide::workspace::kNotesSyncLineRowId;
using microide::workspace::NotesSyncProblem;
using microide::workspace::NotesSyncProblemRowId;
using microide::workspace::NotesSyncService;
using microide::workspace::NotificationService;
using Access = microide::workspace::WorkspaceShell::TestAccess;
using microide::workspace::QuickPickItem;
using State = NotesSyncService::Link::State;
using Status = plugin::PluginHost::SidebarItem::Status;
using Mark = plugin::PluginHost::SidebarItem::Mark;
using namespace std::chrono_literals;

struct Homes {
  explicit Homes(const std::optional<std::filesystem::path>& data = std::nullopt)
      : data_home{"XDG_DATA_HOME", data.value_or(dir.path() / "data").string()} {}
  std::filesystem::path data_home_path() const { return std::getenv("XDG_DATA_HOME"); }

  TemporaryDirectory dir;
  ScopedEnvVar data_home;
  ScopedAppHomes app_homes{dir.path() / "state", dir.path() / "config"};
};

enum class HubPlace { Elsewhere, Here };

void SettleFlow(FlowFixture& flow) {
  Access::SettleFileWrites(flow.shell);
  flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
  (void)flow.shell.ConsumePendingRenderInvalidation();
  Access::OnFramePresented(flow.shell);
  Access::SettleFileWrites(flow.shell);
}

bool FlowEventually(FlowFixture& flow, const std::function<bool()>& predicate,
                    std::chrono::milliseconds timeout = 20s) {
  return WaitUntil(
      [&] {
        SettleFlow(flow);
        return predicate();
      },
      timeout);
}

bool FlowReaches(FlowFixture& flow, State state, std::chrono::milliseconds timeout = 30s) {
  return FlowEventually(
      flow,
      [&] {
        const std::optional<NotesSyncService::Line> line = Access::NotesSync(flow.shell).StatusLine();
        return line.has_value() && line->state == state;
      },
      timeout);
}

bool IsSyncedLine(std::string_view line, std::string_view hub) {
  const std::string prefix = "Synced with " + std::string(hub) + " \xC2\xB7 ";
  if (!line.starts_with(prefix) || line.size() < prefix.size() + 5) {
    return false;
  }
  const std::string_view clock = line.substr(line.size() - 5);
  return std::isdigit(static_cast<unsigned char>(clock[0])) != 0 &&
         std::isdigit(static_cast<unsigned char>(clock[1])) != 0 && clock[2] == ':' &&
         std::isdigit(static_cast<unsigned char>(clock[3])) != 0 &&
         std::isdigit(static_cast<unsigned char>(clock[4])) != 0;
}

void TestTheSyncedLineSaysWhenItLastSettledAndWhatWasRefused() {
  NotesSyncService::Link::Status status;
  status.state = State::Synced;
  Expect(NotesSyncService::LineText(status, "hub", "14:02") == "Synced with hub \xC2\xB7 14:02",
         "the Synced line names the time of the last settled sync");
  Expect(NotesSyncService::LineText(status, "hub", "") == "Synced with hub",
         "before a sync has settled in this window the line names no time");
  status.blocked = {NotesSyncService::Link::Blocked{.path = "a.md", .reason = "read-only"},
                    NotesSyncService::Link::Blocked{.path = "b.md", .reason = "read-only"}};
  Expect(NotesSyncService::LineText(status, "hub", "14:02") == "Synced with hub \xC2\xB7 14:02 \xC2\xB7 2 saves refused",
         "and how many saves the hub refused");
}

struct SyncFixture {
  explicit SyncFixture(const std::function<void(const std::filesystem::path& notes)>& before_open = {},
                       HubPlace place = HubPlace::Elsewhere)
      : homes{place == HubPlace::Here ? std::optional(host.home / ".local" / "share") : std::nullopt},
        flow{"main.c", "int main;\n", [&before_open](const std::filesystem::path&) {
               if (before_open) {
                 before_open(notes::NotesRoot());
               }
             }} {
    PointSshAt(host.SshArgv());
  }

  FakeSshHost host;
  Homes homes;
  std::filesystem::path hub = host.MakeNotesHub();
  std::string hub_name = "fake-notes-" + std::to_string(::getpid());
  FlowFixture flow;

  std::filesystem::path Notes() const { return notes::NotesRoot(); }
  NotesSyncService& Sync() { return Access::NotesSync(flow.shell); }

  void PointSshAt(const std::vector<std::string>& argv) {
    Expect(Access::SetSettingValueTransient(flow.shell, "remote.ssh_command", JoinArgv(argv)), "the ssh seam is set");
  }

  void SetHub(std::string_view value) {
    Expect(Access::SetSettingValueTransient(flow.shell, "notes.sync_host", std::string(value)),
           "notes.sync_host is set");
    Settle();
  }
  void Link() { SetHub("dev@" + hub_name); }
  std::weak_ptr<NotesSyncService::Link> CurrentLink() { return workspace::NotesSyncServiceTestAccess::CurrentLink(Sync()); }
  void LinkHoldingSaves() {
    workspace::NotesSyncServiceTestAccess::HoldSaves(Sync());
    Link();
  }

  void Settle() { SettleFlow(flow); }
  bool Reaches(State state, std::chrono::milliseconds timeout = 30s) { return FlowReaches(flow, state, timeout); }
  bool Eventually(const std::function<bool()>& predicate, std::chrono::milliseconds timeout = 20s) {
    return FlowEventually(flow, predicate, timeout);
  }

  std::string LineText() {
    const std::optional<NotesSyncService::Line> line = Sync().StatusLine();
    return line.has_value() ? line->text : std::string("(no line)");
  }

  void ShowPlace() {
    Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show notes"), "the Notes place shows");
    Settle();
  }

  const plugin::PluginHost::SidebarItem* Row(std::string_view id) {
    for (const plugin::PluginHost::SidebarItem& item : Access::PluginSidebarItems(flow.shell)) {
      if (item.id == id) {
        return &item;
      }
    }
    return nullptr;
  }

  const NotificationService::Notification* Toast(std::string_view key_prefix) {
    for (const NotificationService::Notification& row : Access::ActiveNotifications(flow.shell)) {
      if (row.key.starts_with(key_prefix)) {
        return &row;
      }
    }
    return nullptr;
  }

  std::string ProblemRow(NotesSyncProblem::Kind kind, const std::filesystem::path& target) {
    return NotesSyncProblemRowId(NotesSyncProblem{.kind = kind, .target = target, .message = {}});
  }

  void Select(std::string_view id) {
    const auto& rows = Access::PluginSidebarItems(flow.shell);
    const auto row = std::ranges::find(rows, id, &plugin::PluginHost::SidebarItem::id);
    Expect(row != rows.end(), "the row is shown: " + std::string(id));
    Access::SetPluginSidebarSelectedIndex(flow.shell, static_cast<std::size_t>(row - rows.begin()));
  }

  void EnterOn(std::string_view id) {
    Select(id);
    Expect(Access::OpenSelectedPluginSidebarItem(flow.shell), "Enter is taken on " + std::string(id));
    Settle();
  }

  std::string EditorText() { return Access::ActiveEditor(flow.shell).SnapshotText().Serialize(); }

  void EditAndSave(const std::filesystem::path& note, std::string_view text) {
    Expect(Access::OpenFileInNewTab(flow.shell, note), "the note opens");
    Settle();
    Access::ActiveEditor(flow.shell).MoveCursorTo(0, 0);
    Expect(Access::HandleTextInput(flow.shell, std::string(text)), "the typing is accepted");
    Expect(Access::ExecuteCommandLine(flow.shell, "save"), "the note saves");
    Settle();
  }
};

void TestASecondWindowSaysWhyItDoesNotSyncAndKeepsItsNotesUsable() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  project::remote::MirrorLock other_window(fixture.Notes() / notes::kSyncFolderName);
  std::string error;
  Expect(other_window.Take(&error) == project::remote::MirrorLock::Result::Held, "another window holds: " + error);
  fixture.Link();
  Expect(fixture.Eventually([&] {
    return fixture.LineText() == "Offline \xC2\xB7 Another microide window syncs these notes.";
  }),
         [&] { return "the line names the other window: " + fixture.LineText(); });
  fixture.EditAndSave(fixture.Notes() / "plan.md", "edited ");
  Expect(ReadFile(fixture.Notes() / "plan.md") == "edited plan\n", "the note saves on disk");
  Expect(fixture.LineText() == "Offline \xC2\xB7 Another microide window syncs these notes.",
         [&] { return "the save waits for no push here: " + fixture.LineText(); });
  Expect(!std::filesystem::exists(fixture.hub / "plan.md"), "nothing reaches the hub from this window");
}

void TestAFirstLinkListsTheShownPlaceWhenItSettlesNotPerBatch() {
  constexpr std::size_t kNotes = 1500;
  SyncFixture fixture;
  for (std::size_t index = 0; index < kNotes; ++index) {
    WriteFile(fixture.hub / ("hub" + std::to_string(index) + ".md"), "from the hub\n");
  }
  fixture.ShowPlace();
  const CounterDelta listings(util::PerfCounterId::NotesFolderListings);
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  const auto all_shown = [&] {
    for (std::size_t index = 0; index < kNotes; ++index) {
      if (fixture.Row((fixture.Notes() / ("hub" + std::to_string(index) + ".md")).string()) == nullptr) {
        return false;
      }
    }
    return true;
  };
  Expect(fixture.Eventually(all_shown), "every pulled note shows once the sync settles");
  Expect(listings() <= 5,
         [&] { return "the place listed when it settled, not per batch: " + std::to_string(listings()); });
}

class ShellThreadQueue {
 public:
  void Post(std::function<void()> job) {
    const std::lock_guard lock(mutex_);
    jobs_.push_back(std::move(job));
  }
  void Drain() {
    std::vector<std::function<void()>> now;
    {
      const std::lock_guard lock(mutex_);
      now.swap(jobs_);
    }
    for (std::function<void()>& job : now) {
      job();
    }
  }

 private:
  std::mutex mutex_;
  std::vector<std::function<void()>> jobs_;
};

void TestSyncTurnedOffAndOnWaitsForTheOldLinkInsteadOfBeingRefusedByIt() {
  FakeSshHost host;
  TemporaryDirectory local;
  const std::filesystem::path notes_folder = local.path() / "notes";
  std::filesystem::create_directories(notes_folder);
  (void)host.MakeNotesHub();
  ShellThreadQueue shell_thread;
  std::vector<std::shared_ptr<NotesSyncService::Link>> retiring;
  NotesSyncService sync(NotesSyncService::Operations{
      .link_config = [&](const project::remote::RemoteHostTarget&) -> std::optional<NotesSyncService::Link::Config> {
        NotesSyncService::Link::Config config;
        config.host = "dev@fake-host";
        config.connect_hub = project::remote::NotesHubOverHostSession(NotesHubSessionConfig(host));
        config.notes = notes_folder;
        config.machine_name = "laptop";
        config.machine_id = [] { return platform::MachineId(); };
        return config;
      },
      .post = [&shell_thread](std::function<void()> job) { shell_thread.Post(std::move(job)); },
      .retire = [&retiring](std::shared_ptr<NotesSyncService::Link> link) { retiring.push_back(std::move(link)); },
  });
  const auto line = [&]() -> std::optional<NotesSyncService::Line> {
    shell_thread.Drain();
    return sync.StatusLine();
  };
  const auto reaches = [&](State state) {
    return WaitUntil([&] { return line().has_value() && line()->state == state; }, 30s);
  };
  sync.Apply("dev@fake-host", "");
  Expect(reaches(State::Synced), "the first link syncs");
  sync.Apply("", "");
  sync.Apply("dev@fake-host", "");
  bool refused = false;
  (void)WaitUntil(
      [&] {
        const std::optional<NotesSyncService::Line> now = line();
        refused = refused || (now.has_value() && now->reason == NotesSyncService::Link::kSyncedElsewhere);
        return false;
      },
      1500ms);
  Expect(!refused, "the new link waits for the old one it replaces, not refused by its lock");
  retiring.clear();
  Expect(reaches(State::Synced), "and syncs once the old one is gone");
}

void TestWithTheSettingEmptyNothingSyncs() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.Settle();
  fixture.EditAndSave(fixture.Notes() / "plan.md", "edited ");
  fixture.ShowPlace();
  Expect(!fixture.Sync().On() && !fixture.Sync().Linked(), "no link is made");
  Expect(!fixture.Sync().StatusLine().has_value() && fixture.Row(kNotesSyncLineRowId) == nullptr,
         "the Notes place shows no sync line");
  Expect(Access::ControlUi(fixture.flow.shell)["notesSync"].IsNull(), "the ui query reports no sync");
  Expect(!std::filesystem::exists(fixture.Notes() / notes::kSyncFolderName / "hub") &&
             !std::filesystem::exists(fixture.Notes() / notes::kSyncFolderName / "state"),
         "no sync state is kept");
  Expect(!std::filesystem::exists(fixture.hub / "plan.md"), "nothing reaches the hub");
  Expect(!Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync is refused while sync is off");
}

void TestASavedNoteKeepsItsOldTextWithSyncOff() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  const auto kept = [&] { return notes::ListVersions(fixture.Notes(), "plan.md"); };
  const std::filesystem::path plan = fixture.Notes() / "plan.md";
  fixture.EditAndSave(plan, "one ");
  Expect(kept().size() == 1 && ReadFile(kept().front().file) == "plan\n", "a save keeps the text it replaced");
  fixture.EditAndSave(plan, "two ");
  Expect(kept().size() == 1, "the next save, within 10 minutes, keeps nothing more");

  Expect(notes::MoveHistory(fixture.Notes(), "plan.md", "elsewhere.md") &&
             notes::KeepVersion(fixture.Notes(), "plan.md", "earlier", std::chrono::system_clock::now() - 3min),
         "the last version is 3 minutes old");
  Expect(Access::SetSettingValueTransient(fixture.flow.shell, "notes.history_interval_minutes", "2"), "every 2 minutes");
  fixture.Settle();
  fixture.EditAndSave(plan, "three ");
  Expect(kept().size() == 2 && ReadFile(kept().front().file) == "two one plan\n", "the interval setting applies at once");

  Expect(notes::KeepVersion(fixture.Notes(), "other.md", "forty days old",
                            std::chrono::system_clock::now() - std::chrono::days{40}) &&
             Access::SetSettingValueTransient(fixture.flow.shell, "notes.history_days", "30"),
         "a shorter age is chosen");
  fixture.Settle();
  Access::DrainProjectBackgroundExecutor(fixture.flow.shell);
  Expect(notes::ListVersions(fixture.Notes(), "other.md").size() == 1, "which removes nothing before the next start");

  project::FileWriteGate& gate = Access::RemoteHosts(fixture.flow.shell).LocalProjectWriteGate();
  for (const std::string_view no_note : {".reminders/plan.md", "attachments/readme.md", "attachments/plan.png"}) {
    WriteFile(fixture.Notes() / no_note, "before");
    Expect(gate.WriteText(fixture.Notes() / no_note, "after", project::WriteExpectation::Anything()).ok &&
               notes::ListVersions(fixture.Notes(), no_note).empty(),
           std::string(no_note) + " is no note and has no history");
  }
}

void TestTheFirstLinkFetchesEachHubNoteOnceWhileTheNotesPlaceWatches() {
  constexpr std::size_t kNotes = 500;
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "local.md", "local\n"); });
  for (std::size_t i = 0; i < kNotes; ++i) {
    WriteFile(fixture.hub / ("n" + std::to_string(i) + ".md"), "note " + std::to_string(i) + "\n");
  }
  fixture.ShowPlace();
  Expect(fixture.Eventually([&] { return Access::Notes(fixture.flow.shell).Listings().WatchesNatively(); }),
         "the shown place watches the notes folder natively before the link starts, so pulled files wake it");
  const CounterDelta reads_counted(util::PerfCounterId::RemoteFileReads);
  const CounterDelta bytes_counted(util::PerfCounterId::RemoteBytesReceived);
  const CounterDelta walks_counted(util::PerfCounterId::RemoteMirrorTreeWalks);
  const CounterDelta manifests_counted(util::PerfCounterId::RemoteManifestFetches);
  const CounterDelta rescans_counted(util::PerfCounterId::RemoteLocalRescans);
  const CounterDelta stats_counted(util::PerfCounterId::RemoteLocalRescanStats);
  fixture.Link();
  Expect(fixture.Eventually(
             [&] {
               return fixture.Sync().StatusLine().has_value() && fixture.Sync().StatusLine()->state == State::Synced &&
                      std::filesystem::exists(fixture.Notes() / ("n" + std::to_string(kNotes - 1) + ".md"));
             },
             120s),
         [&] { return "the first link pulls every hub note: " + fixture.LineText(); });
  const std::uint64_t reads = reads_counted();
  const std::uint64_t bytes = bytes_counted();
  const std::uint64_t walks = walks_counted();
  fixture.Settle();
  const std::uint64_t manifests = manifests_counted();
  const std::uint64_t rescans = rescans_counted();
  const std::uint64_t stats = stats_counted();
  std::fprintf(stderr,
               "first link of %zu notes with the Notes place shown: %llu fetches, %llu bytes received, %llu sweeps, "
               "%llu listings, %llu rescans, %llu rescan stats\n",
               kNotes, static_cast<unsigned long long>(reads), static_cast<unsigned long long>(bytes),
               static_cast<unsigned long long>(walks), static_cast<unsigned long long>(manifests),
               static_cast<unsigned long long>(rescans), static_cast<unsigned long long>(stats));
  Expect(reads == kNotes, "each hub note is fetched once while the Notes place's watch reports the pulled files: " +
                              std::to_string(reads) + " fetches for " + std::to_string(kNotes) + " notes");
  Expect(manifests == 1, "the first link lists once; the place's wakes on pulled files list nothing: " +
                             std::to_string(manifests) + " listings");
  Expect(rescans <= 3 && stats <= 3 * (kNotes + 1),
         "a wake while the notes land only owes a rescan; after the last landing the owed one runs, and each "
         "watch report already fired by then runs one more (at most two: the latch lets the next report fire "
         "while the last one still travels to the engine): " +
             std::to_string(rescans) + " rescans, " + std::to_string(stats) + " stats");
}

void WriteSizableHubNotes(const std::filesystem::path& hub, std::size_t count) {
  const std::string body(48 * 1024, 'x');
  for (std::size_t i = 0; i < count; ++i) {
    WriteFile(hub / ("n" + std::to_string(i) + ".md"), "note " + std::to_string(i) + "\n" + body + "\n");
  }
}

std::size_t CountPulledNotes(const std::filesystem::path& notes_root) {
  std::size_t pulled = 0;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(notes_root, ec)) {
    const std::string name = entry.path().filename().string();
    pulled += name.starts_with("n") && name.ends_with(".md") ? 1 : 0;
  }
  return pulled;
}

constexpr std::size_t kNotesOfAHeldPull = 300;
constexpr std::size_t kRepliesOfAHeldPull = 5 * 1024 * 1024;

std::string LastPulledNote() { return "n99.md"; }

template <typename MidPull>
bool HoldingTheFirstPull(FlowFixture& flow, const FakeSshHost& host, const std::filesystem::path& notes_root,
                         MidPull&& mid_pull) {
  const bool held = FlowEventually(
      flow, [&] { return host.RepliesAreHeld() && CountPulledNotes(notes_root) > 0; }, 120s);
  if (held && CountPulledNotes(notes_root) < kNotesOfAHeldPull) {
    mid_pull();
    host.ReleaseReplies();
    return true;
  }
  host.ReleaseReplies();
  return false;
}

void TestTheLineSaysSyncingUntilTheFirstPullHasLanded() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "local.md", "local\n"); });
  WriteSizableHubNotes(fixture.hub, kNotesOfAHeldPull);
  fixture.host.HoldRepliesAfter(kRepliesOfAHeldPull);
  fixture.PointSshAt(fixture.host.SshArgv());
  fixture.Link();
  Expect(HoldingTheFirstPull(fixture.flow, fixture.host, fixture.Notes(),
                             [&] {
                               Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"),
                                      "notes-sync runs mid-pull");
                             }),
         "the pull is held half done, with a sync asked then");
  std::size_t not_syncing_mid_pull = 0;
  std::string first_wrong_line;
  Expect(fixture.Eventually(
             [&] {
               const std::size_t pulled = CountPulledNotes(fixture.Notes());
               const std::optional<NotesSyncService::Line> line = fixture.Sync().StatusLine();
               if (pulled < kNotesOfAHeldPull && (!line.has_value() || line->state != State::Syncing) &&
                   not_syncing_mid_pull++ == 0) {
                 first_wrong_line = std::to_string(pulled) + " of " + std::to_string(kNotesOfAHeldPull) + ": " +
                                    fixture.LineText();
               }
               return pulled == kNotesOfAHeldPull && line.has_value() && line->state == State::Synced;
             },
             120s),
         [&] { return "the first link lands every note and says Synced: " + fixture.LineText(); });
  Expect(not_syncing_mid_pull == 0, [&] {
    return "the line says Syncing while the first pull lands: " + std::to_string(not_syncing_mid_pull) +
           " polls said otherwise, first at " + first_wrong_line;
  });
}

void TestSettingTheHubLinksAndSaysSo() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "Work" / "plan.md", "plan\n"); });
  WriteFile(fixture.hub / "todo.md", "todo\n");
  fixture.ShowPlace();
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "the link reaches Synced: " + fixture.LineText(); });
  Expect(IsSyncedLine(fixture.LineText(), fixture.hub_name), [&] { return "the line: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] {
           return std::filesystem::exists(fixture.hub / "Work" / "plan.md") &&
                  std::filesystem::exists(fixture.Notes() / "todo.md");
         }),
         "each side gets the other's note");
  Expect(fixture.Eventually([&] {
           const plugin::PluginHost::SidebarItem* row = fixture.Row(kNotesSyncLineRowId);
           return row != nullptr && row->label == fixture.LineText() && row->status == Status::Done;
         }),
         "the Notes place shows the line");
  fixture.SetHub("");
  Expect(!fixture.Sync().Linked() && !fixture.Sync().StatusLine().has_value(), "emptying the setting unlinks");
}

void TestTheLinkFollowsAChangedSshCommand() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.PointSshAt({"false"});
  fixture.Link();
  Expect(fixture.Reaches(State::Offline), [&] { return "with ssh failing the link is offline: " + fixture.LineText(); });
  fixture.PointSshAt(fixture.host.SshArgv());
  Expect(fixture.Reaches(State::Synced),
         [&] { return "the link connects with the ssh command set after it was made: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }), "the note reaches the hub");
}

void TestASshCommandChangedTwiceDuringAnAttemptLeavesOneLink() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  TemporaryDirectory scratch;
  const auto wrapper = [&](std::string_view name, std::string_view then) {
    const std::filesystem::path path = scratch.path() / name;
    WriteFile(path, "#!/bin/sh\necho x >> " + (scratch.path() / (std::string(name) + ".log")).string() + "\n" +
                        std::string(then) + "\n");
    std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    return path.string();
  };
  const auto calls = [&](std::string_view name) {
    const std::filesystem::path log = scratch.path() / (std::string(name) + ".log");
    return std::filesystem::exists(log) ? ReadFile(log).size() / 2 : std::size_t{0};
  };
  const std::string slow = wrapper("slow", "sleep 2; exit 255");
  const std::string failing = wrapper("failing", "exit 255");
  const std::string working = wrapper("working", "exec " + JoinArgv(fixture.host.SshArgv()) + " \"$@\"");
  fixture.PointSshAt({slow});
  fixture.Link();
  Expect(fixture.Eventually([&] { return calls("slow") > 0; }), "the first link's attempt is under way");
  std::vector<std::weak_ptr<NotesSyncService::Link>> earlier = {fixture.CurrentLink()};
  fixture.PointSshAt({failing});
  earlier.push_back(fixture.CurrentLink());
  fixture.PointSshAt({working});
  Expect(fixture.Reaches(State::Synced), [&] { return "the link made last connects: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }), "the note reaches the hub");
  Expect(earlier[0].lock() != fixture.CurrentLink().lock() && earlier[1].lock() != fixture.CurrentLink().lock(),
         "each ssh command made its own link");
  Expect(fixture.Eventually([&] { return earlier[0].expired() && earlier[1].expired(); }),
         "no link made with an earlier ssh command is left to try again");
}

void TestAFailedFirstConnectIsRetried() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  TemporaryDirectory scratch;
  const std::filesystem::path unreachable = scratch.path() / "unreachable";
  const std::filesystem::path ssh = scratch.path() / "ssh";
  WriteFile(unreachable, "");
  WriteFile(ssh, "#!/bin/sh\nif [ -e " + unreachable.string() + " ]; then exit 255; fi\nexec " +
                     JoinArgv(fixture.host.SshArgv()) + " \"$@\"\n");
  std::filesystem::permissions(ssh, std::filesystem::perms::owner_all);
  fixture.PointSshAt({ssh.string()});
  fixture.Link();
  Expect(fixture.Reaches(State::Offline), [&] { return "with the hub unreachable the link is offline: " + fixture.LineText(); });
  std::filesystem::remove(unreachable);
  Expect(fixture.Reaches(State::Synced),
         [&] { return "once the hub is reachable the link connects by itself: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }), "the note reaches the hub");
}

void TestASaveWaitsUntilTheWindowLosesFocus() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.LinkHoldingSaves();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }), "plan is on the hub");
  fixture.EditAndSave(fixture.Notes() / "plan.md", "edited ");
  Expect(fixture.Eventually([&] { return fixture.Sync().WaitingChanges().size() == 1; }), "the save is waiting");
  WriteFile(fixture.hub / "from-hub.md", "hub\n");
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.Notes() / "from-hub.md"); }),
         "the link pulls a change of the hub meanwhile");
  Expect(ReadFile(fixture.hub / "plan.md") == "plan\n", "the save waits for the push delay");
  Expect(SendWindowFocus(fixture.flow.shell, false), "the window loses focus");
  Expect(fixture.Eventually([&] { return ReadFile(fixture.hub / "plan.md") == "edited plan\n"; }, 10s),
         "losing focus pushes the save at once");
}

void TestTheWaitingNotesAreNamedAsTheLineCountsThem() {
  SyncFixture fixture([](const std::filesystem::path& notes) {
    WriteFile(notes / "plan.md", "plan\n");
    WriteFile(notes / "Work" / "todo.md", "todo\n");
  });
  fixture.LinkHoldingSaves();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "Work" / "todo.md"); }), "todo is on the hub");
  fixture.EditAndSave(fixture.Notes() / "Work" / "todo.md", "edited ");
  fixture.Settle();
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync-waiting"), "notes-sync-waiting runs");
  Expect(fixture.Eventually([&] { return Access::QuickPick(fixture.flow.shell).title == "Waiting to Sync"; }),
         "the waiting changes are listed");
  const std::vector<QuickPickItem>& items = Access::QuickPick(fixture.flow.shell).items;
  const std::optional<NotesSyncService::Line> line = Access::NotesSync(fixture.flow.shell).StatusLine();
  Expect(line.has_value() && line->waiting == items.size(),
         "the picker lists what the line counts: " + std::to_string(items.size()) + " listed, " +
             (line.has_value() ? std::to_string(line->waiting) : std::string("no line")) + " counted");
  Expect(items.size() == 1 && items.front().primary_label == "todo.md" &&
             items.front().secondary_label == "Work \xC2\xB7 saved" &&
             items.front().value == "open " + workspace::QuoteCommandArg((fixture.Notes() / "Work" / "todo.md").string()),
         "the save waiting for the push delay is named with its folder and opens the note: " +
             (items.empty() ? std::string("none") : items.front().secondary_label));
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs");
  Expect(fixture.Eventually([&] { return ReadFile(fixture.hub / "Work" / "todo.md") == "edited todo\n"; }), "the save is pushed");
  Expect(fixture.Eventually([&] { return Access::NotesSync(fixture.flow.shell).WaitingChanges().empty(); }),
         "and nothing waits any more");
}

void TestAPulledChangeReachesOpenTabs() {
  SyncFixture fixture([](const std::filesystem::path& notes) {
    WriteFile(notes / "plan.md", "plan\n");
    WriteFile(notes / "draft.md", "draft\n");
    WriteFile(notes / "gone.md", "gone\n");
  });
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "gone.md"); }), "the notes reach the hub");

  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.Notes() / "plan.md"), "plan opens");
  fixture.Settle();
  WriteFile(fixture.hub / "plan.md", "plan from the hub\n");
  Expect(fixture.Eventually([&] { return fixture.EditorText() == "plan from the hub\n"; }),
         [&] { return "a clean tab shows the pulled text: " + fixture.EditorText(); });

  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.Notes() / "draft.md"), "draft opens");
  fixture.Settle();
  Access::ActiveEditor(fixture.flow.shell).MoveCursorTo(0, 0);
  Expect(Access::HandleTextInput(fixture.flow.shell, "unsaved "), "the draft gets unsaved typing");
  WriteFile(fixture.hub / "draft.md", "draft from the hub\n");
  Expect(fixture.Eventually([&] { return ReadFile(fixture.Notes() / "draft.md") == "draft from the hub\n"; }),
         "the pull lands on disk");
  fixture.Settle();
  Expect(fixture.EditorText() == "unsaved draft\n", "a dirty tab keeps its typing");

  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.Notes() / "gone.md"), "gone opens");
  fixture.Settle();
  std::filesystem::remove(fixture.hub / "gone.md");
  const auto open_on_gone = [&] {
    return std::ranges::any_of(Access::OpenTabs(fixture.flow.shell), [&](const auto& tab) {
      return tab.editor_state.has_value() &&
             tab.editor_state->viewport.path().filename() == std::filesystem::path("gone.md");
    });
  };
  Expect(fixture.Eventually([&] { return !open_on_gone(); }), "a pulled delete closes the clean tab");
  Expect(!std::filesystem::exists(fixture.Notes() / "gone.md"), "the note left this machine's notes");
}

void TestANoteCreatedByAnotherProgramTravelsAtNotesSync() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  WriteFile(fixture.Notes() / "Work" / "imported.md", "imported\n");
  WriteFile(fixture.Notes() / "plan.md", "plan\nedited outside\n");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs");
  Expect(fixture.Eventually([&] {
           return Holds(fixture.hub / "Work" / "imported.md", "imported\n") &&
                  Holds(fixture.hub / "plan.md", "plan\nedited outside\n");
         }),
         "a note another program created while the link ran reaches the hub at notes-sync, as an edit does");
}

void TestAReminderTravelsBothWays() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  workspace::NoteReminderService& reminders = Access::NoteReminders(fixture.flow.shell);
  const std::filesystem::path plan = fixture.Notes() / "plan.md";
  const std::filesystem::path on_hub = fixture.hub / notes::ReminderFilePath("plan.md");
  const std::int64_t later = reminders.Now() + 3600;

  std::filesystem::create_directories(on_hub.parent_path());
  WriteFile(on_hub, notes::EncodeReminderFile({.due = later, .changed = reminders.Now()}));
  Expect(fixture.Eventually([&] { return reminders.Find(plan) != nullptr && reminders.Find(plan)->due == later; }),
         "a reminder set on another machine is pending here after the pull");

  WriteFile(on_hub, notes::EncodeReminderFile({.due = 0, .unseen = true, .changed = reminders.Now()}));
  Expect(fixture.Eventually([&] { return fixture.Toast("note.reminder:plan.md") != nullptr; }),
         "a reminder that rang on another machine first rings here");
  Expect(reminders.UnseenCount() == 1, "and waits to be seen");

  std::filesystem::remove(on_hub);
  Expect(fixture.Eventually([&] { return reminders.Find(plan) == nullptr && fixture.Toast("note.reminder:") == nullptr; }),
         "seen on the other machine, its toast closes and its mark goes here");
  Expect(!std::filesystem::exists(fixture.Notes() / notes::ReminderFilePath("plan.md")), "its file left this machine");

  Expect(reminders.Remind(plan, "2h").empty(), "a reminder is set here");
  const std::int64_t due = reminders.Find(plan)->due;
  Expect(fixture.Eventually([&] {
           const std::optional<notes::ReminderRecord> record = notes::ReadReminderFile(on_hub);
           return record.has_value() && record->due == due;
         }),
         "a reminder set here reaches the hub");
}

bool EverRang(const FlowFixture& flow, std::string_view key) {
  return std::ranges::any_of(Access::RecentNotifications(flow.shell),
                             [key](const NotificationService::Posted& posted) { return posted.row.key == key; });
}

std::int64_t WallClockSeconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

struct LaunchedSync {
  FakeSshHost host;
  Homes homes;
  std::filesystem::path hub = host.MakeNotesHub();
  std::string hub_host = "dev@fake-notes-" + std::to_string(::getpid());
  std::int64_t now = WallClockSeconds();
  notes::ReminderRecord later{.due = now + 3600, .changed = now - 300};

  [[nodiscard]] std::function<void(workspace::WorkspaceShell&, const std::filesystem::path&)> WithSync() {
    return [this](workspace::WorkspaceShell& shell, const std::filesystem::path&) {
      Expect(Access::SetSettingValueTransient(shell, "remote.ssh_command", JoinArgv(host.SshArgv())) &&
                 Access::SetSettingValueTransient(shell, "notes.sync_host", hub_host),
             "this machine syncs its notes from its start");
    };
  }

  [[nodiscard]] bool RemindLater(const std::filesystem::path& root, const std::string& note) const {
    return notes::StoreReminderFile(project::LocalFileWriteGate(), root, note, later);
  }

  [[nodiscard]] static std::filesystem::path ReminderOf(const std::filesystem::path& root, const std::string& note) {
    return root / notes::ReminderFilePath(note);
  }
};

void TestAReminderSeenElsewhereWhileThisMachineWasOffDoesNotRingAtLaunch() {
  LaunchedSync sync;
  const std::filesystem::path& hub = sync.hub;
  const std::filesystem::path plan = notes::NotesRoot() / "plan.md";
  WriteFile(plan, "plan\n");
  const std::string key = workspace::NoteReminderService::NotificationKey("plan.md");
  const std::filesystem::path on_hub = hub / notes::ReminderFilePath("plan.md");
  std::int64_t due = 0;
  {
    FlowFixture first("main.c", "int main;\n", sync.WithSync());
    Expect(FlowReaches(first, State::Synced), "the first run links");
    workspace::NoteReminderService& reminders = Access::NoteReminders(first.shell);
    workspace::NoteReminderServiceTestAccess::LiveInThePast(reminders, 2h);
    due = reminders.Now() + 3600;
    Expect(reminders.Set(plan, {.due = due}), "a reminder is set for an hour later, by a clock two hours behind");
    Expect(Access::ExecuteCommandLine(first.shell, "notes-sync"), "notes-sync runs");
    Expect(FlowEventually(first,
                          [&] {
                            const std::optional<notes::ReminderRecord> record = notes::ReadReminderFile(on_hub);
                            return record.has_value() && record->due == due;
                          }),
           "the reminder reaches the hub");
    Expect(!EverRang(first, key) && reminders.Now() < due, "the first run quits before the reminder is due");
    first.shell.Shutdown();
  }
  std::filesystem::remove(on_hub);
  Expect(WallClockSeconds() > due, "the reminder came due while this machine was off");

  FlowFixture second("main.c", "int main;\n", sync.WithSync());
  Expect(FlowReaches(second, State::Synced), "the next run links");
  workspace::NoteReminderService& reminders = Access::NoteReminders(second.shell);
  Expect(FlowEventually(second,
                        [&] {
                          return reminders.Find(plan) == nullptr &&
                                 !std::filesystem::exists(notes::NotesRoot() / notes::ReminderFilePath("plan.md"));
                        }),
         "the reminder seen on another machine while this one was off is gone here once it synced");
  SettleFlow(second);
  Expect(!EverRang(second, key) && reminders.UnseenCount() == 0 && !reminders.HoldsLaunchRings(),
         "and it never rang at launch, though it was overdue when this machine started");
}

void TestTheLaunchHoldLastsUntilTheFirstPullHasLanded() {
  LaunchedSync sync;
  const std::filesystem::path& hub = sync.hub;
  WriteSizableHubNotes(hub, kNotesOfAHeldPull);
  sync.host.HoldRepliesAfter(kRepliesOfAHeldPull);
  WriteFile(notes::NotesRoot() / "plan.md", "plan\n");
  Expect(notes::StoreReminderFile(project::LocalFileWriteGate(), notes::NotesRoot(), "plan.md",
                                  notes::ReminderRecord{.due = sync.now - 60, .changed = sync.now - 120}),
         "an overdue reminder is on disk before the start");
  const std::string late_note = LastPulledNote();
  Expect(sync.RemindLater(notes::NotesRoot(), late_note) && sync.RemindLater(hub, late_note),
         "a reminder of a hub note not pulled yet is here and on the hub, so the launch holds an orphan sweep");
  const std::filesystem::path late_here = LaunchedSync::ReminderOf(notes::NotesRoot(), late_note);
  const std::filesystem::path late_on_hub = LaunchedSync::ReminderOf(hub, late_note);
  FlowFixture flow("main.c", "int main;\n", sync.WithSync());
  const std::string key = workspace::NoteReminderService::NotificationKey("plan.md");
  std::size_t reminder_gone = 0;
  Expect(HoldingTheFirstPull(flow, sync.host, notes::NotesRoot(),
                             [&] {
                               Expect(Access::ExecuteCommandLine(flow.shell, "notes-sync"), "notes-sync runs mid-pull");
                             }),
         "the pull is held half done, with a sync asked then");
  std::size_t released_mid_pull = 0;
  std::size_t first_release = 0;
  Expect(FlowEventually(
             flow,
             [&] {
               const std::size_t pulled = CountPulledNotes(notes::NotesRoot());
               if (pulled < kNotesOfAHeldPull &&
                   (!Access::NotesSync(flow.shell).FirstOutcomePending(sync.hub_host) || EverRang(flow, key)) &&
                   released_mid_pull++ == 0) {
                 first_release = pulled;
               }
               if (!std::filesystem::exists(late_here) || !std::filesystem::exists(late_on_hub)) {
                 ++reminder_gone;
               }
               return pulled == kNotesOfAHeldPull && EverRang(flow, key);
             },
             120s),
         "the first pull lands every note, then the held reminder rings");
  SettleFlow(flow);
  Expect(reminder_gone == 0 && std::filesystem::exists(late_here) && std::filesystem::exists(late_on_hub),
         "the orphan sweep deletes no reminder of a note still to land, here or on the hub: gone in " +
             std::to_string(reminder_gone) + " polls; at the end here=" +
             std::to_string(std::filesystem::exists(late_here)) +
             " hub=" + std::to_string(std::filesystem::exists(late_on_hub)));
  Expect(released_mid_pull == 0, [&] {
    return "the launch hold lasts until the first pull has landed: released at " + std::to_string(first_release) +
           " of " + std::to_string(kNotesOfAHeldPull) + " notes";
  });
}

pid_t HubServerPid(const FakeSshHost& host) {
  const int fd = platform::ConnectUnixSocket(project::remote::ServerSocketPath(host.server_dir()));
  if (fd < 0) {
    return 0;
  }
  auto client = project::remote::RemoteServerClient::Create();
  std::string error;
  if (!client->ConnectFds(fd, fd, project::remote::HelloRequest{.release = "test"}, &error)) {
    return 0;
  }
  const std::optional<project::remote::ServerStatus> status = client->Status(&error);
  return static_cast<pid_t>(status.has_value() ? status->pid.value_or(0) : 0);
}

void TestAHubLostDuringTheFirstPullDeletesNoReminderOfANoteStillToLand() {
  LaunchedSync sync;
  const std::filesystem::path& hub = sync.hub;
  WriteSizableHubNotes(hub, kNotesOfAHeldPull);
  sync.host.HoldRepliesAfter(kRepliesOfAHeldPull);
  const std::string late_note = LastPulledNote();
  Expect(sync.RemindLater(notes::NotesRoot(), late_note) && sync.RemindLater(hub, late_note),
         "a reminder of a hub note not pulled yet is here and on the hub, so the launch holds an orphan sweep");
  const std::filesystem::path late_here = LaunchedSync::ReminderOf(notes::NotesRoot(), late_note);
  const std::filesystem::path late_on_hub = LaunchedSync::ReminderOf(hub, late_note);
  FlowFixture flow("main.c", "int main;\n", sync.WithSync());
  Expect(HoldingTheFirstPull(flow, sync.host, notes::NotesRoot(),
                             [&] {
                               const pid_t server = HubServerPid(sync.host);
                               Expect(server > 0 && ::kill(server, SIGKILL) == 0, "the hub's server is killed");
                             }),
         "the hub is lost while its first pull is held half done");
  std::size_t reminder_gone = 0;
  Expect(FlowEventually(
             flow,
             [&] {
               const std::size_t pulled = CountPulledNotes(notes::NotesRoot());
               if (!std::filesystem::exists(late_here) || !std::filesystem::exists(late_on_hub)) {
                 ++reminder_gone;
               }
               return pulled == kNotesOfAHeldPull && Access::NotesSync(flow.shell).Synced();
             },
             180s),
         [&] { return "the link comes back and lands every note: " + std::to_string(CountPulledNotes(notes::NotesRoot())); });
  SettleFlow(flow);
  Expect(reminder_gone == 0 && std::filesystem::exists(late_here) && std::filesystem::exists(late_on_hub),
         "a lost link deletes no reminder of a note still to land: gone in " + std::to_string(reminder_gone) +
             " polls; at the end here=" + std::to_string(std::filesystem::exists(late_here)) +
             " hub=" + std::to_string(std::filesystem::exists(late_on_hub)));
}

void TestAHubNoteWhoseFetchFailsKeepsItsReminder() {
  LaunchedSync sync;
  const std::filesystem::path& hub = sync.hub;
  WriteSizableHubNotes(hub, kNotesOfAHeldPull);
  sync.host.HoldRepliesAfter(kRepliesOfAHeldPull);
  WriteFile(hub / "zz.md", "listed, then unreadable\n");
  Expect(sync.RemindLater(notes::NotesRoot(), "zz.md") && sync.RemindLater(hub, "zz.md") &&
             sync.RemindLater(notes::NotesRoot(), "gone.md"),
         "a reminder of a hub note is here and on the hub, and one of a note that is nowhere is here");
  const std::filesystem::path kept_here = LaunchedSync::ReminderOf(notes::NotesRoot(), "zz.md");
  const std::filesystem::path kept_on_hub = LaunchedSync::ReminderOf(hub, "zz.md");
  const std::filesystem::path gone_here = LaunchedSync::ReminderOf(notes::NotesRoot(), "gone.md");
  FlowFixture flow("main.c", "int main;\n", sync.WithSync());
  Expect(HoldingTheFirstPull(flow, sync.host, notes::NotesRoot(),
                             [&] { std::filesystem::permissions(hub / "zz.md", std::filesystem::perms::none); }),
         "the hub note was listed, then made unreadable while the pull is held");
  const bool swept = FlowEventually(
      flow,
      [&] {
        return CountPulledNotes(notes::NotesRoot()) == kNotesOfAHeldPull &&
               Access::NotesSync(flow.shell).Synced() && !std::filesystem::exists(gone_here);
      },
      120s);
  std::filesystem::permissions(hub / "zz.md", std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  Expect(swept, "the first sync settles and the sweep removes the reminder of a note that is nowhere");
  Expect(!std::filesystem::exists(notes::NotesRoot() / "zz.md"), "the note the hub could not serve is not here");
  SettleFlow(flow);
  Expect(std::filesystem::exists(kept_here) && std::filesystem::exists(kept_on_hub),
         "the reminder of a listed note that failed to fetch stays here and on the hub: here=" +
             std::to_string(std::filesystem::exists(kept_here)) +
             " hub=" + std::to_string(std::filesystem::exists(kept_on_hub)));
}

void TestAHubNoteTheHubCannotReadKeepsItsReminder() {
  LaunchedSync sync;
  const std::filesystem::path& hub = sync.hub;
  WriteFile(hub / "plain.md", "readable\n");
  WriteFile(hub / "zz.md", "never readable\n");
  Expect(sync.RemindLater(notes::NotesRoot(), "zz.md") && sync.RemindLater(hub, "zz.md") &&
             sync.RemindLater(notes::NotesRoot(), "gone.md"),
         "a reminder of a hub note is here and on the hub, and one of a note that is nowhere is here");
  std::filesystem::permissions(hub / "zz.md", std::filesystem::perms::none);
  if (::access((hub / "zz.md").c_str(), R_OK) == 0) {
    return;
  }
  const std::filesystem::path kept_here = LaunchedSync::ReminderOf(notes::NotesRoot(), "zz.md");
  const std::filesystem::path kept_on_hub = LaunchedSync::ReminderOf(hub, "zz.md");
  const std::filesystem::path gone_here = LaunchedSync::ReminderOf(notes::NotesRoot(), "gone.md");
  FlowFixture flow("main.c", "int main;\n", sync.WithSync());
  const bool swept = FlowEventually(
      flow,
      [&] {
        return std::filesystem::exists(notes::NotesRoot() / "plain.md") && Access::NotesSync(flow.shell).Synced() &&
               !std::filesystem::exists(gone_here);
      },
      60s);
  SettleFlow(flow);
  const bool here = std::filesystem::exists(kept_here);
  const bool on_hub = std::filesystem::exists(kept_on_hub);
  std::filesystem::permissions(hub / "zz.md", std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  Expect(swept, "the first sync settles and the sweep removes the reminder of a note that is nowhere");
  Expect(!std::filesystem::exists(notes::NotesRoot() / "zz.md"), "the note the hub cannot read is not here");
  Expect(here && on_hub, "the reminder of a note the hub lists but cannot read stays here and on the hub: here=" +
                             std::to_string(here) + " hub=" + std::to_string(on_hub));
}

void TestAnOrphanSweepWhoseLinkClosesDeletesNothingAndWaitsForTheNextSync() {
  LaunchedSync sync;
  const std::filesystem::path& hub = sync.hub;
  WriteSizableHubNotes(hub, kNotesOfAHeldPull);
  sync.host.HoldRepliesAfter(kRepliesOfAHeldPull);
  WriteFile(hub / "zz.md", "listed, then unreadable\n");
  Expect(sync.RemindLater(notes::NotesRoot(), "zz.md") && sync.RemindLater(hub, "zz.md"),
         "a reminder of a hub note is here and on the hub");
  const std::filesystem::path kept_here = LaunchedSync::ReminderOf(notes::NotesRoot(), "zz.md");
  const std::filesystem::path kept_on_hub = LaunchedSync::ReminderOf(hub, "zz.md");
  const std::filesystem::path gone_here = LaunchedSync::ReminderOf(notes::NotesRoot(), "gone.md");
  FlowFixture flow("main.c", "int main;\n", sync.WithSync());
  Expect(HoldingTheFirstPull(flow, sync.host, notes::NotesRoot(),
                             [&] { std::filesystem::permissions(hub / "zz.md", std::filesystem::perms::none); }),
         "zz.md was listed, then made unreadable while the pull is held");
  Expect(FlowEventually(
             flow,
             [&] {
               return CountPulledNotes(notes::NotesRoot()) == kNotesOfAHeldPull &&
                      Access::NotesSync(flow.shell).Synced() &&
                      !Access::NoteReminderSync(flow.shell).HoldsOrphanSweep();
             },
             120s),
         "the first link settles with zz.md listed but not landed, and the launch's sweep has run");
  SettleFlow(flow);
  Expect(std::filesystem::exists(kept_here), "the launch's sweep keeps the reminder of the listed note");

  Expect(sync.RemindLater(notes::NotesRoot(), "gone.md"),
         "a reminder of a note that is nowhere appears here");
  Expect(Access::NotesSync(flow.shell).Synced(), "the link is Synced when the sweep starts");
  Access::NoteReminderSync(flow.shell).SweepOrphans();
  Expect(Access::SetSettingValueTransient(flow.shell, "notes.sync_host", "") && !Access::NotesSync(flow.shell).Linked(),
         "sync is turned off, closing the link, before the sweep's read is answered");
  Expect(FlowEventually(flow, [&] { return Access::NoteReminderSync(flow.shell).HoldsOrphanSweep(); }, 30s),
         "the sweep answered after the link closed knows nothing of the hub and is held again");
  SettleFlow(flow);
  Expect(std::filesystem::exists(kept_here) && std::filesystem::exists(kept_on_hub) && std::filesystem::exists(gone_here),
         "a sweep that cannot ask the hub deletes nothing: zz here=" + std::to_string(std::filesystem::exists(kept_here)) +
             " hub=" + std::to_string(std::filesystem::exists(kept_on_hub)) +
             " gone here=" + std::to_string(std::filesystem::exists(gone_here)));

  std::filesystem::permissions(hub / "zz.md", std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  const CounterDelta relisted(util::PerfCounterId::RemoteManifestFetches);
  Expect(Access::SetSettingValueTransient(flow.shell, "notes.sync_host", sync.hub_host), "sync is turned on again");
  std::size_t synced_before_a_listing = 0;
  const bool swept = FlowEventually(
      flow,
      [&] {
        const bool synced = Access::NotesSync(flow.shell).Synced();
        if (synced && relisted() == 0) {
          ++synced_before_a_listing;
        }
        return synced && !std::filesystem::exists(gone_here);
      },
      120s);
  Expect(synced_before_a_listing == 0, "the new link is not Synced before its engine has listed the hub: " +
                                           std::to_string(synced_before_a_listing) + " polls");
  Expect(swept, "after the next Synced the held sweep runs and removes the reminder of a note that is nowhere");
  SettleFlow(flow);
  Expect(std::filesystem::exists(kept_here) && std::filesystem::exists(kept_on_hub),
         "the reminder of the hub's note stays here and on the hub");
}

void TestWithTheHubUnreachableAnOverdueReminderRingsAtLaunch() {
  Homes homes;
  const std::int64_t now = WallClockSeconds();
  WriteFile(notes::NotesRoot() / "plan.md", "plan\n");
  Expect(notes::StoreReminderFile(project::LocalFileWriteGate(), notes::NotesRoot(), "plan.md",
                                  notes::ReminderRecord{.due = now - 60, .changed = now - 120}),
         "an overdue reminder is on disk before the start");
  FlowFixture flow("main.c", "int main;\n", [](workspace::WorkspaceShell& shell, const std::filesystem::path&) {
    Expect(Access::SetSettingValueTransient(shell, "remote.ssh_command", "false") &&
               Access::SetSettingValueTransient(shell, "notes.sync_host",
                                                "dev@unreachable-" + std::to_string(::getpid())),
           "sync is on and its hub cannot be reached");
  });
  const std::string key = workspace::NoteReminderService::NotificationKey("plan.md");
  Expect(FlowEventually(flow, [&] { return EverRang(flow, key); }),
         "with the hub out of reach the overdue reminder rings once the link has failed");
  const std::optional<NotesSyncService::Line> line = Access::NotesSync(flow.shell).StatusLine();
  Expect(line.has_value() && line->state != State::Syncing, "the link has reached an outcome");
  Expect(std::ranges::count_if(Access::RecentNotifications(flow.shell),
                               [&key](const NotificationService::Posted& posted) { return posted.row.key == key; }) == 1,
         "it rings once");
}

void TestTheFirstOutcomeIsPendingFromTheSettingBeforeTheLinkStarts() {
  NotesSyncService sync(NotesSyncService::Operations{});
  Expect(sync.FirstOutcomePending(" dev@hub ") && !sync.FirstOutcomePending("  ") && !sync.FirstOutcomePending(""),
         "a setting the service has not applied yet already says the first sync is ahead, and only a set one");
  Expect(NotesSyncService::Wanted(" dev@hub ") && !NotesSyncService::Wanted(" "), "sync is wanted when the setting names a hub");
}

void TestWithSyncOnAnOrphanedReminderWaitsForTheFirstSync() {
  Homes homes;
  const std::int64_t now = WallClockSeconds();
  const std::filesystem::path orphan = notes::NotesRoot() / notes::ReminderFilePath("later.md");
  Expect(notes::StoreReminderFile(project::LocalFileWriteGate(), notes::NotesRoot(), "later.md",
                                  notes::ReminderRecord{.due = now + 3600, .changed = now}) &&
             std::filesystem::exists(orphan),
         "a reminder file whose note has not arrived is on disk");
  FlowFixture flow("main.c", "int main;\n", [](workspace::WorkspaceShell& shell, const std::filesystem::path&) {
    Expect(Access::SetSettingValueTransient(shell, "remote.ssh_command", "false") &&
               Access::SetSettingValueTransient(shell, "notes.sync_host",
                                                "dev@unreachable-" + std::to_string(::getpid())),
           "sync is on and its hub cannot be reached");
  });
  Expect(FlowEventually(flow,
                        [&] {
                          const std::optional<NotesSyncService::Line> line = Access::NotesSync(flow.shell).StatusLine();
                          return line.has_value() && line->state == State::Offline;
                        }),
         "the link fails");
  SettleFlow(flow);
  Expect(std::filesystem::exists(orphan), "the orphan is kept until a sync has said whether its note exists");
}

void TestOfflineSaysHowManyChangesWait() {
  SyncFixture fixture([](const std::filesystem::path& notes) {
    WriteFile(notes / "one.md", "one\n");
    WriteFile(notes / "two.md", "two\n");
  });
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  fixture.SetHub("");
  fixture.PointSshAt({"false"});
  fixture.Link();
  Expect(fixture.Reaches(State::Offline), [&] { return "an unreachable hub is offline: " + fixture.LineText(); });
  fixture.EditAndSave(fixture.Notes() / "one.md", "edited ");
  fixture.EditAndSave(fixture.Notes() / "two.md", "edited ");
  Expect(fixture.Eventually([&] { return fixture.LineText() == "Offline \xC2\xB7 2 changes waiting"; }),
         [&] { return "the line counts the waiting changes: " + fixture.LineText(); });
  const util::JsonValue ui = Access::ControlUi(fixture.flow.shell);
  Expect(ui["notesSync"]["state"].AsString() == "offline" && ui["notesSync"]["waiting"].AsInt(-1) == 2 &&
             ui["notesSync"]["text"].AsString() == fixture.LineText(),
         "the ui query reports the state, the line and the count");

  fixture.SetHub("");
  fixture.PointSshAt(fixture.host.SshArgv());
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "the hub is back: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] {
           return ReadFile(fixture.hub / "one.md") == "edited one\n" && ReadFile(fixture.hub / "two.md") == "edited two\n";
         }),
         "both waiting changes reach the hub");
}

void TestAMassDeleteOnTheHubAsks() {
  constexpr int kNotes = 24;
  SyncFixture fixture([](const std::filesystem::path& notes) {
    for (int index = 0; index < kNotes; ++index) {
      WriteFile(notes / ("n" + std::to_string(index) + ".md"), "note\n");
    }
  });
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "n23.md"); }), "the notes reach the hub");
  for (int index = 0; index < 20; ++index) {
    std::filesystem::remove(fixture.hub / ("n" + std::to_string(index) + ".md"));
  }
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs");
  Expect(fixture.Eventually([&] { return fixture.Toast(workspace::kNotesSyncNoticeKey) != nullptr; }),
         "the held removal asks");
  const NotificationService::Notification* toast = fixture.Toast(workspace::kNotesSyncNoticeKey);
  Expect(toast != nullptr && toast->sticky && toast->actions.size() == 2 && toast->actions[0].label == "Delete Them" &&
             toast->actions[1].label == "Keep Them",
         "it offers Delete Them and Keep Them");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync-problems"), "notes-sync-problems runs");
  fixture.Settle();
  const std::string held = fixture.ProblemRow(NotesSyncProblem::Kind::HeldDeletes, {});
  Expect(fixture.Row(held) != nullptr && fixture.Toast(workspace::kNotesSyncNoticeKey) == nullptr,
         "the question is a row under the sync line, and the notice that said it is gone");
  const util::JsonValue ui = Access::ControlUi(fixture.flow.shell);
  Expect(ui["notesSync"]["problems"].AsArray().size() == 1 && ui["notesSync"]["problems"].AsArray()[0]["row"].AsString() == held,
         "the ui query lists the problem");
  fixture.EnterOn(held);
  Expect(std::filesystem::exists(fixture.Notes() / "n0.md"), "nothing is removed by Enter on the row");
  Expect(Access::ExecuteAction(fixture.flow.shell, workspace::ActionId::KeepHeldNotes, {}), "Keep Them runs");
  Expect(fixture.Eventually([&] { return fixture.Row(held) == nullptr; }), "the question goes away");
  Expect(std::filesystem::exists(fixture.Notes() / "n0.md") && std::filesystem::exists(fixture.Notes() / "n19.md"),
         "the notes stay here");
}

void TestAConflictCopyIsAnnouncedAndMarked() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "a\nb\nc\n"); });
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }), "plan is on the hub");
  fixture.SetHub("");
  WriteFile(fixture.Notes() / "plan.md", "a\nb here\nc\n");
  WriteFile(fixture.hub / "plan.md", "a\nb there\nc\n");
  fixture.ShowPlace();
  fixture.Link();
  const auto copy = [&]() -> std::optional<std::filesystem::path> {
    for (const auto& entry : std::filesystem::directory_iterator(fixture.Notes())) {
      if (entry.path().filename().string().starts_with("plan (conflict")) {
        return entry.path();
      }
    }
    return std::nullopt;
  };
  Expect(fixture.Eventually([&] { return copy().has_value(); }), "a conflict copy is kept");
  Expect(fixture.Eventually([&] {
           return ReadFile(fixture.Notes() / "plan.md") == "a\nb there\nc\n" && ReadFile(*copy()) == "a\nb here\nc\n";
         }),
         "the note takes the hub's text and the copy keeps this machine's");
  Expect(fixture.Eventually([&] { return fixture.Toast(workspace::kNotesSyncNoticeKey) != nullptr; }),
         "the copy is announced");
  Expect(fixture.Eventually([&] {
           const plugin::PluginHost::SidebarItem* row = fixture.Row(copy()->string());
           return row != nullptr && row->mark == Mark::Attention;
         }),
         "the copy's row wants attention");
  fixture.SetHub("");
  Expect(fixture.Toast(workspace::kNotesSyncNoticeKey) != nullptr && fixture.Sync().WantsAttention(*copy()),
         "a copy nobody opened is still announced and marked when the notes are unlinked");
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked again: " + fixture.LineText(); });
  Expect(fixture.Toast(workspace::kNotesSyncNoticeKey) != nullptr && fixture.Sync().WantsAttention(*copy()),
         "and when they are linked again");
  fixture.EnterOn(kNotesSyncLineRowId);
  const std::string row = fixture.ProblemRow(NotesSyncProblem::Kind::ConflictCopy, *copy());
  Expect(fixture.Toast(workspace::kNotesSyncNoticeKey) == nullptr, "opening the sync line closes the notice");
  fixture.EnterOn(row);
  Expect(fixture.EditorText() == "a\nb here\nc\n", "Enter on the copy's row opens the copy: " + fixture.EditorText());
  Expect(fixture.Row(row) == nullptr, "the row goes with the problem");
  Expect(fixture.Toast(workspace::kNotesSyncNoticeKey) == nullptr && !fixture.Sync().WantsAttention(*copy()),
         "opening the copy clears the mark and the notice");
}


void TestReplacingANoteOpenWithUnsavedEditsKeepsTheEdits() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "on disk\n"); });
  const std::filesystem::path plan = fixture.Notes() / "plan.md";
  Expect(notes::KeepVersion(fixture.Notes(), "plan.md", "kept\n", std::chrono::system_clock::now()), "a version is kept");
  const std::vector<notes::NoteVersion> kept = notes::ListVersions(fixture.Notes(), "plan.md");
  Expect(kept.size() == 1, "one version is kept");
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, plan), "plan opens");
  fixture.Settle();
  Access::ActiveEditor(fixture.flow.shell).MoveCursorTo(0, 0);
  Access::ActiveEditor(fixture.flow.shell).InsertText("unsaved ");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell,
                                    "notes-history-replace " + workspace::QuoteCommandArg(kept.front().file.string())),
         "notes-history-replace runs");
  Expect(fixture.Eventually([&] { return ReadFile(plan) == "kept\n"; }), "the note's file holds the version");
  Expect(fixture.Eventually([&] { return Access::HasExternalChangeBanner(fixture.flow.shell, plan); }),
         "the tab with unsaved edits says its file changed on disk");
  Expect(fixture.EditorText() == "unsaved on disk\n", "the unsaved edit is still in the tab: " + fixture.EditorText());
  const std::vector<notes::NoteVersion> after = notes::ListVersions(fixture.Notes(), "plan.md");
  Expect(after.size() == 2 && ReadFile(after.front().file) == "on disk\n",
         "the text the replace overwrote is kept as a version");
}

void TestAMergedAwayVersionOpensBesideTheNote() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "a\nb\nc\n"); });
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }), "plan is on the hub");
  fixture.SetHub("");
  WriteFile(fixture.Notes() / "plan.md", "A here\nb\nc\n");
  WriteFile(fixture.hub / "plan.md", "a\nb\nC there\n");
  fixture.Link();
  Expect(fixture.Eventually([&] { return ReadFile(fixture.Notes() / "plan.md") == "A here\nb\nC there\n"; }),
         "the two changes merge");
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, fixture.Notes() / "plan.md"), "plan opens");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-history"), "notes-history runs");
  Expect(fixture.Eventually([&] { return Access::QuickPick(fixture.flow.shell).title == "Note History"; }),
         [&] {
           std::string seen = "the kept versions are listed; kept: " +
                              std::to_string(notes::ListVersions(fixture.Notes(), "plan.md").size()) + ", " +
                              fixture.LineText();
           for (const NotificationService::Notification& row : Access::ActiveNotifications(fixture.flow.shell)) {
             seen += "\n" + row.message;
           }
           return seen;
         });
  const std::vector<QuickPickItem>& items = Access::QuickPick(fixture.flow.shell).items;
  Expect(items.size() == 1 && items.front().value.starts_with("notes-history "),
         "the version from before the merge is the one listed: " + std::to_string(items.size()));
  const std::vector<notes::NoteVersion> kept = notes::ListVersions(fixture.Notes(), "plan.md");
  Expect(kept.size() == 1, "one version is kept");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-history " + workspace::QuoteCommandArg(kept.front().file.string())),
         "the version opens");
  const auto comparison = [&]() -> const workspace::TabEntry* {
    for (const workspace::TabEntry& tab : Access::OpenTabs(fixture.flow.shell)) {
      if (tab.compare.has_value()) {
        return &tab;
      }
    }
    return nullptr;
  };
  Expect(fixture.Eventually([&] { return comparison() != nullptr; }), "a comparison opens");
  const workspace::CompareTabState& compare = *comparison()->compare;
  Expect(compare.left_content != nullptr && *compare.left_content == "A here\nb\nc\n",
         "the left side is the text from before the merge");
  Expect(compare.right_path == fixture.Notes() / "plan.md" && compare.right_editable,
         "the right side is the note as it is now");
  Expect(compare.left_path == kept.front().file && compare.note_version,
         "the left side is the kept version, which a comparison does not edit");
  Expect(!Access::ExecuteCommandLine(fixture.flow.shell, "notes-history " + workspace::QuoteCommandArg((fixture.Notes() / "plan.md").string())),
         "a path that is no kept version is refused");
}


void TestNamingThisMachineAsTheHubIsRefused() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); }, HubPlace::Here);
  Expect(fixture.Notes() == fixture.hub, "this machine's notes are the hub's");
  fixture.ShowPlace();
  fixture.Link();
  Expect(fixture.Reaches(State::Stopped), [&] { return "the link stops: " + fixture.LineText(); });
  Expect(fixture.LineText() == "This machine is the hub: its notes are the hub's notes.",
         [&] { return "the line says why: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] {
           const plugin::PluginHost::SidebarItem* row = fixture.Row(kNotesSyncLineRowId);
           return row != nullptr && row->status == Status::Error;
         }),
         "the Notes place shows the refusal");
  Expect(!std::filesystem::exists(fixture.Notes() / notes::kSyncFolderName) &&
             ReadFile(fixture.Notes() / "plan.md") == "plan\n",
         "nothing is written");
}

void TestFoldersOfTheOldLayoutAreOrdinaryFoldersLeftAsTheyAre() {
  const std::vector<std::string> here_files = {"general/ideas.md", "projects/x-abc123/plan.md"};
  const std::vector<std::string> hub_files = {"general/hub.md", "projects/y-def456/todo.md"};
  std::map<std::string, FileStamp> here_before;
  SyncFixture fixture([&](const std::filesystem::path& notes) {
    WriteFile(notes / here_files[0], "idea\n");
    WriteFile(notes / here_files[1], "plan\n");
    here_before = StampsOf(notes, here_files);
  });
  WriteFile(fixture.hub / hub_files[0], "from the hub\n");
  WriteFile(fixture.hub / hub_files[1], "todo\n");
  const std::map<std::string, FileStamp> hub_before = StampsOf(fixture.hub, hub_files);
  fixture.ShowPlace();
  Expect(StampsOf(fixture.Notes(), here_files) == here_before,
         "the launch and the shown place leave general/ and projects/ byte for byte as they were");
  Expect(fixture.Row(NotesFolderRowId("general")) != nullptr &&
             fixture.Row(NotesFolderRowId("projects")) != nullptr,
         "they are ordinary top-level folders of the tree");
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "the link syncs: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] {
           return Holds(fixture.Notes() / hub_files[0], "from the hub\n") &&
                  Holds(fixture.Notes() / hub_files[1], "todo\n") && Holds(fixture.hub / here_files[0], "idea\n") &&
                  Holds(fixture.hub / here_files[1], "plan\n");
         }),
         "their notes sync both ways under the same paths, as any folder's do");
  fixture.Settle();
  Expect(StampsOf(fixture.Notes(), here_files) == here_before && StampsOf(fixture.hub, hub_files) == hub_before,
         "and the sync leaves every one of them where it was, byte for byte and unwritten");
}

void TestWithThePlaceShownAHubChangeIsPulledWithoutAListing() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.ShowPlace();
  Expect(fixture.Eventually([&] { return Access::Notes(fixture.flow.shell).Listings().WatchesNatively(); }),
         "the shown place watches the notes folder natively");
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  fixture.Settle();
  const CounterDelta manifests_counted(util::PerfCounterId::RemoteManifestFetches);
  WriteFile(fixture.hub / "plan.md", "plan, changed on the hub\n");
  WriteFile(fixture.hub / "fresh.md", "made on the hub\n");
  Expect(fixture.Eventually([&] {
           return Holds(fixture.Notes() / "plan.md", "plan, changed on the hub\n") &&
                  Holds(fixture.Notes() / "fresh.md", "made on the hub\n");
         }),
         "the hub's changes are pulled while the place is shown");
  Expect(fixture.Eventually([&] {
           return std::ranges::any_of(Access::PluginSidebarItems(fixture.flow.shell),
                                      [](const auto& item) { return item.label == "fresh"; });
         }),
         "the place woke on the pulled files");
  WriteFile(fixture.hub / "later.md", "made after the place woke\n");
  Expect(fixture.Eventually([&] { return Holds(fixture.Notes() / "later.md", "made after the place woke\n"); }),
         "the link has worked through that wake");
  const std::uint64_t manifests = manifests_counted();
  Expect(manifests == 0, "the hub's watch brought the changes and the place's wake on the pulled files lists nothing: " +
                             std::to_string(manifests) + " listings");
  const CounterDelta listed(util::PerfCounterId::RemoteManifestFetches);
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs");
  Expect(fixture.Eventually([&] {
           return listed() > 0;
         }),
         "notes-sync lists the hub even with nothing changed here");
  fixture.Settle();
  Expect(listed() == 1,
         "notes-sync lists once");
}

void TestWithThePlaceShownANoteMadeOrEditedOutsideReachesTheHub() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.ShowPlace();
  Expect(fixture.Eventually([&] { return Access::Notes(fixture.flow.shell).Listings().WatchesNatively(); }),
         "the shown place watches the notes folder natively");
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  fixture.Settle();
  WriteFile(fixture.Notes() / "Work" / "outside.md", "made by another program\n");
  Expect(fixture.Eventually([&] { return Holds(fixture.hub / "Work" / "outside.md", "made by another program\n"); }),
         "a note another program makes while the place is shown reaches the hub");
  WriteFile(fixture.Notes() / "plan.md", "plan, edited by another program\n");
  Expect(fixture.Eventually([&] { return Holds(fixture.hub / "plan.md", "plan, edited by another program\n"); }),
         "an edit another program makes while the place is shown reaches the hub");
}

void TestSyncKeepsNoWatchOfItsOwn() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  Expect(Access::Notes(fixture.flow.shell).Listings().WatchedFolders().empty(), "with the Notes place hidden nothing is watched");
  fixture.ShowPlace();
  Expect(fixture.Eventually([&] { return !Access::Notes(fixture.flow.shell).Listings().WatchedFolders().empty(); }),
         "the shown place watches its folders");
  WriteFile(fixture.Notes() / "plan.md", "plan, written by another program\n");
  Expect(fixture.Eventually([&] { return ReadFile(fixture.hub / "plan.md") == "plan, written by another program\n"; }),
         "the place's watch report pushes an edit made outside");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "sidebar-show tree"), "the tree shows");
  fixture.Settle();
  Expect(Access::Notes(fixture.flow.shell).Listings().WatchedFolders().empty(), "hiding the place leaves no watch for sync");
  WriteFile(fixture.Notes() / "plan.md", "plan, edited while hidden\n");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs");
  Expect(fixture.Eventually([&] { return ReadFile(fixture.hub / "plan.md") == "plan, edited while hidden\n"; }),
         "notes-sync pushes it");
}


void TestQuittingPushesWhatWaits() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.LinkHoldingSaves();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }), "plan is on the hub");
  fixture.EditAndSave(fixture.Notes() / "plan.md", "edited ");
  Expect(ReadFile(fixture.hub / "plan.md") == "plan\n", "the save waits for the push delay");
  fixture.flow.shell.Shutdown();
  Expect(ReadFile(fixture.hub / "plan.md") == "edited plan\n", "the waiting save reached the hub before the quit ended");
}

}

class RestorePermissions {
 public:
  RestorePermissions(std::filesystem::path path, std::filesystem::perms perms)
      : path_(std::move(path)), perms_(perms) {}
  RestorePermissions(const RestorePermissions&) = delete;
  RestorePermissions& operator=(const RestorePermissions&) = delete;
  ~RestorePermissions() {
    std::error_code error;
    std::filesystem::permissions(path_, perms_, error);
  }

 private:
  std::filesystem::path path_;
  std::filesystem::perms perms_;
};

bool HasAction(const NotificationService::Notification& toast, std::string_view label) {
  return std::ranges::any_of(toast.actions, [label](const workspace::NotificationAction& action) { return action.label == label; });
}

void TestANoteTheHubRefusesIsReportedAndRetried() {
  SyncFixture fixture;
  WriteFile(fixture.hub / "locked" / "plan.md", "plan\n");
  fixture.Link();
  const std::filesystem::path note = fixture.Notes() / "locked" / "plan.md";
  Expect(fixture.Reaches(State::Synced) && fixture.Eventually([&] { return std::filesystem::exists(note); }),
         [&] { return "the hub note is here: " + fixture.LineText(); });
  const std::filesystem::path locked = fixture.hub / "locked";
  const RestorePermissions restore(locked, std::filesystem::perms::owner_all);
  std::filesystem::permissions(locked, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
  if (::access(locked.c_str(), W_OK) == 0) {
    return;
  }
  fixture.EditAndSave(note, "edited ");
  const std::string key(workspace::kNotesSyncNoticeKey);
  Expect(fixture.Eventually([&] { return fixture.Toast(key) != nullptr; }, 30s),
         [&] { return "the save the hub refused is reported, not left waiting: " + fixture.LineText(); });
  const NotificationService::Notification* toast = fixture.Toast(key);
  Expect(toast != nullptr && toast->message.find("locked/plan.md") != std::string::npos &&
             HasAction(*toast, "Retry") && HasAction(*toast, "Replace on Host"),
         [&] { return "the notice names the note, why, and offers Retry: " + (toast ? toast->message : std::string()); });
  Expect(fixture.LineText().find("1 save refused") != std::string::npos,
         [&] { return "the line says a save was refused: " + fixture.LineText(); });
  std::filesystem::permissions(locked, std::filesystem::perms::owner_all);
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync-problems"), "notes-sync-problems runs");
  fixture.Settle();
  fixture.Select(fixture.ProblemRow(NotesSyncProblem::Kind::BlockedSave, note));
  Expect(Access::ExecuteAction(fixture.flow.shell, workspace::ActionId::SettleNoteSave, {"retry"}),
         "the row's Retry is taken for the note it names");
  Expect(fixture.Eventually(
             [&] {
               return ReadFile(locked / "plan.md") == "edited plan\n" && fixture.Toast(key) == nullptr &&
                      fixture.LineText().find("refused") == std::string::npos;
             },
             30s),
         [&] { return "the retried save reaches the hub and the notice goes: " + fixture.LineText(); });
}

void TestASecondNoteThatCannotGoToTheTrashIsToldAfterTheFirstWasDismissed() {
  SyncFixture fixture([](const std::filesystem::path& notes) {
    for (const char* name : {"a.md", "b.md", "c.md", "d.md", "e.md"}) {
      WriteFile(notes / name, "note\n");
    }
  });
  WriteFile(fixture.homes.data_home_path() / "Trash", "a file where the trash should be");
  fixture.Link();
  Expect(fixture.Reaches(State::Synced) && fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "e.md"); }),
         [&] { return "linked: " + fixture.LineText(); });
  const auto told_after_removing = [&fixture](const char* note, const char* count) {
    std::filesystem::remove(fixture.hub / note);
    Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs");
    Expect(fixture.Eventually([&] {
      const NotificationService::Notification* toast = fixture.Toast(workspace::kNotesSyncNoticeKey);
      return toast != nullptr && toast->message.starts_with(count);
    }),
           [&] { return std::string("a notice says ") + count; });
    Expect(std::filesystem::exists(fixture.Notes() / note), "the note stays here");
  };
  told_after_removing("a.md", "1 note ");
  Expect(fixture.Sync().DismissNews(fixture.Sync().Problems().front().target), "the first failure is dismissed");
  Expect(fixture.Sync().Problems().empty() && fixture.Toast(workspace::kNotesSyncNoticeKey) == nullptr,
         "it is gone, row and notice");
  told_after_removing("b.md", "2 notes ");
}

void TestANoteWhoseTextCannotBeKeptIsToldAndNotReplaced() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.Link();
  Expect(fixture.Reaches(State::Synced) && fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }),
         [&] { return "linked: " + fixture.LineText(); });
  const std::filesystem::path where_versions_go = notes::HistoryRoot(fixture.Notes()) / "plan.md";
  WriteFile(where_versions_go, "a file where the versions of plan should be");
  WriteFile(fixture.hub / "plan.md", "plan, edited on the hub\n");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs");
  Expect(fixture.Eventually([&] {
    const NotificationService::Notification* toast = fixture.Toast(workspace::kNotesSyncNoticeKey);
    return toast != nullptr && toast->message.starts_with("1 note was not updated from the hub");
  }),
         [&] { return "a notice says the note was not updated: " + ReadFile(fixture.Notes() / "plan.md"); });
  Expect(ReadFile(fixture.Notes() / "plan.md") == "plan\n", "the note keeps its text");
  std::filesystem::remove(where_versions_go);
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs again");
  Expect(fixture.Eventually([&] {
    return ReadFile(fixture.Notes() / "plan.md") == "plan, edited on the hub\n" && fixture.Sync().Problems().empty() &&
           fixture.Toast(workspace::kNotesSyncNoticeKey) == nullptr;
  }),
         [&] { return "once Note History can be written the note is updated and the notice goes: " + fixture.LineText(); });
}

void TestNewsOfTheSyncStaysUntilItIsDismissed() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.ShowPlace();
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  fixture.SetHub("");
  const std::string other = project::remote::EncodeHubRecord({.machine_id = "another-machine", .path = "/elsewhere"});
  Expect(persistence::PersistedRecordWriter::WriteFile(fixture.Notes() / notes::kSyncFolderName / "hub",
                                                       std::as_bytes(std::span(other)), 0),
         "the notes were last linked with another hub");
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked again: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return fixture.Sync().Problems().size() == 1; }), "the other hub is news");
  const std::string news = NotesSyncProblemRowId(fixture.Sync().Problems().front());
  fixture.EnterOn(kNotesSyncLineRowId);
  fixture.EnterOn(news);
  Expect(fixture.Row(news) != nullptr, "Enter leaves the news where it is");
  fixture.Select(news);
  Expect(Access::ExecuteAction(fixture.flow.shell, workspace::ActionId::DismissNotesSyncNews, {}), "Dismiss runs");
  fixture.Settle();
  Expect(fixture.Row(news) == nullptr, "a dismissed row goes");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs");
  Expect(fixture.Reaches(State::Synced) && fixture.Sync().Problems().empty(), "the next sync does not bring it back");
}

void TestANoteTheHubCannotReadIsReportedUntilItCanBeRead() {
  SyncFixture fixture;
  WriteFile(fixture.hub / "plain.md", "readable\n");
  WriteFile(fixture.hub / "zz.md", "unreadable for now\n");
  const RestorePermissions restore(fixture.hub / "zz.md",
                                   std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  std::filesystem::permissions(fixture.hub / "zz.md", std::filesystem::perms::none);
  if (::access((fixture.hub / "zz.md").c_str(), R_OK) == 0) {
    return;
  }
  fixture.Link();
  Expect(fixture.Reaches(State::Synced) &&
             fixture.Eventually([&] { return std::filesystem::exists(fixture.Notes() / "plain.md"); }),
         [&] { return "the readable note arrives: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return fixture.Toast(workspace::kNotesSyncNoticeKey) != nullptr; }),
         "a hub note the hub cannot read is reported");
  const NotificationService::Notification* toast = fixture.Toast(workspace::kNotesSyncNoticeKey);
  Expect(toast != nullptr && toast->message.find("zz.md") != std::string::npos &&
             toast->message.find("1 file") != std::string::npos,
         [&] { return "the notice names the note: " + (toast ? toast->message : std::string()); });
  std::filesystem::permissions(fixture.hub / "zz.md",
                               std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs");
  Expect(fixture.Eventually([&] {
    return std::filesystem::exists(fixture.Notes() / "zz.md") &&
           fixture.Toast(workspace::kNotesSyncNoticeKey) == nullptr;
  }),
         "once the hub can read it the note arrives and the notice goes");
}

void RegisterNotesSyncShellTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesSyncShell/ASecondWindowSaysWhyItDoesNotSyncAndKeepsItsNotesUsable",
          TestASecondWindowSaysWhyItDoesNotSyncAndKeepsItsNotesUsable);
  AddTest(tests, "NotesSyncShell/AFirstLinkListsTheShownPlaceWhenItSettlesNotPerBatch",
          TestAFirstLinkListsTheShownPlaceWhenItSettlesNotPerBatch);
  AddTest(tests, "NotesSyncShell/SyncTurnedOffAndOnWaitsForTheOldLinkInsteadOfBeingRefusedByIt",
          TestSyncTurnedOffAndOnWaitsForTheOldLinkInsteadOfBeingRefusedByIt);
  AddTest(tests, "NotesSyncShell/WithTheSettingEmptyNothingSyncs", TestWithTheSettingEmptyNothingSyncs);
  AddTest(tests, "NotesSyncShell/ASavedNoteKeepsItsOldTextWithSyncOff", TestASavedNoteKeepsItsOldTextWithSyncOff);
  AddTest(tests, "NotesSyncShell/SettingTheHubLinksAndSaysSo", TestSettingTheHubLinksAndSaysSo);
  AddTest(tests, "NotesSyncShell/TheFirstLinkFetchesEachHubNoteOnceWhileTheNotesPlaceWatches",
          TestTheFirstLinkFetchesEachHubNoteOnceWhileTheNotesPlaceWatches);
  AddTest(tests, "NotesSyncShell/TheLineSaysSyncingUntilTheFirstPullHasLanded",
          TestTheLineSaysSyncingUntilTheFirstPullHasLanded);
  AddTest(tests, "NotesSyncShell/TheLinkFollowsAChangedSshCommand", TestTheLinkFollowsAChangedSshCommand);
  AddTest(tests, "NotesSyncShell/AFailedFirstConnectIsRetried", TestAFailedFirstConnectIsRetried);
  AddTest(tests, "NotesSyncShell/ASshCommandChangedTwiceDuringAnAttemptLeavesOneLink",
          TestASshCommandChangedTwiceDuringAnAttemptLeavesOneLink);
  AddTest(tests, "NotesSyncShell/NamingThisMachineAsTheHubIsRefused", TestNamingThisMachineAsTheHubIsRefused);
  AddTest(tests, "NotesSyncShell/FoldersOfTheOldLayoutAreOrdinaryFoldersLeftAsTheyAre",
          TestFoldersOfTheOldLayoutAreOrdinaryFoldersLeftAsTheyAre);
  AddTest(tests, "NotesSyncShell/ASaveWaitsUntilTheWindowLosesFocus", TestASaveWaitsUntilTheWindowLosesFocus);
  AddTest(tests, "NotesSyncShell/TheWaitingNotesAreNamedAsTheLineCountsThem",
          TestTheWaitingNotesAreNamedAsTheLineCountsThem);
  AddTest(tests, "NotesSyncShell/APulledChangeReachesOpenTabs", TestAPulledChangeReachesOpenTabs);
  AddTest(tests, "NotesSyncShell/OfflineSaysHowManyChangesWait", TestOfflineSaysHowManyChangesWait);
  AddTest(tests, "NotesSyncShell/AMassDeleteOnTheHubAsks", TestAMassDeleteOnTheHubAsks);
  AddTest(tests, "NotesSyncShell/AConflictCopyIsAnnouncedAndMarked", TestAConflictCopyIsAnnouncedAndMarked);
  AddTest(tests, "NotesSyncShell/ReplacingANoteOpenWithUnsavedEditsKeepsTheEdits",
          TestReplacingANoteOpenWithUnsavedEditsKeepsTheEdits);
  AddTest(tests, "NotesSyncShell/AMergedAwayVersionOpensBesideTheNote", TestAMergedAwayVersionOpensBesideTheNote);
  AddTest(tests, "NotesSyncShell/WithThePlaceShownAHubChangeIsPulledWithoutAListing",
          TestWithThePlaceShownAHubChangeIsPulledWithoutAListing);
  AddTest(tests, "NotesSyncShell/WithThePlaceShownANoteMadeOrEditedOutsideReachesTheHub",
          TestWithThePlaceShownANoteMadeOrEditedOutsideReachesTheHub);
  AddTest(tests, "NotesSyncShell/SyncKeepsNoWatchOfItsOwn", TestSyncKeepsNoWatchOfItsOwn);
  AddTest(tests, "NotesSyncShell/QuittingPushesWhatWaits", TestQuittingPushesWhatWaits);
  AddTest(tests, "NotesSyncShell/ANoteCreatedByAnotherProgramTravelsAtNotesSync",
          TestANoteCreatedByAnotherProgramTravelsAtNotesSync);
  AddTest(tests, "NotesSyncShell/AReminderTravelsBothWays", TestAReminderTravelsBothWays);
  AddTest(tests, "NotesSyncShell/AReminderSeenElsewhereWhileThisMachineWasOffDoesNotRingAtLaunch",
          TestAReminderSeenElsewhereWhileThisMachineWasOffDoesNotRingAtLaunch);
  AddTest(tests, "NotesSyncShell/WithTheHubUnreachableAnOverdueReminderRingsAtLaunch",
          TestWithTheHubUnreachableAnOverdueReminderRingsAtLaunch);
  AddTest(tests, "NotesSyncShell/TheLaunchHoldLastsUntilTheFirstPullHasLanded",
          TestTheLaunchHoldLastsUntilTheFirstPullHasLanded);
  AddTest(tests, "NotesSyncShell/AHubLostDuringTheFirstPullDeletesNoReminderOfANoteStillToLand",
          TestAHubLostDuringTheFirstPullDeletesNoReminderOfANoteStillToLand);
  AddTest(tests, "NotesSyncShell/AHubNoteWhoseFetchFailsKeepsItsReminder", TestAHubNoteWhoseFetchFailsKeepsItsReminder);
  AddTest(tests, "NotesSyncShell/AHubNoteTheHubCannotReadKeepsItsReminder", TestAHubNoteTheHubCannotReadKeepsItsReminder);
  AddTest(tests, "NotesSyncShell/ANoteTheHubRefusesIsReportedAndRetried", TestANoteTheHubRefusesIsReportedAndRetried);
  AddTest(tests, "NotesSyncShell/TheSyncedLineSaysWhenItLastSettledAndWhatWasRefused",
          TestTheSyncedLineSaysWhenItLastSettledAndWhatWasRefused);
  AddTest(tests, "NotesSyncShell/ASecondNoteThatCannotGoToTheTrashIsToldAfterTheFirstWasDismissed",
          TestASecondNoteThatCannotGoToTheTrashIsToldAfterTheFirstWasDismissed);
  AddTest(tests, "NotesSyncShell/ANoteWhoseTextCannotBeKeptIsToldAndNotReplaced",
          TestANoteWhoseTextCannotBeKeptIsToldAndNotReplaced);
  AddTest(tests, "NotesSyncShell/NewsOfTheSyncStaysUntilItIsDismissed", TestNewsOfTheSyncStaysUntilItIsDismissed);
  AddTest(tests, "NotesSyncShell/ANoteTheHubCannotReadIsReportedUntilItCanBeRead",
          TestANoteTheHubCannotReadIsReportedUntilItCanBeRead);
  AddTest(tests, "NotesSyncShell/AnOrphanSweepWhoseLinkClosesDeletesNothingAndWaitsForTheNextSync",
          TestAnOrphanSweepWhoseLinkClosesDeletesNothingAndWaitsForTheNextSync);
  AddTest(tests, "NotesSyncShell/TheFirstOutcomeIsPendingFromTheSettingBeforeTheLinkStarts",
          TestTheFirstOutcomeIsPendingFromTheSettingBeforeTheLinkStarts);
  AddTest(tests, "NotesSyncShell/WithSyncOnAnOrphanedReminderWaitsForTheFirstSync",
          TestWithSyncOnAnOrphanedReminderWaitsForTheFirstSync);
}

}
