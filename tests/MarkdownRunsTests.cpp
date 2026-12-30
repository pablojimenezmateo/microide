#include "TestSupport.h"

#include "workspace/markdown/MarkdownRuns.h"

#if MICROIDE_PERF_HARNESS_BUILD
#include "perf/AllocationCounter.h"
#endif

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using microide::editor::SyntaxTokenKind;
using microide::workspace::MarkdownInlineRenderer;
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

MarkdownText RenderLinked(std::string_view markdown) {
  MarkdownInlineRenderer renderer;
  MarkdownText out;
  out.lines.push_back(MarkdownLine{});
  renderer.Render(markdown, MarkdownStyle::Text, out, MarkdownInlineRenderer::Options{.track_links = true});
  out.lines.back().run_count = static_cast<std::uint32_t>(out.runs.size());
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

void TestEmphasisThatEndsInsideAnotherEndsBoth() {
  const auto styled = [](std::string_view markdown) {
    const MarkdownText out = Render(markdown);
    return StyledRuns(out, out.lines[0]);
  };
  Expect(styled("**Note *x*** and **bold**") ==
             std::vector<StyledText>{{"Note ", MarkdownStyle::Strong},
                                     {"x", MarkdownStyle::StrongEmphasis},
                                     {" and ", MarkdownStyle::Text},
                                     {"bold", MarkdownStyle::Strong}},
         "one run of asterisks closes the emphasis and the strong around it");
  Expect(styled("***bold** it*") == std::vector<StyledText>{{"bold", MarkdownStyle::StrongEmphasis},
                                                            {" it", MarkdownStyle::Emphasis}},
         "one run opens both, and they close apart");
  Expect(styled("**a") == std::vector<StyledText>{{"**a", MarkdownStyle::Text}},
         "what closes nothing stays as written");
  Expect(styled("**a*") == std::vector<StyledText>{{"*", MarkdownStyle::Text}, {"a", MarkdownStyle::Emphasis}},
         "and so does the part of a run that closes nothing");
  Expect(styled("*a [b*](c) d*") == std::vector<StyledText>{{"a b* d", MarkdownStyle::Emphasis}},
         "a delimiter inside a link closes nothing outside it");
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

void TestStrikethrough() {
  const MarkdownText out = Render("**bold** and ~~gone~~ and \\*literal\\* and ~one~");
  Expect(out.LineText(out.lines[0]) == "bold and gone and *literal* and one", "delimiters are dropped, escapes kept");
  const auto struck = [&](std::string_view text) {
    return std::any_of(out.runs.begin(), out.runs.end(),
                       [&](const MarkdownRun& run) { return out.RunText(run) == text && run.strike; });
  };
  Expect(struck("gone") && struck("one"), "double and single tildes strike through");
  Expect(!struck("bold") && out.runs[0].style == MarkdownStyle::Strong, "strong is not struck");
  Expect(Render("see https://x.io/a").links.empty(), "a hover tracks no links");
  Expect(Render("a ~~ b ~~ c").text == "a ~~ b ~~ c", "spaced tildes stay literal");
  Expect(Render("a ~~~b~~~ c").text == "a ~~~b~~~ c", "three tildes inline stay literal");
}

void TestBareUrlsAreLinks() {
  const MarkdownText out = RenderLinked("see https://example.com/a_b_c, then (http://x.io/y_(z)) and https://q.io.");
  Expect(out.LineText(out.lines[0]) == "see https://example.com/a_b_c, then (http://x.io/y_(z)) and https://q.io.",
         "bare URLs keep their text, underscores included");
  Expect(out.links.size() == 3, "three bare URLs, three links");
  Expect(out.Destination(1) == "https://example.com/a_b_c" && out.Destination(2) == "http://x.io/y_(z)" &&
             out.Destination(3) == "https://q.io",
         "trailing punctuation and an unmatched parenthesis are not part of the URL");
  Expect(RenderLinked("xhttps://no.link").links.empty() && RenderLinked("https://").links.empty(),
         "a URL must start a word and have something after the scheme");
}

void TestLinkRunsCarryTheirDestination() {
  const MarkdownText out =
      RenderLinked("See [the *docs*](https://example.com/a_(b) \"Title\") or <https://x.io/p_q>, ![logo](i.png), "
             "[angle](<a b.md>) and [ref][1].");
  Expect(out.links.size() == 4, "inline links, autolinks and images each carry a destination");
  Expect(out.Destination(1) == "https://example.com/a_(b)" && !out.links[0].image, "the title is not the destination");
  Expect(out.Destination(2) == "https://x.io/p_q", "an autolink's destination is its text");
  const MarkdownText mail = RenderLinked("Write to <me@example.com>");
  Expect(mail.links.size() == 1 && mail.Destination(1) == "mailto:me@example.com",
         "a mail address in angle brackets is a mail link, not a file's name");
  Expect(out.Destination(3) == "i.png" && out.links[2].image, "an image is a link marked as an image");
  Expect(out.Destination(4) == "a b.md", "an angle-bracket destination may hold spaces");
  for (const MarkdownRun& run : out.runs) {
    const std::string_view text = out.RunText(run);
    if (text == "the " || text == "docs") {
      Expect(run.link == 1, "every run of a link's text carries the link");
    }
    if (text == "ref") {
      Expect(run.link == 0, "an unresolved reference link has no destination");
    }
  }
}

void TestEntitiesCanStayAsWritten() {
  MarkdownInlineRenderer renderer;
  MarkdownText out;
  out.lines.push_back(MarkdownLine{});
  renderer.Render("AT&amp;T &copy;", MarkdownStyle::Text, out, MarkdownInlineRenderer::Options{.decode_entities = false});
  Expect(out.text == "AT&amp;T &copy;", "the reading view shows entities as written");
}

const std::vector<std::string_view> kHoverGoldenInputs = {
    "extern int \\_\\_THROW;",
    "__THROW and foo_bar_baz",
    "a \\* b \\` c \\\\ d \\q",
    "Use `std::vector<int>` here, or ``a`b`` and `` `x` ``.",
    "a `\\_x` b",
    "an `unclosed span",
    "*a* **b** ***c*** _d_ __e__ **x *y* z**",
    "2 * 3 * 4",
    "**`code` inside**",
    "See [the *docs*](https://example.com/a_(b)) or <https://x.io/p_q>, ![logo](i.png) and [ref][1].",
    "[not a link] (x)",
    "a &lt;b&gt; &amp; &quot;&#x41;&#66;&nbsp;c&apos;",
    "&#x1F600;",
    "AT&T &bogus; &#xZZ;",
    "```cpp\nint value = 42; // note\n```",
    "```zzz-unknown\nint x;\n```\n```\n*not emphasis*\n```",
    "```python\ns = \"\"\"a\nb\"\"\"\nx = 1\n```",
    "Example:\n````markdown\n```cpp\nint x;\n```\n````\n~~~\n```\n~~~\nafter",
    "```cpp\nint x;\n\nint y;",
    "line one\nline two\r\n\n\n### Title ###\n- a\n  continued\n2. b\n---\nSetext\n======\nhard  \nbreak\\\nhere\n",
    "### function `printf`\n\n---\n→ `int`\nParameters:\n- `const char *restrict __format`\n- `...`\n\n"
    "Writes *formatted* output to **stdout**; see [man 3 printf](https://man7.org/x_(y)).\n"
    "Returns \\_\\_THROW &amp; sets `errno` &lt;on error&gt;.\n",
};

std::string DumpHoverGolden() {
  std::string dump;
  MarkdownRenderer renderer;
  MarkdownText out;
  for (const std::string_view input : kHoverGoldenInputs) {
    renderer.Render(input, out);
    dump += "== input\n";
    for (const MarkdownLine& line : out.lines) {
      dump += "line " + std::to_string(static_cast<int>(line.kind)) + "\n";
      for (std::uint32_t i = line.first_run; i < line.first_run + line.run_count; ++i) {
        const MarkdownRun& run = out.runs[i];
        dump += "  run " + std::to_string(static_cast<int>(run.style)) + " " +
                std::to_string(static_cast<int>(run.token)) + " [" + std::string(out.RunText(run)) + "]\n";
      }
    }
  }
  return dump;
}

void TestHoverOutputIsUnchanged() {
  std::ifstream file(FixturePath("markdown/hover-runs.golden"), std::ios::binary);
  const std::string golden{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  if (const char* out = std::getenv("MICROIDE_HOVER_DUMP")) {
    std::ofstream(out) << DumpHoverGolden();
  }
  Expect(!golden.empty() && DumpHoverGolden() == golden,
         "hover rendering of the language-server fixtures is byte-identical to before the reading view");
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
  AddTest(tests, "MarkdownRuns/EmphasisThatEndsInsideAnotherEndsBoth", TestEmphasisThatEndsInsideAnotherEndsBoth);
  AddTest(tests, "MarkdownRuns/LinksRenderAsText", TestLinksRenderAsText);
  AddTest(tests, "MarkdownRuns/EntitiesUnescape", TestEntitiesUnescape);
  AddTest(tests, "MarkdownRuns/FencesAreHighlightedWithTheEditorTokenizer",
          TestFencesAreHighlightedWithTheEditorTokenizer);
  AddTest(tests, "MarkdownRuns/NestedFences", TestNestedFences);
  AddTest(tests, "MarkdownRuns/Blocks", TestBlocks);
  AddTest(tests, "MarkdownRuns/HoverOutputIsUnchanged", TestHoverOutputIsUnchanged);
  AddTest(tests, "MarkdownRuns/Strikethrough", TestStrikethrough);
  AddTest(tests, "MarkdownRuns/BareUrlsAreLinks", TestBareUrlsAreLinks);
  AddTest(tests, "MarkdownRuns/LinkRunsCarryTheirDestination", TestLinkRunsCarryTheirDestination);
  AddTest(tests, "MarkdownRuns/EntitiesCanStayAsWritten", TestEntitiesCanStayAsWritten);
  AddTest(tests, "MarkdownRuns/SixtyFourKiBDocumentRendersOnceWithBoundedAllocations",
          TestSixtyFourKiBDocumentRendersOnceWithBoundedAllocations);
  AddTest(tests, "MarkdownRuns/PathologicalInputStaysLinearAndLiteral",
          TestPathologicalInputStaysLinearAndLiteral);
}

}
