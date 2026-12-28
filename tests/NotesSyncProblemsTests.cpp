#include "TestSupport.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "workspace/notes/NotesPlaceTargets.h"
#include "workspace/notes/NotesSyncProblems.h"
#include "workspace/notes/NotesSyncRows.h"

namespace microide::tests {
namespace {

using microide::workspace::ActionId;
using microide::workspace::kNotesSyncLineRowId;
using microide::workspace::NotesSyncNotice;
using microide::workspace::NotesSyncProblem;
using microide::workspace::NotificationAction;
using microide::workspace::NotificationService;
using microide::workspace::UnseenNoteCopies;
using Kind = NotesSyncProblem::Kind;
using LinkStatus = project::remote::NotesSyncLink::Status;
using SidebarItem = plugin::PluginHost::SidebarItem;

const std::filesystem::path kNotes = "/notes";

LinkStatus EverythingWrong() {
  LinkStatus status;
  status.held_deletes = 20;
  status.blocked = {{.path = "a.md", .reason = "read-only"}, {.path = "b:c.md", .reason = "read-only"}};
  status.unreadable = 1;
  status.first_unreadable = "zz.md";
  status.refused_hub_paths = 3;
  status.first_refused_hub_path = ".sync/state";
  status.trash_failures = 1;
  status.trash_error = "no trash";
  status.unkept_versions = 2;
  status.unkept_version_error = "plan.md: cannot write";
  status.state_set_aside = "/notes/.sync/state.broken";
  status.other_hub_set_aside = "/notes/.sync/state.other";
  status.changes_refused = "no more watches";
  return status;
}

const UnseenNoteCopies kCopies = {{kNotes / "plan (conflict).md", kNotes / "plan.md"}};

std::vector<NotesSyncProblem> ProblemsOf(const LinkStatus& status, const UnseenNoteCopies& copies = {}) {
  return workspace::NotesSyncProblemsOf(status, "hub", kNotes, copies);
}

void TestEveryProblemIsOneRowUnderTheOpenLine() {
  const std::vector<NotesSyncProblem> problems = ProblemsOf(EverythingWrong(), kCopies);
  Expect(problems.size() == 11, "two refused saves, one copy and the eight single facts are eleven problems");
  std::vector<SidebarItem> rows;
  workspace::AppendNotesSyncRows(rows, {.text = "Synced"}, problems, true);
  Expect(rows.size() == 12 && rows.front().id == kNotesSyncLineRowId && rows.front().collapsible && !rows.front().collapsed,
         "the line opens onto one row per problem");
  for (std::size_t index = 0; index < problems.size(); ++index) {
    const SidebarItem& row = rows[index + 1];
    Expect(row.label == problems[index].message && row.depth == 1 && !row.label.empty(), "a row says its problem's sentence");
    const std::optional<NotesSyncProblem> named = workspace::NotesSyncProblemOfRow(row.id);
    Expect(named.has_value() && named->kind == problems[index].kind && named->target == problems[index].target,
           "a row's id names its problem: " + row.id);
    const std::optional<workspace::NotesRowTarget> target = workspace::NotesTargetOfRow(row);
    Expect(target.has_value() && target->kind == workspace::MenuTargetOf(problems[index].kind) &&
               target->path == problems[index].target && !workspace::WorkspaceTreeContextMenuItems(target->kind).empty(),
           "a row has a menu that knows what it is about");
  }
}

void TestWithNothingWrongTheLineIsAPlainRow() {
  Expect(ProblemsOf({}).empty(), "a link with nothing wrong has no problem");
  std::vector<SidebarItem> rows;
  workspace::AppendNotesSyncRows(rows, {.text = "Synced"}, ProblemsOf({}), true);
  Expect(rows.size() == 1 && !rows.front().collapsible, "without a problem the line has nothing to open");
  rows.clear();
  workspace::AppendNotesSyncRows(rows, {.text = "Synced"}, ProblemsOf(EverythingWrong()), false);
  Expect(rows.size() == 1 && rows.front().collapsible && rows.front().collapsed, "a closed line hides its problems");
}

void TestEnterDoesOnlyWhatCannotLoseANote() {
  for (const NotesSyncProblem& problem : ProblemsOf(EverythingWrong(), kCopies)) {
    const std::optional<NotificationAction> action = workspace::HarmlessActionOf(problem);
    const std::string label = action.has_value() ? action->label : "";
    const std::string wanted = problem.kind == Kind::BlockedSave ? "Retry" : problem.kind == Kind::ConflictCopy ? "Open Copy" : "";
    Expect(label == wanted, "Enter on \"" + problem.message + "\" does \"" + label + "\"");
  }
}

void TestNotesNotUpdatedForWantOfAVersionAreOneCountedRow() {
  LinkStatus status;
  status.unkept_versions = 1;
  status.unkept_version_error = "plan.md: cannot write in /notes/.sync/history";
  const std::vector<NotesSyncProblem> one = ProblemsOf(status);
  Expect(one.size() == 1 && one.front().kind == Kind::VersionNotKept && one.front().notes == 1 &&
             workspace::IsNews(one.front().kind) &&
             one.front().message == "1 note was not updated from the hub, because Note History could not keep the text "
                                    "here: plan.md: cannot write in /notes/.sync/history",
         "one note is one row of news: " + (one.empty() ? std::string() : one.front().message));
  status.unkept_versions = 3;
  const std::vector<NotesSyncProblem> three = ProblemsOf(status);
  Expect(three.size() == 1 && three.front().notes == 3 && three.front().message.starts_with("3 notes were not updated") &&
             three.front().target == one.front().target && !workspace::IsCovered(three.front(), one) &&
             workspace::IsCovered(one.front(), three),
         "more notes are the same row with a higher count, which is news again after a dismissal");
}

std::size_t LeftOf(workspace::DismissedNews& dismissed, const LinkStatus& status) {
  std::vector<NotesSyncProblem> problems = ProblemsOf(status);
  dismissed.TakeFrom(problems);
  return problems.size();
}

void TestDismissedNewsComesBackOnlyWithMoreOfIt() {
  LinkStatus status;
  status.trash_failures = 2;
  status.trash_error = "a.md";
  workspace::DismissedNews dismissed;
  dismissed.Dismiss(ProblemsOf(status).front());
  Expect(LeftOf(dismissed, status) == 0, "dismissed news is gone");
  status.trash_failures = 1;
  status.trash_error = "b.md";
  Expect(LeftOf(dismissed, status) == 0, "and stays gone while less of it is left");
  status.trash_failures = 2;
  Expect(LeftOf(dismissed, status) == 1, "one more failure is news again");
  dismissed.Dismiss(ProblemsOf(status).front());
  Expect(LeftOf(dismissed, {}) == 0 && LeftOf(dismissed, status) == 1, "so is a failure after all were settled");
  LinkStatus aside;
  aside.state_set_aside = "/notes/.sync/state.1";
  dismissed.Dismiss(ProblemsOf(aside).front());
  aside.state_set_aside = "/notes/.sync/state.2";
  Expect(LeftOf(dismissed, aside) == 1, "and so is another state set aside");
}

struct NoticeBoard {
  NotesSyncNotice notice;
  std::optional<NotificationService::Request> shown;
  int posted = 0;

  void Publish(const std::vector<NotesSyncProblem>& problems, bool rows_shown = false) {
    notice.Publish(problems, rows_shown,
                   {.notify =
                        [this](NotificationService::Request request) {
                          shown = std::move(request);
                          ++posted;
                        },
                    .dismiss = [this](std::string_view) { shown.reset(); },
                    .shown = [this](std::string_view) { return shown.has_value(); }});
  }
};

void TestOneProblemIsItsOwnNoticeAndSeveralAreCounted() {
  LinkStatus status;
  status.held_deletes = 20;
  NoticeBoard board;
  board.Publish(ProblemsOf(status));
  Expect(board.shown.has_value() && board.shown->sticky && board.shown->actions.size() == 2 &&
             board.shown->actions[0].label == "Delete Them" && board.shown->actions[1].label == "Keep Them" &&
             board.shown->message == "The hub removed 20 notes at once. Remove them here too?",
         "a single problem speaks for itself, with its own buttons");
  board.Publish(ProblemsOf(status, kCopies));
  Expect(board.shown.has_value() && board.shown->sticky && board.shown->message == "Notes sync needs you: 2 things" &&
             board.shown->actions.size() == 1 && board.shown->actions[0].id == ActionId::ShowNotesSyncProblems,
         "two problems are counted in the same notice, which shows them");
  board.Publish(ProblemsOf({}, kCopies));
  Expect(board.shown.has_value() && board.shown->actions.size() == 1 && board.shown->actions[0].label == "Open Copy",
         "with one left the notice is that one again");
  board.Publish({});
  Expect(!board.shown.has_value(), "with none left it goes");
}

void TestAClosedNoticeComesBackOnlyForANewProblem() {
  LinkStatus status;
  status.unreadable = 2;
  status.first_unreadable = "zz.md";
  NoticeBoard board;
  board.Publish(ProblemsOf(status, kCopies));
  board.Publish(ProblemsOf(status, kCopies));
  Expect(board.posted == 1, "a problem that stays is told once");
  board.shown.reset();
  status.unreadable = 1;
  status.first_unreadable = "yy.md";
  board.Publish(ProblemsOf(status, kCopies));
  Expect(!board.shown.has_value(), "a lower count in other words does not bring back a closed notice");
  board.Publish(ProblemsOf(status));
  Expect(!board.shown.has_value(), "nor does a problem that was solved");
  status.held_deletes = 20;
  board.Publish(ProblemsOf(status));
  Expect(board.shown.has_value(), "a new kind of problem does");
  board.shown.reset();
  status.held_deletes = 21;
  board.Publish(ProblemsOf(status));
  Expect(board.shown.has_value(), "so does one more note of a kind already told");
  board.shown.reset();
  board.Publish(ProblemsOf(status, kCopies));
  board.shown.reset();
  UnseenNoteCopies two = kCopies;
  two.emplace(kNotes / "todo (conflict).md", kNotes / "todo.md");
  board.Publish(ProblemsOf(status, two));
  Expect(board.shown.has_value(), "and another note in conflict");
  board.shown.reset();
  status.blocked = {{.path = "a.md", .reason = "read-only"}};
  board.Publish(ProblemsOf(status, two));
  board.shown.reset();
  status.blocked = {{.path = "a.md", .reason = "disk full"}};
  board.Publish(ProblemsOf(status, two));
  Expect(!board.shown.has_value(), "but not a new reason for the same refused save");
}

void TestNoNoticeWhileTheRowsAreShown() {
  LinkStatus status;
  status.held_deletes = 20;
  NoticeBoard board;
  board.Publish(ProblemsOf(status), true);
  Expect(board.posted == 0, "the open rows already say it");
  board.Publish(ProblemsOf(status), false);
  Expect(board.posted == 0, "and what they said is not told again once they are out of sight");
  board.Publish(ProblemsOf(status, kCopies), false);
  Expect(board.shown.has_value(), "a problem that arrives later is told");
  board.Publish(ProblemsOf(status, kCopies), true);
  Expect(!board.shown.has_value(), "showing the rows closes the notice");
}

}

void RegisterNotesSyncProblemsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesSyncProblems/EveryProblemIsOneRowUnderTheOpenLine", TestEveryProblemIsOneRowUnderTheOpenLine);
  AddTest(tests, "NotesSyncProblems/WithNothingWrongTheLineIsAPlainRow", TestWithNothingWrongTheLineIsAPlainRow);
  AddTest(tests, "NotesSyncProblems/EnterDoesOnlyWhatCannotLoseANote", TestEnterDoesOnlyWhatCannotLoseANote);
  AddTest(tests, "NotesSyncProblems/DismissedNewsComesBackOnlyWithMoreOfIt", TestDismissedNewsComesBackOnlyWithMoreOfIt);
  AddTest(tests, "NotesSyncProblems/NotesNotUpdatedForWantOfAVersionAreOneCountedRow",
          TestNotesNotUpdatedForWantOfAVersionAreOneCountedRow);
  AddTest(tests, "NotesSyncProblems/OneProblemIsItsOwnNoticeAndSeveralAreCounted",
          TestOneProblemIsItsOwnNoticeAndSeveralAreCounted);
  AddTest(tests, "NotesSyncProblems/AClosedNoticeComesBackOnlyForANewProblem", TestAClosedNoticeComesBackOnlyForANewProblem);
  AddTest(tests, "NotesSyncProblems/NoNoticeWhileTheRowsAreShown", TestNoNoticeWhileTheRowsAreShown);
}

}
