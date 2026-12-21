#include "TestRunner.h"
#include "TestSupport.h"

#include "util/CrashPoint.h"
#include "workspace/persistence/NotesLayoutMigration.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using notes::LegacyFolderMove;
using workspace::NotesLayoutMigration;
using workspace::PersistedNoteReminder;
using workspace::PersistedNoteRemindersState;
using workspace::PersistedNotesLayoutState;

constexpr std::string_view kTaskflowKey = "taskflow-16cda35a3934521a";

struct Stores {
  std::optional<PersistedNotesLayoutState> layout;
  std::optional<PersistedNoteRemindersState> reminders;
  int label_lookups = 0;
  int layout_saves = 0;
  int reminder_saves = 0;

  NotesLayoutMigration::Io Io() {
    return NotesLayoutMigration::Io{
        .load_layout =
            [this](PersistedNotesLayoutState* state) {
              if (!layout.has_value()) {
                return false;
              }
              *state = *layout;
              return true;
            },
        .save_layout =
            [this](const PersistedNotesLayoutState& state) {
              layout = state;
              ++layout_saves;
              return true;
            },
        .load_reminders =
            [this](PersistedNoteRemindersState* state) {
              if (!reminders.has_value()) {
                return false;
              }
              *state = *reminders;
              return true;
            },
        .save_reminders =
            [this](const PersistedNoteRemindersState& state) {
              reminders = state;
              ++reminder_saves;
              return true;
            },
        .label_of_key =
            [this](std::string_view key) {
              ++label_lookups;
              return key == kTaskflowKey ? std::string("taskflow") : std::string();
            },
    };
  }
};

struct LegacyTree {
  TemporaryDirectory temp;
  std::filesystem::path root = temp.path() / "notes";

  LegacyTree() {
    WriteFile(root / "general" / "ideas.md", "ideas\n");
    WriteFile(root / "projects" / std::string(kTaskflowKey) / "plan.md", "plan\n");
  }
};

PersistedNoteRemindersState RemindersInBothScopes() {
  return PersistedNoteRemindersState{
      .reminders = {PersistedNoteReminder{.note = "general/ideas.md", .due = 1'900'000'000},
                    PersistedNoteReminder{.note = "projects/" + std::string(kTaskflowKey) + "/plan.md",
                                          .due = 1'900'000'100},
                    PersistedNoteReminder{.note = "Later/other.md", .due = 1'900'000'200}}};
}

std::vector<std::string> ReminderNotes(const PersistedNoteRemindersState& state) {
  std::vector<std::string> notes;
  for (const PersistedNoteReminder& reminder : state.reminders) {
    notes.push_back(reminder.note);
  }
  return notes;
}

void TestTheFirstStartMovesTheFoldersAndTheReminders() {
  LegacyTree tree;
  Stores stores;
  stores.reminders = RemindersInBothScopes();
  const NotesLayoutMigration::Result result = NotesLayoutMigration::Run(tree.root, stores.Io());
  Expect(!result.error && result.left_behind.empty(), "the migration succeeds");
  Expect(ReadFile(tree.root / "General" / "ideas.md") == "ideas\n" &&
             ReadFile(tree.root / "taskflow" / "plan.md") == "plan\n" && !std::filesystem::exists(tree.root / "general") &&
             !std::filesystem::exists(tree.root / "projects"),
         "general and the project folder are renamed, and projects is gone");
  Expect(result.moves.size() == 2, "the moves are returned for the restored tabs");
  Expect(stores.layout.has_value() && stores.layout->complete && stores.layout->moves == result.moves,
         "the map is recorded as complete");
  Expect(ReminderNotes(*stores.reminders) ==
             std::vector<std::string>{"General/ideas.md", "taskflow/plan.md", "Later/other.md"},
         "each reminder follows its note, and a reminder elsewhere is untouched");
  Expect(stores.reminders->reminders[1].due == 1'900'000'100, "with the same due time");
}

void TestARecordedMigrationReadsNothingAgain() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "notes";
  Stores stores;
  NotesLayoutMigration::Result first = NotesLayoutMigration::Run(root, stores.Io());
  Expect(!first.error && first.moves.empty() && stores.layout.has_value() && stores.layout->complete,
         "a machine without old notes records that nothing needs moving");
  Expect(!std::filesystem::exists(root), "and creates no notes folder");
  WriteFile(root / "general" / "late.md", "late\n");
  WriteFile(root / "projects" / "taskflow-16cda35a3934521a" / "plan.md", "plan\n");
  const int saves = stores.layout_saves;
  const NotesLayoutMigration::Result second = NotesLayoutMigration::Run(root, stores.Io());
  Expect(second.moves.empty() && std::filesystem::exists(root / "general" / "late.md") &&
             std::filesystem::exists(root / "projects" / "taskflow-16cda35a3934521a" / "plan.md") &&
             stores.layout_saves == saves && stores.label_lookups == 0,
         "once recorded, a later start neither looks at the notes folder nor writes the record");
}

struct FailAtStep {
  static inline std::atomic<int> countdown{0};
  static int Hook(const char* site, std::string_view) {
    if (std::string_view(site) != "notes.migration-step") {
      return 0;
    }
    return countdown.fetch_sub(1) == 1 ? EIO : 0;
  }
};

void TestAnInterruptedMigrationCompletesFromItsRecordedPlan() {
  for (int step = 1; step <= 2; ++step) {
    LegacyTree tree;
    Stores stores;
    stores.reminders = RemindersInBothScopes();
    FailAtStep::countdown = step;
    util::SetCrashPointHook(&FailAtStep::Hook);
    const NotesLayoutMigration::Result interrupted = NotesLayoutMigration::Run(tree.root, stores.Io());
    util::SetCrashPointHook(nullptr);
    Expect(static_cast<bool>(interrupted.error), "the interrupted run reports its error");
    Expect(stores.layout.has_value() && !stores.layout->complete && stores.layout->moves.size() == 2,
           "the plan was recorded before the first rename, and is not complete");
    Expect(ReminderNotes(*stores.reminders) == ReminderNotes(RemindersInBothScopes()),
           "the reminders are not touched before every folder has moved");
    const PersistedNotesLayoutState planned = *stores.layout;
    const NotesLayoutMigration::Result resumed = NotesLayoutMigration::Run(tree.root, stores.Io());
    Expect(!resumed.error && resumed.moves == planned.moves && stores.layout->complete,
           "the next start finishes the recorded plan, under the same names");
    Expect(ReadFile(tree.root / "taskflow" / "plan.md") == "plan\n" &&
               !std::filesystem::exists(tree.root / "taskflow 2"),
           "a folder already moved by the first run is not numbered again");
    Expect(ReminderNotes(*stores.reminders) ==
               std::vector<std::string>{"General/ideas.md", "taskflow/plan.md", "Later/other.md"},
           "and the reminders follow their notes");
  }
}

void TestAStopBetweenTheRenamesAndTheRemindersIsFinishedOnce() {
  LegacyTree tree;
  Stores stores;
  stores.reminders = RemindersInBothScopes();
  const std::vector<LegacyFolderMove> plan = notes::PlanLegacyMigration(tree.root, [](std::string_view key) {
    return key == kTaskflowKey ? std::string("taskflow") : std::string();
  });
  stores.layout = PersistedNotesLayoutState{.moves = plan, .complete = false};
  Expect(notes::ApplyLegacyMigration(tree.root, plan).complete, "every folder moved before the stop");
  const NotesLayoutMigration::Result result = NotesLayoutMigration::Run(tree.root, stores.Io());
  Expect(!result.error && stores.layout->complete, "the next start completes the record");
  Expect(ReminderNotes(*stores.reminders) ==
             std::vector<std::string>{"General/ideas.md", "taskflow/plan.md", "Later/other.md"},
         "and moves the reminders once");
  const int reminder_saves = stores.reminder_saves;
  (void)NotesLayoutMigration::Run(tree.root, stores.Io());
  Expect(stores.reminder_saves == reminder_saves, "a later start leaves the reminders alone");
}

void TestAFolderLeftBehindIsReportedAndTheRestIsDone() {
  LegacyTree tree;
  WriteFile(tree.root / "taskflow" / "mine.md", "mine\n");
  Stores numbered;
  (void)NotesLayoutMigration::Run(tree.root, numbered.Io());
  Expect(ReadFile(tree.root / "taskflow 2" / "plan.md") == "plan\n" &&
             ReadFile(tree.root / "taskflow" / "mine.md") == "mine\n",
         "a name taken when planning gets the next free number");

  LegacyTree late;
  Stores stores;
  stores.layout = PersistedNotesLayoutState{
      .moves = notes::PlanLegacyMigration(late.root, [](std::string_view) { return std::string("taskflow"); }),
      .complete = false};
  WriteFile(late.root / "taskflow" / "mine.md", "mine\n");
  const NotesLayoutMigration::Result result = NotesLayoutMigration::Run(late.root, stores.Io());
  Expect(!result.error && stores.layout->complete, "a name taken after planning does not stop the migration");
  Expect(result.left_behind == std::vector<std::string>{"projects/" + std::string(kTaskflowKey)},
         "the folder that could not move is reported");
  Expect(ReadFile(late.root / "General" / "ideas.md") == "ideas\n" &&
             ReadFile(late.root / "projects" / std::string(kTaskflowKey) / "plan.md") == "plan\n" &&
             ReadFile(late.root / "taskflow" / "mine.md") == "mine\n",
         "the other folders move, and both clashing folders keep their notes");
  Expect(std::ranges::none_of(result.moves, [](const LegacyFolderMove& move) { return move.to == "taskflow"; }),
         "the map holds only the moves that happened, so no tab is sent to the user's folder");
}

void TestTheMapFollowsATabUnderAnOldFolder() {
  LegacyTree tree;
  Stores stores;
  const NotesLayoutMigration::Result result = NotesLayoutMigration::Run(tree.root, stores.Io());
  const std::optional<std::filesystem::path> mapped = notes::MapLegacyNotePath(
      tree.root / "projects" / std::string(kTaskflowKey) / "plan.md", tree.root, result.moves);
  Expect(mapped.has_value() && *mapped == tree.root / "taskflow" / "plan.md",
         "a tab of a project note is re-pointed to its new path");
  Expect(!notes::MapLegacyNotePath(tree.temp.path() / "elsewhere.md", tree.root, result.moves).has_value(),
         "a path outside the notes is left alone");
}

}

void RegisterNotesLayoutMigrationTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesLayoutMigration/TheFirstStartMovesTheFoldersAndTheReminders",
          TestTheFirstStartMovesTheFoldersAndTheReminders);
  AddTest(tests, "NotesLayoutMigration/ARecordedMigrationReadsNothingAgain", TestARecordedMigrationReadsNothingAgain);
  AddTest(tests, "NotesLayoutMigration/AnInterruptedMigrationCompletesFromItsRecordedPlan",
          TestAnInterruptedMigrationCompletesFromItsRecordedPlan);
  AddTest(tests, "NotesLayoutMigration/AStopBetweenTheRenamesAndTheRemindersIsFinishedOnce",
          TestAStopBetweenTheRenamesAndTheRemindersIsFinishedOnce);
  AddTest(tests, "NotesLayoutMigration/AFolderLeftBehindIsReportedAndTheRestIsDone",
          TestAFolderLeftBehindIsReportedAndTheRestIsDone);
  AddTest(tests, "NotesLayoutMigration/TheMapFollowsATabUnderAnOldFolder", TestTheMapFollowsATabUnderAnOldFolder);
}

}
