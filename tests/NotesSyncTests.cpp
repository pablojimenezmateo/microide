#include "TestSupport.h"
#include "support/DesktopTrash.h"
#include "support/CounterDelta.h"
#include "support/NotesHubSession.h"

#include "persistence/PersistedRecordWriter.h"
#include "platform/Trash.h"
#include "project/NoteChanges.h"
#include "project/NoteHistory.h"
#include "project/NoteReminderFiles.h"
#include "project/NotesSyncPolicy.h"
#include "project/remote/MirrorWriteGate.h"

#include <functional>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = project::notes;
using LocalTreeOp = remote::MirrorSyncEngine::LocalTreeOp;

std::vector<std::filesystem::path> ConflictCopies(const std::filesystem::path& folder, std::string_view machine) {
  std::vector<std::filesystem::path> copies;
  std::error_code error;
  const std::string marker = "(conflict, " + std::string(machine) + ", ";
  for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
    if (entry.path().filename().string().find(marker) != std::string::npos) {
      copies.push_back(entry.path());
    }
  }
  return copies;
}

struct Machine {
  explicit Machine(std::string machine_name) : name(std::move(machine_name)) {}
  Machine(std::string machine_name, const Machine& hub_of)
      : name(std::move(machine_name)), session(NotesHubSession::SharingHub{hub_of.session}) {}

  std::string name;
  NotesHubSession session;
  std::vector<std::pair<std::string, std::string>> kept_twice;

  void Link() {
    session.Link(notes::NotesSyncOptions(name, session.notes, platform::SystemTrashFolder()),
                 remote::MirrorSyncEngine::Callbacks{
                     .changed = {},
                     .materialized = {},
                     .kept_twice = [this](const std::string& path, const std::string& copy) {
                       kept_twice.emplace_back(path, copy);
                     }});
  }
  void Sync() { session.Sync(); }
  void Write(std::string_view relative, std::string_view text) {
    WriteFile(session.Note(relative), std::string(text));
  }
  void Saved(std::string_view relative, std::string_view text) {
    Write(relative, text);
    session.engine->NotifyLocalWrite(std::string(relative));
    session.engine->Flush();
  }
  void Deleted(std::string_view relative) {
    std::filesystem::remove(session.Note(relative));
    session.engine->NotifyLocalTreeOps({LocalTreeOp{.kind = LocalTreeOp::Kind::Delete,
                                                    .path = std::string(relative),
                                                    .new_path = {}}});
    session.engine->Flush();
  }
  bool Has(std::string_view relative, std::string_view text) const { return Holds(session.Note(relative), text); }
  std::string Text(std::string_view relative) const { return ReadFile(session.Note(relative)); }
  bool Exists(std::string_view relative) const { return std::filesystem::exists(session.Note(relative)); }
  remote::MirrorSyncEngine::Status Status() const { return session.engine->status(); }
};

constexpr std::string_view kPlanReminder = ".reminders/plan.md";

std::string Reminder(notes::ReminderRecord record) { return notes::EncodeReminderFile(record); }

bool HoldsReminder(const std::filesystem::path& file, std::int64_t changed) {
  const std::optional<notes::ReminderRecord> record = notes::ReadReminderFile(file);
  return record.has_value() && record->changed == changed;
}

struct RemindedPlan {
  RemindedPlan() {
    laptop.Write("plan.md", "plan\n");
    laptop.Write(kPlanReminder, Reminder({.due = 5'000'000'000, .changed = 100}));
    laptop.Link();
    desk.Link();
  }
  DesktopTrash trash;
  Machine laptop{"laptop"};
  Machine desk{"desk", laptop};

  bool TrashIsEmpty() const {
    std::error_code error;
    return !std::filesystem::exists(trash.files, error) || std::filesystem::is_empty(trash.files, error);
  }
};

void TestAReminderChangedOnBothMachinesEndsAsTheLaterChange() {
  for (const bool desk_is_later : {false, true}) {
    RemindedPlan both;
    Expect(both.desk.Exists(kPlanReminder), "the reminder file travels with the note");
    const std::int64_t laptop_change = desk_is_later ? 200 : 300;
    const std::int64_t desk_change = desk_is_later ? 300 : 200;
    both.laptop.Write(kPlanReminder, Reminder({.due = 5'000'000'600, .changed = laptop_change}));
    both.desk.Saved(kPlanReminder, Reminder({.due = 5'000'000'900, .changed = desk_change}));
    both.laptop.Sync();
    both.desk.Sync();
    Expect(HoldsReminder(both.laptop.session.Note(kPlanReminder), 300) &&
               HoldsReminder(both.desk.session.Note(kPlanReminder), 300) &&
               HoldsReminder(both.laptop.session.HubNote(kPlanReminder), 300),
           std::string("the reminder changed last wins on both machines and the hub, whichever pushed first; the ") +
               (desk_is_later ? "desk" : "laptop") + " changed it last");
    Expect(ConflictCopies(both.laptop.session.notes / ".reminders", "laptop").empty() &&
               ConflictCopies(both.desk.session.notes / ".reminders", "desk").empty() && both.laptop.kept_twice.empty() &&
               both.desk.kept_twice.empty(),
           "a reminder is never kept twice");
    Expect(notes::ListVersions(both.laptop.session.notes, kPlanReminder).empty() &&
               notes::ListVersions(both.desk.session.notes, kPlanReminder).empty(),
           "a reminder file is not kept in Note History");
  }
}

void TestARingOfAStaleScheduleDoesNotBeatTheUsersMove() {
  constexpr std::int64_t kMovedAt = 4'999'000'000;
  constexpr std::int64_t kOldDue = 5'000'000'000;
  constexpr std::int64_t kNewDue = 5'000'000'900;
  const notes::ReminderRecord moved{.due = kNewDue, .changed = kMovedAt};
  for (const bool ring_reaches_the_hub_first : {false, true}) {
    RemindedPlan both;
    both.desk.Saved(kPlanReminder, Reminder(moved));
    both.laptop.Write(kPlanReminder, Reminder({.due = 0, .unseen = true, .changed = kOldDue}));
    if (ring_reaches_the_hub_first) {
      both.laptop.Sync();
      both.desk.Sync();
    } else {
      both.desk.Sync();
      both.laptop.Sync();
    }
    both.laptop.Sync();
    const auto holds_the_move = [&moved](const std::filesystem::path& file) {
      return notes::ReadReminderFile(file) == std::optional(moved);
    };
    Expect(holds_the_move(both.laptop.session.Note(kPlanReminder)) &&
               holds_the_move(both.desk.session.Note(kPlanReminder)) &&
               holds_the_move(both.laptop.session.HubNote(kPlanReminder)),
           std::string("a reminder the desk moved past its old time stays moved, pending and unseen nowhere, though a "
                       "laptop waking after the old time rang it later by the clock; the ") +
               (ring_reaches_the_hub_first ? "ring" : "move") + " reached the hub first");
  }
}

bool SomewhereHolds(const Machine& machine, std::string_view line) {
  std::error_code error;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(machine.session.notes, error)) {
    if (entry.is_regular_file(error) && entry.path().string().find("/.sync/") == std::string::npos &&
        ReadFile(entry.path()).find(line) != std::string::npos) {
      return true;
    }
  }
  return false;
}

void TestTwoNewFilesAtOnePathAreBothKeptAtARelink() {
  Machine laptop{"laptop"};
  laptop.Write("plan.md", "plan\n");
  laptop.Link();
  Machine desk{"desk", laptop};
  desk.Link();
  laptop.Write("quick.md", "quick\nfrom the laptop\n");
  laptop.Link();
  Expect(Holds(laptop.session.HubNote("quick.md"), "quick\nfrom the laptop\n"), "the laptop's new file is on the hub");
  desk.Write("quick.md", "quick\nfrom the desk\n");
  desk.Link();
  laptop.Sync();
  desk.Sync();
  for (const Machine* machine : {&laptop, &desk}) {
    Expect(SomewhereHolds(*machine, "from the laptop") && SomewhereHolds(*machine, "from the desk"),
           machine->name + " keeps both machines' text of a file each created at the same path, one of them as a "
                           "conflict copy");
  }
}

void TestARescanAdoptsWhatAnotherProgramCreatedOrMoved() {
  Machine laptop{"laptop"};
  laptop.Write("plan.md", "plan\n");
  laptop.Link();
  laptop.Write("Work/imported.md", "imported\n");
  laptop.Sync();
  Expect(!std::filesystem::exists(laptop.session.HubNote("Work/imported.md")),
         "a plain sync after the first does not walk the notes folder");
  std::filesystem::create_directories(laptop.session.Note("Later"));
  std::filesystem::rename(laptop.session.Note("plan.md"), laptop.session.Note("Later/plan.md"));
  laptop.session.engine->RescanLocalAndSync();
  laptop.session.engine->Flush();
  Expect(Holds(laptop.session.HubNote("Work/imported.md"), "imported\n"),
         "a rescan pushes a note another program created while the link ran");
  Expect(Holds(laptop.session.HubNote("Later/plan.md"), "plan\n") &&
             !std::filesystem::exists(laptop.session.HubNote("plan.md")) && !laptop.Exists("plan.md"),
         "and moves a note another program moved, instead of restoring the old path beside the new one");
}

void TestAReminderWrittenAfterTheWalkTravelsOnlyOnceAnnounced() {
  RemindedPlan both;
  constexpr std::string_view kLater = ".reminders/later.md";
  both.laptop.Write("later.md", "later\n");
  both.laptop.Saved("later.md", "later\n");
  both.laptop.Write(kLater, Reminder({.due = 5'000'000'000, .changed = 100}));
  both.laptop.Sync();
  Expect(!std::filesystem::exists(both.laptop.session.HubNote(kLater)),
         "a reminder file written behind the engine's back after its first sync stays on this machine");
  both.laptop.Saved(kLater, Reminder({.due = 5'000'000'000, .changed = 100}));
  both.laptop.Sync();
  Expect(HoldsReminder(both.laptop.session.HubNote(kLater), 100),
         "announced as a local write, it reaches the hub: what the start-up conversion now does");
}

void TestARemovalBeatsARingOnTheOtherMachine() {
  RemindedPlan both;
  both.laptop.Deleted(kPlanReminder);
  both.desk.Write(kPlanReminder, Reminder({.due = 0, .unseen = true, .changed = 5'000'000'000}));
  both.desk.Sync();
  both.laptop.Sync();
  Expect(!both.desk.Exists(kPlanReminder) && !both.laptop.Exists(kPlanReminder) &&
             !std::filesystem::exists(both.laptop.session.HubNote(kPlanReminder)),
         "a reminder seen or removed on the laptop stays gone though the desk rang it before it synced");
  Expect(both.TrashIsEmpty(), "a reminder file removed by sync does not go to the desktop trash");
}

void TestAChangeBeatsARemovalThatCameFirst() {
  RemindedPlan both;
  both.laptop.Deleted(kPlanReminder);
  both.desk.Write(kPlanReminder, Reminder({.due = 5'000'000'900, .changed = 400}));
  both.desk.Sync();
  both.laptop.Sync();
  Expect(HoldsReminder(both.desk.session.Note(kPlanReminder), 400) &&
             HoldsReminder(both.laptop.session.Note(kPlanReminder), 400),
         "a reminder set again on the desk is kept, as a note changed on one side and deleted on the other is");
}

void TestTwoMachinesThatRingWriteTheSameBytes() {
  RemindedPlan both;
  const std::string rung = Reminder({.due = 0, .unseen = true, .changed = 5'000'000'000});
  both.laptop.Saved(kPlanReminder, rung);
  both.desk.Saved(kPlanReminder, rung);
  both.laptop.Sync();
  both.desk.Sync();
  const auto status = both.desk.Status();
  Expect(both.desk.Has(kPlanReminder, rung) && both.laptop.Has(kPlanReminder, rung) && status.conflicts == 0 &&
             both.desk.kept_twice.empty(),
         "a ring on both machines is the same file, so there is nothing to settle");
  both.laptop.Deleted(kPlanReminder);
  both.desk.Sync();
  Expect(!both.desk.Exists(kPlanReminder) && both.TrashIsEmpty(),
         "seen on the laptop, the desk's reminder goes, and not to the desktop trash");
}

void TestTheFirstLinkOnlyAdds() {
  Machine laptop("laptop");
  laptop.Write("General/ideas.md", "ideas\n");
  laptop.Write("General/todo.md", "laptop todo\n");
  Machine desk("desk", laptop);
  desk.Write("General/todo.md", "desk todo\n");
  desk.Write("Work/plan.md", "plan\n");
  laptop.Link();
  desk.Link();
  laptop.Sync();
  const std::vector<std::filesystem::path> desk_copies = ConflictCopies(desk.session.Note("General"), "desk");
  Expect(desk_copies.size() == 1 && ReadFile(desk_copies.front()) == "desk todo\n",
         "the machine linking second keeps its own todo as one conflict copy: " + std::to_string(desk_copies.size()));
  for (const Machine* machine : {&laptop, &desk}) {
    Expect(machine->Has("General/ideas.md", "ideas\n") && machine->Has("Work/plan.md", "plan\n") &&
               machine->Has("General/todo.md", "laptop todo\n") &&
               ConflictCopies(machine->session.Note("General"), "desk").size() == 1,
           machine->name + " ends with ideas, plan, the hub's todo and the one conflict copy");
  }
  Expect(desk.kept_twice.size() == 1 && desk.kept_twice.front().first == "General/todo.md",
         "the conflict copy is announced once");
  Expect(laptop.Status().conflicts == 0 && desk.Status().conflicts == 0, "and nothing is left parked");
}

void TestARelinkOverNotesTheHubHoldsWritesNothingToIt() {
  constexpr int kNotes = 40;
  Machine laptop("laptop");
  for (int i = 0; i < kNotes; ++i) {
    laptop.Write("Bulk/n" + std::to_string(i) + ".md", "note " + std::to_string(i) + "\n");
  }
  laptop.Link();
  laptop.session.Disconnect();
  std::filesystem::remove_all(laptop.session.Note(".sync"));
  const CounterDelta writes_counted(util::PerfCounterId::RemoteFileWrites);
  laptop.Link();
  const remote::MirrorSyncEngine::Status status = laptop.Status();
  Expect(writes_counted() == 0,
         "notes already on the hub with the same text are recorded, not pushed again: " +
             std::to_string(writes_counted()) + " writes for " + std::to_string(kNotes) + " notes");
  Expect(status.dirty == 0 && status.conflicts == 0 && ConflictCopies(laptop.session.Note("Bulk"), "laptop").empty(),
         "and nothing waits or conflicts");
  for (int i = 0; i < kNotes; ++i) {
    const std::string note = "Bulk/n" + std::to_string(i) + ".md";
    Expect(laptop.session.engine->StateOf(note) == remote::MirrorSyncEngine::ContentState::Current,
           note + " is current");
  }
}

void TestADamagedTableIsSetAsideAndRelinks() {
  Machine laptop("laptop");
  laptop.Write("plan.md", "plan\n");
  laptop.Link();
  laptop.session.Disconnect();
  WriteFile(laptop.session.Note(".sync/state"), "not a table");
  WriteFile(persistence::PersistedRecordWriter::BackupPathFor(laptop.session.Note(".sync/state")), "nor this");
  laptop.Link();
  const remote::MirrorSyncEngine::Status status = laptop.Status();
  Expect(!status.state_set_aside.empty() && std::filesystem::exists(std::filesystem::path(status.state_set_aside) / "state"),
         "the damaged table is kept under a dated name and reported: " + status.state_set_aside);
  Expect(status.error.empty() && status.synced_once(), "and the machine links again: " + status.error);
  Expect(laptop.Has("plan.md", "plan\n") && ConflictCopies(laptop.session.notes, "laptop").empty() &&
             status.conflicts == 0,
         "equal notes are agreed again with no copy");
}

void TestChangesToDifferentParagraphsMerge() {
  Machine laptop("laptop");
  laptop.Write("plan.md", "first\nmiddle\nlast\n");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  laptop.Write("plan.md", "FIRST\nmiddle\nlast\n");
  desk.Saved("plan.md", "first\nmiddle\nLAST\n");
  laptop.Sync();
  desk.Sync();
  Expect(laptop.Has("plan.md", "FIRST\nmiddle\nLAST\n") && desk.Has("plan.md", "FIRST\nmiddle\nLAST\n") &&
             Holds(laptop.session.HubNote("plan.md"), "FIRST\nmiddle\nLAST\n"),
         "both changes are in plan on both machines and on the hub");
  Expect(ConflictCopies(laptop.session.notes, "laptop").empty() && laptop.kept_twice.empty(), "with no conflict copy");
  const std::vector<notes::NoteVersion> laptop_kept = notes::ListVersions(laptop.session.notes, "plan.md");
  Expect(laptop_kept.size() == 1 && ReadFile(laptop_kept.front().file) == "FIRST\nmiddle\nlast\n",
         "the laptop keeps its text from before the merge: " + std::to_string(laptop_kept.size()));
  const std::vector<notes::NoteVersion> desk_kept = notes::ListVersions(desk.session.notes, "plan.md");
  Expect(desk_kept.size() == 1 && ReadFile(desk_kept.front().file) == "first\nmiddle\nLAST\n",
         "the desk keeps its text from before the pull: " + std::to_string(desk_kept.size()));
}

void ExpectDeskKeepsThePulledOverPlan(RemindedPlan& both, std::string_view after) {
  both.laptop.Write("plan.md", "changed\n");
  both.laptop.Sync();
  both.desk.Sync();
  Expect(both.desk.Has("plan.md", "changed\n"), "the desk pulls the change");
  const std::vector<notes::NoteVersion> kept = notes::ListVersions(both.desk.session.notes, "plan.md");
  Expect(kept.size() == 1 && ReadFile(kept.front().file) == "plan\n",
         "the text the pull replaced is kept " + std::string(after) + ": " + std::to_string(kept.size()));
}

void TestAPulledReminderDoesNotEndNoteHistory() {
  RemindedPlan both;
  both.laptop.Write(kPlanReminder, Reminder({.due = 5'000'000'600, .changed = 200}));
  both.laptop.Sync();
  both.desk.Sync();
  both.desk.session.engine->PersistNow().get();
  Expect(HoldsReminder(both.desk.session.Note(kPlanReminder), 200), "the desk pulls the reminder");
  ExpectDeskKeepsThePulledOverPlan(both, "after the engine saved what it replaced");
}

void TestTheEnginesOldHistoryFileMakesRoomForNoteHistory() {
  RemindedPlan both;
  both.desk.session.engine.reset();
  std::filesystem::remove_all(notes::HistoryRoot(both.desk.session.notes));
  WriteFile(notes::HistoryRoot(both.desk.session.notes), "");
  both.desk.Link();
  ExpectDeskKeepsThePulledOverPlan(both, "where a file of the engine had the folder's name");
}

std::filesystem::path WhereHistoryOf(const Machine& machine, std::string_view note) {
  return notes::HistoryRoot(machine.session.notes) / std::filesystem::path(note);
}

void TestAPullThatCannotKeepAVersionLeavesTheNote() {
  Machine laptop("laptop");
  laptop.Write("plan.md", "plan\n");
  laptop.Write("other.md", "other\n");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  WriteFile(WhereHistoryOf(desk, "plan.md"), "a file where the versions of plan should be");
  laptop.Saved("plan.md", "plan, edited on laptop\n");
  laptop.Saved("other.md", "other, edited on laptop\n");
  desk.Sync();
  Expect(desk.Has("plan.md", "plan\n"), "the note is not replaced while its text cannot be kept: " + desk.Text("plan.md"));
  Expect(desk.Has("other.md", "other, edited on laptop\n"), "another note is updated");
  const std::string told = desk.Status().unkept_version_error;
  Expect(desk.Status().unkept_versions == 1 && told.starts_with("plan.md: "), "and the failure names the note: " + told);
  desk.Sync();
  Expect(desk.Has("plan.md", "plan\n") && desk.Status().unkept_versions == 1 && desk.Status().unkept_version_error == told,
         "the next sync tries again and tells the same once");
  std::filesystem::remove(WhereHistoryOf(desk, "plan.md"));
  desk.Sync();
  const std::vector<notes::NoteVersion> kept = notes::ListVersions(desk.session.notes, "plan.md");
  Expect(desk.Has("plan.md", "plan, edited on laptop\n") && kept.size() == 1 && ReadFile(kept.front().file) == "plan\n",
         "once Note History can be written the note is updated and its old text kept");
  Expect(desk.Status().unkept_versions == 0 && desk.Status().conflicts == 0, "and nothing is left to tell");
}

void TestAMergeThatCannotKeepAVersionKeepsBoth() {
  Machine laptop("laptop");
  laptop.Write("plan.md", "first\nmiddle\nlast\n");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  WriteFile(WhereHistoryOf(laptop, "plan.md"), "a file where the versions of plan should be");
  laptop.Write("plan.md", "FIRST\nmiddle\nlast\n");
  desk.Saved("plan.md", "first\nmiddle\nLAST\n");
  laptop.Sync();
  Expect(laptop.Has("plan.md", "first\nmiddle\nLAST\n"), "plan holds the hub's text, not a merge: " + laptop.Text("plan.md"));
  Expect(laptop.kept_twice.size() == 1 && ConflictCopies(laptop.session.notes, "laptop").size() == 1 &&
             laptop.Has(laptop.kept_twice.front().second, "FIRST\nmiddle\nlast\n"),
         "and one copy holds the laptop's text: " + std::to_string(laptop.kept_twice.size()));
  Expect(laptop.Status().unkept_versions == 0 && laptop.Status().conflicts == 0, "so nothing waits and nothing is told");
}

void TestAMergeAfterAMergeStartsFromTheMergedText() {
  Machine laptop("laptop");
  laptop.Write("plan.md", "first\nmiddle\nlast\n");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  for (const auto& [top, bottom] : {std::pair{"FIRST", "LAST"}, std::pair{"ONE", "END"}}) {
    const std::string agreed = laptop.Text("plan.md");
    laptop.Write("plan.md", std::string(top) + "\n" + agreed);
    desk.Saved("plan.md", agreed + bottom + "\n");
    laptop.Sync();
    desk.Sync();
  }
  const std::string both = "ONE\nFIRST\nfirst\nmiddle\nlast\nLAST\nEND\n";
  Expect(laptop.Has("plan.md", both) && desk.Has("plan.md", both),
         "the second merge keeps every line too: " + laptop.Text("plan.md"));
  Expect(ConflictCopies(laptop.session.notes, "laptop").empty() && laptop.kept_twice.empty(), "with no conflict copy");
}

void TestTheQuickNoteAppendedOnTwoMachines() {
  Machine laptop("laptop");
  laptop.Write("notes.md", "one\n");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  desk.Saved("notes.md", "one\nfrom desk\n");
  laptop.Saved("notes.md", "one\nfrom laptop\n");
  desk.Sync();
  Expect(laptop.Has("notes.md", "one\nfrom desk\nfrom laptop\n") && desk.Has("notes.md", "one\nfrom desk\nfrom laptop\n"),
         "notes ends with both lines on both machines, the hub's first");
}

void TestTheSameLineChangedTwiceKeepsBoth() {
  Machine desk("desk");
  desk.Write("plan.md", "plan\nrest\n");
  desk.Link();
  Machine laptop("laptop", desk);
  laptop.Link();
  laptop.Write("plan.md", "laptop plan\nrest\n");
  desk.Saved("plan.md", "desk plan\nrest\n");
  laptop.Sync();
  desk.Sync();
  const std::string copy =
      notes::ConflictCopyName("plan.md", "laptop", std::chrono::year_month_day{std::chrono::floor<std::chrono::days>(
                                                       std::chrono::system_clock::now())},
                              1);
  for (const Machine* machine : {&laptop, &desk}) {
    Expect(machine->Has("plan.md", "desk plan\nrest\n") && ConflictCopies(machine->session.notes, "laptop").size() == 1,
           machine->name + ": plan holds desk's text and one copy holds laptop's");
  }
  Expect(laptop.kept_twice.size() == 1 && laptop.Has(laptop.kept_twice.front().second, "laptop plan\nrest\n"),
         "the copy is laptop's text, named like " + copy);
  Expect(laptop.Status().conflicts == 0, "and nothing waits for an answer");
}

void TestAnAttachmentChangedOnBothSides() {
  const std::string first("\x89PNG\r\n\x1a\nfirst\xff", 15);
  Machine desk("desk");
  desk.Write("attachments/diagram.png", first);
  desk.Link();
  Machine laptop("laptop", desk);
  laptop.Link();
  laptop.Write("attachments/diagram.png", first + "laptop");
  desk.Saved("attachments/diagram.png", first + "desk");
  laptop.Sync();
  const std::vector<std::filesystem::path> copies = ConflictCopies(laptop.session.Note("attachments"), "laptop");
  Expect(laptop.Has("attachments/diagram.png", first + "desk") && copies.size() == 1 &&
             copies.front().extension() == ".png" && ReadFile(copies.front()) == first + "laptop",
         "the second to connect keeps the hub's image and its own as a conflict copy");
}

void TestDeletedHereEditedThere() {
  Machine laptop("laptop");
  laptop.Write("plan.md", "plan\n");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  desk.Saved("plan.md", "plan, edited on desk\n");
  laptop.Deleted("plan.md");
  laptop.Sync();
  Expect(laptop.Has("plan.md", "plan, edited on desk\n") && Holds(laptop.session.HubNote("plan.md"), "plan, edited on desk\n"),
         "the delete is dropped and the edit is pulled");
  Expect(laptop.Status().conflicts == 0, "with nothing parked");
}

void TestEditedHereDeletedThere() {
  DesktopTrash trash;
  Machine laptop("laptop");
  laptop.Write("plan.md", "plan\n");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  desk.Deleted("plan.md");
  laptop.Saved("plan.md", "plan, edited on laptop\n");
  desk.Sync();
  Expect(laptop.Has("plan.md", "plan, edited on laptop\n") && desk.Has("plan.md", "plan, edited on laptop\n") &&
             Holds(laptop.session.HubNote("plan.md"), "plan, edited on laptop\n"),
         "the edit is kept on every machine and on the hub");
}

struct UserChanges {
  explicit UserChanges(Machine& on) : machine(on) {}

  Machine& machine;
  remote::MirrorWriteGate gate{*machine.session.store, *machine.session.engine};

  void Report(const notes::SyncedChanges& done) {
    gate.NotifyApplied(done.ops);
    for (const std::filesystem::path& written : done.written) {
      const std::optional<std::string> relative = gate.HostRelative(written);
      Expect(relative.has_value(), "a restored file is inside the notes: " + written.string());
      machine.session.engine->NotifyLocalWrite(relative.value_or(std::string()));
    }
    machine.session.engine->Flush();
  }

  [[nodiscard]] notes::TrashedNote TrashNote(std::string_view relative, std::vector<std::string> attachments) {
    notes::TrashedNote trashed =
        notes::TrashNoteWithAttachments(machine.session.Note(relative), attachments, std::bind_front(notes::TrashNote, platform::SystemTrashFolder()));
    Expect(trashed.result.ok && trashed.kept_attachments.empty(), "the note goes to the trash");
    Report({.ops = trashed.ops, .written = {}});
    return trashed;
  }

  void Restore(std::span<const platform::TrashedPath> moved) {
    const notes::RestoredFromTrash restored = notes::RestoreTrashed(moved);
    Expect(restored.ok(), "the delete is undone: " + restored.refusal);
    Report(restored.changes);
  }
};

enum class UndoneWhen { BeforeTheDeleteReachedTheHub, AfterTheOtherMachinePulledTheDelete };

void ExpectAnUndoneDeleteComesBackAsTheNote(UndoneWhen when) {
  DesktopTrash trash;
  Machine laptop("laptop");
  laptop.Write("plan.md", "plan ![[sketch.png]]\n");
  laptop.Write("attachments/sketch.png", "png bytes");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  Expect(desk.Has("plan.md", "plan ![[sketch.png]]\n") && desk.Has("attachments/sketch.png", "png bytes"),
         "both machines hold the note and its attachment");

  UserChanges user(laptop);
  const notes::TrashedNote trashed = user.TrashNote("plan.md", {"sketch.png"});
  if (when == UndoneWhen::AfterTheOtherMachinePulledTheDelete) {
    laptop.Sync();
    desk.Sync();
    Expect(!std::filesystem::exists(laptop.session.HubNote("plan.md")) && !desk.Exists("plan.md") &&
               !desk.Exists("attachments/sketch.png"),
           "the delete reached the hub and the other machine");
  }
  user.Restore(trashed.moved);
  laptop.Sync();
  desk.Sync();
  laptop.Sync();
  for (const Machine* machine : {&laptop, &desk}) {
    Expect(machine->Has("plan.md", "plan ![[sketch.png]]\n") && machine->Has("attachments/sketch.png", "png bytes"),
           "the note and its attachment are back on the " + machine->name);
    Expect(ConflictCopies(machine->session.notes, "laptop").empty() &&
               ConflictCopies(machine->session.notes, "desk").empty() && machine->kept_twice.empty() &&
               machine->Status().conflicts == 0 && machine->Status().dirty == 0,
           "as the note itself, with no conflict copy and nothing left to send on the " + machine->name);
  }
  Expect(Holds(laptop.session.HubNote("plan.md"), "plan ![[sketch.png]]\n") &&
             Holds(laptop.session.HubNote("attachments/sketch.png"), "png bytes"),
         "and on the hub");
}

void TestADeleteUndoneBeforeItSyncedLeavesTheNote() {
  ExpectAnUndoneDeleteComesBackAsTheNote(UndoneWhen::BeforeTheDeleteReachedTheHub);
}

void TestADeleteUndoneAfterItSyncedBringsTheNoteBackEverywhere() {
  ExpectAnUndoneDeleteComesBackAsTheNote(UndoneWhen::AfterTheOtherMachinePulledTheDelete);
}

void TestAFolderDeleteUndoneAfterItSyncedBringsItsNotesBack() {
  DesktopTrash trash;
  Machine laptop("laptop");
  laptop.Write("Work/plan.md", "plan\n");
  laptop.Write("Work/Old/ideas.md", "ideas\n");
  laptop.Write("Work/attachments/sketch.png", "png bytes");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  Expect(desk.Has("Work/Old/ideas.md", "ideas\n"), "both machines hold the folder");

  UserChanges user(laptop);
  const std::filesystem::path work = laptop.session.Note("Work");
  const platform::TrashOperationResult result = platform::MovePathToTrashFolder(platform::SystemTrashFolder(), work, work);
  Expect(result.ok, "the folder goes to the trash");
  using TreeOp = project::FileWriteGate::TreeOp;
  user.Report({.ops = {TreeOp{.kind = TreeOp::Kind::Trash, .path = work}}, .written = {}});
  laptop.Sync();
  desk.Sync();
  Expect(!desk.Exists("Work/plan.md") && !std::filesystem::exists(laptop.session.HubNote("Work/plan.md")),
         "the delete reached the hub and the other machine");

  const std::vector<platform::TrashedPath> moved = {notes::MovedToTrash(work, result)};
  user.Restore(moved);
  laptop.Sync();
  desk.Sync();
  for (const Machine* machine : {&laptop, &desk}) {
    Expect(machine->Has("Work/plan.md", "plan\n") && machine->Has("Work/Old/ideas.md", "ideas\n") &&
               machine->Has("Work/attachments/sketch.png", "png bytes"),
           "the folder is back with everything in it on the " + machine->name);
    Expect(ConflictCopies(machine->session.notes / "Work", "laptop").empty() &&
               ConflictCopies(machine->session.notes / "Work", "desk").empty() && machine->Status().conflicts == 0 &&
               machine->Status().dirty == 0,
           "with no conflict copy on the " + machine->name);
  }
}

void TestAPulledDeleteGoesToTheTrash() {
  DesktopTrash trash;
  Machine laptop("laptop");
  laptop.Write("Work/plan.md", "plan\n");
  laptop.Write("Work/keep.md", "keep\n");
  laptop.Write("a.md", "a\n");
  laptop.Write("b.md", "b\n");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  std::vector<std::string> removed;
  desk.session.Disconnect();
  desk.Link();
  std::filesystem::remove(laptop.session.HubNote("Work/plan.md"));
  desk.Sync();
  Expect(!desk.Exists("Work/plan.md") && Holds(trash.files / "plan.md", "plan\n"),
         "on desk plan.md is in the desktop trash");
  const std::string info = std::filesystem::exists(trash.info / "plan.md.trashinfo")
                               ? ReadFile(trash.info / "plan.md.trashinfo")
                               : std::string();
  Expect(info.find("Path=" + desk.session.Note("Work/plan.md").generic_string()) != std::string::npos,
         "and the trash remembers where it came from: " + info);
  Expect(desk.Has("Work/keep.md", "keep\n") && desk.Status().held_deletes == 0, "the rest stays, nothing is held");
}

void TestWithNoTrashAPulledDeleteStays() {
  TemporaryDirectory blocked;
  WriteFile(blocked.path() / "data", "a file where the data folder should be");
  const ScopedEnvVar data_home("XDG_DATA_HOME", (blocked.path() / "data").string());
  Machine laptop("laptop");
  laptop.Write("plan.md", "plan\n");
  laptop.Write("a.md", "a\n");
  laptop.Write("b.md", "b\n");
  laptop.Write("c.md", "c\n");
  laptop.Link();
  std::filesystem::remove(laptop.session.HubNote("plan.md"));
  laptop.Sync();
  Expect(laptop.Has("plan.md", "plan\n"), "the note stays when the trash is unavailable");
  Expect(laptop.Status().trash_error.find("plan.md") != std::string::npos,
         "and the failure is reported: " + laptop.Status().trash_error);
  const std::string first = laptop.Status().trash_error;
  laptop.Sync();
  Expect(laptop.Status().trash_failures == 1 && laptop.Status().trash_error == first,
         "the same note failing again is one failure in the same words: " + laptop.Status().trash_error);
  std::filesystem::remove(laptop.session.HubNote("a.md"));
  laptop.Sync();
  Expect(laptop.Status().trash_failures == 2, "a second note is a second failure");
  WriteFile(laptop.session.HubNote("a.md"), "a\n");
  laptop.Sync();
  Expect(laptop.Status().trash_failures == 1, "a note the hub holds again has not failed to go");
}

void TestAMassDeleteIsHeldAtTwentyNotes(bool keep) {
  DesktopTrash trash;
  Machine laptop("laptop");
  for (int i = 0; i < 40; ++i) {
    laptop.Write("n" + std::to_string(i) + ".md", "note " + std::to_string(i) + "\n");
  }
  laptop.Link();
  for (int i = 0; i < 20; ++i) {
    std::filesystem::remove(laptop.session.HubNote("n" + std::to_string(i) + ".md"));
  }
  laptop.Write("n39.md", "note 39, edited\n");
  laptop.Sync();
  Expect(laptop.Status().held_deletes == 20 && laptop.Has("n0.md", "note 0\n") && laptop.Has("n19.md", "note 19\n"),
         "removing 20 of 40 notes on the hub is held: " + std::to_string(laptop.Status().held_deletes));
  Expect(Holds(laptop.session.HubNote("n39.md"), "note 39, edited\n"), "and everything else syncs");
  if (keep) {
    laptop.session.engine->KeepHeldDeletes();
    laptop.session.engine->Flush();
    bool all_back = true;
    for (int i = 0; i < 20; ++i) {
      all_back = all_back && Holds(laptop.session.HubNote("n" + std::to_string(i) + ".md"),
                                   "note " + std::to_string(i) + "\n");
    }
    Expect(all_back && laptop.Has("n0.md", "note 0\n"), "Keep Them puts the 20 back on the hub");
    laptop.Sync();
    Expect(laptop.Status().held_deletes == 0 && laptop.Status().conflicts == 0, "and the next sync holds nothing");
  } else {
    laptop.session.engine->ApproveHeldDeletes();
    laptop.session.engine->Flush();
    Expect(!laptop.Exists("n0.md") && Holds(trash.files / "n0.md", "note 0\n") && laptop.Has("n20.md", "note 20\n"),
           "Delete Them moves the 20 to the trash");
  }
}

void TestRemovalsInQuickSuccessionAreHeldTogether() {
  DesktopTrash trash;
  Machine laptop("laptop");
  for (int i = 0; i < 40; ++i) {
    laptop.Write("n" + std::to_string(i) + ".md", "note " + std::to_string(i) + "\n");
  }
  laptop.Link();
  for (int i = 0; i < 15; ++i) {
    std::filesystem::remove(laptop.session.HubNote("n" + std::to_string(i) + ".md"));
  }
  laptop.Sync();
  Expect(!laptop.Exists("n0.md") && Holds(trash.files / "n0.md", "note 0\n") && laptop.Status().held_deletes == 0,
         "15 removals are under the line and go to the trash");
  for (int i = 15; i < 25; ++i) {
    std::filesystem::remove(laptop.session.HubNote("n" + std::to_string(i) + ".md"));
  }
  laptop.Sync();
  Expect(laptop.Status().held_deletes == 25 && laptop.Has("n0.md", "note 0\n") && laptop.Has("n24.md", "note 24\n"),
         "ten more within seconds trip the hold for all 25: " + std::to_string(laptop.Status().held_deletes));
  Expect(!std::filesystem::exists(trash.files / "n0.md") && !std::filesystem::exists(trash.info / "n0.md.trashinfo"),
         "and the first 15 are taken back out of the trash");
}

void TestRemovalsMoreThanTenSecondsApartAreCountedApart() {
  DesktopTrash trash;
  Machine laptop("laptop");
  for (int i = 0; i < 40; ++i) {
    laptop.Write("n" + std::to_string(i) + ".md", "note " + std::to_string(i) + "\n");
  }
  laptop.Link();
  for (int i = 0; i < 5; ++i) {
    std::filesystem::remove(laptop.session.HubNote("n" + std::to_string(i) + ".md"));
  }
  laptop.Sync();
  Expect(!laptop.Exists("n0.md") && Holds(trash.files / "n0.md", "note 0\n") && laptop.Status().held_deletes == 0,
         "5 removals are under the line and go to the trash");
  laptop.session.hold_clock.Advance(remote::HeldDeletes::kSameCheckout + std::chrono::seconds(1));
  for (int i = 5; i < 30; ++i) {
    std::filesystem::remove(laptop.session.HubNote("n" + std::to_string(i) + ".md"));
  }
  laptop.Sync();
  Expect(laptop.Status().held_deletes == 25 && laptop.Has("n5.md", "note 5\n") && laptop.Has("n29.md", "note 29\n"),
         "25 more, later than ten seconds, are held alone: " + std::to_string(laptop.Status().held_deletes));
  Expect(!laptop.Exists("n0.md") && Holds(trash.files / "n0.md", "note 0\n"),
         "and the first 5 stay in the trash");
}

void TestNineteenRemovalsAreNotHeld() {
  DesktopTrash trash;
  Machine laptop("laptop");
  for (int i = 0; i < 40; ++i) {
    laptop.Write("n" + std::to_string(i) + ".md", "note\n");
  }
  laptop.Link();
  for (int i = 0; i < 19; ++i) {
    std::filesystem::remove(laptop.session.HubNote("n" + std::to_string(i) + ".md"));
  }
  laptop.Sync();
  Expect(laptop.Status().held_deletes == 0 && !laptop.Exists("n0.md") && laptop.Exists("n19.md"),
         "19 removals are under the line and are applied");
}

void TestAHubListingItsSyncFolderIsRefused() {
  NotesHubSession session;
  WriteFile(session.HubNote(".sync/state"), "the hub's own sync state");
  WriteFile(session.HubNote("plan.md"), "plan\n");
  session.served_as_project = session.hub;
  session.Link(notes::NotesSyncOptions("laptop", session.notes, platform::SystemTrashFolder()));
  Expect(Holds(session.Note("plan.md"), "plan\n"), "the hub's notes arrive");
  Expect(ReadFile(session.Note(".sync/state")) != "the hub's own sync state",
         "nothing the hub lists under .sync is written here");
  const remote::MirrorSyncEngine::Status status = session.engine->status();
  Expect(status.refused_host_paths >= 1 && status.first_refused_host_path == ".sync/state",
         "and the refusal is reported: " + status.first_refused_host_path);
}

void TestANoteRemovedOutsideComesBack() {
  Machine laptop("laptop");
  laptop.Write("General/todo.md", "todo\n");
  laptop.Write("Work/plan.md", "plan\n");
  laptop.Link();
  std::filesystem::remove(laptop.session.Note("General/todo.md"));
  std::filesystem::remove_all(laptop.session.Note("Work"));
  laptop.Sync();
  Expect(laptop.Has("General/todo.md", "todo\n") && laptop.Has("Work/plan.md", "plan\n"),
         "a note and a folder removed by another program come back at the next sync");
  laptop.session.Disconnect();
  std::filesystem::remove(laptop.session.Note("General/todo.md"));
  laptop.Link();
  Expect(laptop.Has("General/todo.md", "todo\n") && Holds(laptop.session.HubNote("General/todo.md"), "todo\n"),
         "and after a restart, and the hub never lost them");
}

void TestARenameMadeWhileClosedIsARename() {
  Machine laptop("laptop");
  laptop.Write("Work/plan.md", "plan\n");
  laptop.Link();
  laptop.session.Disconnect();
  std::filesystem::rename(laptop.session.Note("Work/plan.md"), laptop.session.Note("Work/roadmap.md"));
  laptop.Link();
  Expect(Holds(laptop.session.HubNote("Work/roadmap.md"), "plan\n") &&
             !std::filesystem::exists(laptop.session.HubNote("Work/plan.md")),
         "the hub holds roadmap and no plan");
  Expect(!laptop.Exists("Work/plan.md"), "and plan was not pulled again");
}

void TestRenamedHereEditedThere() {
  DesktopTrash trash;
  Machine laptop("laptop");
  laptop.Write("plan.md", "plan\n");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  desk.Saved("plan.md", "plan, edited on desk\n");
  std::filesystem::rename(laptop.session.Note("plan.md"), laptop.session.Note("roadmap.md"));
  laptop.session.engine->NotifyLocalTreeOps(
      {LocalTreeOp{.kind = LocalTreeOp::Kind::Rename, .path = "plan.md", .new_path = "roadmap.md"}});
  laptop.session.engine->Flush();
  laptop.Sync();
  desk.Sync();
  for (const Machine* machine : {&laptop, &desk}) {
    Expect(machine->Has("roadmap.md", "plan, edited on desk\n") && !machine->Exists("plan.md"),
           machine->name + " holds roadmap with desk's text and no plan");
  }
  Expect(!std::filesystem::exists(laptop.session.HubNote("plan.md")) && laptop.Status().conflicts == 0 &&
             ConflictCopies(laptop.session.notes, "laptop").empty(),
         "the hub holds no plan and nothing is parked or copied");
  Expect(!std::filesystem::exists(trash.files / "plan.md"), "the rename did not go through the trash");
}

void TestAFolderRenamedWhileANoteInItWasEdited() {
  DesktopTrash trash;
  Machine laptop("laptop");
  laptop.Write("Work/todo.md", "todo\n");
  laptop.Write("Work/other.md", "other\n");
  laptop.Link();
  Machine desk("desk", laptop);
  desk.Link();
  desk.Write("Work/todo.md", "todo, edited on desk\n");
  std::filesystem::rename(laptop.session.Note("Work"), laptop.session.Note("Job"));
  laptop.session.engine->NotifyLocalTreeOps(
      {LocalTreeOp{.kind = LocalTreeOp::Kind::Rename, .path = "Work", .new_path = "Job"}});
  laptop.session.engine->Flush();
  desk.Sync();
  laptop.Sync();
  for (const Machine* machine : {&laptop, &desk}) {
    Expect(machine->Has("Job/todo.md", "todo, edited on desk\n") && machine->Has("Job/other.md", "other\n") &&
               !machine->Exists("Work"),
           machine->name + " holds Job/todo with desk's text and no Work folder");
  }
  Expect(!std::filesystem::exists(laptop.session.HubNote("Work")) && desk.Status().held_deletes == 0 &&
             !std::filesystem::exists(trash.files / "todo.md"),
         "the hub holds no Work, nothing was held or trashed");
}

void TestAnUnpushedEditFollowsARenameOnTheHub() {
  Machine laptop("laptop");
  laptop.Write("Work/todo.md", "todo\n");
  laptop.Link();
  laptop.session.Disconnect();
  laptop.Write("Work/todo.md", "todo, edited offline\n");
  std::filesystem::rename(laptop.session.HubNote("Work"), laptop.session.HubNote("Job"));
  laptop.session.Connect(notes::NotesSyncOptions("laptop", laptop.session.notes, platform::SystemTrashFolder()));
  laptop.session.engine->LoadStore();
  laptop.session.engine->NotifyLocalWrite("Work/todo.md");
  laptop.session.engine->Flush();
  Expect(Holds(laptop.session.HubNote("Job/todo.md"), "todo, edited offline\n") &&
             !std::filesystem::exists(laptop.session.HubNote("Work")),
         "a push refused because the hub renamed the note follows the rename before any sync");
  laptop.Sync();
  Expect(Holds(laptop.session.HubNote("Job/todo.md"), "todo, edited offline\n") &&
             !std::filesystem::exists(laptop.session.HubNote("Work")),
         "the edit waiting to be pushed lands under the hub's new name, and Work does not come back");
  Expect(laptop.Has("Job/todo.md", "todo, edited offline\n") && !laptop.Exists("Work") &&
             laptop.Status().conflicts == 0,
         "and the machine follows the rename");
}

void TestARenameOnTheHubIsNoMassDelete() {
  DesktopTrash trash;
  Machine laptop("laptop");
  for (int i = 0; i < 30; ++i) {
    laptop.Write("Work/n" + std::to_string(i) + ".md", "note " + std::to_string(i) + "\n");
  }
  laptop.Link();
  std::filesystem::rename(laptop.session.HubNote("Work"), laptop.session.HubNote("Archive"));
  laptop.Sync();
  Expect(laptop.Status().held_deletes == 0 && laptop.Has("Archive/n0.md", "note 0\n") &&
             laptop.Has("Archive/n29.md", "note 29\n") && !laptop.Exists("Work"),
         "a folder of 30 notes renamed by a program on the hub is followed as a rename: " +
             std::to_string(laptop.Status().held_deletes));
  Expect(!std::filesystem::exists(trash.files), "and nothing went to the trash");
}

void TestChangesMadeOutsideArePickedUp() {
  Machine laptop("laptop");
  laptop.Write("General/todo.md", "todo\n");
  laptop.Link();
  laptop.Write("General/todo.md", "todo, written by another program\n");
  laptop.Sync();
  Expect(Holds(laptop.session.HubNote("General/todo.md"), "todo, written by another program\n"),
         "an edit by another program is pushed by the next sync");
  laptop.session.Disconnect();
  laptop.Write("Work/import.md", "imported\n");
  laptop.Write("General/todo.md", "todo, edited while closed\n");
  laptop.Link();
  Expect(Holds(laptop.session.HubNote("Work/import.md"), "imported\n") &&
             Holds(laptop.session.HubNote("General/todo.md"), "todo, edited while closed\n"),
         "and notes written while microide was closed reach the hub at the first sync");
}

}

void RegisterNotesSyncTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesSync/TheFirstLinkOnlyAdds", TestTheFirstLinkOnlyAdds);
  AddTest(tests, "NotesSync/AReminderChangedOnBothMachinesEndsAsTheLaterChange",
          TestAReminderChangedOnBothMachinesEndsAsTheLaterChange);
  AddTest(tests, "NotesSync/ARingOfAStaleScheduleDoesNotBeatTheUsersMove", TestARingOfAStaleScheduleDoesNotBeatTheUsersMove);
  AddTest(tests, "NotesSync/TwoNewFilesAtOnePathAreBothKeptAtARelink", TestTwoNewFilesAtOnePathAreBothKeptAtARelink);
  AddTest(tests, "NotesSync/ARescanAdoptsWhatAnotherProgramCreatedOrMoved", TestARescanAdoptsWhatAnotherProgramCreatedOrMoved);
  AddTest(tests, "NotesSync/AReminderWrittenAfterTheWalkTravelsOnlyOnceAnnounced",
          TestAReminderWrittenAfterTheWalkTravelsOnlyOnceAnnounced);
  AddTest(tests, "NotesSync/ARemovalBeatsARingOnTheOtherMachine", TestARemovalBeatsARingOnTheOtherMachine);
  AddTest(tests, "NotesSync/AChangeBeatsARemovalThatCameFirst", TestAChangeBeatsARemovalThatCameFirst);
  AddTest(tests, "NotesSync/TwoMachinesThatRingWriteTheSameBytes", TestTwoMachinesThatRingWriteTheSameBytes);
  AddTest(tests, "NotesSync/ARelinkOverNotesTheHubHoldsWritesNothingToIt", TestARelinkOverNotesTheHubHoldsWritesNothingToIt);
  AddTest(tests, "NotesSync/ADamagedTableIsSetAsideAndRelinks", TestADamagedTableIsSetAsideAndRelinks);
  AddTest(tests, "NotesSync/ChangesToDifferentParagraphsMerge", TestChangesToDifferentParagraphsMerge);
  AddTest(tests, "NotesSync/APulledReminderDoesNotEndNoteHistory", TestAPulledReminderDoesNotEndNoteHistory);
  AddTest(tests, "NotesSync/TheEnginesOldHistoryFileMakesRoomForNoteHistory",
          TestTheEnginesOldHistoryFileMakesRoomForNoteHistory);
  AddTest(tests, "NotesSync/AMergeAfterAMergeStartsFromTheMergedText", TestAMergeAfterAMergeStartsFromTheMergedText);
  AddTest(tests, "NotesSync/TheQuickNoteAppendedOnTwoMachines", TestTheQuickNoteAppendedOnTwoMachines);
  AddTest(tests, "NotesSync/TheSameLineChangedTwiceKeepsBoth", TestTheSameLineChangedTwiceKeepsBoth);
  AddTest(tests, "NotesSync/AnAttachmentChangedOnBothSides", TestAnAttachmentChangedOnBothSides);
  AddTest(tests, "NotesSync/DeletedHereEditedThere", TestDeletedHereEditedThere);
  AddTest(tests, "NotesSync/EditedHereDeletedThere", TestEditedHereDeletedThere);
  AddTest(tests, "NotesSync/ADeleteUndoneBeforeItSyncedLeavesTheNote", TestADeleteUndoneBeforeItSyncedLeavesTheNote);
  AddTest(tests, "NotesSync/ADeleteUndoneAfterItSyncedBringsTheNoteBackEverywhere",
          TestADeleteUndoneAfterItSyncedBringsTheNoteBackEverywhere);
  AddTest(tests, "NotesSync/AFolderDeleteUndoneAfterItSyncedBringsItsNotesBack",
          TestAFolderDeleteUndoneAfterItSyncedBringsItsNotesBack);
  AddTest(tests, "NotesSync/APulledDeleteGoesToTheTrash", TestAPulledDeleteGoesToTheTrash);
  AddTest(tests, "NotesSync/WithNoTrashAPulledDeleteStays", TestWithNoTrashAPulledDeleteStays);
  AddTest(tests, "NotesSync/APullThatCannotKeepAVersionLeavesTheNote", TestAPullThatCannotKeepAVersionLeavesTheNote);
  AddTest(tests, "NotesSync/AMergeThatCannotKeepAVersionKeepsBoth", TestAMergeThatCannotKeepAVersionKeepsBoth);
  AddTest(tests, "NotesSync/AMassDeleteIsHeldAndKeepThemPutsThemBack", [] { TestAMassDeleteIsHeldAtTwentyNotes(true); });
  AddTest(tests, "NotesSync/AMassDeleteIsHeldAndDeleteThemTrashesThem", [] { TestAMassDeleteIsHeldAtTwentyNotes(false); });
  AddTest(tests, "NotesSync/NineteenRemovalsAreNotHeld", TestNineteenRemovalsAreNotHeld);
  AddTest(tests, "NotesSync/RemovalsInQuickSuccessionAreHeldTogether", TestRemovalsInQuickSuccessionAreHeldTogether);
  AddTest(tests, "NotesSync/RemovalsMoreThanTenSecondsApartAreCountedApart",
          TestRemovalsMoreThanTenSecondsApartAreCountedApart);
  AddTest(tests, "NotesSync/AHubListingItsSyncFolderIsRefused", TestAHubListingItsSyncFolderIsRefused);
  AddTest(tests, "NotesSync/ANoteRemovedOutsideComesBack", TestANoteRemovedOutsideComesBack);
  AddTest(tests, "NotesSync/ARenameMadeWhileClosedIsARename", TestARenameMadeWhileClosedIsARename);
  AddTest(tests, "NotesSync/ChangesMadeOutsideArePickedUp", TestChangesMadeOutsideArePickedUp);
  AddTest(tests, "NotesSync/RenamedHereEditedThere", TestRenamedHereEditedThere);
  AddTest(tests, "NotesSync/AFolderRenamedWhileANoteInItWasEdited", TestAFolderRenamedWhileANoteInItWasEdited);
  AddTest(tests, "NotesSync/ARenameOnTheHubIsNoMassDelete", TestARenameOnTheHubIsNoMassDelete);
  AddTest(tests, "NotesSync/AnUnpushedEditFollowsARenameOnTheHub", TestAnUnpushedEditFollowsARenameOnTheHub);
}

}
