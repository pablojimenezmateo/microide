#include "TestSupport.h"

#include <string>
#include <vector>

#include "editor/EditTypes.h"
#include "editor/FoldingModel.h"
#include "editor/TextViewport.h"

namespace microide::tests {
namespace {

using microide::editor::FoldingModel;
using microide::editor::WrapRowAffinity;
using microide::editor::TextPosition;
using microide::editor::TextViewport;

std::string CaretDump(const TextViewport& viewport) {
  return "(" + std::to_string(viewport.cursor_line()) + "," +
         std::to_string(viewport.cursor_column()) +
         ") row=" + std::to_string(viewport.cursor_visual_row());
}

struct WrapCase {
  const char* name;
  std::string content;
  bool wraps = true;
};

std::vector<WrapCase> WrapCases() {
  return {
      {"exactly-the-wrap-width", "abcdefgh\nshort\nabcdefgh\n", false},
      {"one-cell-over", "abcdefghi\nshort\n"},
      {"many-rows", std::string(60, 'x') + "\nshort\n" + std::string(31, 'y') + "\n"},
      {"empty-lines-between", "\n" + std::string(20, 'z') + "\n\n\nshort\n"},
      {"spaces-so-it-breaks-on-words", "alpha bravo charlie delta echo foxtrot\nshort\n"},
      {"wide-glyphs", "你好你好你好你好你好\nshort\n"},
      {"combining-marks", "cafe\xcc\x81 cafe\xcc\x81 cafe\xcc\x81 cafe\xcc\x81\nshort\n"},
      {"tabs", "\t\tindented and long enough to wrap around\nshort\n"},
      {"trailing-empty-line", std::string(25, 'q') + "\n"},
      {"single-line-no-newline", std::string(25, 'w')},
  };
}

void WalkOneCase(const WrapCase& wrap_case, std::size_t start_column) {
  TextViewport viewport;
  viewport.LoadContent(wrap_case.content, "/tmp/wrap-walk.txt");
  viewport.SetViewportSize(6, 8);
  viewport.SetSoftWrap(true);
  viewport.MoveCursorTo(0, start_column);

  const std::string where =
      std::string(wrap_case.name) + " @col" + std::to_string(start_column) + ": ";
  const std::size_t rows = viewport.visual_line_count();
  Expect(rows >= 1, where + "a loaded document has at least one visual row");
  const std::size_t first_row = viewport.cursor_visual_row();
  Expect(first_row < rows, where + "the start row is inside the document, got " +
                               CaretDump(viewport));

  for (std::size_t step = first_row + 1; step < rows; ++step) {
    viewport.MoveCursorVertical(1);
    Expect(viewport.cursor_visual_row() == step,
           where + "Down should land on visual row " + std::to_string(step) + ", got " +
               CaretDump(viewport));
  }

  const std::size_t last_row = viewport.cursor_visual_row();
  Expect(last_row == rows - 1,
         where + "the walk should have reached the last visual row " +
             std::to_string(rows - 1) + ", got " + CaretDump(viewport));
  viewport.MoveCursorVertical(1);
  Expect(viewport.cursor_visual_row() == last_row,
         where + "Down on the last visual row must stay there, got " + CaretDump(viewport));

  for (std::size_t step = rows - 1; step-- > 0;) {
    viewport.MoveCursorVertical(-1);
    Expect(viewport.cursor_visual_row() == step,
           where + "Up back to row " + std::to_string(step) + " landed on " +
               CaretDump(viewport));
  }
  Expect(viewport.cursor_visual_row() == 0,
         where + "the round trip should end on row 0, got " + CaretDump(viewport));
  viewport.MoveCursorVertical(-1);
  Expect(viewport.cursor_visual_row() == 0,
         where + "Up on the first visual row must stay there, got " + CaretDump(viewport));
}

void TestWrapDownWalkVisitsEveryVisualRowOnce() {
  std::size_t wrapped_cases = 0;
  for (const WrapCase& wrap_case : WrapCases()) {
    TextViewport probe;
    probe.LoadContent(wrap_case.content, "/tmp/wrap-vacuity.txt");
    probe.SetViewportSize(6, 8);
    probe.SetSoftWrap(true);
    const bool wrapped = probe.visual_line_count() > probe.line_count();
    Expect(wrapped == wrap_case.wraps,
           std::string(wrap_case.name) + ": expected wraps=" +
               (wrap_case.wraps ? "true" : "false") + " but got " +
               std::to_string(probe.visual_line_count()) + " visual rows for " +
               std::to_string(probe.line_count()) + " lines");
    if (wrapped) {
      ++wrapped_cases;
    }
    for (std::size_t column : {std::size_t{0}, std::size_t{3}, std::size_t{7}}) {
      WalkOneCase(wrap_case, column);
    }
  }
  Expect(wrapped_cases + 1 == WrapCases().size(),
         "every case but the exactly-the-width boundary must actually wrap, or the walk "
         "is a walk down unwrapped lines: only " +
             std::to_string(wrapped_cases) + " of " + std::to_string(WrapCases().size()) +
             " produced more visual rows than logical lines");
}

void TestWrapWalkKeepsEverySecondaryCaretOnItsOwnRow() {
  const std::string long_line(30, 'a');
  TextViewport viewport;
  viewport.LoadContent(long_line + "\nshort\n" + long_line + "\n",
                       "/tmp/wrap-walk-multi.txt");
  viewport.SetViewportSize(6, 8);
  viewport.SetSoftWrap(true);
  viewport.MoveCursorTo(0, 3);
  viewport.SetSecondaryCarets({{2, 3}});

  for (int step = 1; step <= 3; ++step) {
    viewport.MoveCursorVertical(1);
    Expect(viewport.cursor_line() == 0,
           "the primary should still be inside line 0's wrapped rows, got " +
               CaretDump(viewport));
    Expect(viewport.secondary_carets().size() == 1, "the secondary should survive the walk");
    const TextPosition secondary = viewport.secondary_carets().front();
    Expect(secondary.line == 2,
           "the secondary should still be inside line 2's wrapped rows, got line " +
               std::to_string(secondary.line));
    Expect(secondary.column == viewport.cursor_column(),
           "after Down #" + std::to_string(step) +
               " the secondary should sit at the same column as the primary (identical "
               "lines, identical wrap): primary " +
               std::to_string(viewport.cursor_column()) + " secondary " +
               std::to_string(secondary.column));
  }

  for (int step = 1; step <= 3; ++step) {
    viewport.MoveCursorVertical(-1);
  }
  Expect(viewport.cursor_line() == 0 && viewport.cursor_column() == 3,
         "the primary should come back to (0,3), got " + CaretDump(viewport));
  Expect(viewport.secondary_carets().size() == 1 &&
             viewport.secondary_carets().front() == TextPosition{2, 3},
         "the secondary should come back to (2,3)");
}

void TestVisualRowForLineAgreesWithTheCaretRowAtColumnZero() {
  for (const WrapCase& wrap_case : WrapCases()) {
    TextViewport viewport;
    viewport.LoadContent(wrap_case.content, "/tmp/wrap-agreement.txt");
    viewport.SetViewportSize(6, 8);
    viewport.SetSoftWrap(true);
    for (std::size_t line = 0; line < viewport.line_count(); ++line) {
      viewport.MoveCursorTo(line, 0);
      Expect(viewport.cursor_visual_row() == viewport.VisualRowForLine(line),
             std::string(wrap_case.name) + ": line " + std::to_string(line) +
                 " starts at visual row " + std::to_string(viewport.VisualRowForLine(line)) +
                 " but a caret at its column 0 reports " +
                 std::to_string(viewport.cursor_visual_row()));
    }
  }
}

void TestTogglingWrapKeepsTheCaretsTextPosition() {
  for (const WrapCase& wrap_case : WrapCases()) {
    TextViewport viewport;
    viewport.LoadContent(wrap_case.content, "/tmp/wrap-toggle.txt");
    viewport.SetViewportSize(6, 8);
    viewport.SetSoftWrap(true);
    viewport.MoveCursorVertical(1);
    viewport.MoveCursorVertical(1);
    const TextPosition before{viewport.cursor_line(), viewport.cursor_column()};

    viewport.SetSoftWrap(false);
    Expect(viewport.cursor_line() == before.line && viewport.cursor_column() == before.column,
           std::string(wrap_case.name) + ": turning wrap off moved the caret from (" +
               std::to_string(before.line) + "," + std::to_string(before.column) + ") to " +
               CaretDump(viewport));
    Expect(viewport.cursor_visual_row() == before.line,
           std::string(wrap_case.name) +
               ": with wrap off the caret's visual row is its line, got " + CaretDump(viewport));

    viewport.SetSoftWrap(true);
    Expect(viewport.cursor_line() == before.line && viewport.cursor_column() == before.column,
           std::string(wrap_case.name) + ": turning wrap back on moved the caret to " +
               CaretDump(viewport));
  }
}

void TestWrapWalkSkipsACollapsedFoldOneRowPerPress() {
  TextViewport viewport;
  viewport.LoadContent(
      "head\n"
      "void f() {\n"
      "  aaaaaaaaaaaaaaaaaaaaaaaaaaaa;\n"
      "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb;\n"
      "}\n"
      "tail is long enough to wrap as well\n",
      "/tmp/wrap-fold-walk.cpp");
  viewport.SetViewportSize(30, 9);
  viewport.SetSoftWrap(true);

  FoldingModel folding;
  FoldingModel::ComputeOptions options;
  options.bracket_pairs = {{'{', '}'}};
  options.use_indent_source = true;
  options.tab_size = 4;
  Expect(folding.Compute(viewport.lines().Snapshot(), options), "the fold fixture computes");
  const std::size_t rows_expanded = viewport.visual_line_count();
  Expect(folding.Collapse(1), "the function fold collapses");
  viewport.SetFoldingModel(&folding);

  const std::size_t rows = viewport.visual_line_count();
  Expect(rows < rows_expanded,
         "collapsing must remove rows, or this walks the same view twice: " +
             std::to_string(rows) + " of " + std::to_string(rows_expanded));
  Expect(folding.IsLineHidden(2) && folding.IsLineHidden(3),
         "the wrapped body lines are hidden");

  viewport.MoveCursorTo(0, 0);
  Expect(viewport.cursor_visual_row() == 0, "the walk starts on row 0, got " + CaretDump(viewport));
  bool crossed_the_fold = false;
  for (std::size_t step = 1; step < rows; ++step) {
    viewport.MoveCursorVertical(1);
    Expect(viewport.cursor_visual_row() == step,
           "Down should land on visual row " + std::to_string(step) + " across the fold, got " +
               CaretDump(viewport));
    Expect(!folding.IsLineHidden(viewport.cursor_line()),
           "the caret must never land inside a collapsed fold, got " + CaretDump(viewport));
    if (viewport.cursor_line() > 3) {
      crossed_the_fold = true;
    }
  }
  Expect(crossed_the_fold, "the walk must have gone past the fold, or it proved nothing");

  for (std::size_t step = rows - 1; step-- > 0;) {
    viewport.MoveCursorVertical(-1);
    Expect(viewport.cursor_visual_row() == step,
           "Up back across the fold should land on row " + std::to_string(step) + ", got " +
               CaretDump(viewport));
    Expect(!folding.IsLineHidden(viewport.cursor_line()),
           "Up must not land inside the collapsed fold either, got " + CaretDump(viewport));
  }
}

void TestExactlyOneWrappedRowPaintsEachCaretColumn() {
  TextViewport viewport;
  viewport.LoadContent(std::string(24, 'x') + "\nshort\n", "/tmp/wrap-caret-row.txt");
  viewport.SetViewportSize(6, 8);
  viewport.SetSoftWrap(true);
  const std::size_t rows = viewport.visual_line_count();
  Expect(rows == 5, "fixture: the long line takes three rows of eight; rows " + std::to_string(rows));

  const auto painting_rows = [&](std::size_t column, WrapRowAffinity affinity) {
    std::vector<std::size_t> painting;
    for (std::size_t row = 0; row < rows; ++row) {
      const TextViewport::LineCaret caret =
          viewport.CaretOnWrappedRow(row, TextPosition{0, column}, affinity, column);
      if (caret.visible) {
        painting.push_back(row);
        Expect(caret.column == column - viewport.WrappedVisualRowLayout(row).visual_start,
               "the caret is painted at its distance from the start of its row; column " +
                   std::to_string(column) + " at " + std::to_string(caret.column));
      }
    }
    return painting;
  };

  for (const WrapRowAffinity affinity :
       {WrapRowAffinity::kNextRow, WrapRowAffinity::kPreviousRow}) {
    for (std::size_t column = 0; column <= 24; ++column) {
      Expect(painting_rows(column, affinity).size() == 1,
             "column " + std::to_string(column) + " with affinity " +
                 (affinity == WrapRowAffinity::kNextRow ? "next" : "previous") +
                 " is claimed by " + std::to_string(painting_rows(column, affinity).size()) +
                 " rows; exactly one row must paint each caret");
    }
  }

  Expect(painting_rows(8, WrapRowAffinity::kNextRow) == std::vector<std::size_t>{1},
         "a boundary caret preferring the NEXT row is painted at the leading edge of the row "
         "that begins there, not at the previous row's trailing edge");
  Expect(painting_rows(8, WrapRowAffinity::kPreviousRow) == std::vector<std::size_t>{0},
         "a boundary caret preferring the PREVIOUS row is painted at its trailing edge, and not "
         "again at the start of the row below");
  for (const WrapRowAffinity affinity :
       {WrapRowAffinity::kNextRow, WrapRowAffinity::kPreviousRow}) {
    Expect(painting_rows(24, affinity) == std::vector<std::size_t>{2},
           "the end of a wrapped line is painted on the line's last row");
    Expect(painting_rows(0, affinity) == std::vector<std::size_t>{0},
           "column 0 of a wrapped line is painted on its first row");
  }
}

void TestWrappedRowsPartitionEachLine() {
  const std::vector<std::string> contents = {
      "alpha bravo charlie delta echo foxtrot golf hotel",
      std::string(50, 'x'),
      "\tone\ttwo\tthree\tfour\tfive",
      "  indented and long enough that the hanging indent has to be accounted for",
      "\xe4\xbd\xa0\xe5\xa5\xbd \xe4\xbd\xa0\xe5\xa5\xbd \xe4\xbd\xa0\xe5\xa5\xbd wide glyphs mixed with ascii",
      "cafe\xcc\x81 cafe\xcc\x81 cafe\xcc\x81 combining marks that must not split",
      "",
      "a",
      "one two",
      std::string(7, 'q') + " " + std::string(9, 'r'),
  };

  std::size_t lines_with_several_rows = 0;
  for (std::size_t width = 1; width <= 12; ++width) {
    std::string document;
    for (const std::string& line : contents) {
      document += line;
      document.push_back('\n');
    }
    TextViewport viewport;
    viewport.LoadContent(document, "/tmp/wrap-partition.txt");
    viewport.SetViewportSize(40, width);
    viewport.SetSoftWrap(true);

    const std::size_t rows = viewport.visual_line_count();
    Expect(rows >= viewport.line_count(),
           "wrapping never produces fewer rows than lines at width " +
               std::to_string(width));

    std::size_t row = 0;
    for (std::size_t line = 0; line < viewport.line_count(); ++line) {
      const std::string where =
          "width " + std::to_string(width) + " line " + std::to_string(line) + ": ";
      Expect(row < rows, where + "the table ran out of rows before the lines did");
      const std::size_t line_width = viewport.VisualColumnAt(line, viewport.lines().LineLength(line));

      std::size_t expected_start = 0;
      std::size_t rows_here = 0;
      while (row < rows) {
        const auto meta = viewport.WrappedVisualRowLayout(row);
        if (meta.line_index != line) {
          break;
        }
        Expect(meta.visual_start == expected_start,
               where + "row " + std::to_string(rows_here) + " starts at " +
                   std::to_string(meta.visual_start) + " but the previous one ended at " +
                   std::to_string(expected_start));
        Expect(meta.visual_end >= meta.visual_start,
               where + "a row may not end before it starts");
        Expect(meta.visual_end > meta.visual_start || line_width == 0,
               where + "row " + std::to_string(rows_here) + " is empty on a line " +
                   std::to_string(line_width) + " cells wide");
        expected_start = meta.visual_end;
        ++rows_here;
        ++row;
      }
      Expect(rows_here >= 1, where + "every line owns at least one row");
      Expect(expected_start == line_width,
             where + "the rows cover " + std::to_string(expected_start) +
                 " cells but the line is " + std::to_string(line_width) + " wide");
      if (rows_here > 1) {
        ++lines_with_several_rows;
      }
    }
    Expect(row == rows,
           "width " + std::to_string(width) + ": " + std::to_string(rows - row) +
               " rows belong to no line");
  }
  Expect(lines_with_several_rows >= 40,
         "the sweep must have produced plenty of multi-row lines, got " +
             std::to_string(lines_with_several_rows));
}

void TestWrapHomeAndEndAnswerPerCaretOnOneLine() {
  TextViewport viewport;
  viewport.SetViewportSize(10, 10);
  viewport.SetSoftWrap(true);
  viewport.LoadContent("aaaa bbbb cccc dddd eeee\nshort\n", "/tmp/wrap-per-caret.txt");
  Expect(viewport.visual_line_count() > viewport.line_count(),
         "the fixture must actually wrap, or this proves nothing");

  viewport.MoveCursorTo(0, 2);
  viewport.AddSecondaryCaret(0, 14);
  Expect(viewport.secondary_carets().size() == 1 && viewport.secondary_carets()[0].line == 0,
         "both carets start on line 0");

  viewport.MoveCursorLineEnd();
  Expect(viewport.cursor_column() == 10,
         "the caret on the first row ends at that ROW's end, got " +
             std::to_string(viewport.cursor_column()));
  Expect(viewport.secondary_carets().size() == 1 && viewport.secondary_carets()[0].column == 20,
         "the caret on the second row ends at ITS row's end, not the same column as the first "
         "-- a per-line End would have merged them into one cursor");

  viewport.MoveCursorLineStart();
  Expect(viewport.cursor_column() == 0,
         "Home from the first row's wrap point returns to that row's start, got " +
             std::to_string(viewport.cursor_column()));
  Expect(viewport.secondary_carets().size() == 1 && viewport.secondary_carets()[0].column == 10,
         "Home from the second row's wrap point returns to the SECOND row's start (10), not the "
         "third's -- this is the affinity bit, and without it the caret walks forward a row on "
         "every End/Home pair");
}


}

void RegisterEditorWrapNavigationPropertyTests(std::vector<TestCase>& tests) {
  AddTest(tests, "EditorWrapNavigation/HomeAndEndAnswerPerCaretOnOneLine",
          TestWrapHomeAndEndAnswerPerCaretOnOneLine);
  AddTest(tests, "EditorWrapNavigation/DownWalkVisitsEveryVisualRowOnce",
          TestWrapDownWalkVisitsEveryVisualRowOnce);
  AddTest(tests, "EditorWrapNavigation/WalkKeepsEverySecondaryCaretOnItsOwnRow",
          TestWrapWalkKeepsEverySecondaryCaretOnItsOwnRow);
  AddTest(tests, "EditorWrapNavigation/VisualRowForLineAgreesWithTheCaretRowAtColumnZero",
          TestVisualRowForLineAgreesWithTheCaretRowAtColumnZero);
  AddTest(tests, "EditorWrapNavigation/WalkSkipsACollapsedFoldOneRowPerPress",
          TestWrapWalkSkipsACollapsedFoldOneRowPerPress);
  AddTest(tests, "EditorWrapNavigation/WrappedRowsPartitionEachLine",
          TestWrappedRowsPartitionEachLine);
  AddTest(tests, "EditorWrapNavigation/ExactlyOneWrappedRowPaintsEachCaretColumn",
          TestExactlyOneWrappedRowPaintsEachCaretColumn);
  AddTest(tests, "EditorWrapNavigation/TogglingWrapKeepsTheCaretsTextPosition",
          TestTogglingWrapKeepsTheCaretsTextPosition);
}

}
