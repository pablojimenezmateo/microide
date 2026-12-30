#include "TestSupport.h"

#include "workspace/markdown/MarkdownBlocks.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::MarkdownAlign;
using microide::workspace::MarkdownBlock;
using microide::workspace::MarkdownBlockKind;
using microide::workspace::MarkdownBlockParser;
using microide::workspace::MarkdownDocument;
using microide::workspace::MarkdownListMarker;
using microide::workspace::MarkdownRun;
using microide::workspace::MarkdownStyle;

MarkdownDocument Parse(std::string_view source) {
  MarkdownBlockParser parser;
  MarkdownDocument out;
  parser.Parse(source, out);
  return out;
}

std::vector<std::string> Texts(const MarkdownDocument& doc) {
  std::vector<std::string> texts;
  for (const MarkdownBlock& block : doc.blocks) {
    texts.push_back(doc.BlockText(block));
  }
  return texts;
}

std::vector<MarkdownBlockKind> Kinds(const MarkdownDocument& doc) {
  std::vector<MarkdownBlockKind> kinds;
  for (const MarkdownBlock& block : doc.blocks) {
    kinds.push_back(block.kind);
  }
  return kinds;
}

void TestHeadings() {
  const MarkdownDocument doc = Parse("# One #\n## Two\n###### Six\n####### seven\n\nSetext\n===\nSecond\n---\n");
  Expect(Kinds(doc) == std::vector<MarkdownBlockKind>{MarkdownBlockKind::Heading, MarkdownBlockKind::Heading,
                                                      MarkdownBlockKind::Heading, MarkdownBlockKind::Paragraph,
                                                      MarkdownBlockKind::Heading, MarkdownBlockKind::Heading},
         "ATX levels 1 to 6, seven hashes is a paragraph, setext");
  Expect(Texts(doc) == std::vector<std::string>{"One", "Two", "Six", "####### seven", "Setext", "Second"},
         "closing hashes are dropped; an underline after a paragraph makes it a heading");
  Expect(doc.blocks[0].heading_level == 1 && doc.blocks[1].heading_level == 2 && doc.blocks[2].heading_level == 6 &&
             doc.blocks[4].heading_level == 1 && doc.blocks[5].heading_level == 2,
         "levels are kept");
  const MarkdownDocument setext = Parse("Title\n=====\n");
  Expect(setext.blocks.size() == 1 && setext.blocks[0].heading_level == 1 && setext.blocks[0].source_first == 0 &&
             setext.blocks[0].source_last == 1,
         "a setext heading spans its text and underline lines");
}

void TestParagraphBreaks() {
  const MarkdownDocument doc = Parse("one\ntwo\nthree\n\nhard  \nbreak\\\nend\n");
  Expect(Texts(doc) == std::vector<std::string>{"one two three", "hard\nbreak\nend"},
         "a single line break is a space; a hard break starts a new line in the same block");
  Expect(doc.blocks[1].line_count == 3 && doc.blocks[1].source_first == 4 && doc.blocks[1].source_last == 6,
         "the second paragraph holds three lines and its source range");
}

void TestHardWrappedParagraphIsOneBlock() {
  const std::string line(79, 'w');
  const MarkdownDocument doc = Parse(line + "\n" + line + "\n" + line + "\n");
  Expect(doc.blocks.size() == 1 && doc.blocks[0].line_count == 1,
         "three source lines of a paragraph are one block of one line, wrapped by layout");
  Expect(doc.BlockText(doc.blocks[0]) == line + " " + line + " " + line, "joined with spaces");
}

void TestNestedList() {
  const MarkdownDocument doc = Parse("- parent\n  1. one\n  2. two\n- sibling\n");
  Expect(Texts(doc) == std::vector<std::string>{"parent", "one", "two", "sibling"}, "four items");
  Expect(doc.blocks[0].marker == MarkdownListMarker::Bullet && doc.blocks[0].list_depth == 1,
         "the parent is a bullet at depth 1");
  Expect(doc.blocks[1].marker == MarkdownListMarker::Ordered && doc.blocks[1].list_depth == 2 &&
             doc.blocks[1].ordinal == 1 && doc.blocks[2].ordinal == 2 && doc.blocks[2].list_depth == 2,
         "the numbered items are indented beneath it and numbered 1 and 2");
  Expect(doc.blocks[3].marker == MarkdownListMarker::Bullet && doc.blocks[3].list_depth == 1, "back out to depth 1");

  const MarkdownDocument numbered = Parse("3. three\n7. four\n\npara\n\n5. five\n");
  Expect(numbered.blocks[0].ordinal == 3 && numbered.blocks[1].ordinal == 4 && numbered.blocks[3].ordinal == 5,
         "a list counts from its first number; a paragraph starts a new list");
  const MarkdownDocument continued = Parse("- a\n\n  more of a\n- b\n");
  Expect(Texts(continued) == std::vector<std::string>{"a", "more of a", "b"} &&
             continued.blocks[1].marker == MarkdownListMarker::None && continued.blocks[1].list_depth == 1,
         "an indented paragraph after a blank line continues the item without a new marker");
  const MarkdownDocument empty_item = Parse("-\n- b\n");
  Expect(empty_item.blocks.size() == 2 && empty_item.blocks[0].marker == MarkdownListMarker::Bullet,
         "an empty item still shows its marker");
  const MarkdownDocument trailing_empty = Parse("text\n\n- \n-\n1)");
  Expect(trailing_empty.blocks.size() == 4 && trailing_empty.blocks[1].source_first == 2 &&
             trailing_empty.blocks[2].source_first == 3 && trailing_empty.blocks[3].source_first == 4 &&
             trailing_empty.blocks[3].source_last == 4 && trailing_empty.blocks[3].ordinal == 1,
         "an empty item's block names the item's own line, the last one included");
  Expect(Texts(Parse("text\n1.\n2. two\n")) == std::vector<std::string>{"text 1. 2. two"},
         "an empty item, or one not numbered 1, cannot interrupt a paragraph");
}

void TestAnItemJustStartedLeavesTheOneAboveIt() {
  const MarkdownDocument started = Parse("- a\n- \n- c\n");
  Expect(Texts(started) == std::vector<std::string>{"a", "", "c"} &&
             Kinds(started) == std::vector<MarkdownBlockKind>(3, MarkdownBlockKind::Paragraph),
         "a new empty bullet is an item of its own, not the underline of the item above it");
  const MarkdownDocument numbered = Parse("1. a\n2. ");
  Expect(Texts(numbered) == std::vector<std::string>{"a", ""} && numbered.blocks[1].ordinal == 2,
         "a new empty numbered item is an item of its own");
  const MarkdownDocument lazy = Parse("> q\n===\n");
  Expect(Texts(lazy) == std::vector<std::string>{"q ==="} && lazy.blocks[0].kind == MarkdownBlockKind::Paragraph,
         "a line outside the quote continues its paragraph and underlines nothing");
  Expect(Parse("> a | b\n--- | ---\n").blocks[0].kind == MarkdownBlockKind::Paragraph,
         "nor does it open a table in the quote");
}

void TestTaskList() {
  const MarkdownDocument doc = Parse("- [x] ship\n- [ ] announce\n- [y] not a task\n1. [X] numbered\n");
  Expect(Texts(doc) == std::vector<std::string>{"ship", "announce", "[y] not a task", "numbered"},
         "the bracket characters of a task are not shown");
  Expect(doc.blocks[0].marker == MarkdownListMarker::TaskDone && doc.blocks[1].marker == MarkdownListMarker::TaskOpen &&
             doc.blocks[2].marker == MarkdownListMarker::Bullet && doc.blocks[3].marker == MarkdownListMarker::TaskDone,
         "checked, unchecked, not a task, and a task in a numbered list");
}

void TestBlockQuotes() {
  const MarkdownDocument doc = Parse("> a\n> b\nlazy\n> > nested\n\n> - item\n");
  Expect(Texts(doc) == std::vector<std::string>{"a b lazy", "nested", "item"},
         "quote lines join, a lazy line continues the paragraph");
  Expect(doc.blocks[0].quote_depth == 1 && doc.blocks[1].quote_depth == 2 && doc.blocks[2].quote_depth == 1 &&
             doc.blocks[2].list_depth == 1,
         "nesting depth is kept, lists nest in quotes");
}

void TestRulesAndCode() {
  const MarkdownDocument doc = Parse(
      "***\n- - -\n```cpp\nint main() {}\n\n```\n    indented one\n\n    indented three\ntext\n````\nopen fence\n");
  Expect(Kinds(doc) == std::vector<MarkdownBlockKind>{MarkdownBlockKind::Rule, MarkdownBlockKind::Rule,
                                                      MarkdownBlockKind::Code, MarkdownBlockKind::Code,
                                                      MarkdownBlockKind::Paragraph, MarkdownBlockKind::Code},
         "rules, a fence, indented code, a paragraph, and an unclosed fence");
  Expect(Texts(doc)[2] == "int main() {}\n" && Texts(doc)[3] == "indented one\n\nindented three",
         "code keeps blank lines inside it");
  Expect(doc.blocks[2].source_first == 2 && doc.blocks[2].source_last == 5, "a fence spans its fence lines");
  const auto keyword = std::any_of(doc.text.runs.begin(), doc.text.runs.end(), [&](const MarkdownRun& run) {
    return doc.text.RunText(run) == "int" && run.token != editor::SyntaxTokenKind::Plain;
  });
  Expect(keyword, "a cpp fence keeps the editor's token colours");
  Expect(doc.blocks[5].line_count == 1, "an unclosed fence runs to the end");
}

void TestCodeKeepsItsTabs() {
  Expect(Texts(Parse("```make\nall:\n\tgcc x\n \t\tdeep\n```\n")) == std::vector<std::string>{"all:\n\tgcc x\n \t\tdeep"},
         "a fence keeps the tabs its lines begin with");
  Expect(Texts(Parse("- item\n\n  ```\n  \tin\n\tstraddles\n  ```\n"))[1] == "\tin\n  straddles",
         "only the columns of the item's own indent are taken off, a tab cut by it leaves the rest as spaces");
  Expect(Texts(Parse("\tone\n\t\ttwo\n")) == std::vector<std::string>{"one\n\ttwo"},
         "indented code loses one level and keeps the rest");
}

void TestTables() {
  const MarkdownDocument doc = Parse(
      "| Left | Right | Mid |\n| :-- | --: | :-: |\n| **a** | `b|c` | x \\| y |\n| short |\n| 1 | 2 | 3 | 4 |\n\nafter\n");
  Expect(doc.blocks.size() == 2 && doc.blocks[0].kind == MarkdownBlockKind::Table, "a table then a paragraph");
  const MarkdownBlock& table = doc.blocks[0];
  Expect(table.columns == 3 && table.line_count == 12, "three columns, header plus three rows");
  Expect(doc.alignments[table.first_align] == MarkdownAlign::Left &&
             doc.alignments[table.first_align + 1] == MarkdownAlign::Right &&
             doc.alignments[table.first_align + 2] == MarkdownAlign::Center,
         "the delimiter row sets each column's alignment");
  const auto cell = [&](std::uint32_t row, std::uint32_t column) {
    return doc.text.LineText(doc.text.lines[table.first_line + row * table.columns + column]);
  };
  Expect(cell(0, 0) == "Left" && cell(1, 0) == "a" && cell(1, 1) == "b|c" && cell(1, 2) == "x | y",
         "cells take inline formatting; a pipe in code or escaped stays in the cell");
  Expect(doc.text.runs[doc.text.lines[table.first_line + 3].first_run].style == MarkdownStyle::Strong,
         "a strong cell is strong");
  Expect(cell(2, 0) == "short" && cell(2, 1).empty() && cell(2, 2).empty(), "a short row is padded");
  Expect(cell(3, 2) == "3 | 4", "a long row keeps its extra cells in the last column");
  Expect(table.source_first == 0 && table.source_last == 4, "the table spans its source lines");
  Expect(Parse("a | b\n--- | x\n").blocks[0].kind == MarkdownBlockKind::Paragraph,
         "a bad delimiter row is not a table");
  Expect(Parse("a | b\n--- |\n").blocks[0].kind == MarkdownBlockKind::Paragraph,
         "the header and delimiter row must have the same number of cells");
  const MarkdownDocument piped = Parse("| `a \\| b` | c |\n| - | - |\n| `x \\| y` | z |\n");
  Expect(piped.text.LineText(piped.text.lines[0]) == "a | b" && piped.text.LineText(piped.text.lines[2]) == "x | y",
         "a pipe escaped for the table shows without its backslash inside code too");
}

void TestImages() {
  const MarkdownDocument doc = Parse("![alt text](attachments/shot.png)\n\n- ![listed](x.png)\n\ntext ![inline](y.png)\n");
  Expect(Kinds(doc) == std::vector<MarkdownBlockKind>{MarkdownBlockKind::Image, MarkdownBlockKind::Image,
                                                      MarkdownBlockKind::Paragraph},
         "an image alone in a paragraph or a list item is an image block");
  Expect(doc.text.Destination(doc.blocks[0].image) == "attachments/shot.png" && Texts(doc)[0] == "alt text",
         "the block carries the destination and the alternative text");
  Expect(doc.blocks[1].list_depth == 1 && doc.blocks[1].marker == MarkdownListMarker::Bullet,
         "the image inside a list item keeps the item's marker");
  Expect(Parse("![](empty.png)\n").blocks[0].kind == MarkdownBlockKind::Image, "an empty alternative text is fine");
}

void TestUndrawnConstructsStayAsWritten() {
  const MarkdownDocument doc =
      Parse("<details><summary>More</summary>text</details>\n\n&amp; &copy; $x^2$ [^1]\n\n[^1]: note\n");
  Expect(Texts(doc) == std::vector<std::string>{"<details><summary>More</summary>text</details>",
                                                "&amp; &copy; $x^2$ [^1]", "[^1]: note"},
         "raw HTML, entities, math and footnotes are shown as written");
  const MarkdownDocument front = Parse("---\ntitle: x\n---\nbody\n");
  Expect(Kinds(front) == std::vector<MarkdownBlockKind>{MarkdownBlockKind::FrontMatter, MarkdownBlockKind::Paragraph} &&
             Texts(front)[0] == "title: x" && front.blocks[0].source_last == 2 && front.blocks[1].source_first == 3,
         "leading front matter is a code block above the first paragraph");
  Expect(Kinds(Parse("---\nno close\n"))[0] == MarkdownBlockKind::Rule, "an unclosed front matter is a rule");
  Expect(Kinds(Parse("text\n\n---\na: b\n---\n"))[1] == MarkdownBlockKind::Rule,
         "front matter is only at the start");
}

bool IsKept(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }

std::string StripSyntax(std::string_view source) {
  std::string out;
  std::istringstream lines{std::string(source)};
  std::string line;
  while (std::getline(lines, line)) {
    std::string_view rest = line;
    while (!rest.empty() && (rest.front() == ' ' || rest.front() == '>')) {
      rest.remove_prefix(1);
    }
    if (rest.starts_with("```") || rest.starts_with("~~~")) {
      continue;
    }
    if (rest.starts_with("- [x] ") || rest.starts_with("- [ ] ")) {
      rest.remove_prefix(6);
    }
    std::size_t digits = 0;
    while (digits < rest.size() && std::isdigit(static_cast<unsigned char>(rest[digits])) != 0) {
      ++digits;
    }
    if (digits > 0 && digits < rest.size() && rest[digits] == '.') {
      rest.remove_prefix(digits + 1);
    }
    for (std::size_t i = 0; i < rest.size(); ++i) {
      if (rest[i] == ']' && i + 1 < rest.size() && rest[i + 1] == '(') {
        const std::size_t close = rest.find(')', i);
        const std::size_t nested = rest.find('(', i + 2);
        std::size_t end = close;
        if (nested != std::string_view::npos && nested < close) {
          end = rest.find(')', close + 1);
        }
        i = end;
        continue;
      }
      if (IsKept(rest[i])) {
        out.push_back(rest[i]);
      }
    }
  }
  return out;
}

void TestEveryConstructFixtureLosesNoCharacter() {
  std::ifstream file(FixturePath("markdown/every-construct.md"), std::ios::binary);
  const std::string source{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  Expect(!source.empty(), "the fixture is readable");
  const MarkdownDocument doc = Parse(source);
  std::string rendered;
  for (const MarkdownBlock& block : doc.blocks) {
    for (const char c : doc.BlockText(block)) {
      if (IsKept(c)) {
        rendered.push_back(c);
      }
    }
  }
  const std::string expected = StripSyntax(source);
  Expect(rendered == expected, "every letter and digit outside markers and destinations is rendered, in order:\n" +
                                   expected + "\n" + rendered);
  const auto has_kind = [&](MarkdownBlockKind kind) {
    return std::any_of(doc.blocks.begin(), doc.blocks.end(), [kind](const MarkdownBlock& b) { return b.kind == kind; });
  };
  for (const MarkdownBlockKind kind :
       {MarkdownBlockKind::FrontMatter, MarkdownBlockKind::Heading, MarkdownBlockKind::Paragraph,
        MarkdownBlockKind::Code, MarkdownBlockKind::Rule, MarkdownBlockKind::Table, MarkdownBlockKind::Image}) {
    Expect(has_kind(kind), "the fixture holds every block kind");
  }
  std::uint32_t last = 0;
  for (const MarkdownBlock& block : doc.blocks) {
    Expect(block.source_first >= last && block.source_last >= block.source_first,
           "source ranges are ordered and non-empty");
    last = block.source_first;
  }
}

void TestPathologicalBlocksStayLinear() {
  MarkdownBlockParser parser;
  MarkdownDocument out;
  for (const std::string_view unit : {"> ", "- ", "1. ", "    ", "| ", "```\n", "> - > - ", "- [ ] ", "#\n", "-\n"}) {
    std::string document;
    while (document.size() < 64 * 1024) {
      document.append(unit);
    }
    document.append("x\n");
    parser.Parse(document, out);
    Expect(out.text.text.size() <= document.size(), "rendered text never grows past its source");
  }
}

}

void RegisterMarkdownBlocksTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MarkdownBlocks/Headings", TestHeadings);
  AddTest(tests, "MarkdownBlocks/ParagraphBreaks", TestParagraphBreaks);
  AddTest(tests, "MarkdownBlocks/HardWrappedParagraphIsOneBlock", TestHardWrappedParagraphIsOneBlock);
  AddTest(tests, "MarkdownBlocks/NestedList", TestNestedList);
  AddTest(tests, "MarkdownBlocks/AnItemJustStartedLeavesTheOneAboveIt", TestAnItemJustStartedLeavesTheOneAboveIt);
  AddTest(tests, "MarkdownBlocks/CodeKeepsItsTabs", TestCodeKeepsItsTabs);
  AddTest(tests, "MarkdownBlocks/TaskList", TestTaskList);
  AddTest(tests, "MarkdownBlocks/BlockQuotes", TestBlockQuotes);
  AddTest(tests, "MarkdownBlocks/RulesAndCode", TestRulesAndCode);
  AddTest(tests, "MarkdownBlocks/Tables", TestTables);
  AddTest(tests, "MarkdownBlocks/Images", TestImages);
  AddTest(tests, "MarkdownBlocks/UndrawnConstructsStayAsWritten", TestUndrawnConstructsStayAsWritten);
  AddTest(tests, "MarkdownBlocks/EveryConstructFixtureLosesNoCharacter", TestEveryConstructFixtureLosesNoCharacter);
  AddTest(tests, "MarkdownBlocks/PathologicalBlocksStayLinear", TestPathologicalBlocksStayLinear);
}

}
