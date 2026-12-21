#include "TestRunner.h"
#include "TestSupport.h"
#include "RemoteServerTestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"

#include "project/NoteHistory.h"
#include "util/JsonValue.h"
#include "project/NotesLibrary.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/NotesSyncService.h"

#include <unistd.h>

#include <algorithm>
#include <chrono>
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
  AddTest(tests, "NotesSyncShell/NamingThisMachineAsTheHubIsRefused", TestNamingThisMachineAsTheHubIsRefused);
  AddTest(tests, "NotesSyncShell/FoldersOfTheOldLayoutAreOrdinaryFoldersLeftAsTheyAre",
          TestFoldersOfTheOldLayoutAreOrdinaryFoldersLeftAsTheyAre);
  AddTest(tests, "NotesSyncShell/ASaveWaitsUntilTheWindowLosesFocus", TestASaveWaitsUntilTheWindowLosesFocus);
  AddTest(tests, "NotesSyncShell/APulledChangeReachesOpenTabs", TestAPulledChangeReachesOpenTabs);
  AddTest(tests, "NotesSyncShell/OfflineSaysHowManyChangesWait", TestOfflineSaysHowManyChangesWait);
  AddTest(tests, "NotesSyncShell/AMassDeleteOnTheHubAsks", TestAMassDeleteOnTheHubAsks);
  AddTest(tests, "NotesSyncShell/AConflictCopyIsAnnouncedAndMarked", TestAConflictCopyIsAnnouncedAndMarked);
  AddTest(tests, "NotesSyncShell/AMergedAwayVersionOpensBesideTheNote", TestAMergedAwayVersionOpensBesideTheNote);
  AddTest(tests, "NotesSyncShell/SyncKeepsNoWatchOfItsOwn", TestSyncKeepsNoWatchOfItsOwn);
  AddTest(tests, "NotesSyncShell/QuittingPushesWhatWaits", TestQuittingPushesWhatWaits);
}

}
