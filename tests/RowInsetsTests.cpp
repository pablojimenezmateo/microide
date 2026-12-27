#include "TestSupport.h"

#include "editor/RowInsets.h"
#include "editor/TextLayout.h"
#include "editor/TextViewport.h"
#include "util/PerformanceCounters.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using editor::RowInset;
using editor::RowInsets;
using editor::TextLayout;
using editor::TextViewport;

struct Row {
  std::size_t start = 0;
  std::size_t end = 0;
  std::size_t indent = 0;
  bool operator==(const Row&) const = default;
};

std::vector<Row> WrapAround(std::string_view line, std::size_t columns, const std::vector<RowInset>& insets) {
  std::vector<Row> rows;
  TextLayout::WrapLineSegmentsAround(line, 4, columns, insets,
                                     [&rows](std::size_t start, std::size_t end, std::size_t indent) {
                                       rows.push_back({start, end, indent});
                                     });
  return rows;
}

std::string Shown(const std::vector<Row>& rows) {
  std::string text;
  for (const Row& row : rows) {
    text += "[" + std::to_string(row.start) + ".." + std::to_string(row.end) + " +" + std::to_string(row.indent) + "]";
  }
  return text;
}

void ExpectRows(std::string_view line, std::size_t columns, const std::vector<RowInset>& insets,
                const std::vector<Row>& expected, const std::string& what) {
  const std::vector<Row> rows = WrapAround(line, columns, insets);
  Expect(rows == expected, what + ": " + Shown(rows) + " expected " + Shown(expected));
}

void TestALineWrapsAroundTheCellsInsertedInIt() {
  ExpectRows("abcdefgh", 10, {}, {{0, 8, 0}}, "a line that fits");
  ExpectRows("abcdefgh", 10, {{.visual_column = 2, .cells = 2}}, {{0, 8, 0}}, "it still fits with two cells more");
  ExpectRows("abcdefgh", 10, {{.visual_column = 2, .cells = 3}}, {{0, 7, 0}, {7, 8, 0}},
             "and wraps with one more than that");
  ExpectRows("ab cd ef", 10, {{.visual_column = 6, .cells = 3}}, {{0, 6, 0}, {6, 8, 0}},
             "the cells go to the next row with the character they stand before");
  ExpectRows("ab cd ef", 10, {{.visual_column = 7, .cells = 3}}, {{0, 6, 0}, {6, 8, 0}},
             "and with the word that character is in");
  ExpectRows("abcdefgh", 10, {{.visual_column = 0, .cells = 40}}, {{0, 1, 0}, {1, 8, 0}},
             "a run of cells wider than a row takes one character and no more");
  ExpectRows("ab cdef", 8, {{.visual_column = 7, .cells = 3}}, {{0, 3, 0}, {3, 7, 0}},
             "cells after the last character take the last word along");
  ExpectRows("abcdefg", 8, {{.visual_column = 7, .cells = 3}}, {{0, 7, 0}},
             "and stay where they are when it has no word to take");
  ExpectRows("", 8, {{.visual_column = 0, .cells = 3}}, {{0, 0, 0}}, "an empty line is one row");
  ExpectRows("    abcdef", 8, {{.visual_column = 5, .cells = 2}}, {{0, 4, 0}, {4, 6, 4}, {6, 10, 4}},
             "the rows below the first keep the line's indent");
}

struct Random {
  std::uint64_t state = 0x9E3779B97F4A7C15ull;
  std::size_t Below(std::size_t bound) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<std::size_t>(state % bound);
  }
};

std::string RandomLine(Random& random) {
  static constexpr const char* kPieces[] = {"a", "word", " ", "  ", "\t", "\xC3\xA9", "\xF0\x9F\x98\x80", "e\xCC\x81", "(x, y)"};
  std::string line;
  for (std::size_t i = 0, count = random.Below(14); i < count; ++i) {
    line += kPieces[random.Below(std::size(kPieces))];
  }
  return line;
}

std::size_t WidthOf(std::string_view line) { return TextLayout::VisualColumnForTextColumn(line, line.size(), 4); }

std::vector<RowInset> RandomInsets(Random& random, std::string_view text, std::size_t line, std::size_t most_cells) {
  std::vector<RowInset> insets;
  for (std::size_t i = 0, count = random.Below(4); i < count; ++i) {
    const std::size_t column = TextLayout::ClampTextColumn(text, random.Below(text.size() + 1));
    insets.push_back({.line = line,
                      .visual_column = TextLayout::VisualColumnForTextColumn(text, column, 4),
                      .cells = random.Below(most_cells + 1)});
  }
  std::ranges::stable_sort(insets, {}, &RowInset::visual_column);
  return insets;
}

void TestRowsWithInsertedCellsCoverTheLineAndFit() {
  Random random;
  for (int trial = 0; trial < 4000; ++trial) {
    const std::string line = RandomLine(random);
    const std::size_t columns = 1 + random.Below(24);
    const std::vector<RowInset> insets = RandomInsets(random, line, 0, 6);
    const std::vector<Row> rows = WrapAround(line, columns, insets);
    const std::string what = "trial " + std::to_string(trial) + " [" + line + "] in " + std::to_string(columns) + ": " + Shown(rows);
    Expect(!rows.empty() && rows.front().start == 0 && rows.back().end == WidthOf(line), "the rows cover the line, " + what);
    for (std::size_t i = 0; i < rows.size(); ++i) {
      const Row& row = rows[i];
      const bool last = i + 1 == rows.size();
      Expect(last || (row.end > row.start && rows[i + 1].start == row.end), "each row goes on where the last ended, " + what);
      std::size_t inserted = 0;
      for (const RowInset& inset : insets) {
        inserted += inset.visual_column >= row.start && (last || inset.visual_column < row.end) ? inset.cells : 0;
      }
      std::size_t cells_of_first = 0;
      TextLayout::LineVisualColumnMap map(line, 4);
      for (std::size_t column = 0; column <= line.size(); ++column) {
        const std::size_t at = map.VisualColumnFor(column);
        if (at > row.start) {
          cells_of_first = at - row.start;
          break;
        }
      }
      const bool holds_one_character = row.end - row.start <= cells_of_first;
      const bool trailing_only = last && inserted > 0;
      Expect(row.end - row.start + inserted + row.indent <= columns || holds_one_character || trailing_only,
             "a row holds its text and its inserted cells, " + what);
    }
    std::vector<RowInset> of_no_width = insets;
    for (RowInset& inset : of_no_width) {
      inset.cells = 0;
    }
    Expect(WrapAround(line, columns, of_no_width) == WrapAround(line, columns, {}),
           "cells of no width leave the wrap as it is, " + what);
  }
}

std::shared_ptr<const RowInsets> RandomTable(Random& random, const TextViewport& viewport) {
  RowInsets table{.content_revision = viewport.content_revision()};
  for (std::size_t line = 0; line < viewport.line_count(); ++line) {
    if (random.Below(3) == 0) {
      const std::vector<RowInset> insets = RandomInsets(random, std::string(viewport.lines().LineView(line)), line, 9);
      table.by_line.insert(table.by_line.end(), insets.begin(), insets.end());
    }
  }
  return std::make_shared<const RowInsets>(std::move(table));
}

void TestHintBatchesAndEditsLeaveTheRowsOfAFullRewrap() {
  Random random;
  for (int document = 0; document < 25; ++document) {
    std::string content;
    for (int line = 0; line < 12; ++line) {
      content += RandomLine(random) + "\n";
    }
    TextViewport viewport;
    viewport.LoadContent(content, "/tmp/insets.txt");
    viewport.SetTabSize(4);
    viewport.SetViewportSize(6, 12);
    viewport.SetSoftWrap(true);
    TextViewport beside = viewport;
    for (int step = 0; step < 40; ++step) {
      const std::string where = "document " + std::to_string(document) + " step " + std::to_string(step) + ": ";
      const std::size_t kind = random.Below(6);
      if (kind == 0) {
        viewport.SetRowInsets(nullptr);
      } else if (kind <= 2) {
        const auto table = RandomTable(random, viewport);
        viewport.SetRowInsets(table);
        if (random.Below(2) == 0) {
          beside.SetRowInsets(table);
        }
      } else {
        const std::size_t line = random.Below(viewport.line_count());
        viewport.MoveCursorTo(line, random.Below(viewport.lines().LineLength(line) + 1));
        if (kind == 3) {
          viewport.InsertText(random.Below(2) == 0 ? "\n" : RandomLine(random) + "z");
        } else if (kind == 4) {
          viewport.Backspace();
        } else {
          (void)viewport.Undo();
        }
      }
      for (const TextViewport* view : {&viewport, &beside}) {
        (void)view->visual_line_count();
        const std::string disagreement = view->VerifyDerivedCachesForTesting();
        Expect(disagreement.empty(), where + disagreement);
      }
    }
  }
}

std::string NumberedLines(std::size_t count) {
  std::string content;
  for (std::size_t line = 0; line < count; ++line) {
    content += "line " + std::to_string(1000 + line) + " holds twenty\n";
  }
  return content;
}

std::shared_ptr<const RowInsets> WideInsetsAt(const TextViewport& viewport, const std::vector<std::size_t>& lines) {
  RowInsets table{.content_revision = viewport.content_revision()};
  for (const std::size_t line : lines) {
    table.by_line.push_back({.line = line, .visual_column = 5, .cells = 20});
  }
  return std::make_shared<const RowInsets>(std::move(table));
}

TextViewport WrappedLines(std::size_t count) {
  TextViewport viewport;
  viewport.LoadContent(NumberedLines(count), "/tmp/insets-lines.txt");
  viewport.SetViewportSize(10, 30);
  viewport.SetSoftWrap(true);
  return viewport;
}

void TestAHintBatchWrapsOnlyTheLinesItTouches() {
  TextViewport viewport = WrappedLines(3000);
  Expect(viewport.visual_line_count() == viewport.line_count(), "nothing wraps without hints");
  const auto rewrapped_by = [&](std::shared_ptr<const RowInsets> table) {
    util::ResetPerformanceCounters();
    viewport.SetRowInsets(std::move(table));
    (void)viewport.visual_line_count();
    Expect(util::ReadPerformanceCounter(util::PerfCounterId::EditorEnsureWrappedRowLayoutsRebuilds) == 0,
           "the table of rows is not built again");
    return util::ReadPerformanceCounter(util::PerfCounterId::EditorRowInsetLinesRewrapped);
  };
  Expect(rewrapped_by(WideInsetsAt(viewport, {4, 90, 2500})) == 3, "three lines with hints are wrapped");
  Expect(viewport.visual_line_count() == viewport.line_count() + 3, "and take a second row each");
  Expect(rewrapped_by(WideInsetsAt(viewport, {4, 90, 2500})) == 0, "the same hints again wrap nothing");
  Expect(rewrapped_by(WideInsetsAt(viewport, {4, 91, 2500})) == 2, "a hint that moved wraps the two lines it concerns");
  Expect(rewrapped_by(nullptr) == 3, "hints that go wrap the lines they were on");
  Expect(viewport.visual_line_count() == viewport.line_count(), "which take one row again");
  util::ResetPerformanceCounters();
}

std::string TopText(const TextViewport& viewport) {
  const auto row = viewport.WrappedVisualRowLayout(viewport.scroll_line());
  return "line " + std::to_string(row.line_index) + " from " + std::to_string(row.visual_start);
}

void TestHintsAboveTheViewLeaveItWhereItIs() {
  TextViewport viewport = WrappedLines(200);
  viewport.MoveCursorTo(104, 2);
  viewport.SetScrollLine(100);
  viewport.SetRowInsets(WideInsetsAt(viewport, {3, 40, 100}));
  Expect(viewport.scroll_line() == 102 && TopText(viewport) == "line 100 from 0", "two rows more above: " + TopText(viewport));
  viewport.SetScrollLine(103);
  const std::string second_row = TopText(viewport);
  viewport.SetRowInsets(WideInsetsAt(viewport, {40, 100}));
  Expect(TopText(viewport) == second_row && second_row != "line 100 from 0",
         "a view that begins inside a line stays there: " + second_row + " became " + TopText(viewport));
}

void TestTheFirstEditDropsTheHintsAndKeepsBothViews() {
  TextViewport viewport = WrappedLines(200);
  TextViewport beside = viewport;
  const auto table = WideInsetsAt(viewport, {3, 40});
  for (TextViewport* view : {&viewport, &beside}) {
    view->MoveCursorTo(104, 2);
    view->SetRowInsets(table);
    view->SetScrollLine(102);
    Expect(TopText(*view) == "line 100 from 0", "the view begins at line 100: " + TopText(*view));
  }
  viewport.InsertText("x");
  Expect(viewport.visual_line_count() == viewport.line_count(), "an edited text shows no hints, and wraps without them");
  Expect(TopText(viewport) == "line 100 from 0", "the view does not move: " + TopText(viewport));
  beside.SetRowInsets(nullptr);
  Expect(beside.visual_line_count() == beside.line_count(), "nor does the view beside it wrap around them");
  Expect(TopText(beside) == "line 100 from 0", "which does not move either: " + TopText(beside));
  Expect(viewport.Undo(), "the edit is undone");
  Expect(TopText(viewport) == "line 100 from 0", "and the view is where it was: " + TopText(viewport));
}

void TestAViewWhoseTopWasDeletedBesideItBeginsWhereTheTextWas() {
  TextViewport viewport = WrappedLines(200);
  TextViewport beside = viewport;
  for (TextViewport* view : {&viewport, &beside}) {
    view->SetRowInsets(WideInsetsAt(viewport, {3, 40}));
  }
  beside.SetScrollLine(182);
  Expect(TopText(beside) == "line 180 from 0", "the view begins at line 180: " + TopText(beside));
  Expect(viewport.ReplaceRange({.start = {50, 0}, .end = {185, 0}}, ""), "the lines around it are deleted");
  beside.SetRowInsets(nullptr);
  Expect(TopText(beside) == "line 50 from 0", "the view begins where they were: " + TopText(beside));
}

}

void RegisterRowInsetsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RowInsets/ALineWrapsAroundTheCellsInsertedInIt", TestALineWrapsAroundTheCellsInsertedInIt);
  AddTest(tests, "RowInsets/RowsWithInsertedCellsCoverTheLineAndFit", TestRowsWithInsertedCellsCoverTheLineAndFit);
  AddTest(tests, "RowInsets/HintBatchesAndEditsLeaveTheRowsOfAFullRewrap",
          TestHintBatchesAndEditsLeaveTheRowsOfAFullRewrap);
  AddTest(tests, "RowInsets/AHintBatchWrapsOnlyTheLinesItTouches", TestAHintBatchWrapsOnlyTheLinesItTouches);
  AddTest(tests, "RowInsets/HintsAboveTheViewLeaveItWhereItIs", TestHintsAboveTheViewLeaveItWhereItIs);
  AddTest(tests, "RowInsets/TheFirstEditDropsTheHintsAndKeepsBothViews",
          TestTheFirstEditDropsTheHintsAndKeepsBothViews);
  AddTest(tests, "RowInsets/AViewWhoseTopWasDeletedBesideItBeginsWhereTheTextWas",
          TestAViewWhoseTopWasDeletedBesideItBeginsWhereTheTextWas);
}

}
