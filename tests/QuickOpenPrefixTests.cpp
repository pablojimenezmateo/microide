#include "TestSupport.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "util/JsonValue.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"
#include "workspace/state/QuickOpenMode.h"

namespace microide::tests {
namespace {

using TestAccess = workspace::WorkspaceShell::TestAccess;
using workspace::QuickOpenMode;
using workspace::QuickOpenModeOfQuery;
using workspace::QueryAfterQuickOpenPrefix;
using workspace::WithQuickOpenPrefix;

constexpr SDL_Keymod kCtrl = SDL_KMOD_CTRL;
constexpr auto kCtrlShift = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT);

std::string NumberedLines(int count) {
  std::string text;
  for (int i = 1; i <= count; ++i) {
    text += "line " + std::to_string(i) + "\n";
  }
  return text;
}

struct Shown {
  std::string mode;
  std::string kind;
  std::string query;
};

Shown ShownPicker(workspace::WorkspaceShell& shell) {
  const util::JsonValue ui = TestAccess::ControlUi(shell);
  const util::JsonValue& overlay = ui["overlay"];
  Shown shown;
  if (overlay["visible"].AsBool(false)) {
    shown.mode = overlay["mode"].AsString();
    shown.kind = overlay["kind"].IsString() ? overlay["kind"].AsString() : std::string{};
    shown.query = overlay["query"].IsString() ? overlay["query"].AsString() : std::string{};
  }
  return shown;
}

std::string Describe(const Shown& shown) {
  return shown.mode + (shown.kind.empty() ? "" : "/" + shown.kind) + " '" + shown.query + "'";
}

void ExpectShown(workspace::WorkspaceShell& shell, std::string_view mode, std::string_view kind,
                 std::string_view query, const std::string& what) {
  const Shown shown = ShownPicker(shell);
  Expect(shown.mode == mode && shown.kind == kind && shown.query == query,
         what + ": want " + std::string(mode) + (kind.empty() ? "" : "/" + std::string(kind)) + " '" +
             std::string(query) + "', got " + Describe(shown));
}

void TestThePrefixNamesTheMode() {
  Expect(QuickOpenModeOfQuery("") == QuickOpenMode::Files, "an empty query is files");
  Expect(QuickOpenModeOfQuery("main.cpp:5") == QuickOpenMode::Files, "a file:line query is files");
  Expect(QuickOpenModeOfQuery(">sort") == QuickOpenMode::Commands, "> is commands");
  Expect(QuickOpenModeOfQuery("@init") == QuickOpenMode::DocumentSymbol, "@ is symbols in the file");
  Expect(QuickOpenModeOfQuery("#Widget") == QuickOpenMode::WorkspaceSymbol, "# is workspace symbols");
  Expect(QuickOpenModeOfQuery(":12") == QuickOpenMode::Line, ": is a line");
  Expect(QuickOpenModeOfQuery("!plan") == QuickOpenMode::Note, "! is a note");
  Expect(QueryAfterQuickOpenPrefix(">sort", QuickOpenMode::Commands) == "sort", "the prefix is not matched");
  Expect(QueryAfterQuickOpenPrefix("sort", QuickOpenMode::Commands) == "sort", "an unprefixed query is kept");
  Expect(WithQuickOpenPrefix(QuickOpenMode::Commands, ">sort") == ">sort", "a seed is not prefixed twice");
  Expect(WithQuickOpenPrefix(QuickOpenMode::Line, "4") == ":4", "a seed gets its mode's prefix");
  Expect(WithQuickOpenPrefix(QuickOpenMode::Files, "a.txt") == "a.txt", "files have no prefix");
}

void TestTypingAPrefixSwitchesAndBackspaceReturnsToFiles() {
  FlowFixture fixture("main.txt", NumberedLines(30));
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_P, kCtrl)});
  ExpectShown(fixture.shell, "file-finder", "", "", "Ctrl+P");
  (void)DispatchEvents(fixture.shell, {TextInputEvent(">")});
  ExpectShown(fixture.shell, "command-palette", "", ">", "typing >");
  (void)DispatchEvents(fixture.shell, {TextInputEvent("sort")});
  ExpectShown(fixture.shell, "command-palette", "", ">sort", "typing on after >");
  Expect(ShownPicker(fixture.shell).query == ">sort" && TestAccess::ControlUi(fixture.shell)["overlay"]["count"].AsInt() > 0,
         "the text after > filters the commands");
  for (int i = 0; i < 4; ++i) {
    (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_BACKSPACE)});
  }
  ExpectShown(fixture.shell, "command-palette", "", ">", "Backspace down to the prefix");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_BACKSPACE)});
  ExpectShown(fixture.shell, "file-finder", "", "", "Backspace on the empty command query");

  const auto round_trip = [&](const char* prefix, std::string_view mode, std::string_view kind) {
    (void)DispatchEvents(fixture.shell, {TextInputEvent(prefix)});
    ExpectShown(fixture.shell, mode, kind, prefix, std::string("typing ") + prefix);
    (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_BACKSPACE)});
    ExpectShown(fixture.shell, "file-finder", "", "", std::string("Backspace on ") + prefix);
  };
  round_trip("@", "quick-pick", "document-symbol");
  round_trip("#", "quick-pick", "workspace-symbol");
  round_trip(":", "quick-pick", "go-to-line");
  round_trip("!", "quick-pick", "note");
}

void TestReplacingThePrefixMovesBetweenModes() {
  FlowFixture fixture("main.txt", NumberedLines(30));
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_P, kCtrl), TextInputEvent(":4")});
  ExpectShown(fixture.shell, "quick-pick", "go-to-line", ":4", "typing :4");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_A, kCtrl), TextInputEvent(">wrap")});
  ExpectShown(fixture.shell, "command-palette", "", ">wrap", "replacing :4 with >wrap");
  (void)DispatchEvents(fixture.shell, {TextInputEvent(" #1")});
  ExpectShown(fixture.shell, "command-palette", "", ">wrap #1", "a prefix character after the first stays text");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_A, kCtrl), TextInputEvent("main")});
  ExpectShown(fixture.shell, "file-finder", "", "main", "replacing the query with a plain one");
}

void TestOpenersSeedThePrefixWithoutSwitching() {
  FlowFixture fixture("main.txt", NumberedLines(30));
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_P, kCtrlShift)});
  ExpectShown(fixture.shell, "command-palette", "", ">", "Ctrl+Shift+P");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_ESCAPE)});
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_G, kCtrl)});
  ExpectShown(fixture.shell, "quick-pick", "go-to-line", ":", "Ctrl+G");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_ESCAPE)});
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_O, kCtrlShift)});
  ExpectShown(fixture.shell, "quick-pick", "document-symbol", "@", "Ctrl+Shift+O");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_ESCAPE)});
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "workspace-symbol Widget"), "workspace-symbol runs");
  ExpectShown(fixture.shell, "quick-pick", "workspace-symbol", "#Widget", "workspace-symbol Widget");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_ESCAPE)});
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "notes-go plan"), "Go to Note runs");
  ExpectShown(fixture.shell, "quick-pick", "note", "!plan", "notes-go plan");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_ESCAPE)});
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_P, kCtrl)});
  ExpectShown(fixture.shell, "file-finder", "", "", "the next Ctrl+P opens on an empty query");
}

void TestAPasteThatStartsWithAPrefixSwitches() {
  FlowFixture fixture("main.txt", NumberedLines(30));
  TestAccess::SetClipboardTextReader(fixture.shell, []() -> std::optional<std::string> { return ">sort"; });
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_P, kCtrl), KeyDownEvent(SDLK_V, kCtrl)});
  ExpectShown(fixture.shell, "command-palette", "", ">sort", "pasting >sort into Go to File");
}

void TestGoToLinePreviewsAndEnterGoes() {
  FlowFixture fixture("main.txt", NumberedLines(30));
  auto& editor = TestAccess::ActiveEditor(fixture.shell);
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_G, kCtrl), TextInputEvent("12")});
  Expect(editor.cursor_line() == 11, "typing 12 previews line 12, at " + std::to_string(editor.cursor_line() + 1));
  const util::JsonValue overlay = TestAccess::ControlUi(fixture.shell)["overlay"];
  Expect(overlay["count"].AsInt() == 1, "one row names the line");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_RETURN)});
  Expect(!TestAccess::OverlayVisible(fixture.shell), "Enter closes the picker");
  Expect(editor.cursor_line() == 11, "Enter goes to line 12, at " + std::to_string(editor.cursor_line() + 1));

  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_G, kCtrl), TextInputEvent("5:3"), KeyDownEvent(SDLK_RETURN)});
  Expect(editor.cursor_line() == 4 && editor.cursor_column() == 2,
         "5:3 goes to line 5, column 3, at " + std::to_string(editor.cursor_line() + 1) + ":" +
             std::to_string(editor.cursor_column() + 1));

  const std::size_t last = editor.lines().size() - 1;
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_G, kCtrl), TextInputEvent("999"), KeyDownEvent(SDLK_RETURN)});
  Expect(editor.cursor_line() == last, "a line past the end goes to the last, at " + std::to_string(editor.cursor_line() + 1));

  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_G, kCtrl), TextInputEvent("x")});
  Expect(TestAccess::ControlUi(fixture.shell)["overlay"]["count"].AsInt() == 0, "a line that is not a number has no row");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_RETURN)});
  Expect(editor.cursor_line() == last, "and Enter goes nowhere");
}

void TestEscapeFromGoToLineRestoresTheCaretAndTheScroll() {
  FlowFixture fixture("main.txt", NumberedLines(400));
  auto& editor = TestAccess::ActiveEditor(fixture.shell);
  editor.ApplyRestoredViewState(200, 3, 180, editor.horizontal_scroll());
  fixture.shell.Render(fixture.canvas.renderer(), fixture.width, fixture.height);
  (void)fixture.shell.ConsumePendingRenderInvalidation();
  const std::size_t line = editor.cursor_line();
  const std::size_t column = editor.cursor_column();
  const std::size_t scroll = editor.scroll_line();
  Expect(line == 200 && column == 3, "the fixture puts the caret at 201:4");

  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_G, kCtrl), TextInputEvent("7")});
  Expect(editor.cursor_line() == 6 && editor.scroll_line() != scroll, "typing 7 previews line 7 and scrolls to it");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_ESCAPE)});
  Expect(!TestAccess::OverlayVisible(fixture.shell), "Escape closes the picker");
  Expect(editor.cursor_line() == line && editor.cursor_column() == column,
         "Escape puts the caret back at 201:4, at " + std::to_string(editor.cursor_line() + 1) + ":" +
             std::to_string(editor.cursor_column() + 1));
  Expect(editor.scroll_line() == scroll, "Escape puts the scroll back at " + std::to_string(scroll) + ", at " +
                                             std::to_string(editor.scroll_line()));

  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_G, kCtrl), TextInputEvent("9")});
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_BACKSPACE), KeyDownEvent(SDLK_BACKSPACE)});
  ExpectShown(fixture.shell, "file-finder", "", "", "leaving Go to Line for files");
  Expect(editor.cursor_line() == line && editor.scroll_line() == scroll,
         "leaving the line mode puts the view back too");
}


void TestAPreviewLeavesNoPlaceInTheNavigationHistory() {
  FlowFixture fixture("main.txt", NumberedLines(120));
  auto& editor = TestAccess::ActiveEditor(fixture.shell);
  const auto frame = [&](std::initializer_list<SDL_Event> events) {
    (void)DispatchEvents(fixture.shell, events);
    fixture.shell.Render(fixture.canvas.renderer(), fixture.width, fixture.height);
    (void)fixture.shell.ConsumePendingRenderInvalidation();
  };
  frame({KeyDownEvent(SDLK_G, kCtrl)});
  frame({TextInputEvent("5")});
  frame({TextInputEvent("0")});
  Expect(editor.cursor_line() == 49, "the preview is on line 50");
  frame({KeyDownEvent(SDLK_ESCAPE)});
  frame({KeyDownEvent(SDLK_G, kCtrl)});
  frame({TextInputEvent("9")});
  frame({TextInputEvent("0")});
  frame({KeyDownEvent(SDLK_RETURN)});
  Expect(editor.cursor_line() == 89, "Enter goes to line 90");
  frame({KeyDownEvent(SDLK_LEFT, SDL_KMOD_ALT)});
  Expect(editor.cursor_line() == 0, "Alt+Left goes back to where the jump started, line 1, not to a line the "
                                    "previews passed; at " + std::to_string(editor.cursor_line() + 1));
  frame({KeyDownEvent(SDLK_LEFT, SDL_KMOD_ALT)});
  Expect(editor.cursor_line() == 0, "and no older place was recorded; at " + std::to_string(editor.cursor_line() + 1));
}

void TestThePalettesGoToLineRowOpensTheLinePicker() {
  FlowFixture fixture("main.txt", NumberedLines(30));
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_P, kCtrlShift), TextInputEvent("go to line"),
                                       KeyDownEvent(SDLK_RETURN)});
  ExpectShown(fixture.shell, "quick-pick", "go-to-line", ":", "Go to Line from the palette");
  (void)DispatchEvents(fixture.shell, {TextInputEvent("7"), KeyDownEvent(SDLK_RETURN)});
  Expect(TestAccess::ActiveEditor(fixture.shell).cursor_line() == 6, "and 7 Enter goes to line 7");
}

}

void RegisterQuickOpenPrefixTests(std::vector<TestCase>& tests) {
  AddTest(tests, "QuickOpenPrefix/ThePrefixNamesTheMode", TestThePrefixNamesTheMode);
  AddTest(tests, "QuickOpenPrefix/TypingAPrefixSwitchesAndBackspaceReturnsToFiles",
          TestTypingAPrefixSwitchesAndBackspaceReturnsToFiles);
  AddTest(tests, "QuickOpenPrefix/ReplacingThePrefixMovesBetweenModes", TestReplacingThePrefixMovesBetweenModes);
  AddTest(tests, "QuickOpenPrefix/OpenersSeedThePrefixWithoutSwitching", TestOpenersSeedThePrefixWithoutSwitching);
  AddTest(tests, "QuickOpenPrefix/APasteThatStartsWithAPrefixSwitches", TestAPasteThatStartsWithAPrefixSwitches);
  AddTest(tests, "QuickOpenPrefix/GoToLinePreviewsAndEnterGoes", TestGoToLinePreviewsAndEnterGoes);
  AddTest(tests, "QuickOpenPrefix/EscapeFromGoToLineRestoresTheCaretAndTheScroll",
          TestEscapeFromGoToLineRestoresTheCaretAndTheScroll);
  AddTest(tests, "QuickOpenPrefix/APreviewLeavesNoPlaceInTheNavigationHistory",
          TestAPreviewLeavesNoPlaceInTheNavigationHistory);
  AddTest(tests, "QuickOpenPrefix/ThePalettesGoToLineRowOpensTheLinePicker",
          TestThePalettesGoToLineRowOpensTheLinePicker);
}

}
