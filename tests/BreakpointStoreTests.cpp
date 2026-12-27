#include "TestSupport.h"

#include "editor/BreakpointStore.h"
#include "editor/EditTypes.h"
#include "editor/ShapingActions.h"
#include "editor/TextViewport.h"

#include <filesystem>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::editor::AppliedEdit;
using microide::editor::Breakpoint;
using microide::editor::BreakpointStore;
using microide::editor::SelectionRange;
using microide::editor::TextPosition;
using microide::editor::VerifiedBreakpoint;

AppliedEdit MakeEdit(std::size_t start_line, std::size_t start_col, std::size_t end_line,
                     std::size_t end_col, std::string replacement) {
  return AppliedEdit{SelectionRange{TextPosition{start_line, start_col},
                                    TextPosition{end_line, end_col}},
                     std::move(replacement)};
}

void TestBreakpointStoreToggleAddsAndRemoves() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";

  Expect(store.Toggle(path, 10), "first toggle should add a breakpoint");
  Expect(store.HasBreakpoint(path, 10), "breakpoint should be present after add");
  Expect(!store.Toggle(path, 10), "second toggle should remove the breakpoint");
  Expect(!store.HasBreakpoint(path, 10), "breakpoint should be gone after remove");
  Expect(store.FindByPath(path) == nullptr, "empty file should drop from the store");
}

void TestBreakpointStoreKeepsLinesSorted() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/a.py";
  store.Toggle(path, 30);
  store.Toggle(path, 5);
  store.Toggle(path, 17);

  const auto* breakpoints = store.FindByPath(path);
  Expect(breakpoints != nullptr && breakpoints->size() == 3, "three breakpoints expected");
  Expect((*breakpoints)[0].line == 5 && (*breakpoints)[1].line == 17 &&
             (*breakpoints)[2].line == 30,
         "breakpoints should be sorted ascending by line");
}

void TestBreakpointStorePathNormalizationMatches() {
  BreakpointStore store;
  store.Toggle("/tmp/project/./sub/../main.py", 3);
  Expect(store.HasBreakpoint("/tmp/project/main.py", 3),
         "normalized path spellings should resolve to the same breakpoint");
}

void TestBreakpointStoreSnapshotAllIsDeterministic() {
  BreakpointStore store;
  store.Toggle("/tmp/b.py", 1);
  store.Toggle("/tmp/a.py", 2);
  store.Toggle("/tmp/a.py", 4);

  const auto snapshot = store.SnapshotAll();
  Expect(snapshot.size() == 2, "two files expected in snapshot");
  Expect(snapshot[0].path.generic_string() == "/tmp/a.py", "snapshot should sort files by path");
  Expect(snapshot[0].breakpoints.size() == 2, "a.py should carry two breakpoints");
  Expect(snapshot[1].path.generic_string() == "/tmp/b.py", "b.py should follow a.py");
}

constexpr int kSession = 1;

editor::AdapterAnswers AnsweredWithId(int id) {
  editor::AdapterAnswers answers;
  answers.Put({.session_id = kSession, .id = id, .verified = true});
  return answers;
}

void TestAnAdapterIdNamesABreakpointOfItsOwnSession() {
  constexpr int kOther = 2;
  const std::filesystem::path path = "/tmp/project/main.py";
  BreakpointStore store;
  store.Set(path, 4);
  store.Set(path, 8);
  store.ApplyVerification(kSession, path,
                          {{.id = 1, .verified = true, .line = 5}, {.id = 2, .verified = true, .line = 9}});
  store.ApplyVerification(kOther, path, {{.id = 2, .verified = false, .line = 5, .message = "no code"}});
  store.ApplyBreakpointEvent(kOther, {}, {.id = 2, .verified = false, .line = 5, .message = "unloaded"});
  Expect(store.FindAt(path, 8)->answers.verified() && store.FindAt(path, 8)->answers.message().empty(),
         "id 2 of the other session is not id 2 of this one");
  store.ForgetSession(kSession);
  Expect(!store.FindAt(path, 4)->answers.verified() && store.FindAt(path, 4)->answers.message() == "unloaded",
         "the event reached the breakpoint the other session gave that id");
  Expect(!store.FindAt(path, 8)->answers.answered(), "which has not answered for the second breakpoint");
}

void TestBreakpointStoreApplyVerificationByIndex() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 5);
  store.Toggle(path, 9);

  store.ApplyVerification(kSession, path, {
                                    VerifiedBreakpoint{.id = 1, .verified = true, .line = 6},
                                    VerifiedBreakpoint{.id = 2, .verified = false, .line = 10,
                                                       .message = "no code on line"},
                                });
  const auto* breakpoints = store.FindByPath(path);
  Expect(breakpoints != nullptr && breakpoints->size() == 2, "two breakpoints expected");
  Expect((*breakpoints)[0].answers.verified() && (*breakpoints)[0].answers.IdFrom(kSession) == 1,
         "first breakpoint should be verified with adapter id 1");
  Expect(!(*breakpoints)[1].answers.verified() && (*breakpoints)[1].answers.message() == "no code on line",
         "second breakpoint should carry the rejection message");

  store.ForgetSession(kSession);
  Expect(!(*store.FindByPath(path))[0].answers.verified(), "ForgetSession should clear verified flags");
}

void TestBreakpointStoreApplyVerificationMatchesByLineNotIndex() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 20);
  store.Toggle(path, 30);

  store.ApplyVerification(
      kSession, path, {
                VerifiedBreakpoint{.id = 1, .verified = false, .line = 11, .message = "gone"},
                VerifiedBreakpoint{.id = 2, .verified = true, .line = 21},
                VerifiedBreakpoint{.id = 3, .verified = true, .line = 31},
            });

  const auto* bps = store.FindByPath(path);
  Expect(bps != nullptr && bps->size() == 2, "two breakpoints expected");
  Expect((*bps)[0].line == 20 && (*bps)[0].answers.verified() && (*bps)[0].answers.IdFrom(kSession) == 2,
         "line 20 should match by requested line (id 2), not by index");
  Expect((*bps)[0].answers.message().empty(),
         "the removed-line result must not bleed onto a neighbouring breakpoint");
  Expect((*bps)[1].line == 30 && (*bps)[1].answers.verified() && (*bps)[1].answers.IdFrom(kSession) == 3,
         "line 30 should match by requested line (id 3)");
}

void TestBreakpointStoreApplyVerificationManyLines() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/big.py";
  constexpr std::size_t kCount = 4000;
  for (std::size_t i = 0; i < kCount; ++i) {
    store.Toggle(path, i * 2);
  }
  store.ApplyVerification(
      kSession, path, {
                VerifiedBreakpoint{.id = 1, .verified = true, .line = 1},
                VerifiedBreakpoint{.id = 2, .verified = true, .line = 4001},
                VerifiedBreakpoint{.id = 3, .verified = false, .line = 7999,
                                   .message = "no code"},
                VerifiedBreakpoint{.id = 4, .verified = true, .line = 5000},
            });
  const auto* bps = store.FindByPath(path);
  Expect(bps != nullptr && bps->size() == kCount, "all breakpoints retained");
  const auto find = [&](std::size_t line) -> const Breakpoint* {
    for (const auto& bp : *bps) {
      if (bp.line == line) {
        return &bp;
      }
    }
    return nullptr;
  };
  Expect(find(0)->answers.verified() && find(0)->answers.IdFrom(kSession) == 1, "line 0 verifies by requested line");
  Expect(find(4000)->answers.verified() && find(4000)->answers.IdFrom(kSession) == 2,
         "line 4000 verifies by requested line");
  Expect(!find(7998)->answers.verified() && find(7998)->answers.message() == "no code",
         "line 7998 reflects its rejection");
  Expect(find(4998)->answers.IdFrom(kSession) == 0 && find(5000)->answers.IdFrom(kSession) == 0,
         "an absent requested line does not bleed onto neighbours");
}

void TestBreakpointStoreApplyBreakpointEvent() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 20);
  store.ApplyVerification(kSession, path, {VerifiedBreakpoint{.id = 7, .verified = false, .line = 21,
                                                    .message = "pending bind"}});
  Expect(!(*store.FindByPath(path))[0].answers.verified(), "starts unverified");

  store.ApplyBreakpointEvent(kSession, path, VerifiedBreakpoint{.id = 7, .verified = true, .line = 21});
  const auto* bps = store.FindByPath(path);
  Expect(bps != nullptr && (*bps)[0].answers.verified() && (*bps)[0].answers.message().empty(),
         "the breakpoint event should flip the breakpoint to verified");

  store.ApplyBreakpointEvent(kSession, {}, VerifiedBreakpoint{.id = 7, .verified = false, .line = 21,
                                                    .message = "invalidated"});
  Expect(!(*store.FindByPath(path))[0].answers.verified() &&
             (*store.FindByPath(path))[0].answers.message() == "invalidated",
         "a path-less event should match by adapter id across all files");
}

void TestBreakpointStoreEventForeignIdDoesNotClobberBoundBreakpoint() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.cpp";
  store.Toggle(path, 9);
  store.ApplyVerification(kSession, path, {VerifiedBreakpoint{.id = 5, .verified = true, .line = 10}});
  Expect((*store.FindByPath(path))[0].answers.IdFrom(kSession) == 5, "line breakpoint is bound to id 5");

  store.ApplyBreakpointEvent(
      kSession, path, VerifiedBreakpoint{.id = 99, .verified = false, .line = 10, .message = "func bp"});

  const auto* bps = store.FindByPath(path);
  Expect(bps != nullptr && bps->size() == 1, "the line breakpoint still exists");
  Expect((*bps)[0].answers.IdFrom(kSession) == 5,
         "a foreign-id event must not rewrite the bound breakpoint's adapter id");
  Expect((*bps)[0].answers.verified() && (*bps)[0].answers.message().empty(),
         "a foreign-id event must not overwrite the bound breakpoint's verify state");

  store.Toggle(path, 20);
  store.ApplyBreakpointEvent(kSession, path,
                             VerifiedBreakpoint{.id = 42, .verified = true, .line = 21});
  const auto* after = store.FindByPath(path);
  const auto bound = std::find_if(after->begin(), after->end(),
                                  [](const auto& bp) { return bp.line == 20; });
  Expect(bound != after->end() && bound->answers.IdFrom(kSession) == 42 && bound->answers.verified(),
         "the line fallback still binds an as-yet-unbound breakpoint");
}

void TestBreakpointStoreToggleEnabled() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  Expect(!store.ToggleEnabled(path, 5), "toggling a non-existent breakpoint is a no-op");
  store.Toggle(path, 5);
  Expect((*store.FindByPath(path))[0].enabled, "a new breakpoint is enabled");
  Expect(store.ToggleEnabled(path, 5), "toggling an existing breakpoint returns true");
  Expect(!(*store.FindByPath(path))[0].enabled, "ToggleEnabled disables an enabled breakpoint");
  Expect(store.ToggleEnabled(path, 5) && (*store.FindByPath(path))[0].enabled,
         "toggling again re-enables it");
  Expect(store.HasBreakpoint(path, 5), "ToggleEnabled never removes the breakpoint");
}

void TestBreakpointStoreReplaceAllResetsTransientState() {
  BreakpointStore store;
  std::vector<BreakpointStore::FileBreakpoints> files;
  std::vector<Breakpoint> bps;
  bps.push_back(Breakpoint{.line = 7, .answers = AnsweredWithId(42)});
  bps.push_back(Breakpoint{.line = 2});
  files.push_back(BreakpointStore::FileBreakpoints{.path = "/tmp/x.py", .breakpoints = bps});
  store.ReplaceAll(std::move(files));

  const auto* breakpoints = store.FindByPath("/tmp/x.py");
  Expect(breakpoints != nullptr && breakpoints->size() == 2, "two breakpoints expected");
  Expect((*breakpoints)[0].line == 2 && (*breakpoints)[1].line == 7,
         "ReplaceAll should re-sort by line");
  Expect(!(*breakpoints)[1].answers.verified() && (*breakpoints)[1].answers.IdFrom(kSession) == 0,
         "ReplaceAll should drop persisted transient verification state");
}

void TestReplaceAllKeepsOneBreakpointPerLineOfEveryEntry() {
  BreakpointStore store;
  store.ReplaceAll({
      {.path = "/tmp/x.py", .breakpoints = {Breakpoint{.line = 7}, Breakpoint{.line = 2}, Breakpoint{.line = 7}}},
      {.path = "/tmp/dir/../x.py", .breakpoints = {Breakpoint{.line = 4}}},
  });
  const auto* breakpoints = store.FindByPath("/tmp/x.py");
  Expect(breakpoints != nullptr && breakpoints->size() == 3 && (*breakpoints)[0].line == 2 &&
             (*breakpoints)[1].line == 4 && (*breakpoints)[2].line == 7,
         "two entries of one file join, and a line holds one breakpoint");
  Expect(!store.Toggle("/tmp/x.py", 7) && !store.HasBreakpoint("/tmp/x.py", 7),
         "so one toggle removes it");
}

void TestBreakpointStoreRevisionBumps() {
  BreakpointStore store;
  const std::uint64_t before = store.revision();
  store.Toggle("/tmp/r.py", 1);
  Expect(store.revision() != before, "mutation should bump the revision");
}

void TestBreakpointStoreModifierSetters() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/mod.py";

  store.SetCondition(path, 12, "i > 5");
  Expect(store.HasBreakpoint(path, 12), "setting a condition creates the breakpoint");
  const auto* bps = store.FindByPath(path);
  Expect(bps != nullptr && bps->size() == 1 && (*bps)[0].condition == std::optional<std::string>("i > 5"),
         "condition is stored on the breakpoint");

  store.SetHitCondition(path, 12, ">10");
  store.SetLogMessage(path, 12, "value={x}");
  const auto* after = store.FindByPath(path);
  Expect(after != nullptr && (*after)[0].hit_condition == std::optional<std::string>(">10") &&
             (*after)[0].log_message == std::optional<std::string>("value={x}"),
         "hit condition + log message are stored");

  const std::uint64_t before_clear = store.revision();
  store.SetCondition(path, 12, std::nullopt);
  const auto* cleared = store.FindByPath(path);
  Expect(!(*cleared)[0].condition.has_value(), "nullopt clears the condition");
  Expect((*cleared)[0].hit_condition == std::optional<std::string>(">10") &&
             (*cleared)[0].log_message == std::optional<std::string>("value={x}"),
         "clearing the condition keeps the hit-count and log-message modifiers");
  Expect(store.revision() != before_clear, "clearing a modifier bumps the revision");

  const std::uint64_t before_noop = store.revision();
  store.SetHitCondition(path, 12, ">10");
  Expect(store.revision() == before_noop, "an unchanged modifier does not bump the revision");
}

void TestBreakpointStoreShiftInsertLineAboveMovesDown() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 10);
  Expect(store.ShiftForAppliedEdit(path, MakeEdit(2, 0, 2, 0, "\n")),
         "inserting a line above a breakpoint should shift it");
  Expect(store.HasBreakpoint(path, 11) && !store.HasBreakpoint(path, 10),
         "the breakpoint should move from line 10 to 11");
}

void TestBreakpointStoreShiftFollowsItsLinePushedDownFromItsStart() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 10);
  Expect(store.ShiftForAppliedEdit(path, MakeEdit(10, 0, 10, 0, "\n")),
         "a line break typed at the start of the breakpoint's line moves the line");
  Expect(store.HasBreakpoint(path, 11) && !store.HasBreakpoint(path, 10),
         "the breakpoint goes down with its line");
  Expect(!store.ShiftForAppliedEdit(path, MakeEdit(11, 4, 11, 4, "\n")) && store.HasBreakpoint(path, 11),
         "a line break inside the line leaves the breakpoint on its first half");
}

void TestBreakpointStoreShiftDeleteLineAboveMovesUp() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 10);
  Expect(store.ShiftForAppliedEdit(path, MakeEdit(2, 0, 3, 0, "")),
         "deleting a line above a breakpoint should shift it");
  Expect(store.HasBreakpoint(path, 9) && !store.HasBreakpoint(path, 10),
         "the breakpoint should move from line 10 to 9");
}

void TestBreakpointStoreShiftEditBelowLeavesItPut() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 5);
  Expect(!store.ShiftForAppliedEdit(path, MakeEdit(20, 0, 20, 0, "\n")),
         "an edit below the breakpoint should not move it (returns false)");
  Expect(store.HasBreakpoint(path, 5), "the breakpoint stays on line 5");
}

void TestBreakpointStoreShiftInlineEditIsNoop() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 5);
  Expect(!store.ShiftForAppliedEdit(path, MakeEdit(5, 2, 5, 4, "x")),
         "an in-line edit with no line delta should be a no-op");
  Expect(store.HasBreakpoint(path, 5), "the breakpoint stays on line 5");
}

void TestBreakpointStoreShiftDeletedLineSlidesToEditEnd() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 5);
  store.Toggle(path, 9);
  Expect(store.ShiftForAppliedEdit(path, MakeEdit(4, 0, 7, 0, "")),
         "a multi-line delete spanning a breakpoint should shift the set");
  Expect(store.HasBreakpoint(path, 4), "the breakpoint on a removed line slides to the edit end");
  Expect(store.HasBreakpoint(path, 6) && !store.HasBreakpoint(path, 9),
         "the breakpoint below the delete shifts up by the removed line count");
}

void TestBreakpointsInsideAnIndentedBlockStayOnTheirLines() {
  const std::filesystem::path path = "/tmp/project/main.py";
  editor::TextViewport viewport;
  viewport.LoadContent("a\nb\nc\nd\ne\nf\n", path);
  BreakpointStore store;
  for (const std::size_t line : {1, 2, 3, 5}) {
    store.Toggle(path, line);
  }
  const auto expect_in_place = [&](const std::string& after) {
    const AppliedEdit* edit = viewport.LatestAppliedEdit();
    Expect(edit != nullptr, after + " is one edit");
    Expect(!store.ShiftForAppliedEdit(path, *edit), after + " moves no line, so no breakpoint");
    const auto* breakpoints = store.FindByPath(path);
    Expect(breakpoints != nullptr && breakpoints->size() == 4, after + " keeps every breakpoint");
  };
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(4, 1, true);
  Expect(editor::IndentSelection(viewport), "the block is indented");
  expect_in_place("indenting a block");
  Expect(viewport.Undo(), "and undone");
  expect_in_place("undoing it");
}

void TestBreakpointsInsideAShrunkBlockStayInsideIt() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 5);
  store.Toggle(path, 8);
  store.Toggle(path, 10);
  Expect(store.ShiftForAppliedEdit(path, MakeEdit(4, 0, 9, 3, "one\ntwo\nthree")), "six lines become three");
  const auto* breakpoints = store.FindByPath(path);
  Expect(breakpoints != nullptr && breakpoints->size() == 3 && (*breakpoints)[0].line == 5 &&
             (*breakpoints)[1].line == 6 && (*breakpoints)[2].line == 7,
         "a line the block still has keeps its breakpoint, one past its end goes to its last line");
}

void TestDeletingAWholeLineKeepsTheBreakpointOfTheLineThatTakesItsPlace() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 4);
  store.Toggle(path, 5);
  store.SetCondition(path, 5, "x > 1");
  Expect(store.ShiftForAppliedEdit(path, MakeEdit(4, 0, 5, 0, "")), "deleting line 4 moves line 5 up");
  const auto* breakpoints = store.FindByPath(path);
  Expect(breakpoints != nullptr && breakpoints->size() == 1 && (*breakpoints)[0].line == 4 &&
             (*breakpoints)[0].condition == std::optional<std::string>("x > 1"),
         "the line that moved up keeps its own breakpoint, with its condition; the deleted line's is gone");
}

void TestJoiningALineIntoOneWithABreakpointKeepsThatOne() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 4);
  store.SetCondition(path, 4, "first");
  store.Toggle(path, 5);
  Expect(store.ShiftForAppliedEdit(path, MakeEdit(4, 3, 5, 0, "")), "joining line 5 into line 4 moves it up");
  const auto* breakpoints = store.FindByPath(path);
  Expect(breakpoints != nullptr && breakpoints->size() == 1 &&
             (*breakpoints)[0].condition == std::optional<std::string>("first"),
         "the line that keeps its start keeps its breakpoint");
}

void TestBreakpointStoreShiftCollisionDedupes() {
  BreakpointStore store;
  const std::filesystem::path path = "/tmp/project/main.py";
  store.Toggle(path, 4);
  store.Toggle(path, 5);
  Expect(store.ShiftForAppliedEdit(path, MakeEdit(4, 0, 5, 0, "")),
         "the shift should report a change");
  const auto* bps = store.FindByPath(path);
  Expect(bps != nullptr && bps->size() == 1 && (*bps)[0].line == 4,
         "two breakpoints colliding on one line dedupe to a single breakpoint");
}

}

void RegisterBreakpointStoreTests(std::vector<TestCase>& tests) {
  AddTest(tests, "BreakpointStore/DeletingAWholeLineKeepsTheBreakpointOfTheLineThatTakesItsPlace",
          TestDeletingAWholeLineKeepsTheBreakpointOfTheLineThatTakesItsPlace);
  AddTest(tests, "BreakpointStore/JoiningALineIntoOneWithABreakpointKeepsThatOne",
          TestJoiningALineIntoOneWithABreakpointKeepsThatOne);
  AddTest(tests, "BreakpointStore/ShiftInsertLineAboveMovesDown",
          TestBreakpointStoreShiftInsertLineAboveMovesDown);
  AddTest(tests, "BreakpointStore/ShiftDeleteLineAboveMovesUp",
          TestBreakpointStoreShiftDeleteLineAboveMovesUp);
  AddTest(tests, "BreakpointStore/ShiftEditBelowLeavesItPut",
          TestBreakpointStoreShiftEditBelowLeavesItPut);
  AddTest(tests, "BreakpointStore/ShiftInlineEditIsNoop",
          TestBreakpointStoreShiftInlineEditIsNoop);
  AddTest(tests, "BreakpointStore/ShiftFollowsItsLinePushedDownFromItsStart",
          TestBreakpointStoreShiftFollowsItsLinePushedDownFromItsStart);
  AddTest(tests, "BreakpointStore/ShiftDeletedLineSlidesToEditEnd",
          TestBreakpointStoreShiftDeletedLineSlidesToEditEnd);
  AddTest(tests, "BreakpointStore/ShiftCollisionDedupes",
          TestBreakpointStoreShiftCollisionDedupes);
  AddTest(tests, "BreakpointStore/ModifierSetters", TestBreakpointStoreModifierSetters);
  AddTest(tests, "BreakpointStore/ToggleAddsAndRemoves", TestBreakpointStoreToggleAddsAndRemoves);
  AddTest(tests, "BreakpointStore/KeepsLinesSorted", TestBreakpointStoreKeepsLinesSorted);
  AddTest(tests, "BreakpointStore/PathNormalizationMatches",
          TestBreakpointStorePathNormalizationMatches);
  AddTest(tests, "BreakpointStore/SnapshotAllIsDeterministic",
          TestBreakpointStoreSnapshotAllIsDeterministic);
  AddTest(tests, "BreakpointStore/AnAdapterIdNamesABreakpointOfItsOwnSession",
          TestAnAdapterIdNamesABreakpointOfItsOwnSession);
  AddTest(tests, "BreakpointStore/ApplyVerificationByIndex",
          TestBreakpointStoreApplyVerificationByIndex);
  AddTest(tests, "BreakpointStore/ApplyVerificationMatchesByLineNotIndex",
          TestBreakpointStoreApplyVerificationMatchesByLineNotIndex);
  AddTest(tests, "BreakpointStore/ApplyVerificationManyLines",
          TestBreakpointStoreApplyVerificationManyLines);
  AddTest(tests, "BreakpointStore/ApplyBreakpointEvent", TestBreakpointStoreApplyBreakpointEvent);
  AddTest(tests, "BreakpointStore/EventForeignIdDoesNotClobberBoundBreakpoint",
          TestBreakpointStoreEventForeignIdDoesNotClobberBoundBreakpoint);
  AddTest(tests, "BreakpointStore/InsideAnIndentedBlockStayOnTheirLines",
          TestBreakpointsInsideAnIndentedBlockStayOnTheirLines);
  AddTest(tests, "BreakpointStore/InsideAShrunkBlockStayInsideIt", TestBreakpointsInsideAShrunkBlockStayInsideIt);
  AddTest(tests, "BreakpointStore/ToggleEnabled", TestBreakpointStoreToggleEnabled);
  AddTest(tests, "BreakpointStore/ReplaceAllResetsTransientState",
          TestBreakpointStoreReplaceAllResetsTransientState);
  AddTest(tests, "BreakpointStore/ReplaceAllKeepsOneBreakpointPerLineOfEveryEntry",
          TestReplaceAllKeepsOneBreakpointPerLineOfEveryEntry);
  AddTest(tests, "BreakpointStore/RevisionBumps", TestBreakpointStoreRevisionBumps);
}

}
