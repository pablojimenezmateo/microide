#include "TestSupport.h"

#include "render/TextRenderer.h"
#include "workspace/ProblemsGrouping.h"
#include "workspace/render/SidebarListPaint.h"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using workspace::ProblemsSidebarEntry;

editor::PublishedDiagnostic Diagnostic(const std::filesystem::path& path, std::size_t line, std::size_t column,
                                       editor::DiagnosticSeverity severity, std::string message) {
  editor::PublishedDiagnostic diagnostic;
  diagnostic.owner = "lint";
  diagnostic.path = path;
  diagnostic.range.start.line = line - 1;
  diagnostic.range.start.column = column - 1;
  diagnostic.range.end = diagnostic.range.start;
  diagnostic.severity = severity;
  diagnostic.message = std::move(message);
  return diagnostic;
}

void TestTwoDiagnosticsInOneFileShareOneGroupRow() {
  const std::filesystem::path root = "/work/project";
  const auto entries = workspace::GroupProblemsByFile(
      {
          Diagnostic(root / "src" / "scheduler.cpp", 23, 5, editor::DiagnosticSeverity::Warning, "unused  value"),
          Diagnostic(root / "README.md", 1, 1, editor::DiagnosticSeverity::Info, "heading"),
          Diagnostic(root / "src" / "scheduler.cpp", 23, 43, editor::DiagnosticSeverity::Error, "missing ;"),
      },
      root);
  Expect(entries.size() == 5, "two files make two group rows above three diagnostics");
  const ProblemsSidebarEntry& file = entries[0];
  Expect(file.kind == ProblemsSidebarEntry::Kind::File && file.primary_label == "scheduler.cpp" && file.count == 2 &&
             file.detail_label == "src · 2",
         "the group row names the file, its dim directory and its count: " + file.detail_label);
  Expect(entries[1].kind == ProblemsSidebarEntry::Kind::Diagnostic &&
             entries[1].diagnostic.severity == editor::DiagnosticSeverity::Error && entries[1].detail_label == "23:43" &&
             entries[1].primary_label == "missing ;",
         "the error comes first, with its line:col");
  Expect(entries[2].diagnostic.severity == editor::DiagnosticSeverity::Warning && entries[2].detail_label == "23:5" &&
             entries[2].primary_label == "unused value",
         "then the warning, its message's whitespace collapsed");
  Expect(entries[3].kind == ProblemsSidebarEntry::Kind::File && entries[3].primary_label == "README.md" &&
             entries[3].detail_label == "1",
         "a file at the root has no directory, only its count");
  Expect(workspace::ProblemsSidebarListRow(entries[1]).glyph == workspace::SidebarRowGlyph::Error &&
             workspace::ProblemsSidebarListRow(entries[2]).glyph == workspace::SidebarRowGlyph::Warning &&
             workspace::ProblemsSidebarListRow(entries[4]).glyph == workspace::SidebarRowGlyph::Info &&
             workspace::ProblemsSidebarListRow(entries[0]).glyph == workspace::SidebarRowGlyph::None,
         "each diagnostic row carries its severity glyph; a group row none");
}

void TestAMessageWrapsToTwoLinesWithItsPositionOnTheFirst() {
  const std::filesystem::path root = "/work/project";
  std::string long_message;
  for (int i = 0; i < 40; ++i) {
    long_message += "word" + std::to_string(i) + " ";
  }
  const auto entries = workspace::GroupProblemsByFile(
      {
          Diagnostic(root / "a.cpp", 3, 1, editor::DiagnosticSeverity::Error, long_message),
          Diagnostic(root / "a.cpp", 9, 2, editor::DiagnosticSeverity::Error, "short"),
      },
      root);
  render::TextRenderer text;
  const std::function<workspace::SidebarListRow(std::size_t)> row_at = [&](std::size_t i) {
    return workspace::ProblemsSidebarListRow(entries[i]);
  };
  const auto wrap = workspace::WrapSidebarListRows(1, entries.size(), row_at, 240.0f, text);
  const auto lines_of = [&](std::size_t item) { return wrap->item_first_line[item + 1] - wrap->item_first_line[item]; };
  Expect(lines_of(0) == 1 && lines_of(1) == 2 && lines_of(2) == 1,
         "a long message takes two lines, a short one and the group row one: " + std::to_string(lines_of(1)));
  const auto& second = wrap->lines[wrap->item_first_line[1] + 1];
  Expect(!second.secondary && second.at + second.length == entries[1].primary_label.size(),
         "the second line holds the rest of the message, to be cut with an ellipsis");
  for (const auto& line : wrap->lines) {
    Expect(!line.secondary || line.item == 0, "line:col is not a line of its own");
  }
}

}

void RegisterProblemsGroupingTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ProblemsGrouping/TwoDiagnosticsInOneFileShareOneGroupRow", TestTwoDiagnosticsInOneFileShareOneGroupRow);
  AddTest(tests, "ProblemsGrouping/AMessageWrapsToTwoLinesWithItsPositionOnTheFirst",
          TestAMessageWrapsToTwoLinesWithItsPositionOnTheFirst);
}

}
