#include "TestSupport.h"
#include "TestSupportSdl.h"
#include "WorkspaceShellEventHelpers.h"

#include "persistence/PersistedRecord.h"
#include "persistence/PersistedRecordWriter.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/persistence/PersistenceService.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

namespace microide::tests {
namespace {

using workspace::PersistenceService;
using workspace::WorkspaceShell;
using WorkspaceShellTestAccess = workspace::WorkspaceShell::TestAccess;

struct RecordKind {
  std::string name;
  std::function<bool(const PersistenceService&, const std::filesystem::path&, const std::string&)> save;
  std::function<std::string(const PersistenceService&, const std::filesystem::path&)> load;
};

std::vector<RecordKind> EveryRecordKind() {
  using std::filesystem::path;
  return {
      {"user config",
       [](const PersistenceService& service, const path& file, const std::string& mark) {
         return service.SaveUserConfig(file, {.settings = {{"mark", mark}}});
       },
       [](const PersistenceService& service, const path& file) {
         workspace::PersistedUserConfigState state;
         return service.LoadUserConfig(file, &state) ? state.settings.at(0).second : std::string();
       }},
      {"project config",
       [](const PersistenceService& service, const path& file, const std::string& mark) {
         return service.SaveProjectConfig(file, {.settings = {{"mark", mark}}});
       },
       [](const PersistenceService& service, const path& file) {
         workspace::PersistedProjectConfigState state;
         return service.LoadProjectConfig(file, &state) ? state.settings.at(0).second : std::string();
       }},
      {"project session",
       [](const PersistenceService& service, const path& file, const std::string& mark) {
         workspace::PersistedProjectSessionState state;
         state.sidebar_view_id = mark;
         return service.SaveProjectSession(file, std::move(state));
       },
       [](const PersistenceService& service, const path& file) {
         workspace::PersistedProjectSessionState state;
         return service.LoadProjectSession(file, &state, {}) ? state.sidebar_view_id : std::string();
       }},
      {"workspace session",
       [](const PersistenceService& service, const path& file, const std::string& mark) {
         workspace::PersistedWorkspaceSessionState state;
         state.host_view_collapsed = {mark};
         return service.SaveWorkspaceSession(file, state);
       },
       [](const PersistenceService& service, const path& file) {
         workspace::PersistedWorkspaceSessionState state;
         return service.LoadWorkspaceSession(file, &state) ? state.host_view_collapsed.at(0) : std::string();
       }},
      {"debug state",
       [](const PersistenceService& service, const path& file, const std::string& mark) {
         workspace::PersistedDebugState state;
         state.watch_expressions = {mark};
         return service.SaveDebugState(file, state);
       },
       [](const PersistenceService& service, const path& file) {
         workspace::PersistedDebugState state;
         return service.LoadDebugState(file, &state) ? state.watch_expressions.at(0) : std::string();
       }},
      {"recents",
       [](const PersistenceService& service, const path& file, const std::string& mark) {
         workspace::PersistedMruState state;
         state.recent_files = {{.path = "/" + mark, .project_root = "/"}};
         return service.SaveMruState(file, state);
       },
       [](const PersistenceService& service, const path& file) {
         workspace::PersistedMruState state;
         return service.LoadMruState(file, &state) ? state.recent_files.at(0).path.filename().string() : std::string();
       }},
  };
}

struct StoredTwice {
  explicit StoredTwice(const RecordKind& kind) : record(kind) {
    const PersistenceService service;
    Expect(record.save(service, file, "earlier"), record.name + ": the first save");
    service.FlushPendingWrites();
    Expect(record.save(service, file, "latest"), record.name + ": the second save");
    service.FlushPendingWrites();
  }

  std::vector<std::filesystem::path> Aside() const {
    std::vector<std::filesystem::path> found;
    for (const auto& entry : std::filesystem::directory_iterator(dir.path())) {
      if (entry.path().filename().string().find(".damaged-") != std::string::npos) {
        found.push_back(entry.path());
      }
    }
    std::sort(found.begin(), found.end());
    return found;
  }

  std::string LoadAtNextStart() const { return record.load(PersistenceService{}, file); }

  RecordKind record;
  TemporaryDirectory dir;
  std::filesystem::path file = dir.path() / "record";
  std::filesystem::path backup = persistence::PersistedRecordWriter::BackupPathFor(file);
};

void MarkAsNewerFormat(const std::filesystem::path& file) {
  std::string bytes = ReadFile(file);
  bytes.at(persistence::kPersistedRecordMagic.size()) =
      static_cast<char>(persistence::kPersistedRecordFormatVersion + 1);
  WriteFile(file, bytes);
}

struct OutOfReach {
  explicit OutOfReach(const std::filesystem::path& path) : file(path), kept(path.string() + ".kept") {
    std::filesystem::rename(file, kept);
    std::filesystem::create_directory(file);
  }
  void PutBack() const {
    Expect(std::filesystem::is_directory(file), "what could not be read is still in its place");
    std::filesystem::remove(file);
    std::filesystem::rename(kept, file);
  }
  std::filesystem::path file;
  std::filesystem::path kept;
};

void TestARecordOfANewerFormatIsNeverReplaced() {
  for (const RecordKind& kind : EveryRecordKind()) {
    const StoredTwice stored(kind);
    MarkAsNewerFormat(stored.file);
    const std::string before = ReadFile(stored.file);
    const std::string backup_before = ReadFile(stored.backup);
    {
      const PersistenceService service;
      Expect(kind.load(service, stored.file).empty(), kind.name + ": not read, and no older copy stands in for it");
      Expect(!kind.save(service, stored.file, "replacement"), kind.name + ": the save says that it did not happen");
      service.DeleteState(stored.file);
      service.FlushPendingWrites();
    }
    Expect(ReadFile(stored.file) == before && ReadFile(stored.backup) == backup_before,
           kind.name + ": both files are untouched");
    Expect(stored.Aside().empty(), kind.name + ": nothing is set aside");
  }
}

void TestARecordThatCouldNotBeReadIsBackAtTheNextStart() {
  for (const RecordKind& kind : EveryRecordKind()) {
    const StoredTwice stored(kind);
    const OutOfReach blocked(stored.file);
    {
      const PersistenceService service;
      Expect(kind.load(service, stored.file) == "earlier", kind.name + ": the copy from the save before is shown");
      Expect(!kind.save(service, stored.file, "replacement"), kind.name + ": the save says that it did not happen");
      service.DeleteState(stored.file);
      service.FlushPendingWrites();
    }
    blocked.PutBack();
    Expect(stored.LoadAtNextStart() == "latest", kind.name + ": the next start has what was stored");
  }
}

void TestADamagedRecordIsKeptAndItsBackupUsed() {
  for (const RecordKind& kind : EveryRecordKind()) {
    const StoredTwice stored(kind);
    WriteFile(stored.file, "damaged bytes");
    {
      const PersistenceService service;
      Expect(kind.load(service, stored.file) == "earlier", kind.name + ": the copy from the save before is used");
      Expect(kind.save(service, stored.file, "after"), kind.name + ": later saves are accepted");
      service.FlushPendingWrites();
    }
    const auto aside = stored.Aside();
    Expect(aside.size() == 1 && ReadFile(aside.front()) == "damaged bytes", kind.name + ": the damaged file is kept");
    Expect(stored.LoadAtNextStart() == "after", kind.name + ": the next start has the later save");
    Expect(stored.Aside().size() == 1, kind.name + ": the next start sets nothing else aside");
  }
}

void TestABodyThatDoesNotDecodeIsDamageToo() {
  for (const RecordKind& kind : EveryRecordKind()) {
    const StoredTwice stored(kind);
    const std::vector<std::byte> nonsense(7, std::byte{0xff});
    Expect(persistence::PersistedRecordWriter::WriteFile(stored.file, nonsense, 0), "a whole file, a body of nonsense");
    WriteFile(stored.backup, "damaged backup");
    {
      const PersistenceService service;
      Expect(kind.load(service, stored.file).empty(), kind.name + ": there is nothing to use");
      Expect(kind.save(service, stored.file, "new"), kind.name + ": a new record is written");
      service.FlushPendingWrites();
    }
    Expect(stored.Aside().size() == 2, kind.name + ": the file and its backup are both kept");
    Expect(stored.LoadAtNextStart() == "new", kind.name + ": the next start has the new record");
  }
}

void TestADamagedRecordThatCannotBeSetAsideIsLeftAlone() {
  for (const RecordKind& kind : EveryRecordKind()) {
    const TemporaryDirectory dir;
    const std::filesystem::path file = dir.path() / std::string(250, 'r');
    WriteFile(file, "damaged bytes");
    const PersistenceService service;
    Expect(kind.load(service, file).empty() && service.HasLoadNews(), kind.name + ": not read, and the user is told");
    Expect(!kind.save(service, file, "replacement"), kind.name + ": the save says that it did not happen");
    service.FlushPendingWrites();
    Expect(ReadFile(file) == "damaged bytes", kind.name + ": the damaged file is untouched");
  }
}

void TestARecordThatReadsWholeAgainIsSavedAgain() {
  for (const RecordKind& kind : EveryRecordKind()) {
    const StoredTwice stored(kind);
    const PersistenceService service;
    {
      const OutOfReach blocked(stored.file);
      Expect(kind.load(service, stored.file) == "earlier", kind.name + ": the copy from the save before is shown");
      Expect(!kind.save(service, stored.file, "replacement"), kind.name + ": nothing is saved over it");
      blocked.PutBack();
    }
    Expect(!kind.save(service, stored.file, "replacement"), kind.name + ": nor before it is loaded again");
    Expect(kind.load(service, stored.file) == "latest", kind.name + ": the same run reads what was stored");
    Expect(kind.save(service, stored.file, "after"), kind.name + ": saves are accepted again");
    service.FlushPendingWrites();
    Expect(stored.LoadAtNextStart() == "after", kind.name + ": the next start has the later save");
  }
}

void TestABackupAloneDoesNotMakeAnUnreadRecordReplaceable() {
  for (const RecordKind& kind : EveryRecordKind()) {
    const StoredTwice stored(kind);
    const OutOfReach blocked(stored.file);
    const PersistenceService service;
    (void)kind.load(service, stored.file);
    std::filesystem::remove(stored.file);
    Expect(kind.load(service, stored.file) == "earlier", kind.name + ": the record is gone, its backup is shown");
    Expect(!kind.save(service, stored.file, "replacement"), kind.name + ": nothing is saved in the record's place");
    service.FlushPendingWrites();
    Expect(!std::filesystem::exists(stored.file), kind.name + ": its place stays free");
  }
}

void TestARecordTooLargeToReadBackIsNotWritten() {
  const StoredTwice stored(EveryRecordKind().front());
  const std::vector<std::byte> body(persistence::kMaxPersistedFileBytes - persistence::kPersistedRecordHeaderBytes + 1);
  persistence::PersistedRecordWriterError stage = persistence::PersistedRecordWriterError::None;
  std::error_code cause;
  Expect(!persistence::PersistedRecordWriter::WriteFile(stored.file, body, 0, &stage, &cause) &&
             stage == persistence::PersistedRecordWriterError::TooLarge && cause == std::errc::file_too_large,
         "the write is refused, with its reason");
  Expect(stored.LoadAtNextStart() == "latest", "the stored record is untouched");
}

void TestAMissingRecordIsANewUser() {
  for (const RecordKind& kind : EveryRecordKind()) {
    const TemporaryDirectory dir;
    const std::filesystem::path file = dir.path() / "record";
    const PersistenceService service;
    Expect(kind.load(service, file).empty() && !service.HasLoadNews(), kind.name + ": nothing to read, nothing to tell");
    Expect(kind.save(service, file, "first"), kind.name + ": the first save is accepted");
    service.FlushPendingWrites();
    Expect(kind.load(PersistenceService{}, file) == "first", kind.name + ": the next start has it");
  }
}

void TestADamagedRecordBehindALinkKeepsTheLink() {
  const StoredTwice stored(EveryRecordKind().front());
  const std::filesystem::path link = stored.dir.path() / "link";
  std::filesystem::create_symlink(stored.file, link);
  WriteFile(stored.file, "damaged bytes");
  {
    const PersistenceService service;
    Expect(stored.record.load(service, link) == "earlier", "the backup beside the linked file is used");
    Expect(stored.record.save(service, link, "after"), "a save through the link");
    service.FlushPendingWrites();
  }
  Expect(std::filesystem::is_symlink(link) && stored.LoadAtNextStart() == "after", "the link leads to the new record");
}

struct AppHomes {
  TemporaryDirectory dir;
  std::filesystem::path root = dir.path() / "project";
  std::filesystem::path file = root / "draft.txt";
  std::filesystem::path home = (WriteFile(file, "draft\n"), std::filesystem::create_directories(dir.path() / "home"),
                                dir.path() / "home");
  ScopedEnvVar scoped_home{"HOME", home.string()};
  ScopedAppHomes homes{dir.path() / "state", dir.path() / "config"};
  std::filesystem::path user_config = dir.path() / "config" / "microide" / "config";
  std::filesystem::path session = workspace::ProjectStateDirectory(root.lexically_normal()) / "session";

  void Launch(WorkspaceShell& shell) const {
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    Expect(shell.Initialize({}), "a launch");
    if (WorkspaceShellTestAccess::ProjectRoot(shell).empty()) {
      Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, true, false), "the project opens");
    }
    (void)WorkspaceShellTestAccess::HandleScheduledWake(shell);
  }

  void StoreASettingAndABreakpoint() const {
    WorkspaceShell shell;
    Launch(shell);
    WorkspaceShellTestAccess::OpenFile(shell, file);
    WorkspaceShellTestAccess::ToggleBreakpointForTest(shell, file, 0);
    Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "ui.layout_mode", "compact"), "a setting changes");
    shell.Shutdown();
  }

  std::string LayoutModeAtALaunch() const {
    WorkspaceShell shell;
    Launch(shell);
    return WorkspaceShellTestAccess::GetSettingValue(shell, "ui.layout_mode").value_or("");
  }
};

std::vector<std::string> Messages(const WorkspaceShell& shell, std::string_view containing) {
  std::vector<std::string> found;
  for (const auto& posted : WorkspaceShellTestAccess::RecentNotifications(shell)) {
    if (posted.row.message.find(containing) != std::string::npos) {
      found.push_back(posted.row.message);
    }
  }
  return found;
}

void TestSettingsThatCannotBeReadAreBackAtTheNextStart() {
  const AppHomes homes;
  homes.StoreASettingAndABreakpoint();
  const OutOfReach blocked(homes.user_config);
  std::filesystem::remove(persistence::PersistedRecordWriter::BackupPathFor(homes.user_config));
  {
    WorkspaceShell shell;
    homes.Launch(shell);
    const auto told = Messages(shell, "Could not read your settings");
    Expect(told.size() == 1 && told.front().find(homes.user_config.string()) != std::string::npos &&
               told.front().find("a folder is in the way") != std::string::npos,
           "the user is told once, with the path and the reason" + (told.empty() ? "" : ": " + told.front()));
    Expect(Messages(shell, "cannot be saved").empty(), "starting changes no setting");
    Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "ui.layout_mode", "regular"), "a setting changes");
    Expect(Messages(shell, "cannot be saved").size() == 1, "changing a setting says that it cannot be saved");
    shell.Shutdown();
  }
  blocked.PutBack();
  Expect(homes.LayoutModeAtALaunch() == "compact", "the next start has the stored settings");
}

void TestEveryRecordThatFailsAtAStartIsNamedInOneMessage() {
  const AppHomes homes;
  homes.StoreASettingAndABreakpoint();
  MarkAsNewerFormat(homes.user_config);
  MarkAsNewerFormat(homes.session);
  WorkspaceShell shell;
  homes.Launch(shell);
  const auto told = Messages(shell, "Could not read");
  Expect(told.size() == 1 && told.front().find("your settings and the project session") != std::string::npos,
         "one message names both" + (told.empty() ? "" : ": " + told.front()));
  Expect(told.front().find("not protected against a crash") != std::string::npos, "it says what is at risk");
}

void TestAQuitAsksWhenTheSessionCouldNotBeRead() {
  const AppHomes homes;
  homes.StoreASettingAndABreakpoint();
  MarkAsNewerFormat(homes.session);
  const std::string before = ReadFile(homes.session);
  {
    WorkspaceShell shell;
    homes.Launch(shell);
    WorkspaceShellTestAccess::OpenFile(shell, homes.file);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an edit");
    shell.RequestQuit();
    Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell) && !shell.ConsumeQuitRequested(),
           "the quit asks, since no session keeps the text");
    shell.Shutdown();
  }
  Expect(ReadFile(homes.session) == before, "the stored session is untouched");
}

void TestAQuitAsksWhenAnUnsavedTextIsTooLargeForTheSession() {
  struct SnapshotLimit {
    explicit SnapshotLimit(std::size_t bytes) {
      workspace::SessionTextBudget::SetLimitsForTesting(
          workspace::SessionTextBudget::Limits{.buffer_bytes = bytes, .total_bytes = 1024});
    }
    ~SnapshotLimit() { workspace::SessionTextBudget::SetLimitsForTesting(std::nullopt); }
  };
  const AppHomes homes;
  WorkspaceShell shell;
  homes.Launch(shell);
  WorkspaceShellTestAccess::OpenFile(shell, homes.file);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an edit");
  {
    const SnapshotLimit limit(8);
    shell.RequestQuit();
    Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell) && !shell.ConsumeQuitRequested(),
           "the quit asks, since the session leaves a text this large out");
    Expect(shell.HandleEvent(KeyDownEvent(SDLK_ESCAPE)).handled, "Escape stays in the editor");
  }
  shell.RequestQuit();
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell) && shell.ConsumeQuitRequested(),
         "a text the session keeps needs no question");
  shell.Shutdown();
}

void TestAQuitAsksWhenTheSessionCannotBeWritten() {
  const AppHomes homes;
  WorkspaceShell shell;
  homes.Launch(shell);
  WorkspaceShellTestAccess::OpenFile(shell, homes.file);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an edit");
  std::filesystem::remove_all(homes.session.parent_path());
  WriteFile(homes.session.parent_path(), "a file where the folder of the session goes");
  shell.RequestQuit();
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell) && !shell.ConsumeQuitRequested(),
         "the quit asks, since the text could not be stored");
  shell.Shutdown();
}

void TestAProjectWhoseSessionCouldNotBeReadStaysInTheListOfProjects() {
  const AppHomes homes;
  {
    WorkspaceShell shell;
    homes.Launch(shell);
    WorkspaceShellTestAccess::OpenFile(shell, homes.file);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an edit");
    Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "session.restore_on_launch", "false"), "restore turns off");
    shell.Shutdown();
  }
  const OutOfReach blocked(homes.session);
  std::filesystem::remove(persistence::PersistedRecordWriter::BackupPathFor(homes.session));
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    Expect(shell.Initialize({}), "a launch that cannot read the session");
    shell.Shutdown();
  }
  blocked.PutBack();
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(shell.Initialize({}), "the next launch");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).lines().LineView(0) == "unsaved draft",
         "the unsaved text comes back");
}

void TestRecordingTheTerminalsDoesNotReleaseAnUnreadSession() {
  const AppHomes homes;
  homes.StoreASettingAndABreakpoint();
  const std::string before = ReadFile(homes.session);
  {
    WorkspaceShell shell;
    {
      const OutOfReach blocked(homes.session);
      homes.Launch(shell);
      blocked.PutBack();
    }
    Expect(!WorkspaceShellTestAccess::SaveTerminalLayout(shell, homes.root.lexically_normal()),
           "the terminals of an unread session are not recorded");
    shell.Shutdown();
  }
  Expect(ReadFile(homes.session) == before, "the window's own state did not replace the stored session");
}

void TestADamagedSessionLeavesTheBreakpoints() {
  const AppHomes homes;
  homes.StoreASettingAndABreakpoint();
  WriteFile(homes.session, "damaged bytes");
  std::filesystem::remove(persistence::PersistedRecordWriter::BackupPathFor(homes.session));
  {
    WorkspaceShell shell;
    homes.Launch(shell);
    Expect(Messages(shell, "Found damage in the project session").size() == 1, "the user is told");
    WorkspaceShellTestAccess::OpenFile(shell, homes.file);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an edit");
    shell.RequestQuit();
    Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell), "the new session keeps the text");
    shell.Shutdown();
  }
  WorkspaceShell shell;
  homes.Launch(shell);
  Expect(!WorkspaceShellTestAccess::BreakpointStore(shell).SnapshotAll().empty(), "the breakpoints outlive the session");
}

struct SessionOnlyInItsEarlierCopy {
  AppHomes homes;

  SessionOnlyInItsEarlierCopy() {
    {
      WorkspaceShell shell;
      homes.Launch(shell);
      WorkspaceShellTestAccess::OpenFile(shell, homes.file);
      Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an edit");
      shell.Shutdown();
    }
    std::filesystem::copy_file(homes.session, persistence::PersistedRecordWriter::BackupPathFor(homes.session),
                               std::filesystem::copy_options::overwrite_existing);
    WriteFile(homes.session, "damaged bytes");
  }

  void SaveTheFileSince(std::string_view text) const {
    const auto seen = std::filesystem::last_write_time(homes.file);
    WriteFile(homes.file, std::string(text));
    std::filesystem::last_write_time(homes.file, seen + std::chrono::seconds(2));
  }
};

void TestAnEarlierCopysEditsOlderThanTheFileAreNotRestored() {
  const SessionOnlyInItsEarlierCopy stored;
  stored.SaveTheFileSince("unsaved draft, then more\n");
  WorkspaceShell shell;
  stored.homes.Launch(shell);
  const editor::TextViewport& view = WorkspaceShellTestAccess::ActiveEditor(shell);
  Expect(view.path() == stored.homes.file.lexically_normal(), "the file's tab is back");
  Expect(view.lines().LineView(0) == "unsaved draft, then more" && !view.dirty(),
         "the file saved since wins over the older unsaved text of the earlier copy");
  const auto told = Messages(shell, "draft.txt");
  Expect(told.size() == 1 && told.front().find("the copy from the save before is used") != std::string::npos &&
             told.front().find("Unsaved edits to draft.txt in that copy are older than the file and were left out.") !=
                 std::string::npos,
         "the notice names the file whose unsaved text was left out" + (told.empty() ? std::string() : ": " + told.front()));
  shell.Shutdown();
}

void TestAnEarlierCopysEditsToAnUntouchedFileAreRestored() {
  const SessionOnlyInItsEarlierCopy stored;
  WorkspaceShell shell;
  stored.homes.Launch(shell);
  const editor::TextViewport& view = WorkspaceShellTestAccess::ActiveEditor(shell);
  Expect(view.lines().LineView(0) == "unsaved draft" && view.dirty(),
         "unsaved text of the earlier copy comes back while its file is as the copy saw it");
  Expect(Messages(shell, "left out").empty(), "and nothing is said to be left out");
  shell.Shutdown();
}

}

void RegisterUnreadRecordTests(std::vector<TestCase>& tests) {
  AddTest(tests, "UnreadRecord/ANewerFormatIsNeverReplaced", TestARecordOfANewerFormatIsNeverReplaced);
  AddTest(tests, "UnreadRecord/AnEarlierCopysEditsOlderThanTheFileAreNotRestored",
          TestAnEarlierCopysEditsOlderThanTheFileAreNotRestored);
  AddTest(tests, "UnreadRecord/AnEarlierCopysEditsToAnUntouchedFileAreRestored",
          TestAnEarlierCopysEditsToAnUntouchedFileAreRestored);
  AddTest(tests, "UnreadRecord/WhatCouldNotBeReadIsBackAtTheNextStart",
          TestARecordThatCouldNotBeReadIsBackAtTheNextStart);
  AddTest(tests, "UnreadRecord/ADamagedRecordIsKeptAndItsBackupUsed", TestADamagedRecordIsKeptAndItsBackupUsed);
  AddTest(tests, "UnreadRecord/ABodyThatDoesNotDecodeIsDamageToo", TestABodyThatDoesNotDecodeIsDamageToo);
  AddTest(tests, "UnreadRecord/ADamagedRecordThatCannotBeSetAsideIsLeftAlone",
          TestADamagedRecordThatCannotBeSetAsideIsLeftAlone);
  AddTest(tests, "UnreadRecord/ReadsWholeAgainIsSavedAgain", TestARecordThatReadsWholeAgainIsSavedAgain);
  AddTest(tests, "UnreadRecord/ABackupAloneDoesNotMakeItReplaceable",
          TestABackupAloneDoesNotMakeAnUnreadRecordReplaceable);
  AddTest(tests, "UnreadRecord/TooLargeToReadBackIsNotWritten", TestARecordTooLargeToReadBackIsNotWritten);
  AddTest(tests, "UnreadRecord/AMissingRecordIsANewUser", TestAMissingRecordIsANewUser);
  AddTest(tests, "UnreadRecord/ADamagedRecordBehindALinkKeepsTheLink", TestADamagedRecordBehindALinkKeepsTheLink);
  AddTest(tests, "UnreadRecord/SettingsThatCannotBeReadAreBackAtTheNextStart",
          TestSettingsThatCannotBeReadAreBackAtTheNextStart);
  AddTest(tests, "UnreadRecord/EveryRecordThatFailsAtAStartIsNamedInOneMessage",
          TestEveryRecordThatFailsAtAStartIsNamedInOneMessage);
  AddTest(tests, "UnreadRecord/AQuitAsksWhenTheSessionCouldNotBeRead", TestAQuitAsksWhenTheSessionCouldNotBeRead);
  AddTest(tests, "UnreadRecord/AQuitAsksWhenAnUnsavedTextIsTooLargeForTheSession",
          TestAQuitAsksWhenAnUnsavedTextIsTooLargeForTheSession);
  AddTest(tests, "UnreadRecord/AQuitAsksWhenTheSessionCannotBeWritten", TestAQuitAsksWhenTheSessionCannotBeWritten);
  AddTest(tests, "UnreadRecord/AProjectWhoseSessionCouldNotBeReadStaysInTheListOfProjects",
          TestAProjectWhoseSessionCouldNotBeReadStaysInTheListOfProjects);
  AddTest(tests, "UnreadRecord/RecordingTheTerminalsDoesNotReleaseAnUnreadSession",
          TestRecordingTheTerminalsDoesNotReleaseAnUnreadSession);
  AddTest(tests, "UnreadRecord/ADamagedSessionLeavesTheBreakpoints", TestADamagedSessionLeavesTheBreakpoints);
}

}
