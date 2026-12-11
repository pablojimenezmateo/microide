#include "TestSupport.h"

#include "workspace/lsp/HoverPresentation.h"

#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::HoverPresentation;
using microide::workspace::MarkdownLineKind;
using microide::workspace::MarkdownRenderer;
using microide::workspace::PresentHover;

std::vector<std::string> Texts(const HoverPresentation& hover, const std::vector<std::uint32_t>& indices) {
  std::vector<std::string> texts;
  for (const std::uint32_t index : indices) {
    const auto& line = hover.markdown.lines[index];
    texts.push_back(line.kind == MarkdownLineKind::Break ? "<break>" : hover.markdown.LineText(line));
  }
  return texts;
}

void TestATypeHoverLeadsWithItsDeclaration() {
  MarkdownRenderer renderer;
  HoverPresentation hover;
  PresentHover(renderer,
               "### struct `Task`  \nprovided by `\"scheduler.hpp\"`  \n\n---\nA unit of work the scheduler runs "
               "once.\n\n---\n```cpp\nstruct Task {}\n```", "F12", hover);
  Expect(Texts(hover, hover.header_lines) == std::vector<std::string>{"struct Task {}"},
         "the declaration is the header line");
  Expect(hover.markdown.lines[hover.header_lines[0]].kind == MarkdownLineKind::Code, "and it is highlighted code");
  Expect(Texts(hover, hover.body_lines) == std::vector<std::string>{"A unit of work the scheduler runs once."},
         "the doc follows, with no title row and no break around it");
  Expect(hover.source == "scheduler.hpp", "the provider is the footer's source, without its quotes");
  Expect(hover.footer == "scheduler.hpp \xc2\xb7 F12 definition", "the footer is composed once, with the key");
}

void TestAFunctionHoverKeepsItsParametersAsProse() {
  MarkdownRenderer renderer;
  HoverPresentation hover;
  PresentHover(renderer,
               "### function `printf`  \nprovided by `<cstdio>`  \n\n---\n\xe2\x86\x92 `int`  \nParameters:  \n- "
               "`const char *__restrict __format`\n\n---\n```cpp\nextern int printf(const char *__restrict __format, "
               "...)\n```", "F12", hover);
  Expect(Texts(hover, hover.header_lines) ==
             std::vector<std::string>{"extern int printf(const char *__restrict __format, ...)"},
         "the signature is the header");
  Expect(Texts(hover, hover.body_lines) ==
             std::vector<std::string>{"\xe2\x86\x92 int", "Parameters:", "- const char *__restrict __format"},
         "the return type and parameters are the prose");
  Expect(hover.source == "cstdio", "a system header's angle brackets go too");
}

void TestAHoverWithoutCodeLeadsWithItsHeading() {
  MarkdownRenderer renderer;
  HoverPresentation hover;
  PresentHover(renderer, "## variable `count`\n\nHow many \\_\\_items there are.\n\n\n", "F12", hover);
  Expect(Texts(hover, hover.header_lines) == std::vector<std::string>{"variable count"}, "the heading is the header");
  Expect(Texts(hover, hover.body_lines) == std::vector<std::string>{"How many __items there are."},
         "escapes are rendered, and no trailing break is kept");
  Expect(hover.source.empty(), "no provider, no source");
  Expect(hover.PlainText() == "variable count\nHow many __items there are.", "its plain text joins the lines");
}

void TestPlainProseIsAllBody() {
  MarkdownRenderer renderer;
  HoverPresentation hover;
  PresentHover(renderer, "just text", "F12", hover);
  Expect(hover.header_lines.empty() && Texts(hover, hover.body_lines) == std::vector<std::string>{"just text"},
         "a hover of plain prose has no header");
  PresentHover(renderer, "", "F12", hover);
  Expect(hover.empty() && hover.footer.empty(), "an empty hover presents nothing, not even a footer");
}


std::string Rendered(std::string_view markdown) {
  MarkdownRenderer renderer;
  microide::workspace::MarkdownText out;
  renderer.Render(markdown, out);
  std::string text;
  for (const auto& line : out.lines) {
    if (!text.empty()) {
      text += '\n';
    }
    if (line.kind != MarkdownLineKind::Break) {
      text += out.LineText(line);
    }
  }
  return text;
}

void TestServerMarkdownRendersAsTheOldFlattenerPromised() {
  Expect(Rendered("```python\ndef f(*args, **kwargs): __init__\n```\nCalls **it**.") ==
             "def f(*args, **kwargs): __init__\nCalls it.",
         "a fenced block keeps its text verbatim");
  Expect(Rendered("`` int Util.Twice(int value) ``") == "int Util.Twice(int value)",
         "a padded code span loses one space each side");
  Expect(Rendered("`a__b__c` and `` `x` `` and **bold**") == "a__b__c and `x` and bold",
         "a code span's content is literal, backticks inside a longer run included");
  Expect(Rendered("a lone ` stays") == "a lone ` stays", "an unmatched backtick is literal text");
  Expect(Rendered("\n```typescript\nimport twice\n```\n") == "import twice", "tsserver's leading blank line goes");
  Expect(Rendered("**bold** and __strong__, a\\_b, `code`") == "bold and strong, a_b, code",
         "emphasis, escapes and inline code become text");
  Expect(Rendered("#hashtag stays\n####### seven") == "#hashtag stays ####### seven",
         "only a real heading (1-6 '#' and a space) loses its marker");
}

void TestEscapedPlainTextRendersAsWritten() {
  const std::string plain = "### foo `x` *y* _z_ <a> &amp; 1. - [l](u)\n  second line\\";
  Expect(Rendered(microide::workspace::EscapeMarkdown(plain)) ==
             "### foo `x` *y* _z_ <a> &amp; 1. - [l](u)\nsecond line\\",
         "plaintext escaped for the renderer comes back as written, line by line: [" +
             Rendered(microide::workspace::EscapeMarkdown(plain)) + "]");
}

}

void RegisterHoverPresentationTests(std::vector<TestCase>& tests) {
  AddTest(tests, "HoverPresentation/ATypeHoverLeadsWithItsDeclaration", TestATypeHoverLeadsWithItsDeclaration);
  AddTest(tests, "HoverPresentation/AFunctionHoverKeepsItsParametersAsProse",
          TestAFunctionHoverKeepsItsParametersAsProse);
  AddTest(tests, "HoverPresentation/AHoverWithoutCodeLeadsWithItsHeading", TestAHoverWithoutCodeLeadsWithItsHeading);
  AddTest(tests, "HoverPresentation/PlainProseIsAllBody", TestPlainProseIsAllBody);
  AddTest(tests, "HoverPresentation/ServerMarkdownRendersAsTheOldFlattenerPromised",
          TestServerMarkdownRendersAsTheOldFlattenerPromised);
  AddTest(tests, "HoverPresentation/EscapedPlainTextRendersAsWritten", TestEscapedPlainTextRendersAsWritten);
}

}
