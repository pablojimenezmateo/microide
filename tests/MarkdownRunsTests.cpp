#include "TestSupport.h"

#include "workspace/markdown/MarkdownRuns.h"

#if MICROIDE_PERF_HARNESS_BUILD
#include "perf/AllocationCounter.h"
#endif

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using microide::editor::SyntaxTokenKind;
using microide::workspace::MarkdownLine;
using microide::workspace::MarkdownLineKind;
using microide::workspace::MarkdownRenderer;
using microide::workspace::MarkdownRun;
using microide::workspace::MarkdownStyle;
using microide::workspace::MarkdownText;

MarkdownText Render(std::string_view markdown) {
  MarkdownRenderer renderer;
  MarkdownText out;
  renderer.Render(markdown, out);
  return out;
}

struct StyledText {
  std::string text;
  MarkdownStyle style;
  bool operator==(const StyledText&) const = default;
};

std::vector<StyledText> StyledRuns(const MarkdownText& out, const MarkdownLine& line) {
  std::vector<StyledText> styled;
  for (std::uint32_t i = line.first_run; i < line.first_run + line.run_count; ++i) {
    styled.push_back({std::string(out.RunText(out.runs[i])), out.runs[i].style});
  }
  return styled;
}

std::vector<std::string> LineTexts(const MarkdownText& out) {
  std::vector<std::string> texts;
  for (const MarkdownLine& line : out.lines) {
    texts.push_back(line.kind == MarkdownLineKind::Break ? std::string("<break>")
                                                         : out.LineText(line));
  }
  return texts;
}

void TestEscapedUnderscoresRenderPlainly() {
  const MarkdownText out = Render("extern int \\_\\_THROW;");
  Expect(out.lines.size() == 1, "one prose line");
  Expect(out.LineText(out.lines[0]) == "extern int __THROW;", "\\_\\_THROW shows as __THROW");
  Expect(out.text.find('\\') == std::string::npos, "no escape backslash is ever displayed");
  Expect(StyledRuns(out, out.lines[0]) ==
             std::vector<StyledText>{{"extern int __THROW;", MarkdownStyle::Text}},
         "escaped underscores open no emphasis, and the line stays one run");

  Expect(Render("__THROW and foo_bar_baz").LineText(Render("__THROW and foo_bar_baz").lines[0]) ==
             "__THROW and foo_bar_baz",
         "unmatched and intraword underscores stay literal");
  Expect(Render("a \\* b \\` c \\\\ d \\q").text == "a * b ` c \\ d \\q",
         "every ASCII punctuation escape unescapes; a backslash before a letter stays");
}

void TestCodeSpans() {
  const MarkdownText out = Render("Use `std::vector<int>` here, or ``a`b`` and `` `x` ``.");
  Expect(StyledRuns(out, out.lines[0]) ==
             std::vector<StyledText>{{"Use ", MarkdownStyle::Text},
                                     {"std::vector<int>", MarkdownStyle::Code},
                                     {" here, or ", MarkdownStyle::Text},
                                     {"a`b", MarkdownStyle::Code},
                                     {" and ", MarkdownStyle::Text},
                                     {"`x`", MarkdownStyle::Code},
                                     {".", MarkdownStyle::Text}},
         "code spans keep their content verbatim and strip one padding space");
  Expect(Render("a `\\_x` b").text == "a \\_x b", "escapes inside a code span stay as written");
  Expect(Render("an `unclosed span").text == "an `unclosed span", "an unclosed span is literal");
}

void TestEmphasis() {
  const MarkdownText out = Render("*a* **b** ***c*** _d_ __e__ **x *y* z**");
  Expect(StyledRuns(out, out.lines[0]) ==
             std::vector<StyledText>{{"a", MarkdownStyle::Emphasis},
                                     {" ", MarkdownStyle::Text},
                                     {"b", MarkdownStyle::Strong},
                                     {" ", MarkdownStyle::Text},
                                     {"c", MarkdownStyle::StrongEmphasis},
                                     {" ", MarkdownStyle::Text},
                                     {"d", MarkdownStyle::Emphasis},
                                     {" ", MarkdownStyle::Text},
                                     {"e", MarkdownStyle::Strong},
                                     {" ", MarkdownStyle::Text},
                                     {"x ", MarkdownStyle::Strong},
                                     {"y", MarkdownStyle::StrongEmphasis},
                                     {" z", MarkdownStyle::Strong}},
         "single, double and triple delimiters, and emphasis nested in strong");
  Expect(Render("2 * 3 * 4").text == "2 * 3 * 4", "spaced asterisks are not emphasis");
  Expect(Render("**`code` inside**").runs[0].style == MarkdownStyle::Code,
         "a code span inside strong stays code");
}

void TestLinksRenderAsText() {
  const MarkdownText out =
      Render("See [the *docs*](https://example.com/a_(b)) or <https://x.io/p_q>, "
             "![logo](i.png) and [ref][1].");
  Expect(out.LineText(out.lines[0]) == "See the docs or https://x.io/p_q, logo and ref.",
         "links, autolinks and images show only their text");
  Expect(std::any_of(out.runs.begin(), out.runs.end(),
                     [&](const MarkdownRun& run) {
                       return out.RunText(run) == "docs" && run.style == MarkdownStyle::Emphasis;
                     }),
         "link text keeps its inline styling");
  Expect(Render("[not a link] (x)").text == "[not a link] (x)", "brackets alone stay literal");
}

void TestEntitiesUnescape() {
  Expect(Render("a &lt;b&gt; &amp; &quot;&#x41;&#66;&nbsp;c&apos;").text ==
             "a <b> & \"AB c'",
         "named and numeric entities decode");
  Expect(Render("&#x1F600;").text == "\xF0\x9F\x98\x80", "a numeric entity decodes to UTF-8");
  Expect(Render("AT&T &bogus; &#xZZ;").text == "AT&T &bogus; &#xZZ;",
         "an unknown or malformed entity stays literal");
}

void TestFencesAreHighlightedWithTheEditorTokenizer() {
  for (const std::string_view language : {"cpp", "c++", "CPP"}) {
    const MarkdownText out =
        Render(std::string("```") + std::string(language) + "\nint value = 42; // note\n```");
    Expect(out.lines.size() == 1 && out.lines[0].kind == MarkdownLineKind::Code,
           "a fence becomes one code line per content line, fences dropped");
    Expect(out.LineText(out.lines[0]) == "int value = 42; // note", "code text is verbatim");
    const auto token_of = [&](std::string_view text) {
      for (const MarkdownRun& run : out.runs) {
        if (out.RunText(run) == text) {
          return run.token;
        }
      }
      return SyntaxTokenKind::Plain;
    };
    Expect(token_of("int") != SyntaxTokenKind::Plain, "the fence language highlights a keyword");
    Expect(token_of("// note") == SyntaxTokenKind::Comment, "and a comment");
    Expect(std::all_of(out.runs.begin(), out.runs.end(),
                       [](const MarkdownRun& run) { return run.style == MarkdownStyle::CodeBlock; }),
           "every run in a fence is code-block styled");
  }

  const MarkdownText plain = Render("```zzz-unknown\nint x;\n```\n```\n*not emphasis*\n```");
  Expect(LineTexts(plain) == std::vector<std::string>{"int x;", "*not emphasis*"},
         "fence content is never parsed as markdown");
  Expect(std::all_of(plain.runs.begin(), plain.runs.end(),
                     [](const MarkdownRun& run) { return run.token == SyntaxTokenKind::Plain; }),
         "an unknown or missing language renders plain code");

  const MarkdownText multi = Render("```python\ns = \"\"\"a\nb\"\"\"\nx = 1\n```");
  Expect(multi.lines.size() == 3, "three code lines");
  Expect(multi.runs[multi.lines[1].first_run].token == SyntaxTokenKind::String,
         "the tokenizer state carries across the lines of one fence");
}

void TestNestedFences() {
  const MarkdownText out = Render(
      "Example:\n"
      "````markdown\n"
      "```cpp\n"
      "int x;\n"
      "```\n"
      "````\n"
      "~~~\n"
      "```\n"
      "~~~\n"
      "after");
  Expect(LineTexts(out) ==
             std::vector<std::string>{"Example:", "```cpp", "int x;", "```", "```", "after"},
         "a shorter or different fence inside a fence is content");
  Expect(out.lines[1].kind == MarkdownLineKind::Code && out.lines[5].kind == MarkdownLineKind::Prose,
         "the outer fence closes only on its own marker and length");

  const MarkdownText unclosed = Render("```cpp\nint x;\n\nint y;");
  Expect(LineTexts(unclosed) == std::vector<std::string>{"int x;", "", "int y;"},
         "an unclosed fence runs to the end, blank lines included");
  Expect(unclosed.lines[1].kind == MarkdownLineKind::Code, "a blank line in a fence is code");
}

void TestBlocks() {
  const MarkdownText out = Render(
      "line one\n"
      "line two\r\n"
      "\n"
      "\n"
      "### Title ###\n"
      "- a\n"
      "  continued\n"
      "2. b\n"
      "---\n"
      "Setext\n"
      "======\n"
      "hard  \n"
      "break\\\n"
      "here\n");
  Expect(LineTexts(out) == std::vector<std::string>{"line one line two", "<break>", "Title",
                                                   "- a continued", "2. b", "<break>", "Setext",
                                                   "hard", "break", "here"},
         "paragraphs join, blank lines and rules break once, headings and items start lines");
  Expect(out.runs[out.lines[2].first_run].style == MarkdownStyle::Strong, "an ATX heading is strong");
  Expect(out.runs[out.lines[6].first_run].style == MarkdownStyle::Strong, "a setext heading is strong");
  Expect(out.lines[2].kind == MarkdownLineKind::Heading && out.lines[6].kind == MarkdownLineKind::Heading,
         "and both are heading lines, so a popup can drop a title row");
  Expect(out.lines[0].kind == MarkdownLineKind::Prose && out.lines[3].kind == MarkdownLineKind::Prose,
         "while paragraphs and items stay prose");
  Expect(Render("\n\n").lines.empty() && Render("").lines.empty(), "nothing renders nothing");
  Expect(Render("a\n\n").lines.size() == 1, "no trailing break");
}

std::string SixtyFourKiBDocument() {
  const std::string_view section =
      "### function `printf`\n"
      "\n"
      "---\n"
      "→ `int`\n"
      "Parameters:\n"
      "- `const char *restrict __format`\n"
      "- `...`\n"
      "\n"
      "Writes *formatted* output to **stdout**; see [man 3 printf](https://man7.org/x_(y)).\n"
      "Returns \\_\\_THROW &amp; sets `errno` &lt;on error&gt;.\n"
      "````markdown\n"
      "```cpp\n"
      "int printf(const char *__restrict __format, ...);\n"
      "```\n"
      "````\n"
      "```cpp\n"
      "// In stdio.h\n"
      "extern int printf(const char *__restrict __format, ...) __attribute__((format(printf, 1, 2)));\n"
      "```\n"
      "\n";
  std::string document;
  while (document.size() < 64 * 1024) {
    document.append(section);
  }
  return document;
}

void CompileTheFenceLanguagesOnce() {
  MarkdownRenderer renderer;
  MarkdownText out;
  renderer.Render("```markdown\nx\n```\n```cpp\nint x;\n```", out);
}

void TestSixtyFourKiBDocumentRendersOnceWithBoundedAllocations() {
  const std::string document = SixtyFourKiBDocument();
  CompileTheFenceLanguagesOnce();
  MarkdownRenderer renderer;
  MarkdownText out;
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot first_before = perf::Allocations::Snapshot();
#endif
  renderer.Render(document, out);
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationDelta first = perf::Allocations::DeltaSince(first_before);
  Expect(first.allocations <= 64,
         "rendering 64 KiB allocates a bounded number of buffers, not per line or run; got " +
             std::to_string(first.allocations) + " allocations for " + std::to_string(out.lines.size()) + " lines, " + std::to_string(out.runs.size()) + " runs");
#endif
  Expect(out.text.size() <= document.size(), "rendered text is never longer than its source");
  Expect(out.text.find("\\_") == std::string::npos && out.text.find("&amp;") == std::string::npos,
         "nothing raw survives in 64 KiB");
  const std::size_t code_lines = static_cast<std::size_t>(std::count_if(
      out.lines.begin(), out.lines.end(),
      [](const MarkdownLine& line) { return line.kind == MarkdownLineKind::Code; }));
  Expect(code_lines > 0 && code_lines < out.lines.size(), "prose and code both present");

  const std::string first_text = out.text;
  const std::vector<MarkdownRun> first_runs = out.runs;
  const std::vector<MarkdownLine> first_lines = out.lines;
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot again_before = perf::Allocations::Snapshot();
#endif
  renderer.Render(document, out);
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationDelta again = perf::Allocations::DeltaSince(again_before);
  Expect(again.allocations == 0,
         "a second response into the same buffers allocates nothing; got " +
             std::to_string(again.allocations));
#endif
  Expect(out.text == first_text && out.runs == first_runs && out.lines == first_lines,
         "rendering is deterministic");
}

void TestPathologicalInputStaysLinearAndLiteral() {
  const std::size_t size = 64 * 1024;
  MarkdownRenderer renderer;
  MarkdownText out;
  for (const std::string_view unit : {"[", "*a ", "` ", "_x ", "![", "(", "&#", "``` x `` "}) {
    std::string document;
    while (document.size() < size) {
      document.append(unit);
    }
#if MICROIDE_PERF_HARNESS_BUILD
    const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
#endif
    renderer.Render(document, out);
#if MICROIDE_PERF_HARNESS_BUILD
    const perf::AllocationDelta delta = perf::Allocations::DeltaSince(before);
    Expect(delta.allocations <= 64, "pathological input allocates a bounded number of buffers");
#endif
    Expect(out.lines.size() <= 1 || unit.starts_with("```"),
           "a run of unmatched delimiters renders as one prose line");
    Expect(out.text.size() <= document.size(), "and never grows");
  }
  std::string nested;
  for (int i = 0; i < 4096; ++i) {
    nested.append("[*");
  }
  nested.append("x");
  for (int i = 0; i < 4096; ++i) {
    nested.append("*](u)");
  }
  renderer.Render(nested, out);
  Expect(out.text.find('x') != std::string::npos, "deep nesting stops recursing and keeps the text");
}

}

void RegisterMarkdownRunsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MarkdownRuns/EscapedUnderscoresRenderPlainly", TestEscapedUnderscoresRenderPlainly);
  AddTest(tests, "MarkdownRuns/CodeSpans", TestCodeSpans);
  AddTest(tests, "MarkdownRuns/Emphasis", TestEmphasis);
  AddTest(tests, "MarkdownRuns/LinksRenderAsText", TestLinksRenderAsText);
  AddTest(tests, "MarkdownRuns/EntitiesUnescape", TestEntitiesUnescape);
  AddTest(tests, "MarkdownRuns/FencesAreHighlightedWithTheEditorTokenizer",
          TestFencesAreHighlightedWithTheEditorTokenizer);
  AddTest(tests, "MarkdownRuns/NestedFences", TestNestedFences);
  AddTest(tests, "MarkdownRuns/Blocks", TestBlocks);
  AddTest(tests, "MarkdownRuns/SixtyFourKiBDocumentRendersOnceWithBoundedAllocations",
          TestSixtyFourKiBDocumentRendersOnceWithBoundedAllocations);
  AddTest(tests, "MarkdownRuns/PathologicalInputStaysLinearAndLiteral",
          TestPathologicalInputStaysLinearAndLiteral);
}

}
