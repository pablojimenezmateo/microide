#include "TestSupport.h"

#include "editor/SnippetEngine.h"
#include "editor/TextViewport.h"
#include "util/StringUtil.h"

#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>

namespace microide::tests {
namespace {

using microide::editor::SelectionRange;
using microide::editor::SnippetSessionState;
using microide::editor::CommitSnippetSession;
using microide::editor::SnippetOnCaretMoved;
using microide::editor::SnippetNavigateTab;
using microide::editor::TextPosition;
using microide::editor::SnippetTryInsertText;
using microide::editor::SnippetTryBackspace;
using microide::editor::SnippetTryDeleteForward;
using microide::editor::ExpandSnippetAtSelection;
using microide::editor::ParseSnippetBody;
using microide::editor::TextViewport;
using microide::util::IsValidUtf8;

void TestSnippetParseHoldsItsInvariantsOnRandomBodies() {
  static constexpr std::string_view kTokens[] = {
      "$", "{", "}", "0", "1", "2", "12", ":", "|", ",", "\\", "/", "a", " ", "\xc3\xa9",
      "\n", "TM_FILENAME", "UNKNOWN", "${1:", "${2|x,y|}", "$0", "${1/a/b/}", "\\$", "\\}"};
  std::mt19937 rng(20261029);
  std::uniform_int_distribution<std::size_t> pick(0, std::size(kTokens) - 1);
  std::uniform_int_distribution<int> length(1, 40);
  const auto resolve = [](std::string_view name) -> std::optional<std::string> {
    if (name == "TM_FILENAME") {
      return std::string("f\xc3\xa9.cpp");
    }
    return std::nullopt;
  };
  int failures = 0;
  for (int round = 0; round < 20000 && failures == 0; ++round) {
    std::string body;
    for (int i = length(rng); i > 0; --i) {
      body += kTokens[pick(rng)];
    }
    const auto parsed = ParseSnippetBody(body, resolve);
    const std::string_view expanded = parsed.expanded;
    for (std::size_t i = 0; i < parsed.occurrences.size(); ++i) {
      const auto& occurrence = parsed.occurrences[i];
      bool ok = occurrence.start_off <= occurrence.end_off && occurrence.end_off <= expanded.size();
      for (const std::size_t off : {occurrence.start_off, occurrence.end_off}) {
        ok = ok && (off >= expanded.size() ||
                    !microide::util::IsUtf8ContinuationByte(static_cast<unsigned char>(expanded[off])));
      }
      if (ok && occurrence.parent != microide::editor::SnippetParseResult::kNoParent) {
        ok = occurrence.parent < parsed.occurrences.size() && occurrence.parent != i;
        if (ok) {
          const auto& parent = parsed.occurrences[occurrence.parent];
          ok = parent.start_off <= occurrence.start_off && occurrence.end_off <= parent.end_off;
        }
      }
      if (!ok) {
        ++failures;
        Expect(false, "occurrence " + std::to_string(i) + " is out of place for body '" + body + "'");
        break;
      }
    }
    if (round % 50 == 0 && failures == 0) {
      TextViewport viewport;
      viewport.LoadContent("x\ny", "/tmp/snippet.cpp");
      viewport.MoveCursorTo(0, 1);
      SnippetSessionState session;
      (void)ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 1}, {0, 1}}, body);
      for (int tab = 0; tab < 4 && session.active; ++tab) {
        (void)SnippetNavigateTab(viewport, session, false);
        (void)SnippetTryInsertText(viewport, session, "\xc3\xa9");
        (void)SnippetTryBackspace(viewport, session);
      }
      for (const std::string& line : viewport.lines()) {
        if (!IsValidUtf8(line)) {
          ++failures;
          Expect(false, "expanding '" + body + "' left invalid UTF-8 in the buffer");
          break;
        }
      }
    }
  }
}

void TestSnippetSimpleExpansion() {
  TextViewport viewport;
  viewport.LoadContent("x", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 1);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 1}, {0, 1}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "(${1:world})$0"),
         "snippet expansion should apply");
  Expect(viewport.lines()[0] == "x(world)",
         "zero-width trigger at end should insert snippet after existing text");
  Expect(session.active, "placeholder session should be active before final stop");
}

std::string SnippetBufferText(const TextViewport& viewport) {
  std::string out;
  for (std::size_t i = 0; i < viewport.lines().size(); ++i) {
    if (i != 0) {
      out += "\\n";
    }
    out += viewport.lines()[i];
  }
  return out;
}

std::string DescribeSnippetRange(const SelectionRange& range) {
  return "(" + std::to_string(range.start.line) + "," + std::to_string(range.start.column) + ")-(" +
         std::to_string(range.end.line) + "," + std::to_string(range.end.column) + ")";
}

std::string DescribeSnippetTab(const SnippetSessionState& session, int tab) {
  const auto found = session.ranges_by_tab.find(tab);
  if (found == session.ranges_by_tab.end()) {
    return "none";
  }
  std::string out = std::to_string(found->second.size()) + " range(s)";
  for (const editor::SnippetStopRange& range : found->second) {
    out += " " + DescribeSnippetRange(range.Range());
  }
  return out;
}

bool ExpandSnippetInAnEmptyDocument(TextViewport& viewport, SnippetSessionState& session,
                                    std::string_view body) {
  viewport.LoadContent("", "/tmp/snippet.cpp");
  viewport.BeginUndoGroup();
  return ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 0}, {0, 0}}, body);
}

void TestSnippetMultiLinePlaceholderKeepsItsEndColumnWhenAnEarlierStopGrows() {
  TextViewport viewport;
  SnippetSessionState session;
  Expect(ExpandSnippetInAnEmptyDocument(viewport, session, "$1 ${2:foo\nbar}baz"),
         "fixture: the snippet expands");
  Expect(SnippetBufferText(viewport) == " foo\\nbarbaz",
         "fixture: the expansion is ' foo' / 'barbaz', got: " + SnippetBufferText(viewport));
  const auto before = session.ranges_by_tab.find(2);
  Expect(before != session.ranges_by_tab.end() && before->second.size() == 1 &&
             before->second[0].start == TextPosition{0, 1} &&
             before->second[0].end == TextPosition{1, 3},
         "fixture: tab 2 spans (0,1)-(1,3), got: " + DescribeSnippetTab(session, 2));

  Expect(SnippetTryInsertText(viewport, session, "a"), "fixture: typing at the first stop is taken");
  Expect(SnippetBufferText(viewport) == "a foo\\nbarbaz",
         "fixture: the typed text lands at the first stop, got: " + SnippetBufferText(viewport));
  const auto after = session.ranges_by_tab.find(2);
  Expect(after != session.ranges_by_tab.end() && after->second.size() == 1 &&
             after->second[0].start == TextPosition{0, 2} &&
             after->second[0].end == TextPosition{1, 3},
         "tab 2 starts one column later and still ends at (1,3), got: " +
             DescribeSnippetTab(session, 2));

  Expect(SnippetNavigateTab(viewport, session, false), "fixture: Tab goes to the second stop");
  Expect(viewport.SelectedText() == "foo\nbar",
         "the second stop selects its whole placeholder, got: '" + viewport.SelectedText() + "'");
}

void TestSnippetTypingOverAPlaceholderDropsTheStopsNestedInItAndKeepsTheirMirrorsOutside() {
  TextViewport viewport;
  SnippetSessionState session;
  Expect(ExpandSnippetInAnEmptyDocument(viewport, session, "$3 ${1:a ${2:b ${3:c}}}$0"),
         "fixture: the snippet expands");
  Expect(SnippetBufferText(viewport) == "c a b c",
         "fixture: the expansion is 'c a b c', got: " + SnippetBufferText(viewport));
  Expect(SnippetTryInsertText(viewport, session, "x"), "fixture: typing over the first stop is taken");
  Expect(SnippetBufferText(viewport) == "c x",
         "fixture: the typed text replaces the placeholder, got: " + SnippetBufferText(viewport));
  Expect(session.ranges_by_tab.count(2) == 0,
         "tab 2 was inside the replaced placeholder and is gone, got: " +
             DescribeSnippetTab(session, 2));
  const auto outer = session.ranges_by_tab.find(3);
  Expect(outer != session.ranges_by_tab.end() && outer->second.size() == 1,
         "tab 3 keeps only its mirror outside the replaced placeholder, got: " +
             DescribeSnippetTab(session, 3));
}

void TestSnippetTypingOverAPlaceholderDropsEveryLevelNestedInIt() {
  TextViewport viewport;
  SnippetSessionState session;
  Expect(ExpandSnippetInAnEmptyDocument(viewport, session, "${1:a ${2:b ${3:c}}}$0"),
         "fixture: the snippet expands");
  Expect(SnippetBufferText(viewport) == "a b c",
         "fixture: the expansion is 'a b c', got: " + SnippetBufferText(viewport));
  Expect(SnippetTryInsertText(viewport, session, "x"), "fixture: typing over the first stop is taken");
  Expect(SnippetBufferText(viewport) == "x",
         "fixture: the typed text replaces the placeholder, got: " + SnippetBufferText(viewport));
  Expect(session.ranges_by_tab.count(2) == 0 && session.ranges_by_tab.count(3) == 0,
         "tabs 2 and 3 were inside the replaced placeholder and are gone, got tab 2: " +
             DescribeSnippetTab(session, 2) + ", tab 3: " + DescribeSnippetTab(session, 3));
}

void TestSnippetTypingOverAPlaceholderLeavesItsMultiLineMirrorInPlace() {
  TextViewport viewport;
  SnippetSessionState session;
  Expect(ExpandSnippetInAnEmptyDocument(viewport, session, "${1:x} ${1:y\nz}"),
         "fixture: the snippet expands");
  Expect(SnippetBufferText(viewport) == "x y\\nz",
         "fixture: the expansion is 'x y' / 'z', got: " + SnippetBufferText(viewport));
  Expect(SnippetTryInsertText(viewport, session, "!"), "fixture: typing over the first stop is taken");
  Expect(viewport.lines()[0].starts_with("! "),
         "the typed text replaces the first placeholder and the space after it stays, got: " +
             SnippetBufferText(viewport));
}

void TestSnippetTypingInANestedMirrorLeavesTheFirstLineOfItsMultiLineParentAlone() {
  TextViewport viewport;
  SnippetSessionState session;
  Expect(ExpandSnippetInAnEmptyDocument(viewport, session, "${1:a\n${2:b $1}}"),
         "fixture: the snippet expands");
  Expect(SnippetBufferText(viewport) == "a\\nb ",
         "fixture: the expansion is 'a' / 'b ', got: " + SnippetBufferText(viewport));
  viewport.ClearSelection();
  viewport.MoveCursorTo(1, 2);
  const bool taken = SnippetTryInsertText(viewport, session, "x");
  Expect(viewport.lines()[0] == "a",
         std::string("typing at (1,2) leaves the first line alone (the snippet ") +
             (taken ? "took" : "declined") + " the text), got: " + SnippetBufferText(viewport));
}

void TestSnippetCyclingAChoiceLeavesAMirrorThatSpansLinesAlone() {
  TextViewport viewport;
  SnippetSessionState session;
  Expect(ExpandSnippetInAnEmptyDocument(viewport, session, "${1:|aa,bbb|}-$2 ${1:x\ny}$0"), "fixture: expands");
  Expect(SnippetBufferText(viewport) == "aa- x\\ny", "fixture: the text, got: " + SnippetBufferText(viewport));
  Expect(DescribeSnippetTab(session, 1) == "2 range(s) (0,0)-(0,2) (0,4)-(1,1)",
         "fixture: the choice and a placeholder of its tab that spans lines, got: " + DescribeSnippetTab(session, 1));
  Expect(SnippetNavigateTab(viewport, session, false), "Tab cycles the choice");
  Expect(SnippetBufferText(viewport) == "bbb- x\\ny",
         "the choice is replaced and the placeholder that spans lines is not written to, got: " +
             SnippetBufferText(viewport));
  Expect(DescribeSnippetTab(session, 1) == "2 range(s) (0,0)-(0,3) (0,5)-(1,1)" &&
             DescribeSnippetTab(session, 2) == "1 range(s) (0,4)-(0,4)",
         "and every stop after the choice moves with it, got: " + DescribeSnippetTab(session, 1) + " and " +
             DescribeSnippetTab(session, 2));
}

void TestSnippetTypingOverAStopDropsAMirrorNestedInIt() {
  TextViewport viewport;
  SnippetSessionState session;
  Expect(ExpandSnippetInAnEmptyDocument(viewport, session, "${1:a$1} $1"), "fixture: expands");
  Expect(SnippetBufferText(viewport) == "a a", "fixture: the text, got: " + SnippetBufferText(viewport));
  Expect(DescribeSnippetTab(session, 1) == "4 range(s) (0,0)-(0,1) (0,1)-(0,1) (0,2)-(0,3) (0,3)-(0,3)",
         "fixture: a stop and its mirror, each with the mirror nested in it, got: " + DescribeSnippetTab(session, 1));
  Expect(SnippetTryInsertText(viewport, session, "x"), "typing over the stop is taken");
  Expect(SnippetBufferText(viewport) == "x x",
         "the text is written once in the stop and once in the mirror after it, got: " +
             SnippetBufferText(viewport));
  Expect(DescribeSnippetTab(session, 1) == "2 range(s) (0,0)-(0,1) (0,2)-(0,3)",
         "and the mirrors that were inside the replaced text are gone, got: " + DescribeSnippetTab(session, 1));
}

void TestSnippetTwoMirrorsAtOnePlaceKeepTheirOwnText() {
  TextViewport viewport;
  SnippetSessionState session;
  Expect(ExpandSnippetInAnEmptyDocument(viewport, session, "$1$1"), "fixture: expands");
  Expect(SnippetTryInsertText(viewport, session, "a"), "the first key is taken");
  Expect(SnippetBufferText(viewport) == "aa" && DescribeSnippetTab(session, 1) == "2 range(s) (0,0)-(0,1) (0,1)-(0,2)",
         "each mirror holds its own copy, got: " + SnippetBufferText(viewport) + " " + DescribeSnippetTab(session, 1));
  Expect(SnippetTryInsertText(viewport, session, "b"), "the second key is taken");
  Expect(SnippetBufferText(viewport) == "abab" && DescribeSnippetTab(session, 1) == "2 range(s) (0,0)-(0,2) (0,2)-(0,4)",
         "and goes on doing so, got: " + SnippetBufferText(viewport) + " " + DescribeSnippetTab(session, 1));
}

void TestSnippetZeroWidthStopBeforeTheEditedOneStaysWhereItIs() {
  TextViewport viewport;
  SnippetSessionState session;
  Expect(ExpandSnippetInAnEmptyDocument(viewport, session, "$2$1"), "fixture: the snippet expands");
  Expect(SnippetBufferText(viewport).empty(),
         "fixture: two bare stops expand to nothing, got: " + SnippetBufferText(viewport));
  Expect(SnippetTryInsertText(viewport, session, "a"), "fixture: typing at the first stop is taken");
  Expect(SnippetBufferText(viewport) == "a",
         "fixture: the first stop holds 'a', got: " + SnippetBufferText(viewport));
  Expect(SnippetNavigateTab(viewport, session, false), "fixture: Tab goes to the second stop");
  Expect(SnippetTryInsertText(viewport, session, "b"),
         "fixture: typing at the second stop is taken, tab 2: " + DescribeSnippetTab(session, 2));
  Expect(SnippetBufferText(viewport) == "ba",
         "the second stop is written before the first, got: " + SnippetBufferText(viewport));
}

void TestSnippetLinesTakeTheIndentationOfTheTriggerLine() {
  constexpr std::string_view kBody = "if (${1:ready}) {\n\t$0\n}\n\ndone();";
  struct Case {
    bool soft_tabs;
    std::string_view before;
    std::string_view after;
    std::size_t last_stop_column;
  };
  for (const Case& c : {Case{true, "{\n  x\n}\n", "{\n  if (ready) {\n    \n  }\n\n  done();\n}\n", 4},
                        Case{false, "{\n\tx\n}\n", "{\n\tif (ready) {\n\t\t\n\t}\n\n\tdone();\n}\n", 2},
                        Case{true, "{\nx\n}\n", "{\nif (ready) {\n  \n}\n\ndone();\n}\n", 2}}) {
    TextViewport viewport;
    viewport.LoadContent(std::string(c.before), "/tmp/snippet-indent.cpp");
    viewport.SetSoftTabs(c.soft_tabs);
    viewport.SetIndentWidth(2);
    const std::size_t trigger_end = viewport.lines().LineLength(1);
    SnippetSessionState session;
    viewport.BeginUndoGroup();
    Expect(ExpandSnippetAtSelection(viewport, session,
                                    SelectionRange{{1, trigger_end - 1}, {1, trigger_end}}, kBody),
           "the multi-line snippet expands");
    const std::string expanded = viewport.SerializeDocumentText();
    Expect(expanded == c.after, "each line stands under the trigger's line, got: " + expanded);
    const auto selected = viewport.selection_range();
    Expect(selected.has_value() && viewport.TextInRange(*selected) == "ready",
           "the first placeholder is selected");
    Expect(SnippetNavigateTab(viewport, session, false), "Tab goes to the last stop");
    Expect(viewport.cursor_line() == 2 && viewport.cursor_column() == c.last_stop_column,
           "the last stop is after the indentation of its line");
  }
}

void TestSnippetExpansionConsumesTheCaretSetAndRestoresItOnRefusal() {
  {
    TextViewport viewport;
    viewport.LoadContent("aa\nbb\ncc\n", "/tmp/snippet-multicaret.cpp");
    SnippetSessionState session;
    viewport.MoveCursorTo(0, 2);
    viewport.AddSecondaryCaret(1, 2);
    viewport.AddSecondaryCaret(2, 2);
    Expect(viewport.has_multiple_carets(), "three carets before the expansion");

    viewport.BeginUndoGroup();
    Expect(ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 2}, {0, 2}},
                                    "(${1:x})$0"),
           "the expansion applies at the trigger");
    Expect(viewport.lines()[0] == "aa(x)", "it expands at the trigger range only");
    Expect(viewport.lines()[1] == "bb" && viewport.lines()[2] == "cc",
           "the other carets' lines are untouched -- this is not a multi-caret expansion");
    Expect(!viewport.has_multiple_carets(),
           "the expansion consumed the secondary carets rather than leaving them at "
           "coordinates the expansion has already moved");
    Expect(session.active, "the placeholder session is live");
  }
  {
    TextViewport viewport;
    viewport.LoadContent("aa\nbb\ncc\n", "/tmp/snippet-refused.cpp");
    viewport.SetReadOnly(true);
    SnippetSessionState session;
    viewport.MoveCursorTo(0, 2);
    viewport.AddSecondaryCaret(1, 2);
    viewport.AddSecondaryCaret(2, 2);
    const auto before = viewport.secondary_carets();
    Expect(before.size() == 2, "two secondaries before the refused expansion");

    viewport.BeginUndoGroup();
    const bool expanded =
        ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 2}, {0, 2}}, "(${1:x})");
    Expect(!expanded, "a read-only buffer refuses the expansion");
    Expect(viewport.lines()[0] == "aa" && viewport.lines()[1] == "bb" &&
               viewport.lines()[2] == "cc",
           "a refused expansion leaves the buffer alone");
    const auto after = viewport.secondary_carets();
    Expect(after.size() == before.size() && after[0] == before[0] && after[1] == before[1],
           "a refused expansion puts the caret set back exactly, got " +
               std::to_string(after.size()) + " carets");
    Expect(!session.active, "no session is started by a refused expansion");
  }
}

void TestSnippetExpansionThatReproducesTheTriggerIsAnExpansion() {
  for (const std::string_view body : {std::string_view("WORD$0"), std::string_view("${1:WORD}")}) {
    TextViewport viewport;
    viewport.LoadContent("WORD\n", "/tmp/snippet-noop.cpp");
    viewport.MoveCursorTo(0, 4);
    SnippetSessionState session;
    viewport.BeginUndoGroup();
    Expect(ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 0}, {0, 4}}, body),
           "an expansion that reproduces its trigger succeeds: " + std::string(body));
    Expect(viewport.lines()[0] == "WORD", "and leaves the buffer reading as the expansion");
  }
  {
    TextViewport viewport;
    viewport.LoadContent("WORD\n", "/tmp/snippet-noop-placeholder.cpp");
    SnippetSessionState session;
    viewport.BeginUndoGroup();
    Expect(ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 0}, {0, 4}},
                                    "${1:WORD}x$0"),
           "a real edit with a placeholder expands");
    Expect(viewport.lines()[0] == "WORDx", "control: the edit landed");
  }
  {
    TextViewport viewport;
    viewport.LoadContent("WORD\n", "/tmp/snippet-noop-session.cpp");
    SnippetSessionState session;
    viewport.BeginUndoGroup();
    Expect(ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 0}, {0, 4}},
                                    "${1:WORD}"),
           "a placeholder over the text in place expands");
    Expect(session.active, "and its session is live");
    const auto selected = viewport.selection_range();
    Expect(selected.has_value() && selected->start.column == 0 && selected->end.column == 4,
           "with the placeholder selected");
  }
}

void TestSnippetMultiOccurrenceLinkedTab() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:x} ${1:y}$0"),
         "multi-tab1 expansion");
  Expect(viewport.lines()[0] == "x y", "both placeholders expand in place of trigger");
  Expect(session.ranges_by_tab[1].size() == 2u, "tab 1 should track both ranges");
  viewport.ClearSelection();
  viewport.MoveCursorTo(0, 1);
  Expect(SnippetTryInsertText(viewport, session, "!"),
         "insert should mirror across linked placeholders");
  Expect(viewport.lines()[0] == "x! y!",
         "linked edit mirrors at caret column inside each placeholder");
}

void TestSnippetMultiOccurrenceLinkedTabMultiKeystroke() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:x} ${1:y}$0"),
         "multi-tab1 expansion");
  Expect(viewport.lines()[0] == "x y", "both placeholders expand in place of trigger");

  viewport.ClearSelection();
  viewport.MoveCursorTo(0, 1);
  Expect(SnippetTryInsertText(viewport, session, "!"), "first mirrored keystroke");
  Expect(SnippetTryInsertText(viewport, session, "?"), "second mirrored keystroke");
  Expect(SnippetTryInsertText(viewport, session, "."), "third mirrored keystroke");
  Expect(viewport.lines()[0] == "x!?. y!?.",
         "successive linked edits must keep mirroring at the correct column in every occurrence");
}

void TestSnippetMirrorShiftAcrossLines() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet-lines.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger,
                                  "$1 $1 ${2:a}\nplain\n$1 $1 ${3:b}$0"),
         "a multi-line snippet with mirrors on two lines should expand");
  Expect(viewport.lines()[0] == "  a" && viewport.lines()[1] == "plain" &&
             viewport.lines()[2] == "  b",
         "the expansion lays out three lines with empty tab-1 occurrences");

  Expect(SnippetTryInsertText(viewport, session, "XY"), "typing into tab 1 mirrors everywhere");
  Expect(viewport.lines()[0] == "XY XY a", "both line-0 mirrors take the text");
  Expect(viewport.lines()[2] == "XY XY b", "both line-2 mirrors take the text");
  Expect(viewport.lines()[1] == "plain", "the untouched line between them is unchanged");

  Expect(session.ranges_by_tab[2].size() == 1u && session.ranges_by_tab[2][0].start.line == 0u &&
             session.ranges_by_tab[2][0].start.column == 6u,
         "tab 2 follows line 0's shift only");
  Expect(session.ranges_by_tab[3].size() == 1u && session.ranges_by_tab[3][0].start.line == 2u &&
             session.ranges_by_tab[3][0].start.column == 6u,
         "tab 3 follows line 2's shift only");

  Expect(SnippetTryInsertText(viewport, session, "Z"), "second mirrored keystroke");
  Expect(viewport.lines()[0] == "XYZ XYZ a" && viewport.lines()[2] == "XYZ XYZ b",
         "successive edits keep mirroring at the correct column on both lines");
}

void TestSnippetChoiceTabCycles() {
  TextViewport viewport;
  viewport.LoadContent("z", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 1}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:|aa,bb|}$0"), "choice snippet");
  Expect(viewport.lines()[0] == "aa", "first choice replaces trigger range");
  Expect(SnippetNavigateTab(viewport, session, false), "tab should cycle choice or advance");
  Expect(viewport.lines()[0] == "bb", "second choice should replace");
}

void TestSnippetExitWhenCaretLeavesPlaceholder() {
  TextViewport viewport;
  viewport.LoadContent("z", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 0}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:in}$0"), "expand");
  Expect(session.active, "session active while in placeholder");
  viewport.MoveCursorTo(0, 3);
  SnippetOnCaretMoved(viewport, session);
  Expect(!session.active, "moving caret out should commit session");
  Expect(!viewport.UndoGroupActive(), "commit should end undo group");
}

void TestSnippetExpansionSingleUndoStep() {
  TextViewport viewport;
  viewport.LoadContent("orig", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 0}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:a}$0"), "expand");
  Expect(viewport.Undo(), "first undo should revert grouped snippet edit");
  Expect(viewport.lines()[0] == "orig", "buffer restored");
  session.Reset(nullptr);
}

void TestSnippetTypedPlaceholderTextSurvivesUndoThenRedo() {
  for (const bool committed : {false, true}) {
    const std::string when = committed ? " (session committed)" : " (session still open)";
    TextViewport viewport;
    viewport.LoadContent("x\nint main() {}\n", "/tmp/snippet.cpp");
    viewport.MoveCursorTo(0, 1);
    SnippetSessionState session;
    viewport.BeginUndoGroup();
    SelectionRange trigger{{0, 0}, {0, 1}};
    Expect(ExpandSnippetAtSelection(viewport, session, trigger, "pair<${1:First}, ${2:Second}> ${1:First}"),
           "expands" + when);
    Expect(SnippetTryInsertText(viewport, session, "e\xCC\x81"), "typing replaces the default" + when);
    Expect(SnippetTryInsertText(viewport, session, "\xCE\xA9"), "and extends it" + when);
    Expect(SnippetTryBackspace(viewport, session), "a backspace in the placeholder" + when);
    Expect(SnippetTryInsertText(viewport, session, "z"), "and another keystroke" + when);
    if (committed) {
      viewport.MoveCursorTo(1, 3);
      SnippetOnCaretMoved(viewport, session);
      Expect(!session.active, "leaving the placeholder commits the session");
    }
    const std::string typed = viewport.SerializeDocumentText();
    Expect(typed == "pair<e\xCC\x81z, Second> e\xCC\x81z\nint main() {}\n", "the typed text is in every mirror" + when);
    Expect(viewport.Undo(), "one undo" + when);
    Expect(viewport.SerializeDocumentText() == "x\nint main() {}\n",
           "takes the whole session back: expansion and what was typed into it" + when);
    Expect(viewport.Redo(), "one redo" + when);
    Expect(viewport.SerializeDocumentText() == typed,
           "brings back what was typed, not the snippet's defaults" + when);
    session.Reset(nullptr);
  }
}

void TestSnippetABareTabStopShowsTheDefaultOfItsTab() {
  const auto expanded = [](std::string_view body) { return ParseSnippetBody(body).expanded; };
  const auto expect = [&](std::string_view body, std::string_view wanted) {
    const std::string got = expanded(body);
    Expect(got == wanted, "'" + std::string(body) + "' expands to '" + got + "'");
  };
  expect("for (int ${1:i} = 0; $1 < ${2:n}; ++${1})", "for (int i = 0; i < n; ++i)");
  expect("$1 ${1:late}", "late late");
  expect("${1|one,two|} $1", "one one");
  expect("${1:a ${2:b}} $1 $2", "a b a b b");
  expect("${1:a$1} $1", "a a");
  expect("${1:a$2} ${2:b$1}", "ab ba");
  expect("${1:first} ${1:second} $1", "first second first");

  int resolved = 0;
  const auto counting = [&](std::string_view) { return std::optional<std::string>(std::to_string(++resolved)); };
  Expect(ParseSnippetBody("${1:$RANDOM} $1", counting).expanded == "1 1", "a mirror holds the same value of a variable");

  TextViewport viewport;
  viewport.LoadContent("", "/tmp/snippet.cpp");
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  Expect(ExpandSnippetAtSelection(viewport, session, {{0, 0}, {0, 0}}, "${1:pre ${2:in}} $1 $2$0"), "expands");
  Expect(SnippetNavigateTab(viewport, session, false), "the inner placeholder is next");
  Expect(SnippetTryInsertText(viewport, session, "x"), "typing replaces it");
  Expect(viewport.lines()[0] == "pre x pre x x",
         "in every copy of the default, got '" + viewport.lines()[0] + "'");
  CommitSnippetSession(viewport, session);
}

void TestSnippetMirrorsInAnUnusedDefaultAreNotFilled() {
  std::string body;
  for (int tab = 1; tab < 30; ++tab) {
    const std::string next = "$" + std::to_string(tab + 1);
    body += "${" + std::to_string(tab) + ":${FILE:" + next + next + "}}";
  }
  const auto parsed = ParseSnippetBody(
      body, [](std::string_view) { return std::optional<std::string>("f"); });
  Expect(!parsed.rejected && parsed.expanded == std::string(29, 'f'), "each default is the variable's value");
}

void TestSnippetEngineIgnoresInsertWhenSessionInactive() {
  TextViewport viewport;
  viewport.LoadContent("ok", "/tmp/snippet.cpp");
  SnippetSessionState session;
  Expect(!SnippetTryInsertText(viewport, session, "x"),
         "host should not route text through snippet path when session inactive (simulates "
         "workspace toggle / no session)");
}

void TestSnippetTypingReplacesSelectedDefault() {
  TextViewport viewport;
  viewport.LoadContent("", "/tmp/snippet.cpp");
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 0}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:foo} and ${1:foo}$0"),
         "expands");
  Expect(viewport.has_selection(), "the focused placeholder's default is selected");
  Expect(SnippetTryInsertText(viewport, session, "x"), "typing routes through the session");
  Expect(viewport.lines()[0] == "x and x", "the keystroke replaces the default in every mirror");
  Expect(!viewport.has_selection(), "the caret is collapsed after the keystroke");
  Expect(viewport.cursor_column() == 1u, "the caret sits after the typed text");
  Expect(SnippetTryInsertText(viewport, session, "y"), "a second keystroke appends");
  Expect(viewport.lines()[0] == "xy and xy", "the second keystroke extends what was typed");
  Expect(session.ranges_by_tab[1][1].start.column == 7u &&
             session.ranges_by_tab[1][1].end.column == 9u,
         "the second mirror's range follows the replacement and the append");

  viewport.MoveCursorTo(0, 0, false);
  viewport.MoveCursorTo(0, 2, true);
  Expect(SnippetTryBackspace(viewport, session), "backspace over a field selection");
  Expect(viewport.lines()[0] == " and ", "backspace removes the selected field text everywhere");
  Expect(SnippetTryInsertText(viewport, session, "ab"), "retype");
  viewport.MoveCursorTo(0, 0, false);
  viewport.MoveCursorTo(0, 1, true);
  Expect(SnippetTryDeleteForward(viewport, session), "delete over a field selection");
  Expect(viewport.lines()[0] == "b and b", "delete removes the selected field text everywhere");
  Expect(viewport.cursor_column() == 0u, "the caret lands at the removed span's start");
  Expect(session.active, "the session survives the edits");

  Expect(!SnippetTryBackspace(viewport, session),
         "backspace at the field's start falls back to an ordinary backspace");
}

void TestSnippetParseTopLevelEscapes() {
  const auto parsed = ParseSnippetBody("echo \\$HOME \\\\ \\} $1");
  Expect(parsed.expanded == "echo $HOME \\ } ", "top-level escapes yield the literal byte");
  Expect(parsed.occurrences.size() == 1u && parsed.occurrences[0].tab_stop == 1,
         "the tab stop after the escapes is still parsed");
  const auto other = ParseSnippetBody("a\\nb");
  Expect(other.expanded == "a\\nb", "any other backslash pair stays two literal bytes");
}

void TestSnippetParseNestedPlaceholders() {
  const auto parsed = ParseSnippetBody("${1:foo ${2:bar} baz}$0");
  Expect(parsed.expanded == "foo bar baz", "nested defaults flatten");
  Expect(parsed.occurrences.size() == 3u, "outer, inner and final stops are recorded");
  const auto& outer = parsed.occurrences[0];
  const auto& inner = parsed.occurrences[1];
  Expect(outer.tab_stop == 1 && outer.start_off == 0 && outer.end_off == 11,
         "the outer spans its whole default");
  Expect(inner.tab_stop == 2 && inner.start_off == 4 && inner.end_off == 7,
         "the inner spans its own default inside the outer");
  Expect(inner.parent == 0 && outer.parent == microide::editor::SnippetParseResult::kNoParent,
         "the inner names the outer as its parent");
  Expect(parsed.occurrences[2].tab_stop == 0 && parsed.occurrences[2].start_off == 11,
         "the final stop follows the outer's closing brace");

  const auto deep = ParseSnippetBody("${1:${2:${3:x}}}");
  Expect(deep.expanded == "x" && deep.occurrences.size() == 3u &&
             deep.occurrences[2].parent == 1 && deep.occurrences[1].parent == 0,
         "nesting chains");
}

void TestSnippetParseVariables() {
  const auto resolve = [](std::string_view name) -> std::optional<std::string> {
    if (name == "FILE") return std::string("main.cpp");
    if (name == "EMPTY") return std::string{};
    return std::nullopt;
  };
  const auto parsed = ParseSnippetBody("$FILE ${FILE} ${FILE:ignored ${1:x}} ${EMPTY:dflt} $EMPTY|",
                                       resolve);
  Expect(parsed.expanded == "main.cpp main.cpp main.cpp dflt |",
         "set variables insert their value; an empty one its default");
  Expect(parsed.occurrences.empty(), "a stepped-over default records no stops");

  for (const std::string_view fallback : {"{", "{x", "${1:{", "$1", "\\}", "a{b"}) {
    const std::string body = "<${FILE:" + std::string(fallback) + (fallback == "${1:{" ? "}" : "") + "}> $2";
    const auto stepped_over = ParseSnippetBody(body, resolve);
    Expect(stepped_over.expanded == "<main.cpp> " && stepped_over.occurrences.size() == 1u,
           "a default ends where it would if it were used: " + body + " gave " + stepped_over.expanded);
  }

  const auto unknown = ParseSnippetBody("${2:b} $NOPE ${NOPE} ${OTHER:o} $1", resolve);
  Expect(unknown.expanded == "b NOPE NOPE o ", "unknown variables insert their name or default");
  Expect(unknown.occurrences.size() == 5u, "each unknown variable is a placeholder");
  Expect(unknown.occurrences[1].tab_stop == 3 && unknown.occurrences[2].tab_stop == 3,
         "the same unknown name shares one stop, numbered after the last numeric one");
  Expect(unknown.occurrences[3].tab_stop == 4 && unknown.occurrences[3].start_off == 12 &&
             unknown.occurrences[3].end_off == 13,
         "a different unknown name gets the next stop, spanning its default");
  Expect(unknown.occurrences[4].tab_stop == 1, "numeric stops keep their numbers");

  const auto transformed =
      ParseSnippetBody("${1/(.*)/${1:/upcase}/} ${FILE/\\.cpp$/.h/}x", resolve);
  Expect(transformed.expanded == " main.cppx", "a transform is stepped over, value untransformed");
  Expect(transformed.occurrences.size() == 1u && transformed.occurrences[0].tab_stop == 1 &&
             transformed.occurrences[0].end_off == 0,
         "a transformed tab stop is a plain zero-width stop");
}

void TestSnippetEditorVariables() {
  TextViewport viewport;
  viewport.LoadContent("int x;", "/tmp/proj/main.cpp");
  microide::editor::LanguageContractView contract;
  contract.line_comment = "//";
  contract.block_comment_open = "/*";
  contract.block_comment_close = "*/";
  viewport.SetLanguageContractView(std::move(contract));
  const SelectionRange trigger{{0, 4}, {0, 5}};
  using microide::editor::ResolveEditorSnippetVariable;
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "TM_FILENAME") == "main.cpp", "filename");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "TM_FILENAME_BASE") == "main", "stem");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "TM_DIRECTORY") == "/tmp/proj", "dir");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "TM_FILEPATH") == "/tmp/proj/main.cpp",
         "path");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "TM_CURRENT_LINE") == "int x;", "line");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "TM_CURRENT_WORD") == "x", "word");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "TM_LINE_NUMBER") == "1", "1-based line");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "LINE_COMMENT") == "//", "line comment");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "BLOCK_COMMENT_END") == "*/",
         "block comment end");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "TM_SELECTED_TEXT") == std::string{},
         "no selection: set but empty");
  Expect(!ResolveEditorSnippetVariable(viewport, trigger, "NOT_A_THING").has_value(),
         "an unknown name is unknown");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "CURRENT_YEAR")->size() == 4u, "year");
  Expect(ResolveEditorSnippetVariable(viewport, trigger, "UUID")->size() == 36u, "uuid");

  SnippetSessionState session;
  viewport.BeginUndoGroup();
  Expect(ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 6}, {0, 6}},
                                  " $LINE_COMMENT ${TM_SELECTED_TEXT:todo}$0"),
         "a body with variables expands");
  Expect(viewport.lines()[0] == "int x; // todo", "variables resolve through the editor");
}

void TestSnippetProjectVariables() {
  TextViewport viewport;
  viewport.LoadContent("", "/tmp/proj/src/main.cpp");
  const auto resolved = [&](std::string_view name, const std::filesystem::path& root) {
    return microide::editor::ResolveEditorSnippetVariable(viewport, SelectionRange{}, name, {.project_root = root});
  };
  Expect(resolved("RELATIVE_FILEPATH", "/tmp/proj") == "src/main.cpp", "the path from the project's folder");
  Expect(resolved("RELATIVE_FILEPATH", "/tmp/other") == "/tmp/proj/src/main.cpp", "a file outside keeps its whole path");
  Expect(resolved("RELATIVE_FILEPATH", "") == "/tmp/proj/src/main.cpp", "and so does a file without a project");
  Expect(resolved("WORKSPACE_NAME", "/tmp/proj") == "proj", "the project's name");
  Expect(resolved("WORKSPACE_FOLDER", "/tmp/proj") == "/tmp/proj", "the project's folder");
  const std::string offset = resolved("CURRENT_TIMEZONE_OFFSET", "").value_or("");
  Expect(offset.size() == 6 && offset[3] == ':', "an offset is written +hh:mm");

  SnippetSessionState session;
  viewport.BeginUndoGroup();
  Expect(ExpandSnippetAtSelection(viewport, session, SelectionRange{}, "$WORKSPACE_NAME/$RELATIVE_FILEPATH",
                                  microide::editor::InsertedIndentation::UnderTheLine,
                                  {.project_root = "/tmp/proj"}),
         "a body with the project's names expands");
  Expect(viewport.lines()[0] == "proj/src/main.cpp", "through the editor too");
}

void TestSnippetReadsTheClipboardOnlyWhenNamed() {
  int reads = 0;
  const microide::editor::SnippetSurroundings around{.selected_text = "chosen", .read_clipboard = [&reads] {
                                                       ++reads;
                                                       return std::optional<std::string>("clip");
                                                     }};
  const auto expanded = [&](std::string_view body) {
    TextViewport viewport;
    viewport.LoadContent("", "/tmp/a.cpp");
    SnippetSessionState session;
    viewport.BeginUndoGroup();
    Expect(ExpandSnippetAtSelection(viewport, session, SelectionRange{}, body,
                                    microide::editor::InsertedIndentation::UnderTheLine, around),
           "the body expands");
    return std::string(viewport.lines()[0]);
  };
  Expect(expanded("<$TM_SELECTED_TEXT>") == "<chosen>" && reads == 0, "a body without CLIPBOARD leaves it unread");
  Expect(expanded("$CLIPBOARD") == "clip" && reads > 0, "a body that names it gets its text");
}

void TestSnippetNestedPlaceholderSession() {
  {
    TextViewport viewport;
    viewport.LoadContent("", "/tmp/snippet.cpp");
    SnippetSessionState session;
    viewport.BeginUndoGroup();
    Expect(ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 0}, {0, 0}},
                                    "${1:foo ${2:bar}} ${3:z}$0"),
           "a nested body expands");
    Expect(viewport.lines()[0] == "foo bar z", "the flattened defaults are inserted");
    Expect(session.nested_links.size() == 1u, "the inner stop is linked to the outer");
    Expect(SnippetNavigateTab(viewport, session, false), "Tab moves to the inner stop");
    Expect(viewport.SelectedText() == "bar", "the inner default is selected");
    Expect(SnippetTryInsertText(viewport, session, "quux"), "typing into the inner");
    Expect(viewport.lines()[0] == "foo quux z", "the inner default is replaced");
    const editor::SnippetStopRange& outer = session.ranges_by_tab[1][0];
    Expect(outer.start.column == 0 && outer.end.column == 8,
           "the outer grows around the edited inner");
    Expect(session.ranges_by_tab[3][0].start.column == 9, "the stop after the outer shifts");
    Expect(SnippetNavigateTab(viewport, session, true), "Shift+Tab back to the outer");
    Expect(viewport.SelectedText() == "foo quux", "the outer selects its grown text");
  }
  {
    TextViewport viewport;
    viewport.LoadContent("", "/tmp/snippet.cpp");
    SnippetSessionState session;
    viewport.BeginUndoGroup();
    Expect(ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 0}, {0, 0}},
                                    "${1:foo ${2:bar}} ${3:z}$0"),
           "a nested body expands");
    Expect(SnippetTryInsertText(viewport, session, "x"), "typing over the outer");
    Expect(viewport.lines()[0] == "x z", "the whole outer default is replaced");
    Expect(session.ranges_by_tab.count(2) == 0, "the inner stop is discarded");
    Expect(session.nested_links.empty(), "no link survives the outer's edit");
    Expect(session.navigate_order.size() == 3u && session.navigate_order[1] == 3,
           "the navigation order skips the discarded stop");
    Expect(SnippetNavigateTab(viewport, session, false), "Tab moves on");
    Expect(viewport.SelectedText() == "z", "straight to the stop after the outer");
  }
}

void TestSnippetParseFallbackLeavesDollarLiteral() {
  const auto parsed = ParseSnippetBody("$}");
  Expect(parsed.expanded == "$}", "non-placeholder `$` sequences stay literal");
  Expect(parsed.occurrences.empty(), "no tab stops for invalid placeholder");
}

void TestSnippetCrossTabShiftOnInsert() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:i} ${2:n}$0"),
         "two distinct tab stops on one line should expand");
  Expect(viewport.lines()[0] == "i n", "placeholders expand to 'i n'");
  Expect(session.ranges_by_tab[2].size() == 1u &&
             session.ranges_by_tab[2][0].start.column == 2u,
         "tab 2 starts at column 2 before tab 1 is edited");

  viewport.ClearSelection();
  viewport.MoveCursorTo(0, 1);
  Expect(SnippetTryInsertText(viewport, session, "ndex"), "grow $1 from 'i' to 'index'");
  Expect(viewport.lines()[0] == "index n", "typing into $1 grows it in place: 'index n'");
  Expect(session.ranges_by_tab[2][0].start.column == 6u,
         "editing tab 1 must shift tab 2's recorded start (2 -> 6), so FocusTabStop "
         "later lands on the moved placeholder, not a stale column");
}

void TestSnippetCrossTabShiftOnBackspace() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:index} ${2:n}$0"),
         "two tab stops on one line should expand");
  Expect(viewport.lines()[0] == "index n", "placeholders expand to 'index n'");
  Expect(session.ranges_by_tab[2][0].start.column == 6u, "tab 2 starts at column 6");

  viewport.ClearSelection();
  viewport.MoveCursorTo(0, 5);
  Expect(SnippetTryBackspace(viewport, session), "backspace inside $1 should delete one char");
  Expect(viewport.lines()[0] == "inde n", "backspace shrinks $1 to 'inde'");
  Expect(session.ranges_by_tab[2][0].start.column == 5u,
         "deleting in tab 1 must shift tab 2's recorded start (6 -> 5), not leave it stale");
}

void TestSnippetCrossTabShiftOnChoice() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:|short,longer|} ${2:x}$0"),
         "a choice tab stop plus a second tab stop should expand");
  Expect(viewport.lines()[0] == "short x", "first choice fills $1: 'short x'");
  Expect(session.ranges_by_tab[2][0].start.column == 6u, "tab 2 starts at column 6");

  Expect(SnippetNavigateTab(viewport, session, false), "cycling the choice should apply 'longer'");
  Expect(viewport.lines()[0] == "longer x", "second choice grows $1: 'longer x'");
  Expect(session.ranges_by_tab[2][0].start.column == 7u,
         "a choice that changes $1's length must shift tab 2's recorded start (6 -> 7)");
}

void TestSnippetLoneCarriageReturnBodyPositions() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:a}\r${2:b}$0"),
         "snippet body with a lone CR should expand");
  Expect(viewport.lines().size() == 2 && viewport.lines()[0] == "a" && viewport.lines()[1] == "b",
         "a lone CR should split the inserted text into two lines");
  Expect(session.ranges_by_tab[2].size() == 1u &&
             session.ranges_by_tab[2][0].start.line == 1u &&
             session.ranges_by_tab[2][0].start.column == 0u,
         "tab 2 must map onto the normalized second line, not a stale column on line 0");
}

void TestSnippetUtf8BackspaceDeletesWholeCodepoint() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:\xC3\xA9}-${1:\xC3\xA9}$0"),
         "mirrored placeholder containing 'é' should expand");
  Expect(viewport.lines()[0] == "\xC3\xA9-\xC3\xA9", "expands to 'é-é'");
  Expect(IsValidUtf8(viewport.lines()[0]), "expanded buffer is valid UTF-8");
  Expect(session.ranges_by_tab[1].size() == 2u, "two mirrored placeholders");

  Expect(SnippetTryBackspace(viewport, session), "backspace inside mirrored 'é'");
  Expect(viewport.lines()[0] == "-",
         "backspace deletes the whole 'é' from every mirror, leaving just '-'");
  Expect(IsValidUtf8(viewport.lines()[0]), "buffer stays valid UTF-8 after backspace");
  Expect(session.ranges_by_tab[1][0].start.column == session.ranges_by_tab[1][0].end.column &&
             session.ranges_by_tab[1][1].start.column == session.ranges_by_tab[1][1].end.column,
         "both mirrors collapse to empty and stay column-consistent (no half-byte residue)");
}

void TestSnippetUtf8DeleteForwardDeletesWholeCodepoint() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:\xC3\xA9z}-${1:\xC3\xA9z}$0"),
         "mirrored placeholder 'éz' should expand");
  Expect(viewport.lines()[0] == "\xC3\xA9z-\xC3\xA9z", "expands to 'éz-éz'");

  viewport.MoveCursorTo(0, 0);
  Expect(SnippetTryDeleteForward(viewport, session), "delete-forward on leading 'é'");
  Expect(viewport.lines()[0] == "z-z",
         "delete-forward removes the whole 'é' from every mirror, keeping the trailing 'z'");
  Expect(IsValidUtf8(viewport.lines()[0]), "buffer stays valid UTF-8 after delete-forward");
  Expect(session.ranges_by_tab[1][0].end.column - session.ranges_by_tab[1][0].start.column == 1u,
         "first mirror now holds the single-byte 'z'");
  Expect(session.ranges_by_tab[1][1].end.column - session.ranges_by_tab[1][1].start.column == 1u,
         "second mirror stays consistent and holds 'z'");
}

void TestSnippetMultiLineInsertDeclinesFastPath() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:i} ${2:n}$0"),
         "two tab stops on one line should expand");
  Expect(viewport.lines()[0] == "i n", "placeholders expand to 'i n'");
  Expect(session.ranges_by_tab[2][0].start.column == 2u, "tab 2 starts at column 2");

  Expect(!SnippetTryInsertText(viewport, session, "x\ny"),
         "multi-line insert must decline the mirror fast path");
  Expect(viewport.lines().size() == 1 && viewport.lines()[0] == "i n",
         "declined insert leaves the buffer untouched (host does the real insert)");
  Expect(!session.active,
         "the snippet session must be dropped on a multi-line insert, not left with stale ranges");
}

void TestSnippetDiscardsPreExpansionSecondaryCarets() {
  TextViewport viewport;
  viewport.LoadContent("word\nsecond", "/tmp/snippet.cpp");
  viewport.MoveCursorTo(0, 0);
  viewport.SetSecondaryCarets({{1, 0}});
  Expect(viewport.secondary_carets().size() == 1, "precondition: one secondary caret");

  SnippetSessionState session;
  viewport.BeginUndoGroup();
  SelectionRange trigger{{0, 0}, {0, 4}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, "${1:x}$0"),
         "snippet expands over the trigger");
  CommitSnippetSession(viewport, session);

  Expect(viewport.secondary_carets().empty(),
         "pre-expansion secondary carets are discarded on commit, not restored at stale offsets");
}

void TestSnippetParseBareTabStopReadsAllDigits() {
  const auto parsed = ParseSnippetBody("a$10b");
  Expect(parsed.expanded == "ab",
         "the multi-digit id must not leak digits into the expanded text");
  Expect(parsed.occurrences.size() == 1 && parsed.occurrences.front().tab_stop == 10,
         "a bare $10 is tab stop 10, matching the braced ${10} form and VSCode");

  const auto two = ParseSnippetBody("$2$10");
  Expect(two.occurrences.size() == 2 && two.occurrences[0].tab_stop == 2 &&
             two.occurrences[1].tab_stop == 10,
         "adjacent bare tab stops each consume their own full digit run");
}

void TestABodyThatIsNoSnippetIsInsertedAsItIs() {
  TextViewport viewport;
  viewport.LoadContent("let tri;", "/tmp/snippet.txt");
  SnippetSessionState session;
  const std::string body = "total $1000000";
  Expect(ExpandSnippetAtSelection(viewport, session, SelectionRange{{0, 4}, {0, 7}}, body), "the item is accepted");
  Expect(viewport.lines()[0] == "let total $1000000;",
         "a body the parser rejects replaces the typed word as plain text, it does not delete it");
  Expect(!session.active, "and there is nothing to tab through");
}

void TestSnippetParseRejectsHugeTabId() {
  const auto parsed = ParseSnippetBody("${999999999:x}");
  Expect(parsed.occurrences.empty() && parsed.expanded.empty(),
         "an out-of-range tab-stop id is rejected without overflow");
}

void TestSnippetParseRejectsTooManyPlaceholders() {
  std::string body;
  for (int i = 0; i < 5000; ++i) {
    body += "$1";
  }
  const auto parsed = ParseSnippetBody(body);
  Expect(parsed.occurrences.empty() && parsed.expanded.empty(),
         "a body past the placeholder cap is rejected without unbounded growth");
}

void TestSnippetParseRejectsTooManyChoices() {
  std::string body = "${1:|";
  for (int i = 0; i < 400; ++i) {
    body += "a,";
  }
  body += "z|}";
  const auto parsed = ParseSnippetBody(body);
  Expect(parsed.occurrences.empty() && parsed.expanded.empty(),
         "a placeholder past the choice cap is rejected without unbounded growth");
}

void TestSnippetParseRejectsNewlineInChoice() {
  const auto lf = ParseSnippetBody("${1:|a,b\nc|}$0");
  Expect(lf.occurrences.empty() && lf.expanded.empty(),
         "a choice containing a newline must be rejected");
  const auto cr = ParseSnippetBody("${1:|a,b\rc|}$0");
  Expect(cr.occurrences.empty() && cr.expanded.empty(),
         "a choice containing a carriage return must be rejected");
  const auto ok = ParseSnippetBody("${1:|aa,bb|}$0");
  Expect(!ok.occurrences.empty(), "a single-line choice must still parse");
}

void TestSnippetParseHonorsEscapedDelimiters() {
  const auto brace = ParseSnippetBody("${1:a\\}b}");
  Expect(brace.occurrences.size() == 1 && brace.expanded == "a}b",
         "an escaped } in default text is literal, not a terminator");

  const auto dollar = ParseSnippetBody("${1:price \\$5}");
  Expect(dollar.expanded == "price $5", "an escaped $ is literal in default text");

  const auto choice = ParseSnippetBody("${1:|a\\,b,c|}");
  Expect(choice.occurrences.size() == 1 && choice.occurrences[0].choices.size() == 2 &&
             choice.occurrences[0].choices[0] == "a,b" &&
             choice.occurrences[0].choices[1] == "c",
         "an escaped comma stays inside the choice value");
}

void TestSnippetManyMirrorBatchedShift() {
  TextViewport viewport;
  viewport.LoadContent("--", "/tmp/snippet-many-mirror.cpp");
  viewport.MoveCursorTo(0, 0);
  SnippetSessionState session;
  viewport.BeginUndoGroup();

  constexpr int kMirrors = 200;
  std::string body;
  for (int i = 0; i < kMirrors; ++i) {
    body += "${1:a}";
  }
  body += "${2:z}$0";

  SelectionRange trigger{{0, 0}, {0, 2}};
  Expect(ExpandSnippetAtSelection(viewport, session, trigger, body),
         "a snippet with hundreds of linked mirrors should expand");
  Expect(session.ranges_by_tab[1].size() == static_cast<std::size_t>(kMirrors),
         "every mirror occurrence of tab 1 should be recorded");
  Expect(session.ranges_by_tab[2][0].start.column == static_cast<std::size_t>(kMirrors),
         "tab 2 starts right after the N single-char mirrors");

  Expect(SnippetTryInsertText(viewport, session, "bb"),
         "typing into the linked tab should edit every mirror");

  bool mirrors_ok = true;
  for (int i = 0; i < kMirrors; ++i) {
    const editor::SnippetStopRange& r = session.ranges_by_tab[1][static_cast<std::size_t>(i)];
    if (r.start.column != static_cast<std::size_t>(2 * i) ||
        r.end.column != static_cast<std::size_t>(2 * i + 2)) {
      mirrors_ok = false;
      break;
    }
  }
  Expect(mirrors_ok, "every mirror must grow in place to [2i, 2i+2] after the batched shift");
  Expect(session.ranges_by_tab[2][0].start.column == static_cast<std::size_t>(2 * kMirrors),
         "tab 2's recorded start must shift by the aggregate of all mirror edits "
         "(N -> 2N), not a stale column");
  Expect(viewport.lines()[0].size() == static_cast<std::size_t>(2 * kMirrors + 1),
         "the line holds N 'bb' mirrors plus the single-char tab 2");
}

}

void RegisterEditorSnippetTests(std::vector<TestCase>& tests) {
  AddTest(tests, "EditorSnippet/TypingReplacesSelectedDefault",
          TestSnippetTypingReplacesSelectedDefault);
  AddTest(tests, "EditorSnippet/ParseTopLevelEscapes", TestSnippetParseTopLevelEscapes);
  AddTest(tests, "EditorSnippet/ExpansionThatReproducesTheTriggerIsAnExpansion",
          TestSnippetExpansionThatReproducesTheTriggerIsAnExpansion);
  AddTest(tests, "EditorSnippet/ParseHoldsItsInvariantsOnRandomBodies",
          TestSnippetParseHoldsItsInvariantsOnRandomBodies);
  AddTest(tests, "EditorSnippet/ParseNestedPlaceholders", TestSnippetParseNestedPlaceholders);
  AddTest(tests, "EditorSnippet/ParseVariables", TestSnippetParseVariables);
  AddTest(tests, "EditorSnippet/EditorVariables", TestSnippetEditorVariables);
  AddTest(tests, "EditorSnippet/ProjectVariables", TestSnippetProjectVariables);
  AddTest(tests, "EditorSnippet/ReadsTheClipboardOnlyWhenNamed",
          TestSnippetReadsTheClipboardOnlyWhenNamed);
  AddTest(tests, "EditorSnippet/NestedPlaceholderSession", TestSnippetNestedPlaceholderSession);
  AddTest(tests, "EditorSnippet/ManyMirrorBatchedShift", TestSnippetManyMirrorBatchedShift);
  AddTest(tests, "EditorSnippet/ParseHonorsEscapedDelimiters",
          TestSnippetParseHonorsEscapedDelimiters);
  AddTest(tests, "EditorSnippet/ParseRejectsNewlineInChoice",
          TestSnippetParseRejectsNewlineInChoice);
  AddTest(tests, "EditorSnippet/CrossTabShiftOnInsert", TestSnippetCrossTabShiftOnInsert);
  AddTest(tests, "EditorSnippet/CrossTabShiftOnBackspace", TestSnippetCrossTabShiftOnBackspace);
  AddTest(tests, "EditorSnippet/CrossTabShiftOnChoice", TestSnippetCrossTabShiftOnChoice);
  AddTest(tests, "EditorSnippet/LoneCarriageReturnBodyPositions",
          TestSnippetLoneCarriageReturnBodyPositions);
  AddTest(tests, "EditorSnippet/ExpansionConsumesTheCaretSetAndRestoresItOnRefusal",
          TestSnippetExpansionConsumesTheCaretSetAndRestoresItOnRefusal);
  AddTest(tests, "EditorSnippet/SimpleExpansion", TestSnippetSimpleExpansion);
  AddTest(tests, "EditorSnippet/LinesTakeTheIndentationOfTheTriggerLine",
          TestSnippetLinesTakeTheIndentationOfTheTriggerLine);
  AddTest(tests, "EditorSnippet/MultiOccurrenceLinkedTab", TestSnippetMultiOccurrenceLinkedTab);
  AddTest(tests, "EditorSnippet/MultiOccurrenceLinkedTabMultiKeystroke",
          TestSnippetMultiOccurrenceLinkedTabMultiKeystroke);
  AddTest(tests, "EditorSnippet/MirrorShiftAcrossLines", TestSnippetMirrorShiftAcrossLines);
  AddTest(tests, "EditorSnippet/ChoiceTabCycles", TestSnippetChoiceTabCycles);
  AddTest(tests, "EditorSnippet/ExitWhenCaretLeavesPlaceholder",
          TestSnippetExitWhenCaretLeavesPlaceholder);
  AddTest(tests, "EditorSnippet/ExpansionSingleUndoStep", TestSnippetExpansionSingleUndoStep);
  AddTest(tests, "EditorSnippet/TypedPlaceholderTextSurvivesUndoThenRedo",
          TestSnippetTypedPlaceholderTextSurvivesUndoThenRedo);
  AddTest(tests, "EditorSnippet/InsertIgnoredWhenSessionInactive",
          TestSnippetEngineIgnoresInsertWhenSessionInactive);
  AddTest(tests, "EditorSnippet/ABareTabStopShowsTheDefaultOfItsTab",
          TestSnippetABareTabStopShowsTheDefaultOfItsTab);
  AddTest(tests, "EditorSnippet/MirrorsInAnUnusedDefaultAreNotFilled",
          TestSnippetMirrorsInAnUnusedDefaultAreNotFilled);
  AddTest(tests, "EditorSnippet/ParseFallbackDollarLiteral", TestSnippetParseFallbackLeavesDollarLiteral);
  AddTest(tests, "EditorSnippet/Utf8BackspaceDeletesWholeCodepoint",
          TestSnippetUtf8BackspaceDeletesWholeCodepoint);
  AddTest(tests, "EditorSnippet/Utf8DeleteForwardDeletesWholeCodepoint",
          TestSnippetUtf8DeleteForwardDeletesWholeCodepoint);
  AddTest(tests, "EditorSnippet/MultiLineInsertDeclinesFastPath",
          TestSnippetMultiLineInsertDeclinesFastPath);
  AddTest(tests, "EditorSnippet/DiscardsPreExpansionSecondaryCarets",
          TestSnippetDiscardsPreExpansionSecondaryCarets);
  AddTest(tests, "EditorSnippet/ParseBareTabStopReadsAllDigits",
          TestSnippetParseBareTabStopReadsAllDigits);
  AddTest(tests, "EditorSnippet/ABodyThatIsNoSnippetIsInsertedAsItIs", TestABodyThatIsNoSnippetIsInsertedAsItIs);
  AddTest(tests, "EditorSnippet/MultiLinePlaceholderKeepsItsEndColumnWhenAnEarlierStopGrows",
          TestSnippetMultiLinePlaceholderKeepsItsEndColumnWhenAnEarlierStopGrows);
  AddTest(tests, "EditorSnippet/TypingOverAPlaceholderDropsTheStopsNestedInItAndKeepsTheirMirrorsOutside",
          TestSnippetTypingOverAPlaceholderDropsTheStopsNestedInItAndKeepsTheirMirrorsOutside);
  AddTest(tests, "EditorSnippet/TypingOverAPlaceholderDropsEveryLevelNestedInIt",
          TestSnippetTypingOverAPlaceholderDropsEveryLevelNestedInIt);
  AddTest(tests, "EditorSnippet/TypingOverAPlaceholderLeavesItsMultiLineMirrorInPlace",
          TestSnippetTypingOverAPlaceholderLeavesItsMultiLineMirrorInPlace);
  AddTest(tests, "EditorSnippet/TypingInANestedMirrorLeavesTheFirstLineOfItsMultiLineParentAlone",
          TestSnippetTypingInANestedMirrorLeavesTheFirstLineOfItsMultiLineParentAlone);
  AddTest(tests, "EditorSnippet/CyclingAChoiceLeavesAMirrorThatSpansLinesAlone",
          TestSnippetCyclingAChoiceLeavesAMirrorThatSpansLinesAlone);
  AddTest(tests, "EditorSnippet/TypingOverAStopDropsAMirrorNestedInIt",
          TestSnippetTypingOverAStopDropsAMirrorNestedInIt);
  AddTest(tests, "EditorSnippet/TwoMirrorsAtOnePlaceKeepTheirOwnText",
          TestSnippetTwoMirrorsAtOnePlaceKeepTheirOwnText);
  AddTest(tests, "EditorSnippet/ZeroWidthStopBeforeTheEditedOneStaysWhereItIs",
          TestSnippetZeroWidthStopBeforeTheEditedOneStaysWhereItIs);
  AddTest(tests, "EditorSnippet/ParseRejectsHugeTabId", TestSnippetParseRejectsHugeTabId);
  AddTest(tests, "EditorSnippet/ParseRejectsTooManyPlaceholders",
          TestSnippetParseRejectsTooManyPlaceholders);
  AddTest(tests, "EditorSnippet/ParseRejectsTooManyChoices",
          TestSnippetParseRejectsTooManyChoices);
}

}
