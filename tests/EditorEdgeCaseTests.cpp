#include "TestSupport.h"

#include <algorithm>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "editor/FoldingModel.h"
#include "editor/LanguageContractView.h"
#include "editor/ShapingActions.h"
#include "editor/TextViewport.h"
#include "support/CounterDelta.h"

namespace microide::tests {
namespace {

using microide::editor::FoldingModel;
using microide::editor::LanguageContractView;
using microide::editor::SelectionRange;
using microide::editor::TextPosition;
using microide::editor::TextViewport;

std::string JoinLines(const TextViewport& viewport) {
  std::string out;
  for (std::size_t i = 0; i < viewport.lines().size(); ++i) {
    if (i != 0) out.push_back('\n');
    out.append(viewport.lines()[i]);
  }
  return out;
}

std::string CaretDump(const TextViewport& viewport) {
  std::string out = "P(" + std::to_string(viewport.cursor_line()) + "," +
                    std::to_string(viewport.cursor_column()) + ")";
  for (const TextPosition& caret : viewport.secondary_carets()) {
    out += " S(" + std::to_string(caret.line) + "," + std::to_string(caret.column) + ")";
  }
  return out;
}

void TestMultiCaretShiftDownThenTypeReplacesEverySelection() {
  TextViewport viewport;
  viewport.LoadContent("aaaa\nbbbb\ncccc\ndddd\n", "/tmp/ec-shift-down.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 1);
  viewport.SetSecondaryCarets({{2, 1}});

  viewport.MoveCursorVertical(1, true);
  Expect(viewport.has_selection(), "primary should own a selection after Shift+Down");
  const auto ranges = viewport.secondary_caret_ranges();
  Expect(ranges.size() == 1 && ranges[0].selection_anchor.has_value(),
         "the secondary caret should have begun a selection too");

  viewport.InsertText("X");
  Expect(JoinLines(viewport) == "aXbbb\ncXddd\n",
         std::string("both selections should be replaced, got: ") + JoinLines(viewport));
}

void TestMultiCaretTouchingSelectionsStaySeparateAndStillEdit() {
  TextViewport viewport;
  viewport.LoadContent("aaaa\nbbbb\ncccc\n", "/tmp/ec-merge-grow.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{1, 0}});

  viewport.MoveCursorVertical(1, true);
  Expect(viewport.secondary_carets().size() == 1,
         std::string("two ranged selections that only touch must both survive: ") +
             CaretDump(viewport));
  viewport.InsertText("X");
  Expect(JoinLines(viewport) == "XXcccc\n",
         std::string("both touching selections should be replaced: ") + JoinLines(viewport));
}

void TestMultiCaretOverlappingSelectionsMerge() {
  TextViewport viewport;
  viewport.LoadContent("aaaa\nbbbb\ncccc\n", "/tmp/ec-merge-overlap.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(1, 2, true);
  std::vector<SelectionRange> ranges{
      SelectionRange{TextPosition{1, 1}, TextPosition{2, 2}},
  };
  viewport.SetSecondaryCaretsWithRanges(ranges);

  Expect(viewport.secondary_carets().empty(),
         std::string("overlapping selections must merge into one: ") + CaretDump(viewport));
  const auto merged = viewport.selection_range();
  Expect(merged.has_value() && merged->start == TextPosition{0, 0} &&
             merged->end == TextPosition{2, 2},
         "the surviving selection should span the union of both");
}

void TestMultiCaretVerticalMoveAtBufferEdgeDedupes() {
  TextViewport viewport;
  viewport.LoadContent("aaaa\nbbbb\ncccc\n", "/tmp/ec-edge-dedupe.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 2);
  viewport.SetSecondaryCarets({{1, 2}});

  viewport.MoveCursorVertical(-1);
  viewport.MoveCursorVertical(-1);
  Expect(viewport.secondary_carets().empty(),
         std::string("carets driven onto the same position must merge: ") + CaretDump(viewport));
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 0,
         "primary should sit on the document start");
}

void TestMultiCaretUndoRestoresEveryCaret() {
  TextViewport viewport;
  viewport.LoadContent("aaaa\nbbbb\ncccc\n", "/tmp/ec-undo-carets.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 2);
  viewport.SetSecondaryCarets({{1, 2}, {2, 2}});

  viewport.InsertText("Z");
  Expect(viewport.Undo(), "the multi-caret insert should undo");
  Expect(JoinLines(viewport) == "aaaa\nbbbb\ncccc\n", "undo should restore the text");
  Expect(viewport.secondary_carets().size() == 2,
         std::string("undo should restore both secondary carets: ") + CaretDump(viewport));
}

void TestMultiCaretHomeOnWrappedRowsUsesViewLineStart() {
  TextViewport viewport;
  viewport.LoadContent("abcdefghijklmnop\nabcdefghijklmnop\n", "/tmp/ec-wrap-home.txt");
  viewport.SetViewportSize(10, 8);
  viewport.SetSoftWrap(true);
  viewport.MoveCursorTo(0, 12);
  viewport.SetSecondaryCarets({{1, 12}});

  viewport.MoveCursorLineStart();
  Expect(viewport.cursor_column() == 8,
         "Home on a wrapped row should land on that row's first column, got " +
             std::to_string(viewport.cursor_column()));
  Expect(viewport.secondary_carets().size() == 1 &&
             viewport.secondary_carets().front().column == 8,
         std::string("the secondary caret should use its own row start: ") + CaretDump(viewport));
}

void TestMultiCaretEndOnWrappedRowsUsesViewLineEnd() {
  TextViewport viewport;
  viewport.LoadContent("abcdefghijklmnop\nabcdefghijklmnop\n", "/tmp/ec-wrap-end.txt");
  viewport.SetViewportSize(10, 8);
  viewport.SetSoftWrap(true);
  viewport.MoveCursorTo(0, 2);
  viewport.SetSecondaryCarets({{1, 2}});

  viewport.MoveCursorLineEnd();
  Expect(viewport.cursor_column() == 8,
         "End on the first wrapped row should stop at the wrap point, got " +
             std::to_string(viewport.cursor_column()));
  Expect(viewport.secondary_carets().size() == 1 &&
             viewport.secondary_carets().front().column == 8,
         std::string("the secondary caret should stop at its own wrap point: ") +
             CaretDump(viewport));
  viewport.MoveCursorLineEnd();
  Expect(viewport.cursor_column() == 16,
         "a second End should reach the line's end, got " + std::to_string(viewport.cursor_column()));
  Expect(viewport.secondary_carets().size() == 1 &&
             viewport.secondary_carets().front().column == 16,
         std::string("and so should the secondary caret: ") + CaretDump(viewport));
  viewport.MoveCursorLineEnd();
  Expect(viewport.cursor_column() == 16, "a third End stays at the line's end");
}

void TestMultiCaretDownOnWrappedLineStepsOneVisualRow() {
  TextViewport viewport;
  viewport.LoadContent("abcdefghijklmnop\nZZ\nabcdefghijklmnop\n", "/tmp/ec-wrap-down.txt");
  viewport.SetViewportSize(10, 8);
  viewport.SetSoftWrap(true);
  viewport.MoveCursorTo(0, 2);
  viewport.SetSecondaryCarets({{2, 2}});

  viewport.MoveCursorVertical(1);
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 10,
         std::string("primary should stay on line 0's second row: ") + CaretDump(viewport));
  Expect(viewport.secondary_carets().size() == 1 &&
             viewport.secondary_carets().front() == TextPosition{2, 10},
         std::string("the secondary should also step one visual row: ") + CaretDump(viewport));
}

void TestMultiCaretMoveLineUpBlockedByTopCaretIsNoOp() {
  TextViewport viewport;
  viewport.LoadContent("aaaa\nbbbb\ncccc\n", "/tmp/ec-moveline-top.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{2, 0}});

  microide::editor::MoveLineUp(viewport);
  Expect(viewport.lines()[0] == "aaaa",
         std::string("line 0 cannot move up, so it must stay put: ") + JoinLines(viewport));
}

void TestMultiCaretDeleteLineOnAdjacentLinesRemovesEachOnce() {
  TextViewport viewport;
  viewport.LoadContent("aaaa\nbbbb\ncccc\ndddd\n", "/tmp/ec-deleteline-adj.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(1, 0);
  viewport.SetSecondaryCarets({{2, 0}});

  microide::editor::DeleteLine(viewport);
  Expect(JoinLines(viewport) == "aaaa\ndddd\n",
         std::string("both caret lines should be deleted exactly once: ") + JoinLines(viewport));
}

void TestSelectAllClearsSecondaryCarets() {
  TextViewport viewport;
  viewport.LoadContent("aaaa\nbbbb\ncccc\n", "/tmp/ec-selectall.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{1, 0}, {2, 0}});

  viewport.SelectAll();
  Expect(viewport.secondary_carets().empty(),
         std::string("Select All is a single-selection operation: ") + CaretDump(viewport));
}

void TestMultiCaretCopyAggregatesInDocumentOrder() {
  TextViewport viewport;
  viewport.LoadContent("alpha\nbeta\ngamma\n", "/tmp/ec-mc-copy.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(2, 0);
  viewport.MoveCursorTo(2, 5, true);
  std::vector<SelectionRange> ranges{
      SelectionRange{TextPosition{0, 0}, TextPosition{0, 5}},
  };
  viewport.SetSecondaryCaretsWithRanges(ranges);

  const auto text = viewport.MultiCaretSelectedText();
  Expect(text.has_value(), "two ranged carets should produce an aggregate copy");
  Expect(*text == "alpha\ngamma\n" || *text == "alpha\ngamma",
         std::string("copy should be in document order, got: ") + *text);
}

void TestSecondaryCaretClampsWhenItsLineShrinks() {
  TextViewport viewport;
  viewport.LoadContent("aaaaaaaa\nbbbbbbbb\n", "/tmp/ec-clamp-shrink.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{1, 8}});

  viewport.MoveCursorTo(1, 0);
  viewport.MoveCursorTo(1, 8, true);
  viewport.DeleteSelectedText();

  for (const TextPosition& caret : viewport.secondary_carets()) {
    Expect(caret.line < viewport.lines().size(),
           "a secondary caret must never name a line past the buffer");
    Expect(caret.column <= viewport.lines().LineLength(caret.line),
           std::string("a secondary caret must never name a column past its line: ") +
               CaretDump(viewport));
  }
}

void TestBoxSelectionOverShortLineClampsToThatLine() {
  TextViewport viewport;
  viewport.LoadContent("aaaaaaaaaa\nbb\ncccccccccc\n", "/tmp/ec-box-short.txt");
  viewport.SetViewportSize(10, 40);
  viewport.SetBoxSelection(TextPosition{0, 4}, TextPosition{2, 8});

  const auto ranges = viewport.secondary_caret_ranges();
  for (const auto& caret : ranges) {
    Expect(caret.position.column <= viewport.lines().LineLength(caret.position.line),
           std::string("box caret past its line end: ") + CaretDump(viewport));
    if (caret.selection_anchor.has_value()) {
      Expect(caret.selection_anchor->column <=
                 viewport.lines().LineLength(caret.selection_anchor->line),
             "box anchor past its line end");
    }
  }
}

void TestMultiCaretDeleteSelectionsUndoRestoresText() {
  TextViewport viewport;
  viewport.LoadContent("alpha\nbeta\ngamma\n", "/tmp/ec-mc-delsel-undo.txt");
  viewport.SetViewportSize(10, 40);
  std::vector<SelectionRange> ranges{
      SelectionRange{TextPosition{1, 0}, TextPosition{1, 4}},
      SelectionRange{TextPosition{2, 0}, TextPosition{2, 5}},
  };
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(0, 5, true);
  viewport.SetSecondaryCaretsWithRanges(ranges);

  Expect(viewport.DeleteMultiCaretSelections(), "every caret owns a selection");
  Expect(JoinLines(viewport) == "\n\n\n",
         std::string("all three selections should be gone: ") + JoinLines(viewport));
  Expect(viewport.Undo(), "the aggregate delete should undo in one step");
  Expect(JoinLines(viewport) == "alpha\nbeta\ngamma\n",
         std::string("undo should restore every deleted range: ") + JoinLines(viewport));
}

void TestMultiCaretBackspaceAtColumnZeroJoinsEachLineOnce() {
  TextViewport viewport;
  viewport.LoadContent("aa\nbb\ncc\ndd\n", "/tmp/ec-mc-bs-join.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(1, 0);
  viewport.SetSecondaryCarets({{3, 0}});

  viewport.Backspace();
  Expect(JoinLines(viewport) == "aabb\nccdd\n",
         std::string("each caret should join its own line once: ") + JoinLines(viewport));
}

void TestToggleTaskFlipsEveryCaretsTaskInOneUndoStep() {
  TextViewport viewport;
  viewport.LoadContent("- [ ] a\n- [x] b\nplain\n  1. [X] c\n", "/tmp/ec-task.md");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 7);
  viewport.SetSecondaryCarets({{1, 3}, {2, 2}, {3, 0}});
  Expect(microide::editor::AnyCaretLineIsATask(viewport), "a caret sits on a task");
  Expect(microide::editor::ToggleTasks(viewport), "the toggle applies");
  Expect(JoinLines(viewport) == "- [x] a\n- [ ] b\nplain\n  1. [ ] c\n",
         "each task flips and the plain line stays: " + JoinLines(viewport));
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 7 && viewport.secondary_carets().size() == 3,
         "no caret moves");
  viewport.Undo();
  Expect(JoinLines(viewport) == "- [ ] a\n- [x] b\nplain\n  1. [X] c\n", "one undo step: " + JoinLines(viewport));
}

void TestToggleTaskFlipsTheSelectedLinesThatAreTasks() {
  TextViewport viewport;
  viewport.LoadContent("- [ ] a\n- b\n* [x] c\nnext\n", "/tmp/ec-task-sel.md");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 2);
  viewport.MoveCursorTo(3, 0, true);
  Expect(microide::editor::ToggleTasks(viewport), "the toggle applies");
  Expect(JoinLines(viewport) == "- [x] a\n- b\n* [ ] c\nnext\n", "the selected tasks flip: " + JoinLines(viewport));
  const std::optional<SelectionRange> selection = viewport.selection_range();
  Expect(selection.has_value() && selection->start == TextPosition{0, 2} && selection->end == TextPosition{3, 0},
         "the selection stays where it was");
}

void TestToggleTaskDoesNothingOffATask() {
  TextViewport viewport;
  viewport.LoadContent("- a\n[ ] b\n-[ ] c\n- [ ]d\n", "/tmp/ec-task-none.md");
  viewport.SetViewportSize(10, 40);
  for (std::size_t line = 0; line < 4; ++line) {
    viewport.MoveCursorTo(line, 0);
    Expect(!microide::editor::AnyCaretLineIsATask(viewport), "line " + std::to_string(line) + " is not a task");
    Expect(!microide::editor::ToggleTasks(viewport), "and the toggle changes nothing");
  }
  Expect(JoinLines(viewport) == "- a\n[ ] b\n-[ ] c\n- [ ]d\n", "the text is untouched");
  Expect(!viewport.Undo(), "and leaves no undo step");
}

LanguageContractView MarkdownLists() {
  LanguageContractView view;
  view.smart_indent_enabled = true;
  view.continues_lists = true;
  return view;
}

std::string AfterEnter(std::string_view content, std::size_t line, std::size_t column) {
  TextViewport viewport;
  viewport.LoadContent(std::string(content), "/tmp/ec-list.md");
  viewport.SetViewportSize(10, 40);
  viewport.SetLanguageContractView(MarkdownLists());
  viewport.MoveCursorTo(line, column);
  viewport.InsertNewline();
  return JoinLines(viewport);
}

void TestEnterOnALoneMarkerUnderAParagraphErasesNothing() {
  Expect(AfterEnter("Title\n-\n", 1, 1) == "Title\n-\n\n",
         "a dash under a paragraph underlines a heading, it is no empty item: " + AfterEnter("Title\n-\n", 1, 1));
  Expect(AfterEnter("text\nmore\n1.\n", 2, 2) == "text\nmore\n1.\n\n", "nor is a number that ends a paragraph");
  Expect(AfterEnter("- one\n-\n", 1, 1) == "- one\n\n", "under an item it is an empty item, and Enter ends the list");
  Expect(AfterEnter("- one\nrest of one\n-\n", 2, 1) == "- one\nrest of one\n\n",
         "and under a line that continues an item too");
  Expect(AfterEnter("text\n\n-\n", 2, 1) == "text\n\n\n", "after a blank line it starts a list, and Enter ends it");
  Expect(AfterEnter("-\n", 0, 1) == "\n", "as on the first line");
}

void TestEnterContinuesAMarkdownList() {
  Expect(AfterEnter("- one\n", 0, 5) == "- one\n- \n", "a bullet continues: " + AfterEnter("- one\n", 0, 5));
  Expect(AfterEnter("  * one\n", 0, 7) == "  * one\n  * \n", "with its indent and marker");
  Expect(AfterEnter("+ one\n", 0, 5) == "+ one\n+ \n", "a plus continues");
  Expect(AfterEnter("9. one\n", 0, 6) == "9. one\n10. \n", "a number continues as the next one");
  Expect(AfterEnter("3) one\n", 0, 6) == "3) one\n4) \n", "with its delimiter");
  Expect(AfterEnter("- [x] done\n", 0, 10) == "- [x] done\n- [ ] \n", "a task continues unchecked");
  Expect(AfterEnter("- one two\n", 0, 5) == "- one\n- two\n", "Enter mid-item splits it");
  Expect(AfterEnter("  - \n", 0, 4) == "\n", "Enter on a marker alone ends the list");
  Expect(AfterEnter("- [ ] \n", 0, 6) == "\n", "and on an empty task too");
  Expect(AfterEnter("-one\n", 0, 4) == "-one\n\n", "no marker without its space");
  Expect(AfterEnter("- one\n", 0, 1) == "-\n one\n", "Enter inside the marker is a plain newline");
}

void TestListContinuationIsOneUndoStep() {
  TextViewport viewport;
  viewport.LoadContent("- one\n", "/tmp/ec-list-undo.md");
  viewport.SetViewportSize(10, 40);
  viewport.SetLanguageContractView(MarkdownLists());
  viewport.MoveCursorTo(0, 5);
  viewport.InsertNewline();
  Expect(viewport.cursor_line() == 1 && viewport.cursor_column() == 2, "the caret lands after the new marker");
  viewport.Undo();
  Expect(JoinLines(viewport) == "- one\n", "one undo takes it back: " + JoinLines(viewport));
}

void TestEveryCaretContinuesItsOwnList() {
  TextViewport viewport;
  viewport.LoadContent("- a\n1. b\n- \n", "/tmp/ec-list-mc.md");
  viewport.SetViewportSize(10, 40);
  viewport.SetLanguageContractView(MarkdownLists());
  viewport.MoveCursorTo(2, 2);
  viewport.SetSecondaryCarets({{0, 3}, {1, 4}});
  viewport.InsertNewline();
  Expect(JoinLines(viewport) == "- a\n- \n1. b\n2. \n\n", "each caret continues or ends its list: " + JoinLines(viewport));
  viewport.Undo();
  Expect(JoinLines(viewport) == "- a\n1. b\n- \n", "in one undo step: " + JoinLines(viewport));
}

struct TabbedList {
  std::string text;
  std::size_t caret_column = 0;
};

TabbedList AfterTab(std::string_view content, std::size_t column, bool soft_tabs = true,
                    LanguageContractView contract = MarkdownLists()) {
  TextViewport viewport;
  viewport.LoadContent(std::string(content), "/tmp/ec-list-tab.md");
  viewport.SetViewportSize(10, 40);
  viewport.SetLanguageContractView(contract);
  viewport.SetSoftTabs(soft_tabs);
  viewport.SetIndentWidth(2);
  viewport.MoveCursorTo(0, column);
  viewport.InsertTab();
  return TabbedList{JoinLines(viewport), viewport.cursor_column()};
}

void TestTabNestsAListItemFromRightAfterItsMarker() {
  const TabbedList bullet = AfterTab("- one\n", 2);
  Expect(bullet.text == "  - one\n" && bullet.caret_column == 4,
         "Tab after a bullet's marker nests the item, the caret after the marker: " + bullet.text);
  Expect(AfterTab("- \n", 2).text == "  - \n", "a freshly continued empty item nests too");
  Expect(AfterTab("- [ ] task\n", 6).text == "  - [ ] task\n", "after a task's box the task nests with its box");
  const TabbedList ordered = AfterTab("3. three\n", 3);
  Expect(ordered.text == "  1. three\n" && ordered.caret_column == 5,
         "a nested ordered item restarts at 1: " + ordered.text);
  Expect(AfterTab("  * deep\n", 4).text == "    * deep\n", "a nested item nests one step further");
  Expect(AfterTab("- one\n", 2, false).text == "\t- one\n", "with hard tabs the step is a tab");
  Expect(AfterTab("- one\n", 5).text == "- one \n", "Tab elsewhere in the item inserts its spaces");
  Expect(AfterTab("- one\n", 1).text == "-  one\n", "and so does Tab inside the marker");
  LanguageContractView off = MarkdownLists();
  off.smart_indent_enabled = false;
  Expect(AfterTab("- one\n", 2, true, off).text == "-   one\n", "with smart indent off Tab only inserts spaces");
}

struct OutdentedList {
  std::string text;
  std::size_t caret_column = 0;
};

OutdentedList AfterOutdent(std::string_view content, std::size_t line, std::size_t column) {
  TextViewport viewport;
  viewport.LoadContent(std::string(content), "/tmp/ec-list-outdent.md");
  viewport.SetViewportSize(10, 40);
  viewport.SetLanguageContractView(MarkdownLists());
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(2);
  viewport.MoveCursorTo(line, column);
  (void)microide::editor::OutdentSelection(viewport);
  return OutdentedList{JoinLines(viewport), viewport.cursor_column()};
}

void TestAMovedNumberedItemTakesTheNumberAfterItsSiblingAtTheNewLevel() {
  const OutdentedList unnested = AfterOutdent("1. first\n2. second\n  1. sub\n  2. \n", 3, 5);
  Expect(unnested.text == "1. first\n2. second\n  1. sub\n3. \n" && unnested.caret_column == 3,
         "Shift+Tab takes the number after the previous sibling at the new level: " + unnested.text);
  Expect(AfterOutdent("  4. only\n", 0, 5).text == "1. only\n", "with no sibling before it, the item becomes 1");
  Expect(AfterOutdent("1. a\n  1. b\n2. c\n", 1, 5).text == "1. a\n2. b\n2. c\n",
         "other lines are never renumbered");
  const OutdentedList mid_text = AfterOutdent("1. a\n  1. bee\n", 1, 7);
  Expect(mid_text.text == "1. a\n2. bee\n" && mid_text.caret_column == 5,
         "from inside the text the caret keeps its place in the text: " + mid_text.text);
  Expect(AfterOutdent("1. a\n  - x\n", 1, 4).text == "1. a\n- x\n", "a bullet only loses its indent");
  Expect(AfterOutdent("1. a\n\n  5. b\n", 2, 5).text == "1. a\n\n2. b\n", "a blank line keeps the list");
  Expect(AfterOutdent("- a\n  1. b\n", 1, 5).text == "- a\n1. b\n", "a bullet sibling starts the count at 1");

  Expect(AfterTab("1. a\n", 3).text == "  1. a\n", "nesting with no sibling at the new level gives 1");
  TextViewport viewport;
  viewport.LoadContent("1. a\n  1. x\n2. b\n", "/tmp/ec-list-tab-sibling.md");
  viewport.SetViewportSize(10, 40);
  viewport.SetLanguageContractView(MarkdownLists());
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(2);
  viewport.MoveCursorTo(2, 3);
  viewport.InsertTab();
  Expect(JoinLines(viewport) == "1. a\n  1. x\n  2. b\n",
         "Tab follows the same rule: the nested item continues its new siblings: " + JoinLines(viewport));
}

void TestUnnestingIsOneUndoStep() {
  TextViewport viewport;
  viewport.LoadContent("1. a\n  1. b\n", "/tmp/ec-list-outdent-undo.md");
  viewport.SetViewportSize(10, 40);
  viewport.SetLanguageContractView(MarkdownLists());
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(2);
  viewport.MoveCursorTo(1, 5);
  (void)microide::editor::OutdentSelection(viewport);
  Expect(JoinLines(viewport) == "1. a\n2. b\n", "Shift+Tab un-nests the item: " + JoinLines(viewport));
  viewport.Undo();
  Expect(JoinLines(viewport) == "1. a\n  1. b\n", "one undo takes it back: " + JoinLines(viewport));
}

void TestTabNestingIsOneUndoStep() {
  TextViewport viewport;
  viewport.LoadContent("1. one\n", "/tmp/ec-list-tab-undo.md");
  viewport.SetViewportSize(10, 40);
  viewport.SetLanguageContractView(MarkdownLists());
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(2);
  viewport.MoveCursorTo(0, 3);
  viewport.InsertTab();
  Expect(JoinLines(viewport) == "  1. one\n", "Tab nests the item: " + JoinLines(viewport));
  viewport.Undo();
  Expect(JoinLines(viewport) == "1. one\n" && viewport.cursor_column() == 3,
         "one undo takes the nesting back, the caret after the marker: " + JoinLines(viewport));
}

void TestEveryCaretNestsItsOwnItem() {
  TextViewport viewport;
  viewport.LoadContent("- a\n2. b\nplain\n", "/tmp/ec-list-tab-mc.md");
  viewport.SetViewportSize(10, 40);
  viewport.SetLanguageContractView(MarkdownLists());
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(2);
  viewport.MoveCursorTo(0, 2);
  viewport.SetSecondaryCarets({{1, 3}, {2, 0}});
  viewport.InsertTab();
  Expect(JoinLines(viewport) == "  - a\n  1. b\n  plain\n",
         "each caret after a marker nests its item, any other caret inserts its spaces: " + JoinLines(viewport));
  viewport.Undo();
  Expect(JoinLines(viewport) == "- a\n2. b\nplain\n", "in one undo step: " + JoinLines(viewport));
}

struct TabbedCarets {
  std::string text;
  std::vector<TextPosition> carets;
};

std::vector<TextPosition> SortedDistinct(std::vector<TextPosition> carets) {
  std::sort(carets.begin(), carets.end(), [](const TextPosition& a, const TextPosition& b) {
    return a.line != b.line ? a.line < b.line : a.column < b.column;
  });
  carets.erase(std::unique(carets.begin(), carets.end()), carets.end());
  return carets;
}

TextViewport ListViewport(std::string_view content, bool soft_tabs, std::size_t indent_width) {
  TextViewport viewport;
  viewport.LoadContent(std::string(content), "/tmp/ec-list-tab-carets.md");
  viewport.SetViewportSize(10, 40);
  viewport.SetLanguageContractView(MarkdownLists());
  viewport.SetSoftTabs(soft_tabs);
  viewport.SetIndentWidth(indent_width);
  return viewport;
}

TabbedCarets TabAtEveryCaretAtOnce(std::string_view content, const std::vector<TextPosition>& carets, bool soft_tabs,
                                   std::size_t indent_width) {
  TextViewport viewport = ListViewport(content, soft_tabs, indent_width);
  viewport.MoveCursorTo(carets.front().line, carets.front().column);
  viewport.SetSecondaryCarets(std::vector<TextPosition>(carets.begin() + 1, carets.end()));
  viewport.InsertTab();
  std::vector<TextPosition> after = viewport.secondary_carets();
  after.push_back(TextPosition{viewport.cursor_line(), viewport.cursor_column()});
  return TabbedCarets{JoinLines(viewport), SortedDistinct(std::move(after))};
}

std::size_t ColumnFollowingItsText(std::size_t column, std::string_view prefix, std::string_view nested_prefix,
                                   std::size_t step) {
  if (column == 0) {
    return 0;
  }
  const std::string_view moved = nested_prefix.substr(step);
  std::size_t head = 0;
  while (head < prefix.size() && head < moved.size() && prefix[head] == moved[head]) {
    ++head;
  }
  std::size_t tail = 0;
  while (head + tail < prefix.size() && head + tail < moved.size() &&
         prefix[prefix.size() - tail - 1] == moved[moved.size() - tail - 1]) {
    ++tail;
  }
  if (column <= head) {
    return step + column;
  }
  const std::size_t changed_to = prefix.size() - tail;
  const std::size_t nested_changed_to = moved.size() - tail;
  return step + (column >= changed_to ? nested_changed_to + (column - changed_to) : nested_changed_to);
}

TabbedCarets TabCaretByCaretFromTheBottomUp(std::string_view content, std::vector<TextPosition> pending,
                                            bool soft_tabs, std::size_t indent_width) {
  TextViewport viewport = ListViewport(content, soft_tabs, indent_width);
  const std::size_t step = soft_tabs ? indent_width : 1;
  pending = SortedDistinct(std::move(pending));
  std::vector<TextPosition> done;
  while (!pending.empty()) {
    const TextPosition caret = pending.back();
    pending.pop_back();
    const std::string before = viewport.lines()[caret.line];
    viewport.SetSecondaryCarets({});
    viewport.MoveCursorTo(caret.line, caret.column);
    viewport.InsertTab();
    const std::string after = viewport.lines()[caret.line];
    const TextPosition landed{viewport.cursor_line(), viewport.cursor_column()};
    const bool nested = after.compare(0, caret.column, before, 0, caret.column) != 0;
    for (TextPosition& earlier : pending) {
      if (nested && earlier.line == caret.line) {
        earlier.column = ColumnFollowingItsText(earlier.column, std::string_view(before).substr(0, caret.column),
                                                std::string_view(after).substr(0, landed.column), step);
      }
    }
    pending = SortedDistinct(std::move(pending));
    for (TextPosition& later : done) {
      if (later.line == caret.line) {
        later.column += after.size() - before.size();
      }
    }
    done.push_back(landed);
  }
  return TabbedCarets{JoinLines(viewport), SortedDistinct(std::move(done))};
}

std::string Describe(const TabbedCarets& tabbed) {
  std::string out = "'" + tabbed.text + "'";
  for (const TextPosition& caret : tabbed.carets) {
    out += " (" + std::to_string(caret.line) + "," + std::to_string(caret.column) + ")";
  }
  return out;
}

void TestACaretInsideAListMarkerAndOneAfterItTabLikeOneAfterTheOther() {
  const std::vector<TextPosition> carets{{0, 1}, {0, 2}};
  const TabbedCarets at_once = TabAtEveryCaretAtOnce("- one", carets, true, 2);
  const TabbedCarets in_turn = TabCaretByCaretFromTheBottomUp("- one", carets, true, 2);
  Expect(in_turn.text == "  -  one", "fixture: the item nests and the marker gains a space: " + Describe(in_turn));
  Expect(at_once.text == in_turn.text && at_once.carets == in_turn.carets,
         "Tab at both carets is Tab at each from the bottom up: " + Describe(at_once) + " against " +
             Describe(in_turn));
  const std::vector<TextPosition> in_the_ordinal{{1, 0}, {1, 1}, {1, 2}, {1, 4}};
  const std::string_view renumbered = "1. a\n12. b";
  const TabbedCarets ordinal_at_once = TabAtEveryCaretAtOnce(renumbered, in_the_ordinal, true, 4);
  const TabbedCarets ordinal_in_turn = TabCaretByCaretFromTheBottomUp(renumbered, in_the_ordinal, true, 4);
  Expect(ordinal_at_once.text == ordinal_in_turn.text && ordinal_at_once.carets == ordinal_in_turn.carets,
         "also with carets inside an ordinal the nesting renumbers: " + Describe(ordinal_at_once) + " against " +
             Describe(ordinal_in_turn));
}

void TestTabAtRandomCaretsOnListLinesIsTabCaretByCaretFromTheBottomUp() {
  const std::vector<std::string_view> lines{"- one",      "  * deep",  "3. three", "12. twelve", "- [ ] task",
                                            "plain text", "\t- tabbed", "1. a",     "123. big",   "",
                                            "  7) seven", "+ plus",     "-  wide"};
  std::mt19937 rng(20261227u);
  const auto below = [&rng](std::size_t bound) { return static_cast<std::size_t>(rng() % bound); };
  for (int round = 0; round < 3000; ++round) {
    std::vector<std::string_view> document(2 + below(4));
    std::string content;
    for (std::size_t i = 0; i < document.size(); ++i) {
      document[i] = lines[below(lines.size())];
      content += (i == 0 ? "" : "\n");
      content += document[i];
    }
    std::vector<TextPosition> carets(2 + below(5));
    for (TextPosition& caret : carets) {
      caret.line = below(document.size());
      caret.column = below(document[caret.line].size() + 1);
    }
    carets = SortedDistinct(std::move(carets));
    if (carets.size() < 2) {
      continue;
    }
    const bool soft_tabs = below(4) != 0;
    const std::size_t indent_width = below(2) == 0 ? 2 : 4;
    const TabbedCarets at_once = TabAtEveryCaretAtOnce(content, carets, soft_tabs, indent_width);
    const TabbedCarets in_turn = TabCaretByCaretFromTheBottomUp(content, carets, soft_tabs, indent_width);
    if (at_once.text != in_turn.text || at_once.carets != in_turn.carets) {
      Expect(false, "round " + std::to_string(round) + (soft_tabs ? " soft " : " hard ") +
                        std::to_string(indent_width) + " '" + content + "' carets " +
                        Describe(TabbedCarets{"", carets}) + ": at once " + Describe(at_once) + ", in turn " +
                        Describe(in_turn));
      return;
    }
  }
}

std::vector<SelectionRange> TabSitesOf(const TextViewport& viewport) {
  const TextPosition caret{viewport.cursor_line(), viewport.cursor_column()};
  std::vector<SelectionRange> sites{viewport.selection_range().value_or(SelectionRange{caret, caret})};
  for (const auto& secondary : viewport.secondary_caret_range_view()) {
    sites.push_back(SelectionRange{secondary.selection_anchor.value_or(secondary.position), secondary.position});
  }
  const auto key = [](const SelectionRange& site) {
    return std::tuple{site.start.line, site.start.column, site.end.line, site.end.column};
  };
  std::sort(sites.begin(), sites.end(),
            [&](const SelectionRange& a, const SelectionRange& b) { return key(a) < key(b); });
  return sites;
}

TabbedCarets TabSiteBySiteFromTheBottomUp(std::string_view content, std::vector<SelectionRange> pending,
                                          bool soft_tabs, std::size_t indent_width) {
  TextViewport viewport = ListViewport(content, soft_tabs, indent_width);
  const std::size_t step = soft_tabs ? indent_width : 1;
  std::vector<TextPosition> done;
  while (!pending.empty()) {
    const SelectionRange site = pending.back();
    pending.pop_back();
    const std::string before = viewport.lines()[site.end.line];
    viewport.SetSecondaryCarets({});
    viewport.MoveCursorTo(site.start.line, site.start.column);
    if (!(site.start == site.end)) {
      viewport.MoveCursorTo(site.end.line, site.end.column, true);
    }
    viewport.InsertTab();
    const TextPosition landed{viewport.cursor_line(), viewport.cursor_column()};
    const std::string after = viewport.lines()[landed.line];
    if (site.start == site.end && after.compare(0, site.end.column, before, 0, site.end.column) != 0) {
      const std::string_view prefix = std::string_view(before).substr(0, site.end.column);
      const std::string_view nested_prefix = std::string_view(after).substr(0, landed.column);
      for (SelectionRange& earlier : pending) {
        for (TextPosition* position : {&earlier.start, &earlier.end}) {
          if (position->line == site.end.line) {
            position->column = ColumnFollowingItsText(position->column, prefix, nested_prefix, step);
          }
        }
      }
      pending.erase(std::unique(pending.begin(), pending.end()), pending.end());
    }
    for (TextPosition& later : done) {
      later.column = later.line == site.end.line ? later.column - site.end.column + landed.column : later.column;
      later.line -= site.end.line - site.start.line;
    }
    done.push_back(landed);
  }
  return TabbedCarets{JoinLines(viewport), SortedDistinct(std::move(done))};
}

TextViewport ListViewportWithSites(std::string_view content, const std::vector<SelectionRange>& sites, bool soft_tabs,
                                   std::size_t indent_width) {
  TextViewport viewport = ListViewport(content, soft_tabs, indent_width);
  viewport.MoveCursorTo(sites.front().start.line, sites.front().start.column);
  if (!(sites.front().start == sites.front().end)) {
    viewport.MoveCursorTo(sites.front().end.line, sites.front().end.column, true);
  }
  viewport.SetSecondaryCaretsWithRanges(std::span(sites).subspan(1));
  return viewport;
}

TabbedCarets TabAtOnce(TextViewport& viewport) {
  viewport.InsertTab();
  std::vector<TextPosition> after = viewport.secondary_carets();
  after.push_back(TextPosition{viewport.cursor_line(), viewport.cursor_column()});
  return TabbedCarets{JoinLines(viewport), SortedDistinct(std::move(after))};
}

void TestACaretThatNestsAnItemAndASelectionInItsMarkerTabLikeOneAfterTheOther() {
  const std::vector<SelectionRange> sites{{{0, 0}, {0, 1}}, {{0, 2}, {0, 2}}};
  TextViewport viewport = ListViewportWithSites("- one", sites, true, 2);
  const TabbedCarets in_turn = TabSiteBySiteFromTheBottomUp("- one", sites, true, 2);
  Expect(in_turn.text == "   one", "fixture: the item nests, then its indent and marker give way to a tab: " +
                                       Describe(in_turn));
  const TabbedCarets at_once = TabAtOnce(viewport);
  Expect(at_once.text == in_turn.text && at_once.carets == in_turn.carets,
         "Tab at both is Tab at each from the bottom up: " + Describe(at_once) + " against " + Describe(in_turn));
}

void TestTabAtRandomCaretsAndSelectionsOnListLinesIsTabSiteBySiteFromTheBottomUp() {
  const std::vector<std::string_view> lines{"- one",      "  * deep",  "3. three", "12. twelve", "- [ ] task",
                                            "plain text", "\t- tabbed", "1. a",     "123. big",   "",
                                            "  7) seven", "+ plus",     "-  wide"};
  std::mt19937 rng(20261229u);
  const auto below = [&rng](std::size_t bound) { return static_cast<std::size_t>(rng() % bound); };
  int shared_lines = 0;
  for (int round = 0; round < 6000; ++round) {
    std::vector<std::string_view> document(1 + below(4));
    std::string content;
    for (std::size_t i = 0; i < document.size(); ++i) {
      document[i] = lines[below(lines.size())];
      content += (i == 0 ? "" : "\n");
      content += document[i];
    }
    std::vector<TextPosition> points(2 + below(6));
    for (TextPosition& point : points) {
      point.line = below(document.size());
      point.column = below(std::min<std::size_t>(document[point.line].size(), 8) + 1);
    }
    points = SortedDistinct(std::move(points));
    std::vector<SelectionRange> asked;
    for (std::size_t i = 0; i < points.size(); ++i) {
      const bool selects = i + 1 < points.size() && below(2) == 0;
      asked.push_back(SelectionRange{points[i], selects ? points[i + 1] : points[i]});
      i += selects && below(3) != 0 ? 1 : 0;
    }
    if (asked.size() < 2) {
      continue;
    }
    const bool soft_tabs = below(4) != 0;
    const std::size_t indent_width = below(2) == 0 ? 2 : 4;
    TextViewport viewport = ListViewportWithSites(content, asked, soft_tabs, indent_width);
    const std::vector<SelectionRange> sites = TabSitesOf(viewport);
    for (std::size_t i = 1; i < sites.size(); ++i) {
      const bool mixed = (sites[i].start == sites[i].end) != (sites[i - 1].start == sites[i - 1].end);
      shared_lines += mixed && sites[i].start.line == sites[i - 1].end.line ? 1 : 0;
    }
    const TabbedCarets in_turn = TabSiteBySiteFromTheBottomUp(content, sites, soft_tabs, indent_width);
    const TabbedCarets at_once = TabAtOnce(viewport);
    if (at_once.text != in_turn.text || at_once.carets != in_turn.carets) {
      std::string described;
      for (const SelectionRange& site : sites) {
        described += Describe(TabbedCarets{"", {site.start, site.end}}) + ";";
      }
      Expect(false, "round " + std::to_string(round) + (soft_tabs ? " soft " : " hard ") +
                        std::to_string(indent_width) + " '" + content + "' sites " + described + " at once " +
                        Describe(at_once) + ", in turn " + Describe(in_turn));
      return;
    }
    viewport.Undo();
    Expect(JoinLines(viewport) == content, "one undo brings the text back, round " + std::to_string(round));
  }
  Expect(shared_lines > 1000, "fixture: carets and selections share lines: " + std::to_string(shared_lines));
}

void TestListsContinueOnlyWhereTheLanguageAsksAndSmartIndentIsOn() {
  TextViewport viewport;
  viewport.LoadContent("- one\n", "/tmp/ec-list-off.md");
  viewport.SetViewportSize(10, 40);
  LanguageContractView off = MarkdownLists();
  off.smart_indent_enabled = false;
  viewport.SetLanguageContractView(off);
  viewport.MoveCursorTo(0, 5);
  viewport.InsertNewline();
  Expect(JoinLines(viewport) == "- one\n\n", "smart indent off continues nothing: " + JoinLines(viewport));
  TextViewport code;
  code.LoadContent("- one\n", "/tmp/ec-list-code.txt");
  code.SetViewportSize(10, 40);
  LanguageContractView plain;
  plain.smart_indent_enabled = true;
  code.SetLanguageContractView(plain);
  code.MoveCursorTo(0, 5);
  code.InsertNewline();
  Expect(JoinLines(code) == "- one\n\n", "a language without lists continues nothing: " + JoinLines(code));
}

void TestMultiCaretBackspaceMergesAnErasedPairWithTheCaretAfterIt() {
  TextViewport viewport;
  viewport.LoadContent("\"\"\n", "/tmp/ec-mc-bs-pair.md");
  viewport.SetViewportSize(10, 40);
  LanguageContractView pairs;
  pairs.auto_close_pairs = {{"\"", "\""}};
  pairs.auto_close_enabled = true;
  viewport.SetLanguageContractView(pairs);
  viewport.MoveCursorTo(0, 2);
  viewport.SetSecondaryCarets({{0, 1}});

  viewport.Backspace();
  Expect(JoinLines(viewport) == "\n", "the pair and the quote after it go once: " + JoinLines(viewport));
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 0 && viewport.secondary_carets().empty(),
         "the two carets meet at the start of the erased range as one");
  viewport.Undo();
  Expect(JoinLines(viewport) == "\"\"\n", "undo brings both quotes back: " + JoinLines(viewport));
}

void TestMultiCaretBackspaceLeavesEveryCaretInsideTheDocument() {
  for (const std::string& content : {std::string(""), std::string("\n"), std::string("\n\n"), std::string("a\n"),
                                    std::string("\na"), std::string("\n\n\n"), std::string("a\nb"),
                                    std::string("ab\n\nc"), std::string("\"\"\n"), std::string("\"\""),
                                    std::string("()\n"), std::string("    x\n")}) {
    TextViewport probe;
    probe.LoadContent(content, "/tmp/ec-mc-bs-bounds.md");
    std::vector<TextPosition> positions;
    for (std::size_t line = 0; line < probe.lines().LineCount(); ++line) {
      for (std::size_t column = 0; column <= probe.lines().LineLength(line); ++column) {
        positions.push_back({line, column});
      }
    }
    for (const TextPosition primary : positions) {
      for (const TextPosition secondary : positions) {
        if (primary.line == secondary.line && primary.column == secondary.column) {
          continue;
        }
        for (int presses = 1; presses <= 3; ++presses) {
          TextViewport viewport;
          viewport.LoadContent(content, "/tmp/ec-mc-bs-bounds.md");
          viewport.SetViewportSize(10, 40);
          LanguageContractView pairs;
          pairs.auto_close_pairs = {{"(", ")"}, {"\"", "\""}};
          pairs.auto_close_enabled = true;
          viewport.SetLanguageContractView(pairs);
          viewport.MoveCursorTo(primary.line, primary.column);
          viewport.SetSecondaryCarets({secondary});
          for (int press = 0; press < presses; ++press) {
            viewport.Backspace();
          }
          std::vector<TextPosition> carets = viewport.secondary_carets();
          carets.push_back({viewport.cursor_line(), viewport.cursor_column()});
          for (const TextPosition caret : carets) {
            const bool inside = caret.line < viewport.lines().LineCount() &&
                                caret.column <= viewport.lines().LineLength(caret.line);
            Expect(inside, "content '" + content + "' carets " + std::to_string(primary.line) + ":" +
                               std::to_string(primary.column) + " and " + std::to_string(secondary.line) + ":" +
                               std::to_string(secondary.column) + ", " + std::to_string(presses) +
                               " Backspace(s): a caret is left at " + std::to_string(caret.line) + ":" +
                               std::to_string(caret.column) + " in " +
                               std::to_string(viewport.lines().LineCount()) +
                               " line(s); one caret's erase reached into another's (QA monkey: a Backspace with a "
                               "caret inside an auto-closed pair and one after it)");
          }
        }
      }
    }
  }
}

FoldingModel::ComputeOptions CStyleFoldOptions() {
  FoldingModel::ComputeOptions options;
  options.bracket_pairs = {{'{', '}'}};
  options.use_indent_source = true;
  options.tab_size = 4;
  return options;
}

void TestTurningSoftWrapOnWrapsTheFileOnce() {
  TextViewport viewport;
  viewport.LoadContent("head\naaaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbb\ntail\n", "/tmp/ec-wrap-once.txt");
  viewport.SetViewportSize(20, 8);
  const CounterDelta rebuilds(util::PerfCounterId::EditorEnsureWrappedRowLayoutsRebuilds);
  viewport.SetSoftWrap(true);
  Expect(viewport.VisualRowForLine(2) > 2, "the long line wraps");
  Expect(rebuilds() == 1, "the rows are laid out once, not " + std::to_string(rebuilds()) + " times");
}

void TestCollapsedFoldRemovesEveryWrappedRowOfItsBody() {
  TextViewport viewport;
  viewport.LoadContent(
      "head\n"
      "f() {\n"
      "  aaaaaaaaaaaaaaaaaaaa;\n"
      "  b();\n"
      "}\n"
      "tail\n",
      "/tmp/ec-fold-wrap.cpp");
  viewport.SetViewportSize(20, 8);
  viewport.SetSoftWrap(true);

  const std::size_t tail_row_expanded = viewport.VisualRowForLine(5);

  FoldingModel folding_model;
  Expect(folding_model.Compute(viewport.lines().Snapshot(), CStyleFoldOptions()),
         "the fold fixture should compute");
  Expect(folding_model.Collapse(1), "the function fold should collapse");
  viewport.SetFoldingModel(&folding_model);

  const std::size_t tail_row_collapsed = viewport.VisualRowForLine(5);
  Expect(tail_row_collapsed < tail_row_expanded,
         "collapsing a fold must pull the following line up");

  for (const std::size_t line : {std::size_t{2}, std::size_t{3}, std::size_t{4}}) {
    Expect(folding_model.IsLineHidden(line),
           "line " + std::to_string(line) + " is inside the collapsed fold and must be hidden");
  }
  Expect(!folding_model.IsLineHidden(1) && !folding_model.IsLineHidden(5),
         "the opener and the line after the fold stay visible");

  const std::size_t opener_row = viewport.VisualRowForLine(1);
  Expect(tail_row_collapsed == opener_row + 1,
         "the line after a collapsed fold follows its opener with no gap, got row " +
             std::to_string(tail_row_collapsed) + " after opener row " +
             std::to_string(opener_row));
  Expect(tail_row_expanded - tail_row_collapsed >= 4,
         "collapsing must remove every wrapped row of the body, removed only " +
             std::to_string(tail_row_expanded - tail_row_collapsed));
}

void TestTypingBesideAClosedFoldLaysOutOnlyTheEditedLine() {
  for (const bool wrap : {false, true}) {
    TextViewport viewport;
    viewport.LoadContent("head\nf() {\n  a();\n  b();\n}\nmiddle\ng() {\n  c();\n}\ntail\n", "/tmp/ec-fold-typing.cpp");
    viewport.SetViewportSize(20, 8);
    viewport.SetSoftWrap(wrap);
    FoldingModel folding_model;
    Expect(folding_model.Compute(viewport.lines().Snapshot(), CStyleFoldOptions()) && folding_model.Collapse(1) &&
               folding_model.Collapse(6),
           "both functions are folded");
    viewport.SetFoldingModel(&folding_model);
    (void)viewport.VisualRowForLine(9);
    std::uint64_t rebuilt = 0;
    const auto settles = [&](const std::string& what, const auto& key) {
      const CounterDelta rebuilds(util::PerfCounterId::EditorEnsureWrappedRowLayoutsRebuilds);
      key();
      (void)viewport.VisualRowForLine(9);
      rebuilt += rebuilds();
      const std::string stale = viewport.VerifyDerivedCachesForTesting();
      Expect(stale.empty(), what + (wrap ? " with wrap: " : " without wrap: ") + stale);
    };
    for (const std::size_t line : {0, 1, 5, 6, 9}) {
      viewport.MoveCursorTo(line, 0);
      for (int typed = 0; typed < 30; ++typed) {
        settles("typed on line " + std::to_string(line), [&] { viewport.InsertText(typed % 5 == 4 ? " " : "x"); });
      }
      for (int erased = 0; erased < 30; ++erased) {
        settles("erased on line " + std::to_string(line), [&] { viewport.Backspace(); });
      }
    }
    Expect(rebuilt == 0, "no key lays out the whole file again, " + std::to_string(rebuilt) + " did");
  }
}

void TestVisualRowsStayMonotonicAcrossAFoldUnderWrap() {
  TextViewport viewport;
  viewport.LoadContent(
      "head\n"
      "void f() {\n"
      "  aaaaaaaaaaaaaaaaaaaa;\n"
      "  void g() {\n"
      "    bbbbbbbbbbbbbbbbbbbb;\n"
      "  }\n"
      "}\n"
      "tail is also a fairly long line here\n",
      "/tmp/ec-fold-monotonic.cpp");
  viewport.SetViewportSize(30, 9);
  viewport.SetSoftWrap(true);

  FoldingModel folding_model;
  Expect(folding_model.Compute(viewport.lines().Snapshot(), CStyleFoldOptions()),
         "the nested fold fixture should compute");
  Expect(folding_model.Collapse(3), "the inner fold should collapse");
  viewport.SetFoldingModel(&folding_model);

  std::size_t previous_row = 0;
  bool first = true;
  for (std::size_t line = 0; line < viewport.lines().size(); ++line) {
    const std::size_t row = viewport.VisualRowForLine(line);
    if (folding_model.IsLineHidden(line)) {
      continue;
    }
    if (!first) {
      Expect(row > previous_row,
             "visible line " + std::to_string(line) + " should sit below the one before it, row " +
                 std::to_string(row) + " after " + std::to_string(previous_row));
    }
    first = false;
    previous_row = row;
  }

  Expect(folding_model.Collapse(1), "the outer fold should collapse as well");
  viewport.SetFoldingModel(nullptr);
  viewport.SetFoldingModel(&folding_model);
  previous_row = 0;
  first = true;
  for (std::size_t line = 0; line < viewport.lines().size(); ++line) {
    if (folding_model.IsLineHidden(line)) continue;
    const std::size_t row = viewport.VisualRowForLine(line);
    if (!first) {
      Expect(row > previous_row,
             "nested collapse reordered visible line " + std::to_string(line));
    }
    first = false;
    previous_row = row;
  }
}

void TestMultiCaretEditAcrossACollapsedFoldKeepsBothCarets() {
  TextViewport viewport;
  viewport.LoadContent("head\nvoid f() {\n  a();\n}\ntail\n", "/tmp/ec-fold-mc-edit.cpp");
  viewport.SetViewportSize(20, 40);

  FoldingModel folding_model;
  Expect(folding_model.Compute(viewport.lines().Snapshot(), CStyleFoldOptions()),
         "the fold fixture should compute");
  Expect(folding_model.Collapse(1), "the function fold should collapse");
  viewport.SetFoldingModel(&folding_model);

  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{4, 0}});
  viewport.InsertText("X");

  Expect(viewport.lines()[0] == "Xhead" && viewport.lines()[4] == "Xtail",
         std::string("both carets should have inserted: ") + JoinLines(viewport));
  Expect(viewport.lines()[2] == "  a();",
         "the hidden body must be untouched by an edit outside it");
  Expect(viewport.secondary_carets().size() == 1,
         std::string("the caret past the fold should survive: ") + CaretDump(viewport));
}

void TestDeletingAcrossACollapsedFoldRemovesTheHiddenLines() {
  TextViewport viewport;
  viewport.LoadContent("head\nvoid f() {\n  a();\n}\ntail\n", "/tmp/ec-fold-delete.cpp");
  viewport.SetViewportSize(20, 40);

  FoldingModel folding_model;
  Expect(folding_model.Compute(viewport.lines().Snapshot(), CStyleFoldOptions()),
         "the fold fixture should compute");
  Expect(folding_model.Collapse(1), "the function fold should collapse");
  viewport.SetFoldingModel(&folding_model);

  viewport.MoveCursorTo(0, 4);
  viewport.MoveCursorTo(4, 0, true);
  Expect(viewport.DeleteSelectedText(), "the selection across the fold should delete");
  Expect(JoinLines(viewport) == "headtail\n",
         std::string("the hidden body should go with the selection: ") + JoinLines(viewport));
}

void TestSortLinesDescending() {
  TextViewport viewport;
  viewport.LoadContent("b\nd\na\nc\n", "/tmp/ec-sort-desc.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(3, 1, true);
  Expect(microide::editor::SortLines(viewport, false), "sort should report a change");
  Expect(JoinLines(viewport) == "d\nc\nb\na\n",
         std::string("descending sort, got: ") + JoinLines(viewport));
}

void TestSortLinesTwoDisjointRegions() {
  TextViewport viewport;
  viewport.LoadContent("b\na\nZZ\nYY\nd\nc\n", "/tmp/ec-sort-two.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(1, 1, true);
  std::vector<SelectionRange> ranges = {SelectionRange{TextPosition{4, 0}, TextPosition{5, 1}}};
  viewport.SetSecondaryCaretsWithRanges(ranges);
  Expect(microide::editor::SortLines(viewport, true), "two-region sort changes");
  Expect(JoinLines(viewport) == "a\nb\nZZ\nYY\nc\nd\n",
         std::string("each region sorts alone, got: ") + JoinLines(viewport));
}

void TestToggleLineCommentMixedRegionCommentsAll() {
  TextViewport viewport;
  viewport.LoadContent("// a\nb\n// c\n", "/tmp/ec-mixed-comment.cpp");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(2, 4, true);
  Expect(microide::editor::ToggleLineComment(viewport, "//"), "mixed toggle changes");
  Expect(JoinLines(viewport) == "// // a\n// b\n// // c\n",
         std::string("mixed region should comment every line, got: ") + JoinLines(viewport));
}

void TestCopyLinesUpWithAdjacentCarets() {
  TextViewport viewport;
  viewport.LoadContent("a\nb\nc\nd\n", "/tmp/ec-copy-adj.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(1, 0);
  viewport.SetSecondaryCarets({{2, 0}});
  Expect(microide::editor::CopyLines(viewport, false), "copy lines up changes");
  Expect(JoinLines(viewport) == "a\nb\nc\nb\nc\nd\n",
         std::string("adjacent carets duplicate the merged region once, got: ") +
             JoinLines(viewport));
}

void TestBoxSelectionAcrossATabKeepsTheRectangle() {
  TextViewport viewport;
  viewport.LoadContent("\tabcd\n    abcd\n", "/tmp/ec-box-tab.txt");
  viewport.SetViewportSize(10, 40);
  viewport.SetTabSize(4);
  viewport.SetBoxSelectionVisual(0, 4, 1, 6);
  Expect(viewport.secondary_carets().size() == 1,
         "the box should put a ranged caret on the second line");
  viewport.InsertText("X");
  Expect(JoinLines(viewport) == "\tXcd\n    Xcd\n",
         std::string("box typing replaces the same visual slice, got: ") + JoinLines(viewport));
}

void TestBoxSelectionTypingUndoRestores() {
  TextViewport viewport;
  viewport.LoadContent("abcdef\nabcdef\nabcdef\n", "/tmp/ec-box-undo.txt");
  viewport.SetViewportSize(10, 40);
  viewport.SetBoxSelection(TextPosition{0, 1}, TextPosition{2, 3});
  viewport.InsertText("Z");
  Expect(JoinLines(viewport) == "aZdef\naZdef\naZdef\n",
         std::string("box typing, got: ") + JoinLines(viewport));
  Expect(viewport.Undo(), "box typing undoes as one step");
  Expect(JoinLines(viewport) == "abcdef\nabcdef\nabcdef\n",
         std::string("undo restores, got: ") + JoinLines(viewport));
}

void TestOutdentMixedTabAndSpaces() {
  TextViewport viewport;
  viewport.LoadContent("\tone\n    two\n  three\n", "/tmp/ec-outdent-mixed.txt");
  viewport.SetViewportSize(10, 40);
  viewport.SetIndentWidth(4);
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(2, 7, true);
  Expect(microide::editor::OutdentSelection(viewport), "outdent changes");
  Expect(JoinLines(viewport) == "one\ntwo\nthree\n",
         std::string("each line loses one indent unit, got: ") + JoinLines(viewport));
}

void TestSelectWordAtCursorOnWhitespaceRun() {
  TextViewport viewport;
  viewport.LoadContent("ab    cd\n", "/tmp/ec-word-ws.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 3);
  viewport.SelectWordOrRunAtCursor();
  Expect(viewport.SelectedText() == "    ",
         std::string("whitespace run selects as a word, got: '") + viewport.SelectedText() + "'");
}

void TestDeleteWordForwardAtLineEndJoins() {
  TextViewport viewport;
  viewport.LoadContent("abc\ndef\n", "/tmp/ec-delword-eol.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 3);
  viewport.DeleteWord(1);
  Expect(JoinLines(viewport) == "abcdef\n",
         std::string("VSCode joins the next line, got: ") + JoinLines(viewport));
}


void TestSelectWordAtCursorAtWordEnd() {
  TextViewport viewport;
  viewport.LoadContent("foo bar\n", "/tmp/ec-word-end.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 3);
  viewport.SelectWordAtCursor();
  Expect(viewport.SelectedText() == "foo",
         std::string("caret just past a word selects it, got: '") + viewport.SelectedText() + "'");
}

void TestSelectWordAtCursorAtLineEnd() {
  TextViewport viewport;
  viewport.LoadContent("foo\n", "/tmp/ec-word-lineend.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 3);
  viewport.SelectWordAtCursor();
  Expect(viewport.SelectedText() == "foo",
         std::string("caret at EOL just past a word selects it, got: '") + viewport.SelectedText() + "'");
}

void TestSelectWordAtCursorOnSeparatorRun() {
  TextViewport viewport;
  viewport.LoadContent("a->b\n", "/tmp/ec-word-sep.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 2);
  viewport.SelectWordOrRunAtCursor();
  Expect(viewport.SelectedText() == "->",
         std::string("separator run selects whole, got: '") + viewport.SelectedText() + "'");
}


void TestMultiCaretBareCaretsCopyEveryCaretsLine() {
  TextViewport viewport;
  viewport.LoadContent("alpha\nbeta\ngamma\ndelta\n", "/tmp/ec-mc-line-copy.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(2, 1);
  viewport.SetSecondaryCarets({{0, 1}});

  const auto text = viewport.MultiCaretLineTextForClipboard();
  Expect(text.has_value(), "two bare carets should produce a line aggregate");
  Expect(*text == "alpha\ngamma\n",
         std::string("both lines, in document order, each with its terminator, got: ") + *text);
}

void TestMultiCaretLineCutCapturesWhatItDeletes() {
  TextViewport viewport;
  viewport.LoadContent("alpha\nbeta\ngamma\ndelta\nepsilon\n", "/tmp/ec-mc-line-cut.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(1, 0);
  viewport.SetSecondaryCarets({{3, 0}});

  const auto captured = viewport.MultiCaretLineTextForClipboard();
  Expect(captured.has_value(), "the cut captures a line aggregate");
  const std::string before = JoinLines(viewport);
  Expect(viewport.DeleteCurrentLine(), "the cut deletes");
  const std::string after = JoinLines(viewport);
  Expect(after == "alpha\ngamma\nepsilon\n",
         std::string("only the caret lines go, got: ") + after);

  std::string removed;
  for (const std::string& line : {std::string("beta"), std::string("delta")}) {
    removed += line;
    removed.push_back('\n');
  }
  Expect(*captured == removed,
         std::string("captured text equals the removed lines, got: ") + *captured);
  Expect(before.size() > after.size(), "the buffer actually shrank");
}

void TestMultiCaretLineVerbsExpandACollapsedFold() {
  TextViewport viewport;
  viewport.LoadContent("head {\n  body\n}\ntail\nlast\n", "/tmp/ec-mc-fold-line.txt");
  viewport.SetViewportSize(10, 40);
  FoldingModel folding;
  Expect(folding.Compute(viewport.lines().Snapshot(), CStyleFoldOptions()),
         "the fold fixture should compute");
  Expect(folding.Collapse(0), "the brace fold at line 0 should collapse");
  viewport.SetFoldingModel(&folding);
  Expect(viewport.CollapsedFoldEndAt(0) == 2, "the fold at line 0 covers lines 0..2");

  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{4, 0}});

  const auto captured = viewport.MultiCaretLineTextForClipboard();
  Expect(captured.has_value() && *captured == "head {\n  body\n}\nlast\n",
         std::string("the whole block is captured, not just the opener, got: ") +
             (captured.has_value() ? *captured : std::string("<none>")));

  Expect(viewport.DeleteCurrentLine(), "the multi-caret line delete applies");
  Expect(JoinLines(viewport) == "tail\n",
         std::string("the fold goes whole and the body is not orphaned, got: ") +
             JoinLines(viewport));
}

void TestSingleCaretLineClipboardIsUnchanged() {
  TextViewport viewport;
  viewport.LoadContent("alpha\nbeta\n", "/tmp/ec-single-line-copy.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(1, 2);
  Expect(!viewport.MultiCaretLineTextForClipboard().has_value(),
         "one caret has no multi-caret line aggregate");
  Expect(viewport.CurrentLineTextForClipboard() == "beta\n",
         "the single-caret path still takes the caret's own line");
}


void TestMultiCaretPageUnderWrapStepsVisualRows() {
  TextViewport viewport;
  viewport.LoadContent("aaaaaaaaaaaa\nbbbbbbbbbbbb\ncccccccccccc\ndddddddddddd\n",
                       "/tmp/ec-mc-page-wrap.txt");
  viewport.SetSoftWrap(true);
  viewport.SetViewportSize(4, 8);
  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{1, 0}});

  const std::size_t primary_line_before = viewport.cursor_line();
  viewport.Page(1);

  Expect(viewport.cursor_line() > primary_line_before,
         "the primary caret advanced past its starting line, got line " +
             std::to_string(viewport.cursor_line()));
  Expect(viewport.VisualRowForLine(viewport.cursor_line()) >=
             viewport.VisualRowForLine(primary_line_before) + 2,
         "it advanced by visual rows, not by one logical line");
  Expect(viewport.secondary_carets().size() == 1,
         "the secondary caret survives the page move");
  Expect(viewport.secondary_carets().front().line == viewport.cursor_line() + 1,
         "both carets moved by the same number of rows");
}

void TestMultiCaretPageAtBufferEndDedupes() {
  TextViewport viewport;
  viewport.LoadContent("a\nb\nc\n", "/tmp/ec-mc-page-end.txt");
  viewport.SetViewportSize(4, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{1, 0}});

  viewport.Page(1);
  viewport.Page(1);

  const std::size_t total = viewport.secondary_carets().size() + 1;
  Expect(total <= 2, "carets driven onto the same row collapse, got " + std::to_string(total));
  for (const TextPosition& caret : viewport.secondary_carets()) {
    Expect(!(caret.line == viewport.cursor_line() && caret.column == viewport.cursor_column()),
           "no secondary caret sits exactly on the primary");
  }
}

void TestSelectAllThenTypeUnderWrapLeavesOneCaret() {
  TextViewport viewport;
  viewport.LoadContent("aaaaaaaaaaaa\nbbbbbbbbbbbb\ncccccccccccc\n", "/tmp/ec-wrap-selectall.txt");
  viewport.SetSoftWrap(true);
  viewport.SetViewportSize(6, 8);
  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{1, 0}});

  viewport.SelectAll();
  viewport.InsertText("x");

  Expect(JoinLines(viewport) == "x", std::string("the buffer is replaced, got: ") + JoinLines(viewport));
  Expect(viewport.secondary_carets().empty(), "select-all collapses to a single caret");
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 1,
         "the caret lands after the typed character");
  Expect(viewport.VisualRowForLine(0) == 0 && viewport.VisualRowCount() == 1,
         "the wrap table is rebuilt for the one-line document, rows=" +
             std::to_string(viewport.VisualRowCount()));
}

void TestToggleBlockCommentReachesEveryCaret() {
  TextViewport viewport;
  viewport.LoadContent("aaa();\nbbb();\nccc();\nddd();\n", "/tmp/ec-block-multi.cpp");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 1);
  viewport.SetSecondaryCarets({{2, 1}});

  Expect(microide::editor::ToggleBlockComment(viewport, "/*", "*/"),
         "the toggle should apply");
  Expect(JoinLines(viewport) == "/* aaa(); */\nbbb();\n/* ccc(); */\nddd();\n",
         std::string("both carets' lines should be wrapped, got: ") + JoinLines(viewport));

  Expect(microide::editor::ToggleBlockComment(viewport, "/*", "*/"),
         "the second toggle should apply");
  Expect(JoinLines(viewport) == "aaa();\nbbb();\nccc();\nddd();\n",
         std::string("toggling twice should restore the buffer, got: ") + JoinLines(viewport));

  Expect(viewport.Undo(), "the multi-region toggle should undo");
  Expect(JoinLines(viewport) == "/* aaa(); */\nbbb();\n/* ccc(); */\nddd();\n",
         std::string("one undo should take back the whole toggle, got: ") + JoinLines(viewport));
}

void TestToggleBlockCommentWithTwoCaretsOnOneLine() {
  TextViewport viewport;
  viewport.LoadContent("alpha bravo\nsecond\n", "/tmp/ec-block-same-line.cpp");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 1);
  viewport.SetSecondaryCarets({{0, 8}});

  Expect(microide::editor::ToggleBlockComment(viewport, "/*", "*/"), "the toggle applies");
  Expect(JoinLines(viewport) == "/* alpha bravo */\nsecond\n",
         std::string("one line, one wrap: ") + JoinLines(viewport));
}

void TestToggleBlockCommentKeepsBothSelectionsOfOneLine() {
  TextViewport viewport;
  viewport.LoadContent("alpha bravo\nsecond\n", "/tmp/ec-block-two-selections.cpp");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(0, 5, true);
  const std::vector<SelectionRange> bravo{{{0, 6}, {0, 11}}};
  viewport.SetSecondaryCaretsWithRanges(bravo);

  Expect(microide::editor::ToggleBlockComment(viewport, "/*", "*/"), "the toggle applies");
  Expect(JoinLines(viewport) == "/* alpha */ /* bravo */\nsecond\n",
         std::string("each selection is wrapped: ") + JoinLines(viewport));
  viewport.InsertText("x");
  Expect(JoinLines(viewport) == "/* x */ /* x */\nsecond\n",
         std::string("and typing replaces the two words: ") + JoinLines(viewport));
}

void TestToggleBlockCommentOnAWholeLineSelection() {
  TextViewport viewport;
  viewport.LoadContent("keepA();\nsel1();\nsel2();\nsel3();\nkeepB();\n",
                       "/tmp/ec-block-whole-lines.cpp");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(1, 0);
  viewport.MoveCursorTo(4, 0, true);

  Expect(microide::editor::ToggleBlockComment(viewport, "/*", "*/"), "the toggle applies");
  Expect(JoinLines(viewport) ==
             "keepA();\n/* sel1();\nsel2();\nsel3(); */\nkeepB();\n",
         std::string("the close marker belongs on the last SELECTED line: ") +
             JoinLines(viewport));

  Expect(microide::editor::ToggleBlockComment(viewport, "/*", "*/"), "the second toggle applies");
  Expect(JoinLines(viewport) == "keepA();\nsel1();\nsel2();\nsel3();\nkeepB();\n",
         std::string("and toggling twice restores it: ") + JoinLines(viewport));
}

void TestJoinLinesBareCaretTakesTheLineBelow() {
  TextViewport viewport;
  viewport.LoadContent("alpha\n    beta\ngamma\n", "/tmp/ec-join-below.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 2);

  Expect(microide::editor::JoinLinesAtCarets(viewport), "the join applies");
  Expect(JoinLines(viewport) == "alpha beta\ngamma\n",
         std::string("the line below is appended with one space, its indent trimmed: ") +
             JoinLines(viewport));

  Expect(microide::editor::JoinLinesAtCarets(viewport), "a second press applies");
  Expect(JoinLines(viewport) == "alpha beta gamma\n",
         std::string("and pulls the next line up too: ") + JoinLines(viewport));
}

void TestJoinLinesSpacingEdges() {
  TextViewport viewport;
  viewport.LoadContent("alpha \nbeta\n", "/tmp/ec-join-space.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  Expect(microide::editor::JoinLinesAtCarets(viewport), "the join applies");
  Expect(JoinLines(viewport) == "alpha beta\n",
         std::string("no double space after a trailing one: ") + JoinLines(viewport));

  TextViewport blanks;
  blanks.LoadContent("alpha\n\n\nbeta\n", "/tmp/ec-join-blank.txt");
  blanks.SetViewportSize(10, 40);
  blanks.MoveCursorTo(0, 0);
  blanks.MoveCursorTo(3, 4, true);
  Expect(microide::editor::JoinLinesAtCarets(blanks), "the join applies over blanks");
  Expect(JoinLines(blanks) == "alpha beta\n",
         std::string("empty lines contribute nothing, not stray spaces: ") + JoinLines(blanks));
}

void TestJoinLinesAtEveryCaret() {
  TextViewport viewport;
  viewport.LoadContent("a1\na2\nkeep\nb1\nb2\n", "/tmp/ec-join-multi.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{3, 0}});

  Expect(microide::editor::JoinLinesAtCarets(viewport), "the join applies");
  Expect(JoinLines(viewport) == "a1 a2\nkeep\nb1 b2\n",
         std::string("each caret joined its own pair: ") + JoinLines(viewport));
  Expect(viewport.secondary_caret_range_view().size() == 1,
         "both carets survive the join");
}

void TestJoinLinesAtTheLastLineIsANoOp() {
  TextViewport viewport;
  viewport.LoadContent("only\n", "/tmp/ec-join-last.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(1, 0);
  Expect(!microide::editor::JoinLinesAtCarets(viewport), "there is nothing below to join");
  Expect(JoinLines(viewport) == "only\n", "and the buffer is untouched");
}

void TestUpOnTheFirstRowGoesToRowStartPerCaret() {
  TextViewport viewport;
  viewport.LoadContent("hello\nworld\n", "/tmp/ec-up-first-row.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 3);
  viewport.SetSecondaryCarets({{1, 3}});

  viewport.MoveCursorVertical(-1);
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 0,
         std::string("Up on the first row lands on its start: ") + CaretDump(viewport));
  Expect(viewport.secondary_carets().size() == 1 &&
             viewport.secondary_carets().front() == TextPosition{0, 3},
         std::string("the secondary caret still steps one row: ") + CaretDump(viewport));

  viewport.MoveCursorVertical(-1);
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 0,
         "a second Up stays put");
  Expect(viewport.secondary_carets().empty(),
         std::string("the secondary caret reaches (0,0) too and merges: ") + CaretDump(viewport));
}

void TestDownOnTheLastRowGoesToRowEndPerCaret() {
  TextViewport viewport;
  viewport.LoadContent("hello\nworld", "/tmp/ec-down-last-row.txt");
  viewport.SetViewportSize(10, 40);
  Expect(viewport.lines().size() == 2, "fixture: no phantom line after the last one");
  viewport.MoveCursorTo(1, 2);
  viewport.SetSecondaryCarets({{0, 2}});

  viewport.MoveCursorVertical(1);
  Expect(viewport.cursor_line() == 1 && viewport.cursor_column() == 5,
         std::string("Down on the last row lands on its end: ") + CaretDump(viewport));
  Expect(viewport.secondary_carets().size() == 1 &&
             viewport.secondary_carets().front() == TextPosition{1, 2},
         std::string("the secondary caret still steps one row: ") + CaretDump(viewport));
  Expect(!viewport.has_selection(), "a plain move leaves no selection");
}

void TestShiftUpOnTheFirstRowExtendsToRowStart() {
  TextViewport viewport;
  viewport.LoadContent("hello\n", "/tmp/ec-shift-up-first-row.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 3);
  viewport.MoveCursorVertical(-1, true);
  const auto range = viewport.selection_range();
  Expect(range.has_value() && range->start == TextPosition{0, 0} &&
             range->end == TextPosition{0, 3},
         std::string("Shift+Up on the first row selects back to column 0: ") + CaretDump(viewport));
}

void TestUpDownAtTheEdgeUnderWrapUsesVisualRows() {
  TextViewport viewport;
  viewport.LoadContent("abcdefghijklmnop", "/tmp/ec-wrap-edge-rows.txt");
  viewport.SetViewportSize(10, 8);
  viewport.SetSoftWrap(true);
  Expect(viewport.visual_line_count() == 2, "fixture: the one line wraps into two rows");
  viewport.MoveCursorTo(0, 12);

  viewport.MoveCursorVertical(-1);
  Expect(viewport.cursor_visual_row() == 0 && viewport.cursor_column() == 4,
         "Up from the second row climbs onto the first under the same screen column, got column " +
             std::to_string(viewport.cursor_column()));
  viewport.MoveCursorVertical(-1);
  Expect(viewport.cursor_column() == 0,
         "Up on the first row snaps to the row start, got column " +
             std::to_string(viewport.cursor_column()));

  viewport.MoveCursorTo(0, 3);
  viewport.MoveCursorVertical(1);
  Expect(viewport.cursor_visual_row() == 1 && viewport.cursor_column() == 11,
         "Down from the first row steps onto the second, got column " +
             std::to_string(viewport.cursor_column()));
  viewport.MoveCursorVertical(1);
  Expect(viewport.cursor_column() == 16,
         "Down on the last row goes to its end, got column " +
             std::to_string(viewport.cursor_column()));
}

void TestPlainVerticalMoveOverASelectionStartsFromItsEdge() {
  TextViewport viewport;
  viewport.LoadContent("aaaa\nbbbb\ncccc\ndddd\neeee\n", "/tmp/ec-vertical-from-edge.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(2, 2);
  viewport.MoveCursorTo(0, 2, true);
  viewport.SetSecondaryCaretsWithRanges(std::vector<SelectionRange>{
      SelectionRange{TextPosition{3, 1}, TextPosition{4, 1}},
  });

  viewport.MoveCursorVertical(1);
  Expect(!viewport.has_selection(), "a plain Down collapses the selection");
  Expect(viewport.cursor_line() == 3 && viewport.cursor_column() == 2,
         std::string("Down starts from the selection END (2,2), so it lands on line 3: ") +
             CaretDump(viewport));
  Expect(viewport.secondary_carets().size() == 1 &&
             viewport.secondary_carets().front() == TextPosition{5, 0},
         std::string("the secondary steps from its own selection end: ") + CaretDump(viewport));
}

void TestPlainUpOverAForwardSelectionStartsFromItsStart() {
  TextViewport viewport;
  viewport.LoadContent("aaaa\nbbbb\ncccc\ndddd\n", "/tmp/ec-up-from-start.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(1, 2);
  viewport.MoveCursorTo(3, 2, true);

  viewport.MoveCursorVertical(-1);
  Expect(!viewport.has_selection(), "a plain Up collapses the selection");
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 2,
         std::string("Up starts from the selection START (1,2), so it lands on line 0: ") +
             CaretDump(viewport));
}

void TestTouchingReversedSelectionAtThePrimaryCaretSurvives() {
  TextViewport viewport;
  viewport.LoadContent("alpha beta gamma delta\n", "/tmp/ec-touch-at-primary.txt");
  viewport.SetViewportSize(10, 40);
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(0, 5, true);
  viewport.SetSecondaryCaretsWithRanges(std::vector<SelectionRange>{
      SelectionRange{TextPosition{0, 16}, TextPosition{0, 7}},
  });
  Expect(viewport.secondary_carets().size() == 1, "fixture: the reversed secondary exists");

  viewport.MoveCursorWord(1, true);
  Expect(viewport.cursor_column() == 10, "primary word-steps to the end of 'beta'");
  const auto ranges = viewport.secondary_caret_ranges();
  Expect(ranges.size() == 1 && ranges[0].position == TextPosition{0, 10} &&
             ranges[0].selection_anchor == std::optional<TextPosition>(TextPosition{0, 16}),
         std::string("the secondary shares the primary's position but keeps its own selection: ") +
             CaretDump(viewport));

  viewport.InsertText("X");
  Expect(JoinLines(viewport) == "XX delta\n",
         std::string("both touching selections are replaced: ") + JoinLines(viewport));
}

void TestMultiCaretTabAtASharedPositionPadsBothSites() {
  TextViewport viewport;
  viewport.LoadContent("alpha beta gamma delta\n", "/tmp/ec-tab-shared-position.txt");
  viewport.SetViewportSize(10, 40);
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(4);
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(0, 5, true);
  viewport.SetSecondaryCaretsWithRanges(std::vector<SelectionRange>{
      SelectionRange{TextPosition{0, 16}, TextPosition{0, 7}},
  });
  viewport.MoveCursorWord(1, true);
  Expect(viewport.secondary_carets().size() == 1 && viewport.cursor_column() == 10 &&
             viewport.secondary_carets().front() == TextPosition{0, 10},
         std::string("fixture: two carets share column 10: ") + CaretDump(viewport));

  viewport.InsertTab();
  Expect(JoinLines(viewport) == "      " + std::string(" delta\n"),
         std::string("each selection is replaced by its own soft tab: '") + JoinLines(viewport) +
             "'");
}

void TestMultiCaretTabReplacesSingleLineSelectionsFromTheirStart() {
  TextViewport viewport;
  viewport.LoadContent("abcdef\nabcdef\n", "/tmp/ec-tab-selections.txt");
  viewport.SetViewportSize(10, 40);
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(4);
  viewport.MoveCursorTo(0, 1);
  viewport.MoveCursorTo(0, 3, true);
  viewport.SetSecondaryCaretsWithRanges(std::vector<SelectionRange>{
      SelectionRange{TextPosition{1, 2}, TextPosition{1, 5}},
  });

  viewport.InsertTab();
  Expect(JoinLines(viewport) == "a   def\nab  f\n",
         std::string("column 1 pads 3, column 2 pads 2: '") + JoinLines(viewport) + "'");
  Expect(viewport.cursor_column() == 4 && !viewport.has_selection(),
         std::string("the primary lands after its padding, collapsed: ") + CaretDump(viewport));
}

void TestTabReplacesASelectionFromItsStartWhicheverEndHoldsTheCaret() {
  const auto after_tab = [](std::size_t anchor, std::size_t caret) {
    TextViewport viewport;
    viewport.LoadContent("abcdef\n", "/tmp/ec-tab-selection.txt");
    viewport.SetViewportSize(10, 40);
    viewport.SetSoftTabs(true);
    viewport.SetIndentWidth(4);
    viewport.MoveCursorTo(0, anchor);
    viewport.MoveCursorTo(0, caret, true);
    viewport.InsertTab();
    return JoinLines(viewport);
  };
  Expect(after_tab(3, 1) == "a   def\n", "selected leftwards, column 1 pads to the stop: " + after_tab(3, 1));
  Expect(after_tab(1, 3) == "a   def\n", "selected rightwards, column 1 pads the same: " + after_tab(1, 3));
}

void TestTabKeyClassifierIndentsWholeLineAndSecondarySelections() {
  using microide::editor::ClassifyTabKey;
  using microide::editor::TabKeyIntent;
  TextViewport viewport;
  viewport.LoadContent("  foo\nbar\nbaz\n", "/tmp/ec-tab-classify.txt");
  viewport.SetViewportSize(10, 40);

  viewport.MoveCursorTo(0, 2);
  Expect(ClassifyTabKey(viewport, false) == TabKeyIntent::kInsertTab,
         "a bare caret inserts a tab");
  Expect(ClassifyTabKey(viewport, true) == TabKeyIntent::kOutdent, "Shift always outdents");

  viewport.MoveCursorTo(0, 4, true);
  Expect(ClassifyTabKey(viewport, false) == TabKeyIntent::kInsertTab,
         "a partial single-line selection is replaced by the indent");

  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(0, 5, true);
  Expect(ClassifyTabKey(viewport, false) == TabKeyIntent::kIndentBlock,
         "a selection covering the whole line indents the line instead of eating it");

  viewport.MoveCursorTo(0, 2);
  viewport.SetSecondaryCaretsWithRanges(std::vector<SelectionRange>{
      SelectionRange{TextPosition{1, 1}, TextPosition{2, 1}},
  });
  Expect(ClassifyTabKey(viewport, false) == TabKeyIntent::kMixed,
         "a bare primary beside a secondary's multi-line selection is a mixed set: one "
         "shifts lines, the other inserts at its own column");
  viewport.MoveCursorTo(1, 0);
  viewport.MoveCursorTo(1, 3, true);
  viewport.SetSecondaryCaretsWithRanges(std::vector<SelectionRange>{
      SelectionRange{TextPosition{2, 0}, TextPosition{2, 3}},
  });
  Expect(ClassifyTabKey(viewport, false) == TabKeyIntent::kIndentBlock,
         "when every cursor is a block the whole-set applier still runs");
  viewport.MoveCursorTo(0, 2);
  viewport.SetSecondaryCaretsWithRanges(std::vector<SelectionRange>{
      SelectionRange{TextPosition{1, 2}, TextPosition{1, 1}},
  });
  Expect(ClassifyTabKey(viewport, false) == TabKeyIntent::kInsertTab,
         "a secondary's partial single-line selection still inserts");
}

void TestTabKeyOnAMixedCaretSetIndentsPerCursor() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 200);
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(4);
  viewport.LoadContent("aaaa\nbbbb\ncccc\n", "/tmp/ec-tab-mixed.cpp");
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(0, 4, true);
  viewport.AddSecondaryCaret(2, 2);

  Expect(microide::editor::ClassifyTabKey(viewport, false) ==
             microide::editor::TabKeyIntent::kMixed,
         "a block selection beside a bare caret is a mixed set");
  Expect(microide::editor::ApplyMixedTabKey(viewport), "the mixed apply should change the buffer");
  const auto joined = [&viewport]() {
    return std::string(viewport.lines()[0]) + "/" + std::string(viewport.lines()[1]) + "/" +
           std::string(viewport.lines()[2]);
  };
  Expect(joined() == "    aaaa/bbbb/cc  cc",
         "the block selection shifts its line and the bare caret indents at its own column: " +
             joined());

  const auto selection = viewport.selection_range();
  Expect(selection.has_value() && selection->start.line == 0 && selection->start.column == 4 &&
             selection->end.line == 0 && selection->end.column == 8,
         "the block cursor's selection should still cover 'aaaa' after the shift");
  const auto secondaries = viewport.secondary_caret_range_view();
  Expect(secondaries.size() == 1 && secondaries[0].position.line == 2 &&
             secondaries[0].position.column == 4,
         "the bare caret should sit just past the indent it inserted");

  viewport.Undo();
  Expect(joined() == "aaaa/bbbb/cccc", "one undo should take the whole mixed edit back: " + joined());
}

void TestTabKeyOnALargeMixedCaretSetStaysCorrect() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 200);
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(2);
  std::string content;
  constexpr std::size_t kLines = 400;
  for (std::size_t i = 0; i < kLines; ++i) {
    content += "xxxx\n";
  }
  viewport.LoadContent(content, "/tmp/ec-tab-mixed-large.cpp");

  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(kLines / 2, 0, true);
  std::vector<SelectionRange> secondaries;
  for (std::size_t line = kLines / 2; line < kLines; ++line) {
    secondaries.push_back(
        SelectionRange{TextPosition{line, 2}, TextPosition{line, 2}});
  }
  viewport.SetSecondaryCaretsWithRanges(secondaries);

  Expect(microide::editor::ClassifyTabKey(viewport, false) ==
             microide::editor::TabKeyIntent::kMixed,
         "a block selection plus hundreds of bare carets is a mixed set");
  Expect(microide::editor::ApplyMixedTabKey(viewport), "the mixed apply should change the buffer");

  for (std::size_t line = 0; line < kLines / 2; ++line) {
    Expect(std::string(viewport.lines()[line]) == "  xxxx",
           "every line of the block selection should gain one indent");
  }
  for (std::size_t line = kLines / 2; line < kLines; ++line) {
    Expect(std::string(viewport.lines()[line]) == "xx  xx",
           "every bare caret should indent at its own column");
  }
  Expect(viewport.secondary_caret_range_view().size() == kLines / 2,
         "no caret should be dropped by the mixed apply");
  for (const auto& secondary : viewport.secondary_caret_range_view()) {
    Expect(secondary.position.column == 4,
           "each bare caret should sit just past the two spaces it inserted");
  }
  viewport.Undo();
  Expect(std::string(viewport.lines()[0]) == "xxxx" &&
             std::string(viewport.lines()[kLines - 1]) == "xxxx",
         "one undo should take the whole mixed edit back at scale too");
}

void TestTabKeyOnAMixedCaretSetNeverEatsASecondarySelection() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 200);
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(2);
  viewport.LoadContent("one\ntwo\nthree\nfour\n", "/tmp/ec-tab-mixed-secondary.cpp");
  viewport.MoveCursorTo(0, 1);
  viewport.AddSecondaryCaretWithRange(SelectionRange{TextPosition{2, 0}, TextPosition{3, 4}});

  Expect(microide::editor::ClassifyTabKey(viewport, false) ==
             microide::editor::TabKeyIntent::kMixed,
         "a bare primary beside a multi-line secondary selection is a mixed set");
  Expect(microide::editor::ApplyMixedTabKey(viewport), "the mixed apply should change the buffer");
  const std::string text = std::string(viewport.lines()[0]) + "/" +
                           std::string(viewport.lines()[1]) + "/" +
                           std::string(viewport.lines()[2]) + "/" +
                           std::string(viewport.lines()[3]);
  Expect(text == "o ne/two/  three/  four",
         "the secondary's lines shift and the bare primary indents at its column: " + text);
}

void TestTabKeyOnAMixedCaretSetIndentsASharedLineOnce() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 200);
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(2);
  viewport.LoadContent("alpha\nbeta\ngamma\n", "/tmp/ec-tab-mixed-shared.cpp");
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(1, 0, true);
  viewport.AddSecondaryCaretWithRange(SelectionRange{TextPosition{0, 0}, TextPosition{0, 5}});
  viewport.AddSecondaryCaret(2, 3);

  Expect(microide::editor::ClassifyTabKey(viewport, false) ==
             microide::editor::TabKeyIntent::kMixed,
         "two block sites plus a bare caret is a mixed set");
  Expect(microide::editor::ApplyMixedTabKey(viewport), "the mixed apply should change the buffer");
  const std::string text = std::string(viewport.lines()[0]) + "/" +
                           std::string(viewport.lines()[1]) + "/" +
                           std::string(viewport.lines()[2]);
  Expect(text == "  alpha/beta/gam ma",
         "a line two block sites both cover gains one indent, not two: " + text);
}

void TestTabKeyOnAMixedCaretSetKeepsAReversedSelectionReversed() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 200);
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(4);
  viewport.LoadContent("aaa\nbbb\nccc\nddd", "/tmp/ec-tab-mixed-reversed.cpp");
  viewport.MoveCursorTo(1, 2);
  viewport.MoveCursorTo(0, 1, true);
  viewport.AddSecondaryCaret(3, 0);
  const auto describe = [&viewport]() {
    const auto& anchor = viewport.selection_anchor();
    return "cursor (" + std::to_string(viewport.cursor_line()) + "," +
           std::to_string(viewport.cursor_column()) + "), anchor " +
           (anchor.has_value() ? "(" + std::to_string(anchor->line) + "," +
                                     std::to_string(anchor->column) + ")"
                               : std::string("none")) +
           ", text: " + JoinLines(viewport);
  };

  Expect(viewport.cursor_line() == 0 && viewport.selection_anchor().has_value() &&
             viewport.selection_anchor()->line == 1,
         "fixture: the primary selection runs backward from line 1 to line 0, " + describe());
  Expect(microide::editor::ClassifyTabKey(viewport, false) ==
             microide::editor::TabKeyIntent::kMixed,
         "fixture: a two-line selection beside a bare caret is a mixed set");
  Expect(microide::editor::ApplyMixedTabKey(viewport), "fixture: the mixed apply changes the buffer");
  Expect(viewport.cursor_line() == 0 && viewport.selection_anchor().has_value() &&
             viewport.selection_anchor()->line == 1,
         "the caret stays at the top of the reversed selection and the anchor at its bottom, " +
             describe());
}

void TestToggleLineCommentKeepsACaretLeftOfTheMarkerInPlace() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 200);
  viewport.LoadContent("  x = 1\n", "/tmp/ec-comment-caret.cpp");
  viewport.MoveCursorTo(0, 1);
  Expect(microide::editor::ToggleLineComment(viewport, "//"), "fixture: the toggle comments the line");
  Expect(viewport.lines()[0] == "  // x = 1",
         "fixture: the marker goes after the indentation, got: '" + viewport.lines()[0] + "'");
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 1,
         "a caret left of the inserted marker stays at column 1, got column " +
             std::to_string(viewport.cursor_column()));
}

void TestToggleLineCommentOffKeepsACaretLeftOfTheMarkerInPlace() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 200);
  viewport.LoadContent("  // x = 1\n", "/tmp/ec-uncomment-caret.cpp");
  viewport.MoveCursorTo(0, 1);
  Expect(microide::editor::ToggleLineComment(viewport, "//"), "fixture: the toggle uncomments the line");
  Expect(viewport.lines()[0] == "  x = 1",
         "fixture: the marker and its space are removed, got: '" + viewport.lines()[0] + "'");
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 1,
         "a caret left of the removed marker stays at column 1, got column " +
             std::to_string(viewport.cursor_column()));
}

void TestToggleLineCommentOffPutsACaretInsideTheMarkerWhereTheMarkerWas() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 200);
  viewport.LoadContent("  // x = 1\n", "/tmp/ec-uncomment-caret-in-marker.cpp");
  viewport.MoveCursorTo(0, 3);
  Expect(microide::editor::ToggleLineComment(viewport, "//"), "fixture: the toggle uncomments the line");
  Expect(viewport.lines()[0] == "  x = 1", "fixture: the marker is removed, got: '" + viewport.lines()[0] + "'");
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 2,
         "a caret inside the removed marker is where the marker was, got column " +
             std::to_string(viewport.cursor_column()));
}

void TestTabKeyOnAMixedCaretSetKeepsASelectionEndAtTheLineStartThere() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 200);
  viewport.SetSoftTabs(true);
  viewport.SetIndentWidth(4);
  viewport.LoadContent("aaa\nbbb\nccc\nddd", "/tmp/ec-tab-mixed-line-start.cpp");
  viewport.MoveCursorTo(0, 1);
  viewport.MoveCursorTo(2, 0, true);
  viewport.AddSecondaryCaret(3, 1);
  Expect(microide::editor::ClassifyTabKey(viewport, false) == microide::editor::TabKeyIntent::kMixed,
         "fixture: a selection of two lines beside a bare caret is a mixed set");
  Expect(microide::editor::ApplyMixedTabKey(viewport), "fixture: the mixed apply changes the buffer");
  Expect(JoinLines(viewport) == "    aaa\n    bbb\nccc\nd   dd",
         "fixture: the selected lines are indented and the caret inserts its tab, got: " + JoinLines(viewport));
  Expect(viewport.cursor_line() == 2 && viewport.cursor_column() == 0,
         "the selection still ends at the start of the line after it, as an indent leaves it, got (" +
             std::to_string(viewport.cursor_line()) + "," + std::to_string(viewport.cursor_column()) + ")");
}

void TestTabKeyOnAMixedCaretSetWithHardTabs() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 200);
  viewport.SetSoftTabs(false);
  viewport.SetIndentWidth(4);
  viewport.LoadContent("aaaa\nbbbb\ncccc\n", "/tmp/ec-tab-mixed-hard.cpp");
  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(0, 4, true);
  viewport.AddSecondaryCaret(2, 2);

  Expect(microide::editor::ApplyMixedTabKey(viewport), "the mixed apply should change the buffer");
  const std::string text = std::string(viewport.lines()[0]) + "/" +
                           std::string(viewport.lines()[1]) + "/" +
                           std::string(viewport.lines()[2]);
  Expect(text == "\taaaa/bbbb/cc\tcc", "hard tabs shift and insert one tab each: " + text);
}

}

void RegisterEditorEdgeCaseTests(std::vector<TestCase>& tests) {
  AddTest(tests, "EditorEdgeCase/TurningSoftWrapOnWrapsTheFileOnce", TestTurningSoftWrapOnWrapsTheFileOnce);
  AddTest(tests, "EditorEdgeCase/TabKeyOnAMixedCaretSetIndentsPerCursor",
          TestTabKeyOnAMixedCaretSetIndentsPerCursor);
  AddTest(tests, "EditorEdgeCase/TabKeyOnALargeMixedCaretSetStaysCorrect",
          TestTabKeyOnALargeMixedCaretSetStaysCorrect);
  AddTest(tests, "EditorEdgeCase/TabKeyOnAMixedCaretSetNeverEatsASecondarySelection",
          TestTabKeyOnAMixedCaretSetNeverEatsASecondarySelection);
  AddTest(tests, "EditorEdgeCase/TabKeyOnAMixedCaretSetIndentsASharedLineOnce",
          TestTabKeyOnAMixedCaretSetIndentsASharedLineOnce);
  AddTest(tests, "EditorEdgeCase/TabKeyOnAMixedCaretSetKeepsAReversedSelectionReversed",
          TestTabKeyOnAMixedCaretSetKeepsAReversedSelectionReversed);
  AddTest(tests, "EditorEdgeCase/ToggleLineCommentKeepsACaretLeftOfTheMarkerInPlace",
          TestToggleLineCommentKeepsACaretLeftOfTheMarkerInPlace);
  AddTest(tests, "EditorEdgeCase/ToggleLineCommentOffKeepsACaretLeftOfTheMarkerInPlace",
          TestToggleLineCommentOffKeepsACaretLeftOfTheMarkerInPlace);
  AddTest(tests, "EditorEdgeCase/ToggleLineCommentOffPutsACaretInsideTheMarkerWhereTheMarkerWas",
          TestToggleLineCommentOffPutsACaretInsideTheMarkerWhereTheMarkerWas);
  AddTest(tests, "EditorEdgeCase/TabKeyOnAMixedCaretSetKeepsASelectionEndAtTheLineStartThere",
          TestTabKeyOnAMixedCaretSetKeepsASelectionEndAtTheLineStartThere);
  AddTest(tests, "EditorEdgeCase/TabKeyOnAMixedCaretSetWithHardTabs",
          TestTabKeyOnAMixedCaretSetWithHardTabs);
  AddTest(tests, "EditorEdgeCase/CollapsedFoldRemovesEveryWrappedRowOfItsBody",
          TestCollapsedFoldRemovesEveryWrappedRowOfItsBody);
  AddTest(tests, "EditorEdgeCase/VisualRowsStayMonotonicAcrossAFoldUnderWrap",
          TestVisualRowsStayMonotonicAcrossAFoldUnderWrap);
  AddTest(tests, "EditorEdgeCase/MultiCaretEditAcrossACollapsedFoldKeepsBothCarets",
          TestMultiCaretEditAcrossACollapsedFoldKeepsBothCarets);
  AddTest(tests, "EditorEdgeCase/DeletingAcrossACollapsedFoldRemovesTheHiddenLines",
          TestDeletingAcrossACollapsedFoldRemovesTheHiddenLines);
  AddTest(tests, "EditorEdgeCase/MultiCaretShiftDownThenTypeReplacesEverySelection",
          TestMultiCaretShiftDownThenTypeReplacesEverySelection);
  AddTest(tests, "EditorEdgeCase/MultiCaretTouchingSelectionsStaySeparateAndStillEdit",
          TestMultiCaretTouchingSelectionsStaySeparateAndStillEdit);
  AddTest(tests, "EditorEdgeCase/MultiCaretOverlappingSelectionsMerge",
          TestMultiCaretOverlappingSelectionsMerge);
  AddTest(tests, "EditorEdgeCase/MultiCaretVerticalMoveAtBufferEdgeDedupes",
          TestMultiCaretVerticalMoveAtBufferEdgeDedupes);
  AddTest(tests, "EditorEdgeCase/MultiCaretUndoRestoresEveryCaret",
          TestMultiCaretUndoRestoresEveryCaret);
  AddTest(tests, "EditorEdgeCase/MultiCaretHomeOnWrappedRowsUsesViewLineStart",
          TestMultiCaretHomeOnWrappedRowsUsesViewLineStart);
  AddTest(tests, "EditorEdgeCase/MultiCaretEndOnWrappedRowsUsesViewLineEnd",
          TestMultiCaretEndOnWrappedRowsUsesViewLineEnd);
  AddTest(tests, "EditorEdgeCase/MultiCaretDownOnWrappedLineStepsOneVisualRow",
          TestMultiCaretDownOnWrappedLineStepsOneVisualRow);
  AddTest(tests, "EditorEdgeCase/MultiCaretMoveLineUpBlockedByTopCaretIsNoOp",
          TestMultiCaretMoveLineUpBlockedByTopCaretIsNoOp);
  AddTest(tests, "EditorEdgeCase/MultiCaretDeleteLineOnAdjacentLinesRemovesEachOnce",
          TestMultiCaretDeleteLineOnAdjacentLinesRemovesEachOnce);
  AddTest(tests, "EditorEdgeCase/SelectAllClearsSecondaryCarets", TestSelectAllClearsSecondaryCarets);
  AddTest(tests, "EditorEdgeCase/MultiCaretCopyAggregatesInDocumentOrder",
          TestMultiCaretCopyAggregatesInDocumentOrder);
  AddTest(tests, "EditorEdgeCase/SecondaryCaretClampsWhenItsLineShrinks",
          TestSecondaryCaretClampsWhenItsLineShrinks);
  AddTest(tests, "EditorEdgeCase/BoxSelectionOverShortLineClampsToThatLine",
          TestBoxSelectionOverShortLineClampsToThatLine);
  AddTest(tests, "EditorEdgeCase/MultiCaretDeleteSelectionsUndoRestoresText",
          TestMultiCaretDeleteSelectionsUndoRestoresText);
  AddTest(tests, "EditorEdgeCase/EnterOnALoneMarkerUnderAParagraphErasesNothing",
          TestEnterOnALoneMarkerUnderAParagraphErasesNothing);
  AddTest(tests, "EditorEdgeCase/EnterContinuesAMarkdownList", TestEnterContinuesAMarkdownList);
  AddTest(tests, "EditorEdgeCase/ToggleTaskFlipsEveryCaretsTaskInOneUndoStep",
          TestToggleTaskFlipsEveryCaretsTaskInOneUndoStep);
  AddTest(tests, "EditorEdgeCase/ToggleTaskFlipsTheSelectedLinesThatAreTasks",
          TestToggleTaskFlipsTheSelectedLinesThatAreTasks);
  AddTest(tests, "EditorEdgeCase/ToggleTaskDoesNothingOffATask", TestToggleTaskDoesNothingOffATask);
  AddTest(tests, "EditorEdgeCase/ListContinuationIsOneUndoStep", TestListContinuationIsOneUndoStep);
  AddTest(tests, "EditorEdgeCase/EveryCaretContinuesItsOwnList", TestEveryCaretContinuesItsOwnList);
  AddTest(tests, "EditorEdgeCase/TabNestsAListItemFromRightAfterItsMarker", TestTabNestsAListItemFromRightAfterItsMarker);
  AddTest(tests, "EditorEdgeCase/TabNestingIsOneUndoStep", TestTabNestingIsOneUndoStep);
  AddTest(tests, "EditorEdgeCase/AMovedNumberedItemTakesTheNumberAfterItsSiblingAtTheNewLevel",
          TestAMovedNumberedItemTakesTheNumberAfterItsSiblingAtTheNewLevel);
  AddTest(tests, "EditorEdgeCase/UnnestingIsOneUndoStep", TestUnnestingIsOneUndoStep);
  AddTest(tests, "EditorEdgeCase/EveryCaretNestsItsOwnItem", TestEveryCaretNestsItsOwnItem);
  AddTest(tests, "EditorEdgeCase/ACaretInsideAListMarkerAndOneAfterItTabLikeOneAfterTheOther",
          TestACaretInsideAListMarkerAndOneAfterItTabLikeOneAfterTheOther);
  AddTest(tests, "EditorEdgeCase/TabAtRandomCaretsOnListLinesIsTabCaretByCaretFromTheBottomUp",
          TestTabAtRandomCaretsOnListLinesIsTabCaretByCaretFromTheBottomUp);
  AddTest(tests, "EditorEdgeCase/ACaretThatNestsAnItemAndASelectionInItsMarkerTabLikeOneAfterTheOther",
          TestACaretThatNestsAnItemAndASelectionInItsMarkerTabLikeOneAfterTheOther);
  AddTest(tests, "EditorEdgeCase/TabAtRandomCaretsAndSelectionsOnListLinesIsTabSiteBySiteFromTheBottomUp",
          TestTabAtRandomCaretsAndSelectionsOnListLinesIsTabSiteBySiteFromTheBottomUp);
  AddTest(tests, "EditorEdgeCase/ListsContinueOnlyWhereTheLanguageAsksAndSmartIndentIsOn",
          TestListsContinueOnlyWhereTheLanguageAsksAndSmartIndentIsOn);
  AddTest(tests, "EditorEdgeCase/MultiCaretBackspaceMergesAnErasedPairWithTheCaretAfterIt",
          TestMultiCaretBackspaceMergesAnErasedPairWithTheCaretAfterIt);
  AddTest(tests, "EditorEdgeCase/MultiCaretBackspaceLeavesEveryCaretInsideTheDocument",
          TestMultiCaretBackspaceLeavesEveryCaretInsideTheDocument);
  AddTest(tests, "EditorEdgeCase/MultiCaretBackspaceAtColumnZeroJoinsEachLineOnce",
          TestMultiCaretBackspaceAtColumnZeroJoinsEachLineOnce);
  AddTest(tests, "EditorEdgeCase/MultiCaretBareCaretsCopyEveryCaretsLine",
          TestMultiCaretBareCaretsCopyEveryCaretsLine);
  AddTest(tests, "EditorEdgeCase/MultiCaretLineCutCapturesWhatItDeletes",
          TestMultiCaretLineCutCapturesWhatItDeletes);
  AddTest(tests, "EditorEdgeCase/MultiCaretLineVerbsExpandACollapsedFold",
          TestMultiCaretLineVerbsExpandACollapsedFold);
  AddTest(tests, "EditorEdgeCase/SingleCaretLineClipboardIsUnchanged",
          TestSingleCaretLineClipboardIsUnchanged);
  AddTest(tests, "EditorEdgeCase/MultiCaretPageUnderWrapStepsVisualRows",
          TestMultiCaretPageUnderWrapStepsVisualRows);
  AddTest(tests, "EditorEdgeCase/MultiCaretPageAtBufferEndDedupes",
          TestMultiCaretPageAtBufferEndDedupes);
  AddTest(tests, "EditorEdgeCase/SelectAllThenTypeUnderWrapLeavesOneCaret",
          TestSelectAllThenTypeUnderWrapLeavesOneCaret);
  AddTest(tests, "EditorEdgeCase/SortLinesDescending",
          TestSortLinesDescending);
  AddTest(tests, "EditorEdgeCase/SortLinesTwoDisjointRegions",
          TestSortLinesTwoDisjointRegions);
  AddTest(tests, "EditorEdgeCase/ToggleLineCommentMixedRegionCommentsAll",
          TestToggleLineCommentMixedRegionCommentsAll);
  AddTest(tests, "EditorEdgeCase/CopyLinesUpWithAdjacentCarets",
          TestCopyLinesUpWithAdjacentCarets);
  AddTest(tests, "EditorEdgeCase/BoxSelectionAcrossATabKeepsTheRectangle",
          TestBoxSelectionAcrossATabKeepsTheRectangle);
  AddTest(tests, "EditorEdgeCase/BoxSelectionTypingUndoRestores",
          TestBoxSelectionTypingUndoRestores);
  AddTest(tests, "EditorEdgeCase/OutdentMixedTabAndSpaces",
          TestOutdentMixedTabAndSpaces);
  AddTest(tests, "EditorEdgeCase/SelectWordAtCursorOnWhitespaceRun",
          TestSelectWordAtCursorOnWhitespaceRun);
  AddTest(tests, "EditorEdgeCase/DeleteWordForwardAtLineEndJoins",
          TestDeleteWordForwardAtLineEndJoins);
  AddTest(tests, "EditorEdgeCase/SelectWordAtCursorAtWordEnd", TestSelectWordAtCursorAtWordEnd);
  AddTest(tests, "EditorEdgeCase/SelectWordAtCursorAtLineEnd", TestSelectWordAtCursorAtLineEnd);
  AddTest(tests, "EditorEdgeCase/SelectWordAtCursorOnSeparatorRun", TestSelectWordAtCursorOnSeparatorRun);
  AddTest(tests, "EditorEdgeCase/JoinLinesBareCaretTakesTheLineBelow",
          TestJoinLinesBareCaretTakesTheLineBelow);
  AddTest(tests, "EditorEdgeCase/JoinLinesSpacingEdges", TestJoinLinesSpacingEdges);
  AddTest(tests, "EditorEdgeCase/JoinLinesAtEveryCaret", TestJoinLinesAtEveryCaret);
  AddTest(tests, "EditorEdgeCase/JoinLinesAtTheLastLineIsANoOp",
          TestJoinLinesAtTheLastLineIsANoOp);
  AddTest(tests, "EditorEdgeCase/ToggleBlockCommentOnAWholeLineSelection",
          TestToggleBlockCommentOnAWholeLineSelection);
  AddTest(tests, "EditorEdgeCase/ToggleBlockCommentKeepsBothSelectionsOfOneLine",
          TestToggleBlockCommentKeepsBothSelectionsOfOneLine);
  AddTest(tests, "EditorEdgeCase/ToggleBlockCommentReachesEveryCaret",
          TestToggleBlockCommentReachesEveryCaret);
  AddTest(tests, "EditorEdgeCase/ToggleBlockCommentWithTwoCaretsOnOneLine",
          TestToggleBlockCommentWithTwoCaretsOnOneLine);
  AddTest(tests, "EditorEdgeCase/UpOnTheFirstRowGoesToRowStartPerCaret",
          TestUpOnTheFirstRowGoesToRowStartPerCaret);
  AddTest(tests, "EditorEdgeCase/DownOnTheLastRowGoesToRowEndPerCaret",
          TestDownOnTheLastRowGoesToRowEndPerCaret);
  AddTest(tests, "EditorEdgeCase/ShiftUpOnTheFirstRowExtendsToRowStart",
          TestShiftUpOnTheFirstRowExtendsToRowStart);
  AddTest(tests, "EditorEdgeCase/UpDownAtTheEdgeUnderWrapUsesVisualRows",
          TestUpDownAtTheEdgeUnderWrapUsesVisualRows);
  AddTest(tests, "EditorEdgeCase/PlainVerticalMoveOverASelectionStartsFromItsEdge",
          TestPlainVerticalMoveOverASelectionStartsFromItsEdge);
  AddTest(tests, "EditorEdgeCase/PlainUpOverAForwardSelectionStartsFromItsStart",
          TestPlainUpOverAForwardSelectionStartsFromItsStart);
  AddTest(tests, "EditorEdgeCase/TouchingReversedSelectionAtThePrimaryCaretSurvives",
          TestTouchingReversedSelectionAtThePrimaryCaretSurvives);
  AddTest(tests, "EditorEdgeCase/TypingBesideAClosedFoldLaysOutOnlyTheEditedLine",
          TestTypingBesideAClosedFoldLaysOutOnlyTheEditedLine);
  AddTest(tests, "EditorEdgeCase/MultiCaretTabAtASharedPositionPadsBothSites",
          TestMultiCaretTabAtASharedPositionPadsBothSites);
  AddTest(tests, "EditorEdgeCase/TabReplacesASelectionFromItsStartWhicheverEndHoldsTheCaret",
          TestTabReplacesASelectionFromItsStartWhicheverEndHoldsTheCaret);
  AddTest(tests, "EditorEdgeCase/MultiCaretTabReplacesSingleLineSelectionsFromTheirStart",
          TestMultiCaretTabReplacesSingleLineSelectionsFromTheirStart);
  AddTest(tests, "EditorEdgeCase/TabKeyClassifierIndentsWholeLineAndSecondarySelections",
          TestTabKeyClassifierIndentsWholeLineAndSecondarySelections);
}

}
