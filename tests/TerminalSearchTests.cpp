#include "TestSupport.h"

#include "TerminalSessionTestAccess.h"

#include "terminal/TerminalSearch.h"
#include "terminal/TerminalSession.h"

#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using microide::terminal::FindTerminalLineMatches;
using microide::terminal::MakeTerminalSearchQuery;
using microide::terminal::TerminalCell;
using microide::terminal::TerminalLine;
using microide::terminal::TerminalSearchMatch;
using microide::terminal::TerminalSearchScan;
using microide::terminal::TerminalSearchScratch;
using microide::terminal::TerminalSession;

TerminalLine MakeLine(std::string_view ascii) {
  TerminalLine line;
  line.cells.reserve(ascii.size());
  for (const char character : ascii) {
    TerminalCell cell;
    if (character != '\0') {
      cell.SetAscii(character);
    }
    line.cells.push_back(cell);
  }
  return line;
}

std::vector<TerminalSearchMatch> MatchesIn(const TerminalLine& line,
                                           std::string_view query,
                                           bool case_sensitive = false,
                                           bool whole_word = false) {
  TerminalSearchScratch scratch;
  std::vector<TerminalSearchMatch> matches;
  FindTerminalLineMatches(line, MakeTerminalSearchQuery(query, case_sensitive, whole_word),
                          7, 64, scratch, matches);
  return matches;
}

void TestFindsLiteralMatchesWithGridColumns() {
  const TerminalLine line = MakeLine("error: no such file (error 2)");
  const std::vector<TerminalSearchMatch> matches = MatchesIn(line, "error");
  Expect(matches.size() == std::size_t{2}, "both occurrences should be reported");
  Expect(matches[0].row == std::size_t{7}, "the caller's row should be echoed back");
  Expect(matches[0].column == std::size_t{0}, "the first match starts at column 0");
  Expect(matches[0].length == std::size_t{5}, "the match spans its own cells");
  Expect(matches[1].column == std::size_t{21}, "the second match's column should be exact");

  Expect(MatchesIn(line, "ERROR").size() == 2, "search should fold case by default");
  Expect(MatchesIn(line, "ERROR", true).empty(),
         "the case-sensitive toggle should reject a differently-cased query");
}

void TestReportsOverlappingMatches() {
  const std::vector<TerminalSearchMatch> matches = MatchesIn(MakeLine("aaa"), "aa");
  Expect(matches.size() == std::size_t{2}, "overlapping occurrences should both be reported");
  Expect(matches[0].column == std::size_t{0}, "the first overlap starts at 0");
  Expect(matches[1].column == std::size_t{1}, "the second overlap starts at 1");
}

void TestWholeWordRejectsSubstringHits() {
  const TerminalLine line = MakeLine("cat concatenate cat_x cat.");
  Expect(MatchesIn(line, "cat").size() == 4, "without the toggle every substring counts");
  const std::vector<TerminalSearchMatch> whole =
      MatchesIn(line, "cat", false, true);
  Expect(whole.size() == std::size_t{2}, "only the standalone words should survive");
  Expect(whole[0].column == std::size_t{0}, "the leading word should match");
  Expect(whole[1].column == std::size_t{22}, "a trailing '.' should still bound a word");
}

void TestEmptyCellsReadAsSpaces() {
  TerminalLine line = MakeLine("ab");
  line.cells.push_back(TerminalCell{});
  line.cells.push_back(TerminalCell{});
  TerminalCell trailing;
  trailing.SetAscii('c');
  line.cells.push_back(trailing);
  const std::vector<TerminalSearchMatch> matches = MatchesIn(line, "b  c");
  Expect(matches.size() == std::size_t{1}, "a query spanning blank cells should match");
  Expect(matches[0].column == std::size_t{1}, "the match should start at the 'b'");
  Expect(matches[0].length == std::size_t{4}, "the match should cover the blank cells");
}

void TestWideGlyphSpansBothColumns() {
  TerminalLine line;
  TerminalCell wide;
  wide.SetUtf8("\xE6\xBC\xA2");
  line.cells.push_back(wide);
  TerminalCell spacer;
  spacer.style.set(microide::terminal::cell_attr::kWideTrailing, true);
  line.cells.push_back(spacer);
  TerminalCell tail;
  tail.SetAscii('x');
  line.cells.push_back(tail);

  const std::vector<TerminalSearchMatch> wide_match = MatchesIn(line, "\xE6\xBC\xA2");
  Expect(wide_match.size() == std::size_t{1}, "a wide glyph should be findable");
  Expect(wide_match[0].column == std::size_t{0}, "the match starts at the lead cell");
  Expect(wide_match[0].length == std::size_t{2}, "the span should include the spacer cell");

  const std::vector<TerminalSearchMatch> tail_match = MatchesIn(line, "x");
  Expect(tail_match.size() == std::size_t{1}, "the cell after a wide glyph should be findable");
  Expect(tail_match[0].column == std::size_t{2}, "the spacer must not shift later columns in the reported match");
}

void TestFoldsNonAsciiCase() {
  TerminalLine line;
  TerminalCell cell;
  cell.SetUtf8("\xC3\x89");
  line.cells.push_back(cell);
  Expect(MatchesIn(line, "\xC3\xA9").size() == 1, "case folding should reach non-ASCII letters");
  Expect(MatchesIn(line, "\xC3\xA9", true).empty(),
         "the case-sensitive toggle should keep non-ASCII case distinct");
}

void TestScansScrollbackAndReportsStableBoundary() {
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 4, 40);
  for (int index = 0; index < 20; ++index) {
    TerminalSessionTestAccess::AppendOutput(session, "needle line\r\n");
  }

  TerminalSearchScratch scratch;
  std::vector<TerminalSearchMatch> matches;
  const TerminalSearchScan scan =
      session.FindMatches(MakeTerminalSearchQuery("needle", false, false), {}, 1000, scratch, matches);
  Expect(matches.size() == std::size_t{20}, "every scrollback row should be scanned");
  Expect(!scan.truncated, "a scan below the cap should not report truncation");
  Expect(scan.position.settled_row_end > 0 && scan.position.settled_row_end < scan.line_count,
         "the settled-scrollback boundary should sit above row 0 and below the tail");
  Expect(matches.back().row >= scan.position.settled_row_end,
         "the newest match should live in the still-mutable visible grid");
}

void TestIncrementalRescanExtendsSettledMatches() {
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 4, 40);
  for (int index = 0; index < 20; ++index) {
    TerminalSessionTestAccess::AppendOutput(session, "needle line\r\n");
  }

  TerminalSearchScratch scratch;
  std::vector<TerminalSearchMatch> matches;
  const auto query = MakeTerminalSearchQuery("needle", false, false);
  TerminalSearchScan scan = session.FindMatches(query, {}, 1000, scratch, matches);
  Expect(scan.full_rescan, "a first scan should read every row");

  TerminalSessionTestAccess::AppendOutput(session, "needle again\r\n");
  scan = session.FindMatches(query, scan.position, 1000, scratch, matches);
  Expect(!scan.full_rescan, "an up-to-date position should not force a full rescan");
  Expect(matches.size() == std::size_t{21}, "the new row should extend the settled matches");
  for (std::size_t index = 1; index < matches.size(); ++index) {
    Expect(matches[index - 1].row < matches[index].row, "matches should stay row-ordered");
  }
}

void TestTrimmedRowsLeaveTheSettledMatches() {
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 4, 40);
  session.SetMaxScrollbackLines(200);
  TerminalSearchScratch scratch;
  std::vector<TerminalSearchMatch> matches;
  const auto query = MakeTerminalSearchQuery("needle", false, false);
  TerminalSearchScan scan;
  for (int index = 0; index < 400; ++index) {
    TerminalSessionTestAccess::AppendOutput(session, index % 3 == 0 ? "needle line\r\n" : "other\r\n");
    scan = session.FindMatches(query, scan.position, 1000, scratch, matches);
    Expect(scan.full_rescan == (index == 0), "trimmed rows should not force a full rescan");
  }
  Expect(session.ScrollbackTrimTotal() > 0, "the scrollback cap should have trimmed rows");

  std::vector<TerminalSearchMatch> fresh;
  (void)session.FindMatches(query, {}, 1000, scratch, fresh);
  Expect(matches.size() == fresh.size(), "following the trims should find what a fresh scan finds");
  for (std::size_t index = 0; index < fresh.size(); ++index) {
    Expect(matches[index].row == fresh[index].row, "every kept match should have moved up with its row");
  }
}

void TestAnotherSessionsPositionForcesFullRescan() {
  TerminalSession first;
  TerminalSession second;
  for (TerminalSession* session : {&first, &second}) {
    TerminalSessionTestAccess::Reset(*session, 4, 40);
  }
  for (int index = 0; index < 20; ++index) {
    TerminalSessionTestAccess::AppendOutput(first, "needle\r\n");
    TerminalSessionTestAccess::AppendOutput(second, "other\r\n");
  }
  TerminalSearchScratch scratch;
  std::vector<TerminalSearchMatch> matches;
  const auto query = MakeTerminalSearchQuery("needle", false, false);
  const TerminalSearchScan scan = first.FindMatches(query, {}, 1000, scratch, matches);
  Expect(second.FindMatches(query, scan.position, 1000, scratch, matches).full_rescan,
         "a position belongs to the rows it was taken from");
  Expect(matches.empty(), "the first terminal's matches should not stay for the second");
}

void TestHonorsMatchCap() {
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 4, 40);
  for (int index = 0; index < 50; ++index) {
    TerminalSessionTestAccess::AppendOutput(session, "needle\r\n");
  }
  TerminalSearchScratch scratch;
  std::vector<TerminalSearchMatch> matches;
  const TerminalSearchScan scan =
      session.FindMatches(MakeTerminalSearchQuery("needle", false, false), {}, 10, scratch, matches);
  Expect(matches.size() == std::size_t{10}, "the cap should bound the reported matches");
  Expect(scan.truncated, "hitting the cap should be reported so the count can say so");

  (void)session.FindMatches(MakeTerminalSearchQuery("needle", false, false), scan.position, 30, scratch, matches);
  Expect(matches.size() == std::size_t{30}, "the rows a capped scan left out should be read by the next one");
  for (std::size_t index = 0; index < matches.size(); ++index) {
    Expect(matches[index].row == index, "the next scan should go on where the capped one stopped");
  }
}

}

void RegisterTerminalSearchTests(std::vector<TestCase>& tests) {
  AddTest(tests, "TerminalSearch/LiteralMatchesWithGridColumns",
          TestFindsLiteralMatchesWithGridColumns);
  AddTest(tests, "TerminalSearch/OverlappingMatches", TestReportsOverlappingMatches);
  AddTest(tests, "TerminalSearch/WholeWordRejectsSubstrings", TestWholeWordRejectsSubstringHits);
  AddTest(tests, "TerminalSearch/EmptyCellsReadAsSpaces", TestEmptyCellsReadAsSpaces);
  AddTest(tests, "TerminalSearch/WideGlyphSpansBothColumns", TestWideGlyphSpansBothColumns);
  AddTest(tests, "TerminalSearch/FoldsNonAsciiCase", TestFoldsNonAsciiCase);
  AddTest(tests, "TerminalSearch/ScansScrollback", TestScansScrollbackAndReportsStableBoundary);
  AddTest(tests, "TerminalSearch/IncrementalRescan", TestIncrementalRescanExtendsSettledMatches);
  AddTest(tests, "TerminalSearch/TrimmedRowsLeaveTheSettledMatches", TestTrimmedRowsLeaveTheSettledMatches);
  AddTest(tests, "TerminalSearch/AnotherSessionsPositionForcesFullRescan",
          TestAnotherSessionsPositionForcesFullRescan);
  AddTest(tests, "TerminalSearch/HonorsMatchCap", TestHonorsMatchCap);
}

}
