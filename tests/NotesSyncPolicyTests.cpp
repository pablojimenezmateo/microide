#include "TestSupport.h"

#include "project/NoteHistory.h"
#include "project/NoteHistoryGate.h"
#include "project/NotesLibrary.h"
#include "project/NoteReminderFiles.h"
#include "project/NotesSyncPolicy.h"
#include "util/TextFileIO.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

namespace remote = project::remote;
namespace notes = project::notes;

using Settlement = remote::MirrorSyncEngine::Settlement;
using Sides = remote::MirrorSyncEngine::ConflictSides;

std::chrono::year_month_day December(unsigned day) {
  return std::chrono::year_month_day{std::chrono::year{2026}, std::chrono::December, std::chrono::day{day}};
}

void TestLinesAppendedToANoteWithoutAFinalNewlineLeaveNoBlankLine() {
  const auto merged = notes::MergeNoteTexts("a", "a\nfrom laptop\n", "a\nfrom desk\n");
  Expect(merged == std::optional<std::string>("a\nfrom desk\nfrom laptop\n"),
         "two appends to a note that ended without a newline: " + merged.value_or("overlap"));
  const auto first_lines = notes::MergeNoteTexts("", "from laptop", "from desk");
  Expect(first_lines == std::optional<std::string>("from desk\nfrom laptop"),
         "two first lines of an empty note are both kept: " + first_lines.value_or("overlap"));
}

void TestANoteWithWindowsLineEndingsMergesWithThem() {
  const auto merged =
      notes::MergeNoteTexts("one\r\ntwo\r\nthree\r\n", "ONE\r\ntwo\r\nthree\r\n", "one\r\ntwo\r\nTHREE\r\n");
  std::string shown;
  for (const char byte : merged.value_or("overlap")) {
    shown += byte == '\r' ? "\\r" : byte == '\n' ? "\\n" : std::string(1, byte);
  }
  Expect(merged == std::optional<std::string>("ONE\r\ntwo\r\nTHREE\r\n"),
         "a merged note keeps the line endings its sides share: " + shown);
}

void TestChangesToDifferentLinesAreBothKept() {
  const auto merged = notes::MergeNoteTexts("one\ntwo\nthree\nfour\n", "ONE\ntwo\nthree\nfour\n",
                                            "one\ntwo\nthree\nFOUR\n");
  Expect(merged == std::optional<std::string>("ONE\ntwo\nthree\nFOUR\n"),
         "a first line changed here and a last line changed on the hub are both kept: " + merged.value_or("overlap"));
}

void TestLinesAppendedOnBothSidesAreKeptHubFirst() {
  const auto merged = notes::MergeNoteTexts("a\nb\n", "a\nb\nfrom laptop\n", "a\nb\nfrom desk\n");
  Expect(merged == std::optional<std::string>("a\nb\nfrom desk\nfrom laptop\n"),
         "two appends at the same place keep both, the hub's first: " + merged.value_or("overlap"));
}

void TestTheSameLineChangedTwiceIsAnOverlap() {
  Expect(!notes::MergeNoteTexts("plan\nrest\n", "laptop plan\nrest\n", "desk plan\nrest\n").has_value(),
         "the same line changed differently on both sides is an overlap");
  Expect(!notes::MergeNoteTexts("a\nb\nc\n", "a\nc\n", "a\nB\nc\n").has_value(),
         "a line removed here and changed on the hub is an overlap");
  Expect(!notes::MergeNoteTexts("a\nb\nc\n", "a\nb\nx\nc\n", "a\nB\nc\n").has_value(),
         "an insertion next to a line the other side changed is an overlap");
}

void TestTheSameChangeOnBothSidesIsNoOverlap() {
  const auto merged = notes::MergeNoteTexts("a\nb\n", "a\nB\n", "a\nB\n");
  Expect(merged == std::optional<std::string>("a\nB\n"), "the same change made twice merges to itself");
}

void TestTextThatIsNotUtf8IsAnOverlap() {
  const std::string png("\x89PNG\r\n\x1a\n\xff\xfe", 10);
  Expect(!notes::MergeNoteTexts(png, png + "a", png + "b").has_value(), "bytes that are not text are an overlap");
}

void TestTheSettlementFollowsTheSides() {
  const auto kind = [](Sides sides) { return notes::SettleNoteConflict(sides).kind; };
  Expect(kind(Sides{.path = "plan.md", .base = "a\n", .local = std::nullopt, .host = "b\n"}) == Settlement::Kind::TakeHost,
         "deleted here, edited on the hub: the edit wins");
  Expect(kind(Sides{.path = "plan.md", .base = "a\n", .local = "b\n", .host = std::nullopt}) ==
             Settlement::Kind::KeepLocal,
         "edited here, deleted on the hub: the edit wins");
  Expect(kind(Sides{.path = "plan.md", .base = std::nullopt, .local = "a\n", .host = "b\n"}) ==
             Settlement::Kind::KeepBoth,
         "no common version: kept twice");
  Expect(kind(Sides{.path = "plan.md", .base = "a\n", .local = "x\n", .host = "y\n"}) == Settlement::Kind::KeepBoth,
         "an overlap: kept twice");
  const Settlement merged = notes::SettleNoteConflict(
      Sides{.path = "plan.md", .base = "a\nb\nc\n", .local = "A\nb\nc\n", .host = "a\nb\nC\n"});
  Expect(merged.kind == Settlement::Kind::Merged && merged.merged == "A\nb\nC\n", "a clean merge is written");
}

void TestTheConflictCopyIsNamedForTheMachineAndTheDay() {
  Expect(notes::ConflictCopyName("Work/plan.md", "laptop", December(17), 1) == "Work/plan (conflict, laptop, 17 Dec).md",
         "a note's copy keeps its folder and extension");
  Expect(notes::ConflictCopyName("plan.md", "laptop", December(17), 2) == "plan (conflict, laptop, 17 Dec)-2.md",
         "a taken name gets a number");
  Expect(notes::ConflictCopyName("attachments/diagram.png", "lap/top", December(3), 1) ==
             "attachments/diagram (conflict, lap-top, 3 Dec).png",
         "a machine name cannot add a folder");
  Expect(notes::ConflictCopyName("README", "desk", December(1), 1) == "README (conflict, desk, 1 Dec)",
         "a name with no extension");
}

std::string ReminderBytes(std::int64_t changed, bool unseen) {
  return notes::EncodeReminderFile(
      notes::ReminderRecord{.due = unseen ? 0 : 1'900'000'000, .unseen = unseen, .changed = changed});
}

void TestTheReminderRuleKeepsTheUsersChangeThenTheLater() {
  using Kind = remote::MirrorSyncEngine::Settlement::Kind;
  const auto settle = [](std::optional<std::string> local, std::optional<std::string> host) {
    return notes::SettleNoteConflict(remote::MirrorSyncEngine::ConflictSides{
                                         .path = ".reminders/General/plan.md",
                                         .base = ReminderBytes(1, false),
                                         .local = std::move(local),
                                         .host = std::move(host)})
        .kind;
  };
  Expect(settle(ReminderBytes(300, false), ReminderBytes(200, false)) == Kind::KeepLocal &&
             settle(ReminderBytes(200, false), ReminderBytes(300, false)) == Kind::TakeHost &&
             settle(ReminderBytes(300, false), ReminderBytes(300, false)) == Kind::TakeHost,
         "two user changes: the later change wins, a tie goes to the hub");
  Expect(settle(ReminderBytes(300, true), ReminderBytes(200, true)) == Kind::KeepLocal &&
             settle(ReminderBytes(200, true), ReminderBytes(300, true)) == Kind::TakeHost &&
             settle(ReminderBytes(300, true), ReminderBytes(300, true)) == Kind::TakeHost,
         "two rings: the later ring wins, a tie goes to the hub");
  Expect(settle(ReminderBytes(200, false), ReminderBytes(300, true)) == Kind::KeepLocal &&
             settle(ReminderBytes(300, true), ReminderBytes(200, false)) == Kind::TakeHost,
         "a ring after the user's change does not beat it, on either side");
  Expect(settle(ReminderBytes(400, false), ReminderBytes(300, true)) == Kind::KeepLocal &&
             settle(ReminderBytes(300, true), ReminderBytes(400, false)) == Kind::TakeHost,
         "a user's change after a ring beats it, on either side");
  Expect(settle(std::nullopt, ReminderBytes(900, true)) == Kind::KeepLocal &&
             settle(ReminderBytes(900, true), std::nullopt) == Kind::TakeHost,
         "a removal wins over a ring, which is the machine's clock and not the user");
  Expect(settle(std::nullopt, ReminderBytes(900, false)) == Kind::TakeHost &&
             settle(ReminderBytes(900, false), std::nullopt) == Kind::KeepLocal,
         "a reminder set or snoozed wins over a removal, as a changed note does");
  Expect(settle(std::string("damaged"), ReminderBytes(1, false)) == Kind::TakeHost &&
             settle(ReminderBytes(1, false), std::string("damaged")) == Kind::KeepLocal &&
             settle(std::string("damaged"), std::nullopt) == Kind::TakeHost,
         "a damaged side loses");
  Expect(notes::SettleNoteConflict(remote::MirrorSyncEngine::ConflictSides{
                                       .path = "General/plan.md", .base = {}, .local = "a\n", .host = "b\n"})
                 .kind == Kind::KeepBoth,
         "a note is still settled as a note");
}

void TestTheNotesOptionsHoldAtTwentyRows() {
  const remote::MirrorSyncEngine::Options options = notes::NotesSyncOptions("laptop", {}, {});
  Expect(options.mass_delete_min_rows == 20 && options.mass_delete_fraction == 0.25 &&
             options.policy.trash_pulled_delete && options.policy.trash_pulled_delete("General/plan.md") &&
             !options.policy.trash_pulled_delete(".reminders/General/plan.md") && options.policy.unreadable_state_relinks &&
             options.policy.follow_host_renames &&
             options.policy.settle_conflict && options.policy.name_conflict_copy,
         "the notes policy: 20 rows and a quarter, trash, relink, settle, copies");
}

std::string Join(const std::vector<std::string>& lines) {
  std::string text;
  for (const std::string& line : lines) {
    text += line;
    text += '\n';
  }
  return text;
}

std::vector<std::string> Edited(const std::vector<std::string>& base, std::mt19937& random, char side, int& serial) {
  std::vector<std::string> lines = base;
  const int edits = std::uniform_int_distribution<int>(0, 3)(random);
  for (int i = 0; i < edits; ++i) {
    const int kind = std::uniform_int_distribution<int>(0, 2)(random);
    const std::size_t at = std::uniform_int_distribution<std::size_t>(0, lines.size())(random);
    const std::string added = std::string(1, side) + std::to_string(serial++);
    if (kind == 0 || lines.empty() || at == lines.size()) {
      lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(at), added);
    } else if (kind == 1) {
      lines[at] = added;
    } else {
      lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(at));
    }
  }
  return lines;
}

void TestAMergeLosesNoLineOfEitherSide() {
  std::mt19937 random(20261219);
  int merges = 0;
  for (int round = 0; round < 2000; ++round) {
    std::vector<std::string> base;
    const int count = std::uniform_int_distribution<int>(0, 8)(random);
    for (int i = 0; i < count; ++i) {
      base.push_back("b" + std::to_string(i));
    }
    int serial = 0;
    const std::vector<std::string> local = Edited(base, random, 'L', serial);
    const std::vector<std::string> hub = Edited(base, random, 'H', serial);
    const std::optional<std::string> merged = notes::MergeNoteTexts(Join(base), Join(local), Join(hub));
    if (!merged.has_value()) {
      continue;
    }
    ++merges;
    std::set<std::string> kept;
    for (std::size_t start = 0; start < merged->size();) {
      const std::size_t end = merged->find('\n', start);
      kept.insert(merged->substr(start, end - start));
      start = end == std::string::npos ? merged->size() : end + 1;
    }
    for (const std::vector<std::string>* side : {&local, &hub}) {
      for (const std::string& line : *side) {
        if (line.front() != 'b' && !kept.contains(line)) {
          Expect(false, "round " + std::to_string(round) + " lost " + line + " from base\n" + Join(base) +
                            "local\n" + Join(local) + "hub\n" + Join(hub) + "merged\n" + *merged);
          return;
        }
      }
    }
    if (!merged->empty() && merged->back() != '\n') {
      Expect(false, "round " + std::to_string(round) + " dropped the final newline: " + *merged);
      return;
    }
  }
  Expect(merges > 500, "the property ran on enough clean merges: " + std::to_string(merges));
}

std::chrono::system_clock::time_point AtMinute(int minute) {
  return std::chrono::system_clock::time_point{std::chrono::seconds{1'700'000'000}} + std::chrono::minutes{minute};
}

void TestEveryVersionKeptBeforeAReplaceStaysUntilItsAge() {
  TemporaryDirectory root;
  for (int version = 0; version < 40; ++version) {
    Expect(notes::KeepVersion(root.path(), "Work/plan.md", "v" + std::to_string(version), AtMinute(version)),
           "version " + std::to_string(version) + " is kept, however soon after the last");
  }
  std::vector<notes::NoteVersion> kept = notes::ListVersions(root.path(), "Work/plan.md");
  Expect(kept.size() == 40 && ReadFile(kept.front().file) == "v39", "no count limits them, newest first");
  Expect(notes::KeepVersion(root.path(), "Work/plan.md", "same instant", AtMinute(39)) &&
             ReadFile(notes::ListVersions(root.path(), "Work/plan.md").front().file) == "same instant",
         "a version replaced in the same instant is still the newest");
  Expect(notes::VersionOwner(root.path(), kept.front().file) == std::optional<std::string>("Work/plan.md"),
         "a kept version names its note");

  Expect(notes::KeepVersion(root.path(), "other.md", "old", AtMinute(5)), "another note has an old version");
  Expect(notes::DropVersionsOlderThan(root.path(), AtMinute(30)) == 31, "the ones past their age go, in every note");
  kept = notes::ListVersions(root.path(), "Work/plan.md");
  Expect(kept.size() == 11 && ReadFile(kept.back().file) == "v30" && notes::ListVersions(root.path(), "other.md").empty(),
         "one exactly that old stays: " + std::to_string(kept.size()));
}

void TestASaveKeepsTheOldTextAtMostOncePerInterval() {
  TemporaryDirectory root;
  const auto save = [&](std::string_view text, int minute) {
    const bool kept = notes::KeepVersionBeforeSave(root.path(), "plan.md", text, AtMinute(minute), std::chrono::minutes{10});
    WriteFile(root.path() / "plan.md", std::string(text));
    return kept;
  };
  Expect(!save("one", 0), "a new note has no older text");
  Expect(save("two", 1), "the first change keeps what was there");
  Expect(!save("three", 5) && !save("four", 10), "saves within the interval keep nothing");
  Expect(save("five", 11), "the interval over, the next save does");
  Expect(!save("five", 40), "a save that changes nothing keeps nothing");
  const std::vector<notes::NoteVersion> kept = notes::ListVersions(root.path(), "plan.md");
  Expect(kept.size() == 2 && ReadFile(kept.front().file) == "four" && ReadFile(kept.back().file) == "one",
         "each holds the text the save replaced");
  Expect(notes::KeepVersion(root.path(), "plan.md", "from a merge", AtMinute(41)) && !save("six", 45),
         "a version sync kept counts as the last one");
  Expect(save("seven", 12), "a last version from the future, after a clock change, does not stop the history");
}

std::string TailOf(const std::filesystem::path& file, std::size_t bytes) {
  std::ifstream in(file, std::ios::binary);
  in.seekg(-static_cast<std::streamoff>(bytes), std::ios::end);
  std::string tail(bytes, '\0');
  in.read(tail.data(), static_cast<std::streamsize>(bytes));
  return in.gcount() == static_cast<std::streamsize>(bytes) ? tail : std::string();
}

void TestSyncKeepsTheBytesOfANoteOfAnySizeBeforeReplacingIt() {
  TemporaryDirectory root;
  const remote::MirrorSyncEngine::Options options = notes::NotesSyncOptions("laptop", root.path(), {});
  const std::filesystem::path plan = root.path() / "plan.md";
  const std::string not_text("a\0b\xff\r\n", 6);
  WriteFile(plan, not_text);
  Expect(options.policy.before_replace("plan.md", plan).empty(), "a note that is no text is kept before it is replaced");
  std::vector<notes::NoteVersion> kept = notes::ListVersions(root.path(), "plan.md");
  Expect(kept.size() == 1 && ReadFile(kept.front().file) == not_text, "byte for byte");

  const std::filesystem::path large = root.path() / "large.md";
  const std::string_view tail = "the last line\n";
  WriteFile(large, "# large\n");
  std::filesystem::resize_file(large, util::kMaxTextFileBytes + 1 - tail.size());
  std::ofstream(large, std::ios::binary | std::ios::app) << tail;
  const std::string refused = options.policy.before_replace("large.md", large);
  Expect(refused.empty(), "a note over the text limit is kept before it is replaced: " + refused);
  kept = notes::ListVersions(root.path(), "large.md");
  std::error_code error;
  Expect(kept.size() == 1 && std::filesystem::file_size(kept.front().file, error) == util::kMaxTextFileBytes + 1 &&
             TailOf(kept.front().file, tail.size()) == tail,
         "whole, to its last byte");
  for (const std::filesystem::directory_entry& entry :
       std::filesystem::directory_iterator(kept.front().file.parent_path())) {
    Expect(entry.path() == kept.front().file, "and nothing is left beside the version: " + entry.path().string());
  }

  Expect(options.policy.before_replace("gone.md", root.path() / "gone.md").empty() &&
             notes::ListVersions(root.path(), "gone.md").empty(),
         "a note that is not there has nothing to keep");
  std::filesystem::create_directory(root.path() / "folder.md");
  Expect(options.policy.before_replace("folder.md", root.path() / "folder.md") == "cannot read it",
         "what cannot be read as a file is told so");
}

void TestAVersionOutsideTheHistoryNamesNoNote() {
  TemporaryDirectory root;
  const std::filesystem::path history = notes::HistoryRoot(root.path());
  Expect(!notes::VersionOwner(root.path(), root.path() / "plan.md").has_value(), "a note is no version");
  Expect(!notes::VersionOwner(root.path(), history / ".." / ".." / "plan.md" / "1.md").has_value(),
         "a path climbing out of the history is refused");
  Expect(!notes::VersionOwner(root.path(), history / "plan.md" / "latest.md").has_value(), "a name that is no time is refused");
  Expect(!notes::VersionOwner(root.path(), history / "plan.png" / "5.md").has_value(), "an attachment has no history");
  Expect(!notes::KeepVersion(root.path(), "../escape.md", "x", std::chrono::system_clock::now()) &&
             !std::filesystem::exists(root.path() / ".sync" / "escape.md"),
         "a path outside the notes keeps nothing");
}


void TestARestoredCopyIsNamedAfterItsNote() {
  Expect(notes::RestoredCopyName("plan", 1) == "plan (restored)" && notes::RestoredCopyName("plan", 3) == "plan (restored 3)",
         "a restored copy is named after its note, numbered from the second");
}

void TestHistoryFollowsANoteOrFolderMove() {
  TemporaryDirectory root;
  const auto at = [](int second) { return std::chrono::system_clock::time_point{std::chrono::seconds{1'700'000'000 + second}}; };
  Expect(notes::KeepVersion(root.path(), "Work/plan.md", "v1", at(1)) &&
             notes::KeepVersion(root.path(), "Work/plan.md", "v2", at(2)),
         "two versions are kept");
  Expect(notes::MoveHistory(root.path(), "Work/plan.md", "Work/roadmap.md"), "a renamed note's history moves");
  Expect(notes::ListVersions(root.path(), "Work/plan.md").empty() &&
             notes::ListVersions(root.path(), "Work/roadmap.md").size() == 2,
         "the versions are under the new name only");
  Expect(notes::MoveHistory(root.path(), "Work", "Archive/Work"), "a moved folder's history moves");
  const std::vector<notes::NoteVersion> moved = notes::ListVersions(root.path(), "Archive/Work/roadmap.md");
  Expect(moved.size() == 2 && ReadFile(moved.front().file) == "v2", "with the folder, newest first");
  Expect(notes::KeepVersion(root.path(), "Archive/old.md", "older note", at(3)) &&
             notes::MoveHistory(root.path(), "Archive/Work/roadmap.md", "Archive/old.md"),
         "a move onto a name that has history of its own merges");
  Expect(notes::ListVersions(root.path(), "Archive/old.md").size() == 3 &&
             notes::ListVersions(root.path(), "Archive/Work/roadmap.md").empty(),
         "both histories are kept under the new name");
  Expect(notes::MoveHistory(root.path(), "never.md", "else.md"), "a note without history moves nothing");
  Expect(!notes::MoveHistory(root.path(), "Archive/old.md", "../escape.md") &&
             notes::ListVersions(root.path(), "Archive/old.md").size() == 3,
         "a target outside the notes is refused and nothing moves");
}

void TestTheHistoryGateKeepsVersionsUnderTheRootItWasBuiltWith() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "notes";
  const std::filesystem::path plan = root / "plan.md";
  WriteFile(plan, "before\n");
  project::NoteHistoryGate gate(project::LocalFileWriteGate(), root, std::chrono::minutes{10});
  ScopedEnvVar elsewhere("XDG_DATA_HOME", (temp.path() / "another-session").string());
  Expect(gate.WriteText(plan, "after\n", project::WriteExpectation::Seen({util::StatFileSignature(plan)})).ok,
         "the save is written");
  const std::vector<notes::NoteVersion> kept = notes::ListVersions(root, "plan.md");
  Expect(kept.size() == 1 && ReadFile(kept.front().file) == "before\n",
         "a write asks the environment for nothing: the version is kept under the root the gate was built with");
  Expect(!std::filesystem::exists(temp.path() / "another-session"), "and nothing is made where the environment points now");
}

void TestARefusedSaveKeepsNoVersion() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  const std::filesystem::path plan = notes::NotesRoot() / "plan.md";
  WriteFile(plan, "as it was opened\n");
  const util::FileSignature opened = util::StatFileSignature(plan);
  WriteFile(plan, "changed by another machine since\n");
  project::NoteHistoryGate gate(project::LocalFileWriteGate(), notes::NotesRoot(), std::chrono::minutes{10});
  Expect(!gate.WriteText(plan, "mine\n", project::WriteExpectation::Seen({opened})).ok, "the save is refused");
  Expect(notes::ListVersions(notes::NotesRoot(), "plan.md").empty(), "a save that replaced nothing keeps no version");
  Expect(gate.WriteText(plan, "mine\n", project::WriteExpectation::Seen({util::StatFileSignature(plan)})).ok,
         "a save over the text it saw is written");
  const std::vector<notes::NoteVersion> kept = notes::ListVersions(notes::NotesRoot(), "plan.md");
  Expect(kept.size() == 1 && ReadFile(kept.front().file) == "changed by another machine since\n",
         "and keeps the text it replaced");
}

void TestAHistoryMoveOntoAnotherHistoryLosesNoVersion() {
  TemporaryDirectory root;
  Expect(notes::KeepVersion(root.path(), "plan.md", "mine", AtMinute(1)) &&
             notes::KeepVersion(root.path(), "old.md", "theirs", AtMinute(1)),
         "two notes have a version of the same instant");
  Expect(notes::MoveHistory(root.path(), "plan.md", "old.md"), "one moves onto the other's name");
  std::vector<std::string> texts;
  for (const notes::NoteVersion& version : notes::ListVersions(root.path(), "old.md")) {
    texts.push_back(ReadFile(version.file));
  }
  std::ranges::sort(texts);
  Expect(texts == std::vector<std::string>{"mine", "theirs"}, "both versions are listed");
  Expect(!std::filesystem::exists(notes::HistoryRoot(root.path()) / "plan.md"), "and nothing is left under the old name");
}

void TestAVersionThatCannotMoveStaysWhereItIs() {
  TemporaryDirectory root;
  Expect(notes::KeepVersion(root.path(), "Work/plan.md", "stuck", AtMinute(1)) &&
             notes::KeepVersion(root.path(), "Work/ideas.md", "moves", AtMinute(1)),
         "two notes of a folder have a version");
  WriteFile(notes::HistoryRoot(root.path()) / "Archive" / "plan.md", "a file where the versions of plan would go");
  Expect(!notes::MoveHistory(root.path(), "Work", "Archive"), "the move says that it is not complete");
  Expect(notes::ListVersions(root.path(), "Archive/ideas.md").size() == 1, "what can move does");
  const std::vector<notes::NoteVersion> stayed = notes::ListVersions(root.path(), "Work/plan.md");
  Expect(stayed.size() == 1 && ReadFile(stayed.front().file) == "stuck", "and what cannot is not deleted");
}

}

void RegisterNotesSyncPolicyTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesSyncPolicy/TheReminderRuleKeepsTheUsersChangeThenTheLater", TestTheReminderRuleKeepsTheUsersChangeThenTheLater);
  AddTest(tests, "NotesSyncPolicy/LinesAppendedToANoteWithoutAFinalNewlineLeaveNoBlankLine",
          TestLinesAppendedToANoteWithoutAFinalNewlineLeaveNoBlankLine);
  AddTest(tests, "NotesSyncPolicy/ANoteWithWindowsLineEndingsMergesWithThem",
          TestANoteWithWindowsLineEndingsMergesWithThem);
  AddTest(tests, "NotesSyncPolicy/ChangesToDifferentLinesAreBothKept", TestChangesToDifferentLinesAreBothKept);
  AddTest(tests, "NotesSyncPolicy/LinesAppendedOnBothSidesAreKeptHubFirst", TestLinesAppendedOnBothSidesAreKeptHubFirst);
  AddTest(tests, "NotesSyncPolicy/TheSameLineChangedTwiceIsAnOverlap", TestTheSameLineChangedTwiceIsAnOverlap);
  AddTest(tests, "NotesSyncPolicy/TheSameChangeOnBothSidesIsNoOverlap", TestTheSameChangeOnBothSidesIsNoOverlap);
  AddTest(tests, "NotesSyncPolicy/TextThatIsNotUtf8IsAnOverlap", TestTextThatIsNotUtf8IsAnOverlap);
  AddTest(tests, "NotesSyncPolicy/TheSettlementFollowsTheSides", TestTheSettlementFollowsTheSides);
  AddTest(tests, "NotesSyncPolicy/TheConflictCopyIsNamedForTheMachineAndTheDay",
          TestTheConflictCopyIsNamedForTheMachineAndTheDay);
  AddTest(tests, "NotesSyncPolicy/TheNotesOptionsHoldAtTwentyRows", TestTheNotesOptionsHoldAtTwentyRows);
  AddTest(tests, "NotesSyncPolicy/AMergeLosesNoLineOfEitherSide", TestAMergeLosesNoLineOfEitherSide);
  AddTest(tests, "NotesSyncPolicy/EveryVersionKeptBeforeAReplaceStaysUntilItsAge",
          TestEveryVersionKeptBeforeAReplaceStaysUntilItsAge);
  AddTest(tests, "NotesSyncPolicy/ASaveKeepsTheOldTextAtMostOncePerInterval",
          TestASaveKeepsTheOldTextAtMostOncePerInterval);
  AddTest(tests, "NotesSyncPolicy/HistoryFollowsANoteOrFolderMove", TestHistoryFollowsANoteOrFolderMove);
  AddTest(tests, "NotesSyncPolicy/TheHistoryGateKeepsVersionsUnderTheRootItWasBuiltWith",
          TestTheHistoryGateKeepsVersionsUnderTheRootItWasBuiltWith);
  AddTest(tests, "NotesSyncPolicy/ARefusedSaveKeepsNoVersion", TestARefusedSaveKeepsNoVersion);
  AddTest(tests, "NotesSyncPolicy/AHistoryMoveOntoAnotherHistoryLosesNoVersion",
          TestAHistoryMoveOntoAnotherHistoryLosesNoVersion);
  AddTest(tests, "NotesSyncPolicy/AVersionThatCannotMoveStaysWhereItIs", TestAVersionThatCannotMoveStaysWhereItIs);
  AddTest(tests, "NotesSyncPolicy/ARestoredCopyIsNamedAfterItsNote", TestARestoredCopyIsNamedAfterItsNote);
  AddTest(tests, "NotesSyncPolicy/AVersionOutsideTheHistoryNamesNoNote", TestAVersionOutsideTheHistoryNamesNoNote);
  AddTest(tests, "NotesSyncPolicy/SyncKeepsTheBytesOfANoteOfAnySizeBeforeReplacingIt",
          TestSyncKeepsTheBytesOfANoteOfAnySizeBeforeReplacingIt);
}

}
