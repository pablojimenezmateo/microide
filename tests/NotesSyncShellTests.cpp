#include "TestRunner.h"
#include "TestSupport.h"
#include "RemoteServerTestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/CounterDelta.h"
#include "support/FlowFixture.h"
#include "support/JoinArgv.h"

#include "project/NoteHistory.h"
#include "util/JsonValue.h"
#include "util/PerformanceCounters.h"
#include "project/NotesLibrary.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/NotesSyncService.h"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NotesService;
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
  TemporaryDirectory dir;
  ScopedEnvVar data_home;
  ScopedAppHomes app_homes{dir.path() / "state", dir.path() / "config"};
};

enum class HubPlace { Elsewhere, Here };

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
    std::string ssh;
    for (const std::string& word : argv) {
      ssh += (ssh.empty() ? "" : " ") + word;
    }
    Expect(Access::SetSettingValueTransient(flow.shell, "remote.ssh_command", ssh), "the ssh seam is set");
  }

  void SetHub(std::string_view value) {
    Expect(Access::SetSettingValueTransient(flow.shell, "notes.sync_host", std::string(value)),
           "notes.sync_host is set");
    Settle();
  }
  void Link() { SetHub("dev@" + hub_name); }

  void Settle() {
    Access::SettleFileWrites(flow.shell);
    flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
    (void)flow.shell.ConsumePendingRenderInvalidation();
    Access::OnFramePresented(flow.shell);
    Access::SettleFileWrites(flow.shell);
  }

  bool Reaches(State state, std::chrono::milliseconds timeout = 30s) {
    return WaitUntil(
        [&] {
          Settle();
          const std::optional<NotesSyncService::Line> line = Sync().StatusLine();
          return line.has_value() && line->state == state;
        },
        timeout);
  }

  bool Eventually(const std::function<bool()>& predicate, std::chrono::milliseconds timeout = 20s) {
    return WaitUntil(
        [&] {
          Settle();
          return predicate();
        },
        timeout);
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

void TestWithTheSettingEmptyNothingSyncs() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.Settle();
  fixture.EditAndSave(fixture.Notes() / "plan.md", "edited ");
  fixture.ShowPlace();
  Expect(!fixture.Sync().On() && !fixture.Sync().Linked(), "no link is made");
  Expect(!fixture.Sync().StatusLine().has_value() && fixture.Row(NotesService::kSyncRowId) == nullptr,
         "the Notes place shows no sync line");
  Expect(Access::ControlUi(fixture.flow.shell)["notesSync"].IsNull(), "the ui query reports no sync");
  Expect(!std::filesystem::exists(fixture.Notes() / notes::kSyncFolderName), "no sync state is kept");
  Expect(!std::filesystem::exists(fixture.hub / "plan.md"), "nothing reaches the hub");
  Expect(!Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync is refused while sync is off");
}

void TestTheFirstLinkFetchesEachHubNoteOnceWhileTheNotesPlaceWatches() {
  constexpr std::size_t kNotes = 500;
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "local.md", "local\n"); });
  for (std::size_t i = 0; i < kNotes; ++i) {
    WriteFile(fixture.hub / ("n" + std::to_string(i) + ".md"), "note " + std::to_string(i) + "\n");
  }
  fixture.ShowPlace();
  Expect(fixture.Eventually([&] { return Access::Notes(fixture.flow.shell).WatchesNatively(); }),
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

void TestTheLineSaysSyncingUntilTheFirstPullHasLanded() {
  constexpr std::size_t kNotes = 600;
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "local.md", "local\n"); });
  WriteSizableHubNotes(fixture.hub, kNotes);
  fixture.Link();
  bool asked_mid_pull = false;
  std::size_t not_syncing_mid_pull = 0;
  std::string first_wrong_line;
  Expect(fixture.Eventually(
             [&] {
               const std::size_t pulled = CountPulledNotes(fixture.Notes());
               const std::optional<NotesSyncService::Line> line = fixture.Sync().StatusLine();
               if (pulled > 0 && pulled < kNotes) {
                 if (!asked_mid_pull) {
                   asked_mid_pull = true;
                   Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs mid-pull");
                 }
                 if (!line.has_value() || line->state != State::Syncing) {
                   if (not_syncing_mid_pull++ == 0) {
                     first_wrong_line = std::to_string(pulled) + " of " + std::to_string(kNotes) + ": " +
                                        fixture.LineText();
                   }
                 }
               }
               return pulled == kNotes && line.has_value() && line->state == State::Synced;
             },
             120s),
         [&] { return "the first link lands every note and says Synced: " + fixture.LineText(); });
  Expect(asked_mid_pull, "the pull was seen half done, with a sync asked then");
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
  Expect(fixture.LineText() == "Synced with " + fixture.hub_name, [&] { return "the line: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] {
           return std::filesystem::exists(fixture.hub / "Work" / "plan.md") &&
                  std::filesystem::exists(fixture.Notes() / "todo.md");
         }),
         "each side gets the other's note");
  Expect(fixture.Eventually([&] {
           const plugin::PluginHost::SidebarItem* row = fixture.Row(NotesService::kSyncRowId);
           return row != nullptr && row->label == fixture.LineText() && row->status == Status::Done;
         }),
         "the Notes place shows the line");
  fixture.SetHub("");
  Expect(!fixture.Sync().Linked() && !fixture.Sync().StatusLine().has_value(), "emptying the setting unlinks");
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
  fixture.PointSshAt({failing});
  fixture.PointSshAt({working});
  Expect(fixture.Reaches(State::Synced), [&] { return "the link made last connects: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }), "the note reaches the hub");
  const std::size_t slow_calls = calls("slow");
  const std::size_t failing_calls = calls("failing");
  const auto until = std::chrono::steady_clock::now() + 5s;
  while (std::chrono::steady_clock::now() < until) {
    fixture.Settle();
    std::this_thread::sleep_for(50ms);
  }
  Expect(calls("slow") == slow_calls && calls("failing") == failing_calls,
         [&] {
           return "no link made with an earlier ssh command is still trying: slow " + std::to_string(slow_calls) + " -> " +
                  std::to_string(calls("slow")) + ", failing " + std::to_string(failing_calls) + " -> " +
                  std::to_string(calls("failing"));
         });
  Expect(fixture.Sync().Linked() && fixture.LineText() == "Synced with " + fixture.hub_name,
         [&] { return "one link, synced: " + fixture.LineText(); });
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
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }), "plan is on the hub");
  fixture.EditAndSave(fixture.Notes() / "plan.md", "edited ");
  std::this_thread::sleep_for(1s);
  fixture.Settle();
  Expect(ReadFile(fixture.hub / "plan.md") == "plan\n", "the save waits for the push delay");
  Expect(SendWindowFocus(fixture.flow.shell, false), "the window loses focus");
  Expect(fixture.Eventually([&] { return ReadFile(fixture.hub / "plan.md") == "edited plan\n"; }, 10s),
         "losing focus pushes the save at once");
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
  Expect(fixture.Eventually([&] { return fixture.Toast(workspace::kNotesSyncHeldKey) != nullptr; }),
         "the held removal asks");
  const NotificationService::Notification* toast = fixture.Toast(workspace::kNotesSyncHeldKey);
  Expect(toast != nullptr && toast->sticky && toast->actions.size() == 2 && toast->actions[0].label == "Delete Them" &&
             toast->actions[1].label == "Keep Them",
         "it offers Delete Them and Keep Them");
  Expect(std::filesystem::exists(fixture.Notes() / "n0.md"), "nothing is removed before the answer");
  Expect(Access::ExecuteAction(fixture.flow.shell, workspace::ActionId::KeepHeldNotes, {}), "Keep Them runs");
  Expect(fixture.Eventually([&] { return fixture.Toast(workspace::kNotesSyncHeldKey) == nullptr; }),
         "the question goes away");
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
  Expect(fixture.Eventually([&] { return fixture.Toast(workspace::kNotesSyncCopyKeyPrefix) != nullptr; }),
         "the copy is announced");
  Expect(fixture.Eventually([&] {
           const plugin::PluginHost::SidebarItem* row = fixture.Row(copy()->string());
           return row != nullptr && row->mark == Mark::Attention;
         }),
         "the copy's row wants attention");
  Access::Notes(fixture.flow.shell).OpenNote(*copy(), workspace::KeyboardAfterOpen::MovesToTheEditor);
  fixture.Settle();
  Expect(fixture.Toast(workspace::kNotesSyncCopyKeyPrefix) == nullptr && !fixture.Sync().WantsAttention(*copy()),
         "opening the copy clears the mark and the notice");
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
         "the kept versions are listed");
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
  Expect(compare.left_path.empty(), "the kept version is read-only");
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
           const plugin::PluginHost::SidebarItem* row = fixture.Row(NotesService::kSyncRowId);
           return row != nullptr && row->status == Status::Error;
         }),
         "the Notes place shows the refusal");
  Expect(!std::filesystem::exists(fixture.Notes() / notes::kSyncFolderName) &&
             ReadFile(fixture.Notes() / "plan.md") == "plan\n",
         "nothing is written");
}

struct FileStamp {
  std::string bytes;
  std::filesystem::file_time_type written;
  bool operator==(const FileStamp&) const = default;
};

std::map<std::string, FileStamp> StampsUnder(const std::filesystem::path& root, const std::vector<std::string>& files) {
  std::map<std::string, FileStamp> stamps;
  for (const std::string& file : files) {
    std::error_code error;
    const std::filesystem::file_time_type written = std::filesystem::last_write_time(root / file, error);
    stamps[file] = FileStamp{.bytes = error ? std::string() : ReadFile(root / file), .written = written};
  }
  return stamps;
}

void TestFoldersOfTheOldLayoutAreOrdinaryFoldersLeftAsTheyAre() {
  const std::vector<std::string> here_files = {"general/ideas.md", "projects/x-abc123/plan.md"};
  const std::vector<std::string> hub_files = {"general/hub.md", "projects/y-def456/todo.md"};
  std::map<std::string, FileStamp> here_before;
  SyncFixture fixture([&](const std::filesystem::path& notes) {
    WriteFile(notes / here_files[0], "idea\n");
    WriteFile(notes / here_files[1], "plan\n");
    here_before = StampsUnder(notes, here_files);
  });
  WriteFile(fixture.hub / hub_files[0], "from the hub\n");
  WriteFile(fixture.hub / hub_files[1], "todo\n");
  const std::map<std::string, FileStamp> hub_before = StampsUnder(fixture.hub, hub_files);
  fixture.ShowPlace();
  Expect(StampsUnder(fixture.Notes(), here_files) == here_before,
         "the launch and the shown place leave general/ and projects/ byte for byte as they were");
  Expect(fixture.Row(NotesService::FolderRowId("general")) != nullptr &&
             fixture.Row(NotesService::FolderRowId("projects")) != nullptr,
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
  Expect(StampsUnder(fixture.Notes(), here_files) == here_before && StampsUnder(fixture.hub, hub_files) == hub_before,
         "and the sync leaves every one of them where it was, byte for byte and unwritten");
}

void TestWithThePlaceShownAHubChangeIsPulledWithoutAListing() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.ShowPlace();
  Expect(fixture.Eventually([&] { return Access::Notes(fixture.flow.shell).WatchesNatively(); }),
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
  fixture.Settle();
  std::this_thread::sleep_for(500ms);
  fixture.Settle();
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
  Expect(fixture.Eventually([&] { return Access::Notes(fixture.flow.shell).WatchesNatively(); }),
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
  Expect(Access::Notes(fixture.flow.shell).WatchedFolders().empty(), "with the Notes place hidden nothing is watched");
  fixture.ShowPlace();
  Expect(fixture.Eventually([&] { return !Access::Notes(fixture.flow.shell).WatchedFolders().empty(); }),
         "the shown place watches its folders");
  WriteFile(fixture.Notes() / "plan.md", "plan, written by another program\n");
  Expect(fixture.Eventually([&] { return ReadFile(fixture.hub / "plan.md") == "plan, written by another program\n"; }),
         "the place's watch report pushes an edit made outside");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "sidebar-show tree"), "the tree shows");
  fixture.Settle();
  Expect(Access::Notes(fixture.flow.shell).WatchedFolders().empty(), "hiding the place leaves no watch for sync");
  WriteFile(fixture.Notes() / "plan.md", "plan, edited while hidden\n");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "notes-sync"), "notes-sync runs");
  Expect(fixture.Eventually([&] { return ReadFile(fixture.hub / "plan.md") == "plan, edited while hidden\n"; }),
         "notes-sync pushes it");
}


void TestQuittingPushesWhatWaits() {
  SyncFixture fixture([](const std::filesystem::path& notes) { WriteFile(notes / "plan.md", "plan\n"); });
  fixture.Link();
  Expect(fixture.Reaches(State::Synced), [&] { return "linked: " + fixture.LineText(); });
  Expect(fixture.Eventually([&] { return std::filesystem::exists(fixture.hub / "plan.md"); }), "plan is on the hub");
  fixture.EditAndSave(fixture.Notes() / "plan.md", "edited ");
  Expect(ReadFile(fixture.hub / "plan.md") == "plan\n", "the save waits for the push delay");
  const auto quit = std::chrono::steady_clock::now();
  fixture.flow.shell.Shutdown();
  const auto took = std::chrono::steady_clock::now() - quit;
  Expect(took < 2500ms, "quitting waits at most the 2 s budget: " +
                            std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(took).count()) + " ms");
  Expect(ReadFile(fixture.hub / "plan.md") == "edited plan\n", "the waiting save reached the hub before the quit ended");
}

}

void RegisterNotesSyncShellTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesSyncShell/WithTheSettingEmptyNothingSyncs", TestWithTheSettingEmptyNothingSyncs);
  AddTest(tests, "NotesSyncShell/SettingTheHubLinksAndSaysSo", TestSettingTheHubLinksAndSaysSo);
  AddTest(tests, "NotesSyncShell/TheFirstLinkFetchesEachHubNoteOnceWhileTheNotesPlaceWatches",
          TestTheFirstLinkFetchesEachHubNoteOnceWhileTheNotesPlaceWatches);
  AddTest(tests, "NotesSyncShell/TheLineSaysSyncingUntilTheFirstPullHasLanded",
          TestTheLineSaysSyncingUntilTheFirstPullHasLanded);
  AddTest(tests, "NotesSyncShell/TheLinkFollowsAChangedSshCommand", TestTheLinkFollowsAChangedSshCommand);
  AddTest(tests, "NotesSyncShell/AFailedFirstConnectIsRetried", TestAFailedFirstConnectIsRetried);
  AddTest(tests, "NotesSyncShell/ASshCommandChangedTwiceDuringAnAttemptLeavesOneLink",
          TestASshCommandChangedTwiceDuringAnAttemptLeavesOneLink);
  AddTest(tests, "NotesSyncShell/ANoteCreatedByAnotherProgramTravelsAtNotesSync",
          TestANoteCreatedByAnotherProgramTravelsAtNotesSync);
  AddTest(tests, "NotesSyncShell/NamingThisMachineAsTheHubIsRefused", TestNamingThisMachineAsTheHubIsRefused);
  AddTest(tests, "NotesSyncShell/FoldersOfTheOldLayoutAreOrdinaryFoldersLeftAsTheyAre",
          TestFoldersOfTheOldLayoutAreOrdinaryFoldersLeftAsTheyAre);
  AddTest(tests, "NotesSyncShell/ASaveWaitsUntilTheWindowLosesFocus", TestASaveWaitsUntilTheWindowLosesFocus);
  AddTest(tests, "NotesSyncShell/APulledChangeReachesOpenTabs", TestAPulledChangeReachesOpenTabs);
  AddTest(tests, "NotesSyncShell/OfflineSaysHowManyChangesWait", TestOfflineSaysHowManyChangesWait);
  AddTest(tests, "NotesSyncShell/AMassDeleteOnTheHubAsks", TestAMassDeleteOnTheHubAsks);
  AddTest(tests, "NotesSyncShell/AConflictCopyIsAnnouncedAndMarked", TestAConflictCopyIsAnnouncedAndMarked);
  AddTest(tests, "NotesSyncShell/AMergedAwayVersionOpensBesideTheNote", TestAMergedAwayVersionOpensBesideTheNote);
  AddTest(tests, "NotesSyncShell/WithThePlaceShownAHubChangeIsPulledWithoutAListing",
          TestWithThePlaceShownAHubChangeIsPulledWithoutAListing);
  AddTest(tests, "NotesSyncShell/WithThePlaceShownANoteMadeOrEditedOutsideReachesTheHub",
          TestWithThePlaceShownANoteMadeOrEditedOutsideReachesTheHub);
  AddTest(tests, "NotesSyncShell/SyncKeepsNoWatchOfItsOwn", TestSyncKeepsNoWatchOfItsOwn);
  AddTest(tests, "NotesSyncShell/QuittingPushesWhatWaits", TestQuittingPushesWhatWaits);
}

}
