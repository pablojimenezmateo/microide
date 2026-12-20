#include "TestSupport.h"
#include "TerminalSessionTestAccess.h"
#include "support/TerminalHostMirror.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "terminal/TerminalRowSpace.h"
#include "terminal/TerminalSession.h"

namespace microide::tests {
namespace {

using terminal::TerminalHostHistory;
using terminal::TerminalRowSpace;
using terminal::TerminalRowSpaceChange;
using terminal::TerminalSession;

std::optional<std::size_t> RowOf(const TerminalSession& session, std::string_view needle) {
  const std::vector<terminal::TerminalLine> lines = session.SnapshotLines();
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (LineText(lines[i]).find(needle) != std::string::npos) {
      return i;
    }
  }
  return std::nullopt;
}

std::string TextAt(const TerminalSession& session, std::size_t row) {
  const std::vector<terminal::TerminalLine> lines = session.SnapshotLines();
  return row < lines.size() ? LineText(lines[row]) : std::string();
}

std::size_t FillEveryGap(Mirror& mirror) {
  std::size_t pages = 0;
  while (const std::optional<std::size_t> rule = RowOf(mirror.client, "lines not received yet")) {
    if (++pages > 200) {
      break;
    }
    mirror.client.RequestHostGapFill(*rule, 3);
  }
  return pages;
}

void TestAShiftMovesTheRowsAfterItAndATrimMovesEveryRowUp() {
  const std::array shifts{TerminalHostHistory::RowShift{.after_row = 10, .added = 5}};
  TerminalRowSpaceChange change{.shifts = shifts};
  Expect(change.MapRow(4) == 4, "a row above the shift stays");
  Expect(change.MapRow(20) == 25, "a row below it moves down by what was added");
  Expect(change.MapTopRow(0) == 0, "a view at the very top stays there when history fills in");
  Expect(change.MapTopRow(20) == 25, "a view below the shift moves with its rows");
  change.trim_base = 8;
  Expect(change.MapRow(4) == 9, "rows count from the trim total the shift was recorded against");

  const TerminalRowSpaceChange trim{.rows_trimmed = 3};
  Expect(trim.MapRow(20) == 17 && trim.MapRow(2) == 0 && trim.MapTopRow(0) == 0,
         "a trim moves rows up and pins the trimmed ones to the first row");
  const TerminalRowSpaceChange restore{.rows_restored = 4};
  Expect(restore.MapRow(20) == 24 && restore.MapTopRow(0) == 4,
         "rows restored above move every row down, the top one too");
  Expect(TerminalRowSpaceChange{}.MapRow(7) == 7, "no change maps a row to itself");
}

void TestObservingAGapFillMapsTheRowsBelowIt() {
  Mirror mirror(3, 20);
  mirror.host.SetMaxScrollbackLines(5000);
  mirror.client.SetMaxScrollbackLines(5000);
  mirror.channel->history_source = &mirror.host;
  Expect(mirror.Sync(), "sync");
  mirror.Write("kept\r\n");
  Expect(mirror.Sync(), "the line above the gap arrives");
  for (int i = 0; i < 1200; ++i) {
    mirror.Write("flood " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(0), "the flood is withheld");
  mirror.Write("after\r\n");
  Expect(mirror.Sync(), "the line below the gap arrives");
  TerminalRowSpace space;
  (void)space.Observe(mirror.client);
  const std::optional<std::size_t> kept = RowOf(mirror.client, "kept");
  const std::optional<std::size_t> after = RowOf(mirror.client, "after");
  Expect(kept.has_value() && after.has_value(), "both lines are in the client");
  if (!kept.has_value() || !after.has_value()) {
    return;
  }
  Expect(FillEveryGap(mirror) == 3, "the gap fills in three pages");
  const TerminalRowSpaceChange change = space.Observe(mirror.client);
  Expect(change.shifts.size() == 3, "each page is one shift");
  Expect(TextAt(mirror.client, change.MapRow(*kept)).rfind("kept", 0) == 0, "the row above the gap still names its line");
  Expect(TextAt(mirror.client, change.MapRow(*after)).rfind("after", 0) == 0,
         "the row below the gap follows its line: [" + TextAt(mirror.client, change.MapRow(*after)) + "]");
  const TerminalRowSpaceChange settled = space.Observe(mirror.client);
  Expect(settled.shifts.empty() && settled.rows_trimmed == 0 && settled.rows_restored == 0 && !settled.screen_switched,
         "observing again with nothing new changes nothing");
}

void TestObservingATrimMapsRowsToTheSameLines() {
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 5, 20);
  session.SetMaxScrollbackLines(200);
  for (int i = 0; i < 300; ++i) {
    TerminalSessionTestAccess::AppendOutput(session, "line " + std::to_string(i) + "\r\n");
  }
  TerminalRowSpace space;
  (void)space.Observe(session);
  const std::uint64_t trimmed_before = session.ScrollbackTrimTotal();
  const std::optional<std::size_t> row = RowOf(session, "line 290");
  Expect(row.has_value(), "line 290 is kept");
  for (int i = 300; i < 450; ++i) {
    TerminalSessionTestAccess::AppendOutput(session, "line " + std::to_string(i) + "\r\n");
  }
  const TerminalRowSpaceChange change = space.Observe(session);
  Expect(change.rows_trimmed > 0 && change.rows_trimmed == session.ScrollbackTrimTotal() - trimmed_before,
         "the lines trimmed since the last look, got " + std::to_string(change.rows_trimmed));
  Expect(row.has_value() && TextAt(session, change.MapRow(*row)) == "line 290",
         "the row still names line 290: [" + TextAt(session, row ? change.MapRow(*row) : 0) + "]");
  space.Restart();
  Expect(space.Observe(session).rows_trimmed == session.ScrollbackTrimTotal(),
         "after a restart the whole trim total is new");
}

void TestObservingOlderHistoryMapsRowsDown() {
  Mirror mirror(5, 40);
  mirror.host.SetMaxScrollbackLines(5000);
  mirror.client.SetMaxScrollbackLines(5000);
  mirror.channel->history_source = &mirror.host;
  for (int i = 0; i < 1500; ++i) {
    mirror.Write("old " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(), "the newest history arrives");
  TerminalRowSpace space;
  (void)space.Observe(mirror.client);
  const std::optional<std::size_t> row = RowOf(mirror.client, "old 1400");
  Expect(row.has_value() && !RowOf(mirror.client, "old 0").has_value(), "only the newest lines are in the client");
  mirror.client.RequestOlderHostHistory();
  const TerminalRowSpaceChange change = space.Observe(mirror.client);
  Expect(change.rows_restored > 0, "older lines arrived above");
  Expect(row.has_value() && TextAt(mirror.client, change.MapRow(*row)).rfind("old 1400", 0) == 0,
         "the row still names old 1400");
  Expect(change.MapTopRow(0) == change.rows_restored, "a view at the top keeps showing the line it showed");
}

void TestObservingTheAlternateScreenReportsEachSwitchOnce() {
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 5, 20);
  TerminalRowSpace space;
  Expect(!space.Observe(session).screen_switched, "the main screen is where it starts");
  TerminalSessionTestAccess::AppendOutput(session, "\x1b[?1049h");
  Expect(space.Observe(session).screen_switched, "entering the alternate screen is a switch");
  Expect(!space.Observe(session).screen_switched, "reported once");
  TerminalSessionTestAccess::AppendOutput(session, "\x1b[?1049l");
  Expect(space.Observe(session).screen_switched, "leaving it is a switch");
}

void TestAMissedShiftWindowMapsNothingAndTheNextShiftsMapAgain() {
  Mirror mirror(3, 20);
  mirror.host.SetMaxScrollbackLines(100000);
  mirror.client.SetMaxScrollbackLines(100000);
  mirror.channel->history_source = &mirror.host;
  Expect(mirror.Sync(), "sync");
  mirror.Write("kept\r\n");
  Expect(mirror.Sync(), "the first line arrives");
  const auto withhold = [&](int lines) {
    for (int i = 0; i < lines; ++i) {
      mirror.Write("flood " + std::to_string(i) + "\r\n");
    }
    Expect(mirror.Sync(0), "the flood is withheld");
    mirror.Write("after\r\n");
    Expect(mirror.Sync(), "the line below arrives");
  };
  withhold(static_cast<int>(TerminalHostHistory::kMaxRowShifts + 2) * 500);
  TerminalRowSpace space;
  (void)space.Observe(mirror.client);
  const std::size_t pages = FillEveryGap(mirror);
  Expect(pages > TerminalHostHistory::kMaxRowShifts, "more pages than the shift window holds: " + std::to_string(pages));
  const TerminalRowSpaceChange missed = space.Observe(mirror.client);
  Expect(missed.shifts.empty() && missed.MapRow(10) == 10, "shifts older than the window are not guessed at");
  withhold(700);
  (void)space.Observe(mirror.client);
  Expect(FillEveryGap(mirror) == 2, "a new gap fills in two pages");
  Expect(space.Observe(mirror.client).shifts.size() == 2, "and the observer follows shifts again");
}

}

void RegisterTerminalRowSpaceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "TerminalRowSpace/AShiftMovesTheRowsAfterItAndATrimMovesEveryRowUp",
          TestAShiftMovesTheRowsAfterItAndATrimMovesEveryRowUp);
  AddTest(tests, "TerminalRowSpace/ObservingAGapFillMapsTheRowsBelowIt", TestObservingAGapFillMapsTheRowsBelowIt);
  AddTest(tests, "TerminalRowSpace/ObservingATrimMapsRowsToTheSameLines", TestObservingATrimMapsRowsToTheSameLines);
  AddTest(tests, "TerminalRowSpace/ObservingOlderHistoryMapsRowsDown", TestObservingOlderHistoryMapsRowsDown);
  AddTest(tests, "TerminalRowSpace/ObservingTheAlternateScreenReportsEachSwitchOnce",
          TestObservingTheAlternateScreenReportsEachSwitchOnce);
  AddTest(tests, "TerminalRowSpace/AMissedShiftWindowMapsNothingAndTheNextShiftsMapAgain",
          TestAMissedShiftWindowMapsNothingAndTheNextShiftsMapAgain);
}

}
