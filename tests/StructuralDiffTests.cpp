#include "TestSupport.h"

#include <algorithm>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "compare/CompareModel.h"
#include "compare/DiffSyntax.h"
#include "compare/CompareMoves.h"
#include "compare/HunkRefinement.h"
#include "compare/StructuralDiff.h"
#include "perf/AllocationCounter.h"
#include "util/StringUtil.h"

namespace microide::tests {
namespace {

using compare::BuildCompareModel;
using compare::CompareBuildOptions;
using compare::CompareModel;
using compare::CompareRow;
using compare::CompareRowKind;
using compare::CompareSideChange;
using compare::DiffContentInterner;
using compare::DiffSyntax;
using compare::DiffSyntaxTree;
using compare::DiffTokenKind;
using compare::kNoDiffNode;
using compare::StructuralMatch;

std::shared_ptr<const DiffSyntax> CSyntax() {
  static const std::shared_ptr<const DiffSyntax> kSyntax = [] {
    auto syntax = std::make_shared<DiffSyntax>();
    syntax->line_comments = {"//"};
    syntax->block_comments = {{"/*", "*/"}};
    syntax->delimiters = {{"(", ")"}, {"[", "]"}, {"{", "}"}};
    return std::shared_ptr<const DiffSyntax>(std::move(syntax));
  }();
  return kSyntax;
}

std::shared_ptr<const DiffSyntax> PythonSyntax() {
  static const std::shared_ptr<const DiffSyntax> kSyntax = [] {
    auto syntax = std::make_shared<DiffSyntax>();
    syntax->line_comments = {"#"};
    syntax->delimiters = {{"(", ")"}, {"[", "]"}, {"{", "}"}};
    return std::shared_ptr<const DiffSyntax>(std::move(syntax));
  }();
  return kSyntax;
}

CompareModel Build(const std::string& left, const std::string& right,
                   const std::shared_ptr<const DiffSyntax>& syntax = CSyntax()) {
  CompareBuildOptions options;
  options.syntax = syntax;
  return BuildCompareModel(left, right, options);
}

std::vector<std::string_view> Lines(const std::string& text) {
  std::vector<std::string_view> lines;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t end = text.find('\n', start);
    if (end == std::string::npos) {
      lines.emplace_back(text.data() + start, text.size() - start);
      break;
    }
    lines.emplace_back(text.data() + start, end - start);
    start = end + 1;
  }
  return lines;
}

std::vector<std::string> Tokens(const std::string& text,
                                const std::shared_ptr<const DiffSyntax>& syntax = CSyntax()) {
  const std::vector<std::string_view> lines = Lines(text);
  DiffContentInterner interner;
  DiffSyntaxTree tree;
  compare::BuildDiffSyntaxTree(lines, *syntax, interner, tree);
  std::vector<std::string> out;
  for (const auto& token : tree.tokens) {
    out.emplace_back(token.text);
  }
  return out;
}

std::string Novel(std::string_view text, const std::vector<compare::CompareTextSpan>& spans) {
  std::string out;
  for (const auto& span : spans) {
    if (!out.empty()) {
      out += '|';
    }
    out.append(text.substr(span.start, span.end - span.start));
  }
  return out;
}

const CompareRow* FindRight(const CompareModel& model, std::string_view right_text) {
  for (const auto& row : model.rows) {
    if (row.right_line != 0 && row.right_text == right_text) {
      return &row;
    }
  }
  return nullptr;
}

const CompareRow* FindLeft(const CompareModel& model, std::string_view left_text) {
  for (const auto& row : model.rows) {
    if (row.left_line != 0 && row.left_text == left_text) {
      return &row;
    }
  }
  return nullptr;
}

void TestLexerReadsCommentsStringsAndOperators() {
  const auto tokens = Tokens("a->b += \"x \\\" y\" /* c */ f(1, 2); // tail");
  const std::vector<std::string> expected = {"a",        "->", "b", "+=", "\"x \\\" y\"",
                                             "/* c */",  "f",  "(", "1",  ",",
                                             "2",        ")",  ";", "// tail"};
  Expect(tokens == expected, "lexer should keep strings, comments and operator runs whole");
}

void TestLexerKeepsAByteOrderMarkOutOfTheWordAfterIt() {
  const std::vector<std::string> expected = {"\xEF\xBB\xBF", "with", "a", "mark"};
  Expect(Tokens("\xEF\xBB\xBFwith a mark") == expected,
         "a byte order mark is a token of its own, so a line break after it changes no token");
  Expect(Tokens("\xEF\xBB\xBF\nwith a mark") == expected, "broken onto its own line, the same tokens");
}

void TestLexerApostropheInWordIsNotAQuote() {
  const auto tokens = Tokens("don't stop 'q'", PythonSyntax());
  Expect(std::find(tokens.begin(), tokens.end(), "'q'") != tokens.end(),
         "a quote after a non-word byte should open a string");
  Expect(std::find(tokens.begin(), tokens.end(), "don") != tokens.end() &&
             std::find(tokens.begin(), tokens.end(), "t") != tokens.end(),
         "an apostrophe inside a word should not open a string");
}

void TestLexerSpansLinesForBlockCommentsAndTripleQuotes() {
  const auto comment = Tokens("x /* one\n two */ y");
  Expect(comment.size() == 3 && comment[1] == "/* one\n two */",
         "a block comment should span the lines it covers");
  const auto triple = Tokens("s = \"\"\"a\nb\"\"\"\nt", PythonSyntax());
  Expect(triple.size() == 4 && triple[2] == "\"\"\"a\nb\"\"\"",
         "a triple-quoted string should span lines");
}

void TestUnbalancedDelimitersBecomePunctuation() {
  const std::string text = "if (x) {\n  y(";
  const std::vector<std::string_view> lines = Lines(text);
  DiffContentInterner interner;
  DiffSyntaxTree tree;
  compare::BuildDiffSyntaxTree(lines, *CSyntax(), interner, tree);
  std::size_t lists = 0;
  for (const auto& node : tree.nodes) {
    lists += node.is_list ? 1 : 0;
  }
  Expect(lists == 1, "only the balanced (x) should form a list");
  for (const auto& token : tree.tokens) {
    if (token.text == "{" || (token.text == "(" && token.line == 1)) {
      Expect(token.kind == DiffTokenKind::Punctuation,
             "an unclosed delimiter should be read as punctuation");
    }
  }
}

void TestContentIdsIgnoreLayout() {
  const std::string a = "f(a, b)";
  const std::string b = "f(\n  a,\n  b\n)";
  const std::vector<std::string_view> a_lines = Lines(a);
  const std::vector<std::string_view> b_lines = Lines(b);
  DiffContentInterner interner;
  DiffSyntaxTree left;
  DiffSyntaxTree right;
  compare::BuildDiffSyntaxTree(a_lines, *CSyntax(), interner, left);
  compare::BuildDiffSyntaxTree(b_lines, *CSyntax(), interner, right);
  Expect(left.nodes.size() == right.nodes.size(), "same shape on both sides");
  for (std::size_t index = 0; index < left.nodes.size(); ++index) {
    Expect(left.nodes[index].content_id == right.nodes[index].content_id,
           "re-wrapped subtrees should intern to the same content id");
  }
}

void TestWrappingInABlockMarksOnlyTheNewDelimiters() {
  const auto model = Build(
      "void f() {\n"
      "  step_one(a);\n"
      "  step_two(b);\n"
      "}\n",
      "void f() {\n"
      "  if (ready) {\n"
      "    step_one(a);\n"
      "    step_two(b);\n"
      "  }\n"
      "}\n");
  const CompareRow* head = FindRight(model, "  if (ready) {");
  Expect(head != nullptr && Novel(head->right_text, head->right_changed_spans) == "if (ready) {",
         "the new block head should be novel");
  const CompareRow* close = FindRight(model, "  }");
  Expect(close != nullptr && Novel(close->right_text, close->right_changed_spans) == "}",
         "the new closing brace should be novel");
  for (const char* body : {"    step_one(a);", "    step_two(b);"}) {
    const CompareRow* row = FindRight(model, body);
    Expect(row != nullptr && row->kind == CompareRowKind::Modified,
           "the re-indented body should pair with its old line");
    Expect(compare::LeftSideChange(*row) == CompareSideChange::LayoutOnly &&
               compare::RightSideChange(*row) == CompareSideChange::LayoutOnly,
           "the re-indented body should be a layout-only change");
  }
}

void TestRewrappedCallHasNoNovelTokens() {
  const auto model = Build("call(first, second, third);\n",
                           "call(\n    first,\n    second,\n    third);\n");
  Expect(model.hunks.size() == 1, "the re-wrap is still a textual change git sees");
  for (const auto& row : model.rows) {
    Expect(row.left_changed_spans.empty() && row.right_changed_spans.empty(),
           "a re-wrapped call should carry no novel token");
  }
  const CompareRow* first = FindLeft(model, "call(first, second, third);");
  Expect(first != nullptr && first->kind == CompareRowKind::Modified,
         "the one-line call should sit beside its re-wrapped head");
}

void TestChangedArgumentIsTheOnlyNovelToken() {
  const auto model = Build("total = compute(alpha, beta, gamma);\n",
                           "total = compute(alpha, delta, gamma);\n");
  const CompareRow& row = model.rows.front();
  Expect(Novel(row.left_text, row.left_changed_spans) == "beta" &&
             Novel(row.right_text, row.right_changed_spans) == "delta",
         "only the replaced argument should be novel");
}

void TestEditedCommentMarksOnlyChangedWords() {
  const auto model = Build("x = 1; // the quick brown fox\n", "x = 1; // the slow brown fox\n");
  const CompareRow& row = model.rows.front();
  Expect(Novel(row.left_text, row.left_changed_spans) == "quick" &&
             Novel(row.right_text, row.right_changed_spans) == "slow",
         "an edited comment should be diffed word by word");
}

void TestANonAsciiSymbolIsNotPartOfAWord() {
  const auto tokens = Tokens("scheduler \xE2\x80\x94the caf\xC3\xA9 \xE2\x80\x9Cq\xE2\x80\x9D");
  const std::vector<std::string> expected = {"scheduler", "\xE2\x80\x94", "the", "caf\xC3\xA9",
                                             "\xE2\x80\x9C", "q", "\xE2\x80\x9D"};
  Expect(tokens == expected, "an em dash and curly quotes are tokens of their own; caf\xC3\xA9 is one word");
  const auto model = Build("A tiny task scheduler \xE2\x80\x94 the demo project\n",
                           "A tiny task scheduler \xE2\x80\x94the demo project\n");
  for (const auto& row : model.rows) {
    Expect(row.left_changed_spans.empty() && row.right_changed_spans.empty(),
           "a space removed after an em dash marks no token novel: left '" +
               Novel(row.left_text, row.left_changed_spans) + "', right '" +
               Novel(row.right_text, row.right_changed_spans) + "'");
  }
}

void TestATabTypedIntoARunOfSymbolsMarksNoTokenNovel() {
  std::string smiles;
  for (int i = 0; i < 80; ++i) {
    smiles += "\xF0\x9F\x98\x80";
  }
  const std::string typed = smiles.substr(0, 15 * 4) + "\t" + smiles.substr(15 * 4);
  const auto model = Build("x\n" + smiles + "\ny\n", "x\n" + typed + "\ny\n");
  for (const auto& row : model.rows) {
    Expect(row.left_changed_spans.empty() && row.right_changed_spans.empty(),
           "a tab typed between symbols marks no token novel: left " +
               std::to_string(Novel(row.left_text, row.left_changed_spans).size()) + " bytes, right " +
               std::to_string(Novel(row.right_text, row.right_changed_spans).size()) + " bytes");
  }
}

void TestADeletedLineOfBlanksMarksNoTokenNovel() {
  for (const std::string blanks : {"\v\f", "\f\v", " \v\t", "\v"}) {
    for (const auto& model : {Build("x\n" + blanks + "\ny\n", "x\ny\n"), Build("x\ny\n", "x\n" + blanks + "\ny\n"),
                              Build("x\n" + blanks + "a\ny\n", "x\na\ny\n")}) {
      for (const auto& row : model.rows) {
        Expect(row.left_changed_spans.empty() && row.right_changed_spans.empty(),
               "a vertical tab is space to the lexer, so a line of nothing else holds no token to mark (soak "
               "96055d2c8eec): left " +
                   std::to_string(Novel(row.left_text, row.left_changed_spans).size()) + " bytes, right " +
                   std::to_string(Novel(row.right_text, row.right_changed_spans).size()) + " bytes");
      }
    }
  }
}

void TestAHunkBelowAnOpenStringSaysItStartsInsideIt() {
  const auto open = Build("a\nkeep\nb\n", "`a\nkeep\n    b`\n", compare::GenericDiffSyntax());
  Expect(open.hunks.size() == 2 && !open.hunks[0].enters_inside_literal && open.hunks[1].enters_inside_literal,
         "the hunk below a backtick left open starts inside the string on that side (" +
             std::to_string(open.hunks.size()) + " hunks, flags " +
             (open.hunks.empty() ? std::string("-") : std::to_string(open.hunks.back().enters_inside_literal)) + ")");
  const auto closed = Build("a\nkeep\nb\n", "c\nkeep\n    b\n", compare::GenericDiffSyntax());
  Expect(closed.hunks.size() == 2 && !closed.hunks[1].enters_inside_literal,
         "with nothing left open, it starts in code");
}

void TestReindentedCommentIsLayoutOnly() {
  const auto model = Build("/* a long\n   comment */\nx;\n", "  /* a long\n     comment */\nx;\n");
  for (const auto& row : model.rows) {
    Expect(row.left_changed_spans.empty() && row.right_changed_spans.empty(),
           "a re-indented multi-line comment should carry no novel word");
  }
}

void TestAHunkOverTheByteBudgetIsLeftToItsLines() {
  std::vector<std::string> owned;
  const std::size_t line_count = compare::kStructuralDiffHunkByteBudget / 16;
  for (std::size_t index = 0; index < line_count; ++index) {
    owned.push_back("value_" + std::to_string(index) + " = compute(" + std::to_string(index * 7) + ");");
  }
  const std::vector<std::string_view> big(owned.begin(), owned.end());
  const std::vector<std::string_view> small{"int total = 0;", "return total;"};

  compare::HunkRefinement refinement;
  compare::HunkRefinementStats stats;
  compare::RefineHunk(small, big, *CSyntax(), refinement, &stats);
  Expect(stats.structural_hunks == 0 && stats.flat_fallback_hunks == 0 && stats.graph_vertices == 0,
         "a hunk of " + std::to_string(line_count) + " lines is not lexed and matched token by token (" +
             std::to_string(stats.structural_hunks) + " structural, " +
             std::to_string(stats.flat_fallback_hunks) + " flat, " + std::to_string(stats.graph_vertices) +
             " vertices): typing into a diff with a 50 MB side spent most of each key there");
  Expect(stats.unrefined_hunks == 1, "it is counted as left unrefined");
  Expect(refinement.rows.size() == big.size() && refinement.rows[0].left == 0 && refinement.rows[0].right == 0 &&
             refinement.rows[2].left == compare::kNoHunkLine && refinement.rows[2].right == 2,
         "its lines are paired in order");
  Expect(refinement.left_spans.size() == 2 && refinement.left_spans[1].size() == 1 &&
             refinement.right_spans.size() == big.size() && refinement.right_spans.back().size() == 1,
         "and each line is marked changed as a whole");

  compare::HunkRefinementStats within;
  compare::RefineHunk(small, std::span(big).first(8), *CSyntax(), refinement, &within);
  Expect(within.structural_hunks + within.flat_fallback_hunks == 1 && within.unrefined_hunks == 0,
         "a hunk within the budget is still refined");
}

void TestFlatFallbackMatchesEqualTokensInOrder() {
  const std::string a = "(a b) (c d)";
  const std::string b = "(a x) (y d)";
  const std::vector<std::string_view> a_lines = Lines(a);
  const std::vector<std::string_view> b_lines = Lines(b);
  DiffContentInterner interner;
  DiffSyntaxTree left;
  DiffSyntaxTree right;
  compare::BuildDiffSyntaxTree(a_lines, *CSyntax(), interner, left);
  compare::BuildDiffSyntaxTree(b_lines, *CSyntax(), interner, right);
  StructuralMatch match;
  compare::StructuralDiffStats stats;
  compare::MatchSyntaxTrees(left, right, 1, match, &stats);
  Expect(stats.fell_back, "a one-vertex budget must fall back");
  for (const std::uint32_t index : {0u, 1u, 3u, 4u, 6u, 7u}) {
    Expect(match.lhs_partner[index] == index, "the flat diff should match the shared tokens");
  }
  Expect(match.lhs_partner[2] == kNoDiffNode && match.lhs_partner[5] == kNoDiffNode,
         "the flat diff should leave the replaced tokens novel");
}

void TestAtomOnlyGapNeedsNoSearch() {
  const std::string a = "a b c d e";
  const std::string b = "a x c y e";
  const std::vector<std::string_view> a_lines = Lines(a);
  const std::vector<std::string_view> b_lines = Lines(b);
  DiffContentInterner interner;
  DiffSyntaxTree left;
  DiffSyntaxTree right;
  compare::BuildDiffSyntaxTree(a_lines, *CSyntax(), interner, left);
  compare::BuildDiffSyntaxTree(b_lines, *CSyntax(), interner, right);
  StructuralMatch match;
  compare::StructuralDiffStats stats;
  compare::MatchSyntaxTrees(left, right, compare::kStructuralDiffVertexBudget, match, &stats);
  Expect(stats.vertices == 0 && !stats.fell_back, "an atom-only gap should not be searched");
  Expect(match.lhs_partner[0] == 0 && match.lhs_partner[2] == 2 && match.lhs_partner[4] == 4 &&
             match.lhs_partner[1] == kNoDiffNode && match.lhs_partner[3] == kNoDiffNode,
         "an atom-only gap should match its longest common subsequence");
}

void TestStructuralMatchInvariantsOnRandomInput() {
  std::mt19937 random(20261111);
  const std::vector<std::string> atoms = {"a", "b", "c", "f", "1", ",", ";", "+", "(", ")",
                                          "{", "}", "\"s\"", "\"t u\"", "// c", "\n", "  "};
  const auto generate = [&](std::size_t count) {
    std::string text;
    for (std::size_t index = 0; index < count; ++index) {
      text += atoms[random() % atoms.size()];
      text += ' ';
    }
    return text;
  };
  for (int round = 0; round < 200; ++round) {
    const std::string a = generate(5 + random() % 40);
    const std::string b = generate(5 + random() % 40);
    const std::vector<std::string_view> a_lines = Lines(a);
    const std::vector<std::string_view> b_lines = Lines(b);
    DiffContentInterner interner;
    DiffSyntaxTree left;
    DiffSyntaxTree right;
    compare::BuildDiffSyntaxTree(a_lines, *CSyntax(), interner, left);
    compare::BuildDiffSyntaxTree(b_lines, *CSyntax(), interner, right);
    StructuralMatch match;
    compare::MatchSyntaxTrees(left, right, compare::kStructuralDiffVertexBudget, match);
    std::uint32_t last_partner = 0;
    bool first = true;
    for (std::uint32_t index = 0; index < left.tokens.size(); ++index) {
      const std::uint32_t partner = match.lhs_partner[index];
      if (partner == kNoDiffNode) {
        continue;
      }
      Expect(match.rhs_partner[partner] == index, "matches must be symmetric");
      Expect(first || partner > last_partner, "matches must be in order on both sides");
      first = false;
      last_partner = partner;
      if (match.lhs_replaced[index] == 0) {
        Expect(left.tokens[index].text == right.tokens[partner].text,
               "an unchanged token must match an equal token");
      }
    }

    compare::HunkRefinement refinement;
    compare::RefineHunk(a_lines, b_lines, *CSyntax(), refinement);
    std::uint32_t next_left = 0;
    std::uint32_t next_right = 0;
    for (const compare::HunkRow& row : refinement.rows) {
      if (row.left != compare::kNoHunkLine) {
        Expect(row.left == next_left++, "rows must cover left lines once, in order");
      }
      if (row.right != compare::kNoHunkLine) {
        Expect(row.right == next_right++, "rows must cover right lines once, in order");
      }
    }
    Expect(next_left == a_lines.size() && next_right == b_lines.size(),
           "rows must cover every line of the hunk");
  }
}

void TestAppendedListItemIsTheNovelOne() {
  const auto model = Build("call(a, b);\n", "call(a, b, b);\n");
  const CompareRow& row = model.rows.front();
  Expect(Novel(row.right_text, row.right_changed_spans) == ", b",
         "the appended item and its separator are novel, not the middle item (got '" +
             Novel(row.right_text, row.right_changed_spans) + "')");
}

void TestNewBlockInsideABlockIsTheInnerPair() {
  const auto model = Build(
      "{\n"
      "  x;\n"
      "}\n",
      "{\n"
      "  {\n"
      "    x;\n"
      "  }\n"
      "}\n");
  const CompareRow* inner_open = FindRight(model, "  {");
  const CompareRow* inner_close = FindRight(model, "  }");
  Expect(inner_open != nullptr && Novel(inner_open->right_text, inner_open->right_changed_spans) == "{",
         "the inner, indented brace is the new one");
  Expect(inner_close != nullptr && Novel(inner_close->right_text, inner_close->right_changed_spans) == "}",
         "and its closing brace");
  for (const auto& row : model.rows) {
    if (row.right_text == "{" || row.right_text == "}") {
      Expect(row.right_changed_spans.empty(), "the outer pair, at column 0, is the old block");
    }
  }
}

void TestNewStatementBeforeAnEqualOneSlidesToWholeLines() {
  const auto model = Build("f();\ny = 1;\ng();\n", "f();\ny = 1;\ny = 1;\ng();\n");
  int novel_rows = 0;
  for (const auto& row : model.rows) {
    if (!row.right_changed_spans.empty()) {
      ++novel_rows;
      Expect(Novel(row.right_text, row.right_changed_spans) == "y = 1;",
             "the novel run is one whole statement");
    }
  }
  Expect(novel_rows <= 1, "the inserted statement is novel on one line only");
}

void TestNovelRunDoesNotStraddleALineBreakItNeedNot() {
  const auto model = Build("  )d, )[a]  if (x) {\n)\n", "  )d, )b();\n)[a]  if (x) {\n)\n");
  int novel_rows = 0;
  for (const auto& row : model.rows) {
    if (!row.right_changed_spans.empty()) {
      ++novel_rows;
      Expect(Novel(row.right_text, row.right_changed_spans) == ")b();",
             "the inserted tokens are one run at the end of line 1 (got '" +
                 Novel(row.right_text, row.right_changed_spans) + "')");
    }
  }
  Expect(novel_rows == 1, "the insertion is novel on one line");
}

void TestNovelCallSlidesOntoItsOwnLine() {
  const auto model = Build(")d, f(a)f(a))\n", ")d, f(a)}\nf(a)f(a))\n");
  const CompareRow* first = FindRight(model, ")d, f(a)}");
  const CompareRow* second = FindRight(model, "f(a)f(a))");
  Expect(first != nullptr && Novel(first->right_text, first->right_changed_spans) == "f(a)}",
         "the novel run is the tail of line 1");
  Expect(second != nullptr && second->right_changed_spans.empty(), "and line 2 is unchanged");
}

std::shared_ptr<const DiffSyntax> WithRaw(const std::shared_ptr<const DiffSyntax>& base, std::uint8_t raw) {
  auto syntax = std::make_shared<DiffSyntax>(*base);
  syntax->raw_strings = raw;
  return std::shared_ptr<const DiffSyntax>(std::move(syntax));
}

std::shared_ptr<const DiffSyntax> CppRawSyntax() {
  static const auto kSyntax = WithRaw(CSyntax(), compare::kDiffRawCpp);
  return kSyntax;
}

std::shared_ptr<const DiffSyntax> RustSyntax() {
  static const auto kSyntax = WithRaw(CSyntax(), compare::kDiffRawRust);
  return kSyntax;
}

std::shared_ptr<const DiffSyntax> ShellSyntax() {
  static const auto kSyntax =
      WithRaw(PythonSyntax(), compare::kDiffHeredoc | compare::kDiffHeredocSpaced);
  return kSyntax;
}

void TestRawStringsAreOneToken() {
  Expect(Tokens("auto s = R\"x(a )\" b\n)y)x\";", CppRawSyntax()) ==
             std::vector<std::string>{"auto", "s", "=", "R\"x(a )\" b\n)y)x\"", ";"},
         "a C++ raw string runs to its own delimiter, across lines and quotes");
  Expect(Tokens("let s = r#\"has \"quote\"\"#;", RustSyntax()) ==
             std::vector<std::string>{"let", "s", "=", "r#\"has \"quote\"\"#", ";"},
         "a Rust raw string runs to its hashes");
  Expect(Tokens("let r#type = 1;", RustSyntax()) ==
             std::vector<std::string>{"let", "r", "#", "type", "=", "1", ";"},
         "a raw identifier is not a raw string");
  Expect(Tokens("fooR\"x\"", CppRawSyntax()) == std::vector<std::string>{"fooR", "\"x\""},
         "R in the middle of a word does not start a raw string");
  Expect(Tokens("cat <<'EOF' | sort\nb $x \"\nEOF\necho done", ShellSyntax()) ==
             std::vector<std::string>{"cat", "<<'EOF'", "|", "sort", "b $x \"\nEOF", "echo", "done"},
         "a here-document's body is one token, after the rest of its line");
  Expect(Tokens("x <<-END\n\tbody\n\tEND\ny", ShellSyntax()) ==
             std::vector<std::string>{"x", "<<-END", "\tbody\n\tEND", "y"},
         "<<- ends at the word after leading tabs");
  Expect(Tokens("echo $((1<<2))", ShellSyntax()) ==
             std::vector<std::string>{"echo", "$", "(", "(", "1", "<<", "2", ")", ")"},
         "a shift by a number is not a here-document");
}

void TestAHereStringIsNotAHereDocument() {
  const std::string text = "read a <<< \"$line\"\necho done";
  Expect(Tokens(text, ShellSyntax()) ==
             std::vector<std::string>{"read", "a", "<<<", "\"$line\"", "echo", "done"},
         "a here-string's word is a string on its line, and the next line is code");
  const std::vector<std::string_view> lines = Lines(text);
  Expect(compare::ScanDiffLexState(lines, lines.size(), *ShellSyntax(), {}).code(),
         "the lines after a here-string are not a here-document's body");
}

void TestAShiftInsideShellArithmeticIsNotAHereDocument() {
  const std::string text = "m=$((1 << bit))\necho done";
  const std::vector<std::string> tokens = Tokens(text, ShellSyntax());
  Expect(tokens.size() >= 2 && tokens[tokens.size() - 2] == "echo" && tokens.back() == "done",
         "the line after a shift by a variable is code, " + std::to_string(tokens.size()) + " tokens, the last: " +
             (tokens.empty() ? std::string() : tokens.back()));
  const std::vector<std::string_view> lines = Lines(text);
  Expect(compare::ScanDiffLexState(lines, lines.size(), *ShellSyntax(), {}).code(),
         "a shift inside $(( )) opens no here-document");
  Expect(Tokens("if (( n << 1 > max )); then\ncat << EOF\nbody\nEOF", ShellSyntax()).back() == "body\nEOF",
         "a here-document after a closed (( )) still opens");
}

void TestScanStateCarriesMultiLineTokens() {
  const auto state = [](const std::string& text, const std::shared_ptr<const DiffSyntax>& syntax) {
    const std::vector<std::string_view> lines = Lines(text);
    return compare::ScanDiffLexState(lines, lines.size(), *syntax, {});
  };
  using Kind = compare::DiffLexState::Kind;
  Expect(state("int a; /* opens\nstill", CSyntax()).kind == Kind::BlockComment, "inside a comment");
  Expect(state("int a; /* opens */ int b;", CSyntax()).code(), "a closed comment leaves code");
  Expect(state("s = \"/* not a comment\";", CSyntax()).code(), "a comment opener in a string");
  Expect(state("// /* not a comment", CSyntax()).code(), "a comment opener in a line comment");
  const std::string raw_text = "x = R\"tag(\nbody";
  const compare::DiffLexState raw = state(raw_text, CppRawSyntax());
  Expect(raw.kind == Kind::CppRawString && raw.delimiter == "tag", "inside a raw string, by its tag");
  Expect(state("s = '''\nbody", PythonSyntax()).kind == Kind::TripleString, "inside a triple quote");
  const std::string heredoc_text = "cat <<EOF";
  const compare::DiffLexState heredoc = state(heredoc_text, ShellSyntax());
  Expect(heredoc.kind == Kind::Heredoc && heredoc.delimiter == "EOF",
         "a here-document marker on the last line: its body starts the next region");
}

void TestRegionLexedFromScannedStateAgreesWithAWholeLex() {
  std::mt19937 random(20261113);
  const std::vector<std::string> pieces = {
      "a", "b1", "(", ")", "{", "}", ";", ",", "+", "/*", "*/", "//", "\"", "\"\"\"", "'",
      "`", "R\"(", ")\"", "R\"t(", ")t\"", "r#\"", "\"#", "<<EOF", "<<-EOF", "EOF", "\tEOF",
      "\\", "#", "  ", "\n", "\n", "\n"};
  const std::vector<std::shared_ptr<const DiffSyntax>> syntaxes = {
      CSyntax(), CppRawSyntax(), RustSyntax(),
      WithRaw(CSyntax(), compare::kDiffHeredoc | compare::kDiffHeredocSpaced)};
  const auto same_class = [](DiffTokenKind kind) {
    return kind == DiffTokenKind::Open || kind == DiffTokenKind::Close ? DiffTokenKind::Punctuation
                                                                       : kind;
  };
  for (int round = 0; round < 400; ++round) {
    std::string text;
    const int count = 4 + static_cast<int>(random() % 40);
    for (int index = 0; index < count; ++index) {
      text += pieces[random() % pieces.size()];
      if (random() % 3 == 0) {
        text += ' ';
      }
    }
    const DiffSyntax& syntax = *syntaxes[static_cast<std::size_t>(round) % syntaxes.size()];
    const std::vector<std::string_view> lines = Lines(text);
    DiffContentInterner interner;
    DiffSyntaxTree whole;
    compare::BuildDiffSyntaxTree(lines, syntax, interner, whole);
    for (std::size_t split = 1; split < lines.size(); ++split) {
      const auto below = std::span<const std::string_view>(lines).subspan(split);
      const compare::DiffLexState entry = compare::ScanDiffLexState(lines, split, syntax, {});
      DiffContentInterner region_interner;
      DiffSyntaxTree region;
      compare::BuildDiffSyntaxTree(below, syntax, region_interner, region, entry);
      std::vector<std::string> expected;
      std::vector<std::string> actual;
      for (const auto& token : whole.tokens) {
        if (token.end_line < split) {
          continue;
        }
        const char* begin = token.line >= split ? token.text.data() : below.front().data();
        const std::string_view rest(
            begin, static_cast<std::size_t>(token.text.data() + token.text.size() - begin));
        if (rest.empty()) {
          continue;
        }
        expected.push_back(std::to_string(static_cast<int>(same_class(token.kind))) + ":" +
                           std::string(rest));
      }
      for (const auto& token : region.tokens) {
        actual.push_back(std::to_string(static_cast<int>(same_class(token.kind))) + ":" +
                         std::string(token.text));
      }
      Expect(expected == actual, "a region lexed from the scanned state must agree with the whole "
                                 "lex (round " + std::to_string(round) + ", split " +
                                 std::to_string(split) + "):\n" + text);
      if (expected != actual) {
        return;
      }
    }
  }
}

void TestEntryStateIsPartOfTheRefinementKey() {
  CompareBuildOptions options;
  options.syntax = CSyntax();
  CompareModel model;
  (void)compare::BuildCompareModelInto(model, "/*\nkeep\nold words\nend\n", "/*\nkeep\nnew words\nend\n",
                                       options);
  const auto other_state = compare::BuildCompareModelInto(model, "x;\nkeep\nold words\nend\n",
                                                          "x;\nkeep\nnew words\nend\n", options);
  Expect(other_state.cached_hunks == 0,
         "a hunk whose first line is in another lexical state is not served from the cache");
  const auto same_state = compare::BuildCompareModelInto(model, "x;\nkeep\nold words\nend\n",
                                                         "x;\nkeep\nnew words\nend\n", options);
  Expect(same_state.cached_hunks == 1, "the same text in the same state is");
}

std::string MiddleLines() {
  std::string text;
  for (int line = 0; line < 12; ++line) {
    text += "keep_" + std::to_string(line) + "();\n";
  }
  return text;
}

const std::string kHelper =
    "void helper() {\n"
    "  do_work(alpha, beta);\n"
    "  finish(gamma);\n"
    "}\n";

void TestMovedBlockIsMarkedOnBothSides() {
  const auto model = Build(kHelper + MiddleLines(), MiddleLines() + kHelper);
  int left_moved = 0;
  int right_moved = 0;
  for (const auto& row : model.rows) {
    left_moved += row.left_moved ? 1 : 0;
    right_moved += row.right_moved ? 1 : 0;
    if (row.left_moved) {
      Expect(compare::LeftSideChange(row) == CompareSideChange::Moved, "a moved line reads as moved");
    }
  }
  Expect(left_moved == 4 && right_moved == 4,
         "the four moved lines are marked where they left and where they landed (" +
             std::to_string(left_moved) + "/" + std::to_string(right_moved) + ")");
}

void TestReindentedMoveIsStillAMove() {
  std::string indented;
  for (const std::string_view line : Lines(kHelper)) {
    if (!line.empty()) {
      indented += "    " + std::string(line) + "\n";
    }
  }
  const auto model = Build(kHelper + MiddleLines(), MiddleLines() + "namespace n {\n" + indented + "}\n");
  int moved = 0;
  for (const auto& row : model.rows) {
    moved += row.right_moved ? 1 : 0;
  }
  Expect(moved == 4, "indentation does not stop a move (" + std::to_string(moved) + ")");
}

void TestTrivialOrEditedLinesAreNotMoves() {
  const auto braces = Build("}\n" + MiddleLines(), MiddleLines() + "}\n");
  for (const auto& row : braces.rows) {
    Expect(!row.left_moved && !row.right_moved, "a lone brace is not moved code");
  }
  std::string edited = kHelper;
  edited.replace(edited.find("beta"), 4, "delta");
  const auto changed = Build(kHelper + MiddleLines(), MiddleLines() + edited);
  int moved = 0;
  for (const auto& row : changed.rows) {
    moved += row.right_moved ? 1 : 0;
  }
  Expect(moved == 0, "the runs around the edit are each under 20 alphanumerics: no move (" +
                         std::to_string(moved) + ")");
}

void TestMovesAreBetweenHunksOnly() {
  const auto run = [](int deleted_hunk, int added_hunk) {
    CompareModel model;
    const char* lines[] = {"  do_work(alpha, beta);", "  finish(gamma, delta);"};
    for (int index = 0; index < 2; ++index) {
      CompareRow row;
      row.kind = CompareRowKind::Deleted;
      row.left_text = lines[index];
      row.left_line = index + 1;
      row.hunk = deleted_hunk;
      row.left_changed_spans.push_back({0, row.left_text.size()});
      model.rows.push_back(row);
    }
    for (int index = 0; index < 2; ++index) {
      CompareRow row;
      row.kind = CompareRowKind::Added;
      row.right_text = lines[index];
      row.right_line = index + 1;
      row.hunk = added_hunk;
      row.right_changed_spans.push_back({0, row.right_text.size()});
      model.rows.push_back(row);
    }
    compare::MarkMovedLines(model);
    return model.rows[0].left_moved && model.rows[1].left_moved && model.rows[2].right_moved &&
           model.rows[3].right_moved;
  };
  Expect(run(0, 1), "a run deleted in one hunk and added in another is moved");
  Expect(!run(0, 0), "the same run inside one hunk is not");
}

void TestRebuildRefinesOnlyChangedHunks() {
  std::string left;
  std::string right;
  for (int block = 0; block < 6; ++block) {
    const std::string id = std::to_string(block);
    left += "keep_" + id + "();\nvalue_" + id + " = f(a, b);\n";
    right += "keep_" + id + "();\nvalue_" + id + " = f(a, c);\n";
  }
  CompareBuildOptions options;
  options.syntax = CSyntax();
  CompareModel model;
  const auto first = compare::BuildCompareModelProfiled(left, right, options);
  compare::BuildCompareModelInto(model, left, right, options);
  Expect(model.hunks.size() == 6, "fixture should have six hunks");

  std::string edited = right;
  edited.replace(edited.find("value_3 = f(a, c);"), 18, "value_3 = f(a, d);");
  compare::BuildCompareModelInto(model, left, edited, options);
  const auto fresh = compare::BuildCompareModelProfiled(left, edited, options);
  Expect(fresh.profile.cached_hunks == 0 && first.profile.cached_hunks == 0,
         "a fresh model has nothing cached");
  Expect(model.rows.size() == fresh.model.rows.size(), "a cached rebuild must keep the rows");
  for (std::size_t index = 0; index < model.rows.size(); ++index) {
    const CompareRow& a = model.rows[index];
    const CompareRow& b = fresh.model.rows[index];
    Expect(a.kind == b.kind && a.left_line == b.left_line && a.right_line == b.right_line &&
               Novel(a.left_text, a.left_changed_spans) ==
                   Novel(b.left_text, b.left_changed_spans) &&
               Novel(a.right_text, a.right_changed_spans) ==
                   Novel(b.right_text, b.right_changed_spans),
           "a cached rebuild must match a fresh build row for row");
  }

  edited.replace(edited.find("value_3 = f(a, d);"), 18, "value_3 = f(a, e);");
  const auto profile = compare::BuildCompareModelInto(model, left, edited, options);
  Expect(profile.cached_hunks == 5, "a rebuild should reuse the five unchanged hunks");
  Expect(profile.structural_hunks + profile.flat_fallback_hunks == 1,
         "a rebuild should refine only the edited hunk");
}

void TestCacheIsKeyedOnTextAndSyntax() {
  const std::string a = "x = f(a, b);";
  const std::string b = "x = f(a, c);";
  const std::string c = "x = f(a, cc);";
  const std::vector<std::string_view> a_lines = Lines(a);
  const std::vector<std::string_view> b_lines = Lines(b);
  const std::vector<std::string_view> c_lines = Lines(c);
  compare::HunkRefinementCache cache;
  compare::HunkRefinementStats stats;
  cache.BeginBuild(CSyntax());
  (void)cache.Refine(a_lines, b_lines, &stats);
  (void)cache.Refine(a_lines, c_lines, &stats);
  cache.EndBuild();
  Expect(stats.cached_hunks == 0 && cache.size() == 2, "a first build refines every hunk");

  cache.BeginBuild(CSyntax());
  const compare::HunkRefinementView view = cache.Refine(a_lines, b_lines, &stats);
  Expect(stats.cached_hunks == 1, "the same hunk with the same rules should hit");
  Expect(view.rows().size() == 1 && view.LeftSpans(0).size() == 1 &&
             Novel(a_lines[0], {view.LeftSpans(0).begin(), view.LeftSpans(0).end()}) == "b",
         "a hit should reproduce the refinement");
  cache.EndBuild();
  Expect(cache.size() == 1, "a build keeps only the entries it used");

  cache.BeginBuild(PythonSyntax());
  (void)cache.Refine(a_lines, b_lines, &stats);
  cache.EndBuild();
  Expect(stats.cached_hunks == 1, "the same hunk read with other rules must miss");
}

void TestRefinementCanBeTurnedOff() {
  CompareBuildOptions options;
  options.refine_hunks = false;
  const auto model = BuildCompareModel("a(b)\n", "a(c)\n", options);
  Expect(model.hunks.size() == 1 && model.rows.front().kind == CompareRowKind::Modified,
         "hunks are the line diff's whatever the refinement");
  Expect(model.rows.front().left_changed_spans.empty(),
         "an unrefined build should carry no spans");
}

void TestNovelSpansNeverSplitACharacter() {
  const std::string units[] = {"a", "x", " ", "(", ")", "\"", "//", "\xF0\x9F\x98\x80", "\xE4\xB8\xAD",
                               "e\xCC\x81", "\xC3\xA9", std::string("\x80", 1), "\xFF", "\t", "foo", "1"};
  std::mt19937 rng(7);
  const auto line = [&](std::size_t length) {
    std::string out;
    for (std::size_t i = 0; i < length; ++i) {
      out += units[rng() % std::size(units)];
    }
    return out;
  };
  const auto on_boundary = [](std::string_view text, std::size_t at) {
    return at == 0 || at >= text.size() || (static_cast<unsigned char>(text[at]) & 0xC0u) != 0x80u ||
           util::Utf8SequenceLength(text, [&] {
             std::size_t lead = at;
             while (lead > 0 && at - lead < 3 && (static_cast<unsigned char>(text[lead]) & 0xC0u) == 0x80u) {
               --lead;
             }
             return lead;
           }()) <= at - [&] {
             std::size_t lead = at;
             while (lead > 0 && at - lead < 3 && (static_cast<unsigned char>(text[lead]) & 0xC0u) == 0x80u) {
               --lead;
             }
             return lead;
           }();
  };
  for (int round = 0; round < 300; ++round) {
    std::string left;
    std::string right;
    for (int l = 0; l < 6; ++l) {
      const std::string base = line(1 + rng() % 40);
      left += base + "\n";
      right += (rng() % 3 == 0 ? line(1 + rng() % 70) : base + line(rng() % 4)) + "\n";
    }
    const CompareModel model = BuildCompareModel(left, right);
    for (const CompareRow& row : model.rows) {
      for (const auto& [text, spans] : {std::pair{row.left_text, &row.left_changed_spans},
                                        std::pair{row.right_text, &row.right_changed_spans}}) {
        for (const auto& span : *spans) {
          Expect(span.start < span.end && span.end <= text.size(),
                 "a novel span lies inside its line");
          Expect(on_boundary(text, span.start) && on_boundary(text, span.end),
                 "a novel span never starts or ends inside a character (round " + std::to_string(round) + ")");
        }
      }
    }
  }
}

void TestRefiningReplacedWordsAllocatesNothingOnceWarm() {
  constexpr int kLines = 64;
  std::string left;
  std::string right;
  for (int line = 0; line < kLines; ++line) {
    left += "call(\"the quick brown fox " + std::to_string(line) + "\");\n";
    right += "call(\"the slow brown fox " + std::to_string(line) + "\");\n";
  }
  const std::vector<std::string_view> left_lines = Lines(left);
  const std::vector<std::string_view> right_lines = Lines(right);
  const std::shared_ptr<const DiffSyntax> syntax = CSyntax();
  compare::HunkRefinement refinement;
  compare::RefineHunk(left_lines, right_lines, *syntax, refinement);
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
#endif
  compare::RefineHunk(left_lines, right_lines, *syntax, refinement);
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationDelta delta = perf::Allocations::DeltaSince(before);
  Expect(delta.allocations == 0, "comparing the words of " + std::to_string(kLines) +
                                     " replaced strings reuses its buffers, allocations: " +
                                     std::to_string(delta.allocations));
#endif
  for (std::size_t index = 0; index < static_cast<std::size_t>(kLines); ++index) {
    const std::string_view line = left_lines[index];
    const auto& spans = refinement.left_spans[index];
    Expect(spans.size() == 1 && line.substr(spans[0].start, spans[0].end - spans[0].start) == "quick",
           "each line marks the one word that changed: " + std::string(line));
  }
}

}

void RegisterStructuralDiffTests(std::vector<TestCase>& tests) {
  AddTest(tests, "StructuralDiff/NovelSpansNeverSplitACharacter", TestNovelSpansNeverSplitACharacter);
  AddTest(tests, "StructuralDiff/RefiningReplacedWordsAllocatesNothingOnceWarm",
          TestRefiningReplacedWordsAllocatesNothingOnceWarm);
  AddTest(tests, "StructuralDiff/LexerReadsCommentsStringsAndOperators",
          TestLexerReadsCommentsStringsAndOperators);
  AddTest(tests, "StructuralDiff/LexerApostropheInWordIsNotAQuote",
          TestLexerApostropheInWordIsNotAQuote);
  AddTest(tests, "StructuralDiff/LexerKeepsAByteOrderMarkOutOfTheWordAfterIt",
          TestLexerKeepsAByteOrderMarkOutOfTheWordAfterIt);
  AddTest(tests, "StructuralDiff/LexerSpansLinesForBlockCommentsAndTripleQuotes",
          TestLexerSpansLinesForBlockCommentsAndTripleQuotes);
  AddTest(tests, "StructuralDiff/UnbalancedDelimitersBecomePunctuation",
          TestUnbalancedDelimitersBecomePunctuation);
  AddTest(tests, "StructuralDiff/ContentIdsIgnoreLayout", TestContentIdsIgnoreLayout);
  AddTest(tests, "StructuralDiff/WrappingInABlockMarksOnlyTheNewDelimiters",
          TestWrappingInABlockMarksOnlyTheNewDelimiters);
  AddTest(tests, "StructuralDiff/RewrappedCallHasNoNovelTokens",
          TestRewrappedCallHasNoNovelTokens);
  AddTest(tests, "StructuralDiff/ChangedArgumentIsTheOnlyNovelToken",
          TestChangedArgumentIsTheOnlyNovelToken);
  AddTest(tests, "StructuralDiff/EditedCommentMarksOnlyChangedWords",
          TestEditedCommentMarksOnlyChangedWords);
  AddTest(tests, "StructuralDiff/ATabTypedIntoARunOfSymbolsMarksNoTokenNovel",
          TestATabTypedIntoARunOfSymbolsMarksNoTokenNovel);
  AddTest(tests, "StructuralDiff/AHunkBelowAnOpenStringSaysItStartsInsideIt",
          TestAHunkBelowAnOpenStringSaysItStartsInsideIt);
  AddTest(tests, "StructuralDiff/ADeletedLineOfBlanksMarksNoTokenNovel",
          TestADeletedLineOfBlanksMarksNoTokenNovel);
  AddTest(tests, "StructuralDiff/ReindentedCommentIsLayoutOnly",
          TestReindentedCommentIsLayoutOnly);
  AddTest(tests, "StructuralDiff/ANonAsciiSymbolIsNotPartOfAWord", TestANonAsciiSymbolIsNotPartOfAWord);
  AddTest(tests, "StructuralDiff/FlatFallbackMatchesEqualTokensInOrder",
          TestFlatFallbackMatchesEqualTokensInOrder);
  AddTest(tests, "StructuralDiff/AtomOnlyGapNeedsNoSearch", TestAtomOnlyGapNeedsNoSearch);
  AddTest(tests, "StructuralDiff/MatchInvariantsOnRandomInput",
          TestStructuralMatchInvariantsOnRandomInput);
  AddTest(tests, "StructuralDiff/RefinementCanBeTurnedOff", TestRefinementCanBeTurnedOff);
  AddTest(tests, "StructuralDiff/RebuildRefinesOnlyChangedHunks",
          TestRebuildRefinesOnlyChangedHunks);
  AddTest(tests, "StructuralDiff/CacheIsKeyedOnTextAndSyntax", TestCacheIsKeyedOnTextAndSyntax);
  AddTest(tests, "StructuralDiff/AppendedListItemIsTheNovelOne", TestAppendedListItemIsTheNovelOne);
  AddTest(tests, "StructuralDiff/NewBlockInsideABlockIsTheInnerPair",
          TestNewBlockInsideABlockIsTheInnerPair);
  AddTest(tests, "StructuralDiff/NewStatementBeforeAnEqualOneSlidesToWholeLines",
          TestNewStatementBeforeAnEqualOneSlidesToWholeLines);
  AddTest(tests, "StructuralDiff/NovelRunDoesNotStraddleALineBreakItNeedNot",
          TestNovelRunDoesNotStraddleALineBreakItNeedNot);
  AddTest(tests, "StructuralDiff/NovelCallSlidesOntoItsOwnLine", TestNovelCallSlidesOntoItsOwnLine);
  AddTest(tests, "StructuralDiff/RawStringsAreOneToken", TestRawStringsAreOneToken);
  AddTest(tests, "StructuralDiff/AHereStringIsNotAHereDocument", TestAHereStringIsNotAHereDocument);
  AddTest(tests, "StructuralDiff/AShiftInsideShellArithmeticIsNotAHereDocument",
          TestAShiftInsideShellArithmeticIsNotAHereDocument);
  AddTest(tests, "StructuralDiff/ScanStateCarriesMultiLineTokens", TestScanStateCarriesMultiLineTokens);
  AddTest(tests, "StructuralDiff/RegionLexedFromScannedStateAgreesWithAWholeLex",
          TestRegionLexedFromScannedStateAgreesWithAWholeLex);
  AddTest(tests, "StructuralDiff/EntryStateIsPartOfTheRefinementKey",
          TestEntryStateIsPartOfTheRefinementKey);
  AddTest(tests, "StructuralDiff/MovedBlockIsMarkedOnBothSides", TestMovedBlockIsMarkedOnBothSides);
  AddTest(tests, "StructuralDiff/ReindentedMoveIsStillAMove", TestReindentedMoveIsStillAMove);
  AddTest(tests, "StructuralDiff/TrivialOrEditedLinesAreNotMoves", TestTrivialOrEditedLinesAreNotMoves);
  AddTest(tests, "StructuralDiff/MovesAreBetweenHunksOnly", TestMovesAreBetweenHunksOnly);
  AddTest(tests, "StructuralDiff/AHunkOverTheByteBudgetIsLeftToItsLines", TestAHunkOverTheByteBudgetIsLeftToItsLines);
}

}
