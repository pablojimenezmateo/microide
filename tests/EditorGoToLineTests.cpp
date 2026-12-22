#include "TestSupport.h"

#include "workspace/actions/WorkspaceActionRequests.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <filesystem>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;
using microide::workspace::BuildLineNavigationRequest;
using microide::workspace::WorkspaceShell;

struct GoToFixture {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;

  GoToFixture() {
    const std::filesystem::path root = temp_dir.path() / "project";
    std::filesystem::create_directories(root);
    const std::filesystem::path source = root / "main.cpp";
    WriteFile(source,
              "first line\n"
              "second line\n"
              "ünïcødé here\n"
              "fourth line\n"
              "fifth line\n");
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 800);
    WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  }

  microide::editor::TextViewport& viewport() {
    auto* v = WorkspaceShellTestAccess::ActiveEditorOrNull(shell);
    Expect(v != nullptr, "the go-to fixture must have an active viewport");
    return *v;
  }

  bool Goto(const std::string& spec) {
    return WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::Goto, {spec});
  }
  void Jump(const std::string& spec) {
    WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::Jump, {spec});
  }
  std::size_t Line() { return viewport().cursor_line(); }
  std::size_t Column() { return viewport().cursor_column(); }
};

void TestGoToLineIsOneBased() {
  GoToFixture fixture;
  fixture.Goto("1");
  Expect(fixture.Line() == 0, "line 1 is the first line");
  fixture.Goto("4");
  Expect(fixture.Line() == 3, "line 4 is the fourth line, 0-based 3");
}

void TestGoToColumnCountsCharactersNotBytes() {
  GoToFixture fixture;
  fixture.Goto("3:5");
  Expect(fixture.Line() == 2, "the caret should be on the unicode line");
  Expect(fixture.Column() > 4,
         "a 1-based CHARACTER column must resolve past the multibyte prefix, so the "
         "byte column is greater than the naive 4");

  fixture.Goto("1:5");
  Expect(fixture.Line() == 0 && fixture.Column() == 4,
         "on an ASCII line the 5th character is byte 4");
}

void TestGoToBeyondTheEndClampsToTheLastLine() {
  GoToFixture fixture;
  fixture.Goto("9999");
  Expect(fixture.Line() == fixture.viewport().line_count() - 1,
         "a line past the end clamps to the last line rather than failing");
}

void TestGotoRejectsNonPositiveLines() {
  GoToFixture fixture;
  fixture.Goto("3");
  const std::size_t settled = fixture.Line();
  Expect(settled == 2, "the fixture should be parked on line 3 before the bad input");

  fixture.Goto("-1");
  Expect(fixture.Line() == settled, "goto -1 must not move the caret");
  fixture.Goto("0");
  Expect(fixture.Line() == settled, "goto 0 must not move the caret either");
}

void TestJumpIsARelativeDelta() {
  GoToFixture fixture;
  fixture.Goto("3");
  Expect(fixture.Line() == 2, "start from line 3");

  fixture.Jump("2");
  Expect(fixture.Line() == 4, "jump 2 moves two lines down, not to line 2");
  fixture.Jump("-3");
  Expect(fixture.Line() == 1, "jump -3 moves three lines up");
  fixture.Jump("0");
  Expect(fixture.Line() == 1, "jump 0 stays put");

  fixture.Jump("-9999");
  Expect(fixture.Line() == 0, "a delta past the start clamps to the first line");
  fixture.Jump("9999");
  Expect(fixture.Line() == fixture.viewport().line_count() - 1,
         "a delta past the end clamps to the last line");

  fixture.Goto("3");
  fixture.Jump("9223372036854775807");
  Expect(fixture.Line() == fixture.viewport().line_count() - 1, "the largest delta there is goes to the last line");
  fixture.Goto("3");
  fixture.Jump("-9223372036854775808");
  Expect(fixture.Line() == 0, "and the smallest one to the first");
}

void TestZeroLineIsRejectedForGotoAndAcceptedForJump() {
  Expect(!BuildLineNavigationRequest({"0"}, false).has_value(),
         "goto must reject line 0, which is not a 1-based line");
  Expect(BuildLineNavigationRequest({"0"}, true).has_value(),
         "jump accepts 0, which stays on the line");
}

void TestMalformedSpecsAreRejected() {
  const char* bad[] = {"", "abc", ":5", "12:", "12:-5", "12:5:7", "1 2", "+"};
  for (const char* spec : bad) {
    Expect(!BuildLineNavigationRequest({spec}, false).has_value(),
           "a malformed line spec must be rejected rather than partly parsed");
  }
  Expect(!BuildLineNavigationRequest({}, false).has_value(),
         "no argument at all is not a location");

  const auto plain = BuildLineNavigationRequest({"12"}, false);
  Expect(plain.has_value() && plain->requested_line == 12 && plain->column == 0,
         "a bare line number parses with no column");
  const auto with_column = BuildLineNavigationRequest({"12:5"}, false);
  Expect(with_column.has_value() && with_column->requested_line == 12 &&
             with_column->column == 5,
         "line:column parses both halves");
  const auto negative = BuildLineNavigationRequest({"-3"}, false);
  Expect(negative.has_value() && negative->requested_line == -3,
         "a negative line parses: jump reads it as lines up");
  const auto plus = BuildLineNavigationRequest({"+2:4"}, true);
  Expect(plus.has_value() && plus->requested_line == 2 && plus->column == 4,
         "a leading + parses as the plain number, column and all");
}

void TestJumpPlusMovesForwardAndAJunkArgumentIsRefused() {
  GoToFixture fixture;
  fixture.Goto("3");
  fixture.Jump("+2");
  Expect(fixture.Line() == 4, "jump +2 from line 3 lands on line 5 (0-based 4)");
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(fixture.shell, "jump abc"),
         "jump with a non-location argument is refused");
  Expect(fixture.Line() == 4, "and the caret stays where it was");
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(fixture.shell, "goto x:y"),
         "goto with a non-location argument is refused");
}

}

void RegisterEditorGoToLineTests(std::vector<TestCase>& tests) {
  AddTest(tests, "EditorGoToLine/LineIsOneBased", TestGoToLineIsOneBased);
  AddTest(tests, "EditorGoToLine/ColumnCountsCharactersNotBytes",
          TestGoToColumnCountsCharactersNotBytes);
  AddTest(tests, "EditorGoToLine/BeyondTheEndClampsToTheLastLine",
          TestGoToBeyondTheEndClampsToTheLastLine);
  AddTest(tests, "EditorGoToLine/GotoRejectsNonPositiveLines",
          TestGotoRejectsNonPositiveLines);
  AddTest(tests, "EditorGoToLine/JumpIsARelativeDelta", TestJumpIsARelativeDelta);
  AddTest(tests, "EditorGoToLine/ZeroLineRejectedForGotoAcceptedForJump",
          TestZeroLineIsRejectedForGotoAndAcceptedForJump);
  AddTest(tests, "EditorGoToLine/MalformedSpecsAreRejected", TestMalformedSpecsAreRejected);
  AddTest(tests, "EditorGoToLine/JumpPlusMovesForwardAndAJunkArgumentIsRefused",
          TestJumpPlusMovesForwardAndAJunkArgumentIsRefused);
}

}
