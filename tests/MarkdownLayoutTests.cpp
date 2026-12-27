#include "TestSupport.h"

#include "workspace/markdown/MarkdownLayout.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::LayOutMarkdown;
using microide::workspace::LayOutTooLargeMarkdown;
using microide::workspace::MarkdownBlockKind;
using microide::workspace::MarkdownBlockParser;
using microide::workspace::MarkdownDocument;
using microide::workspace::MarkdownFace;
using microide::workspace::MarkdownHeadingSlug;
using microide::workspace::MarkdownImageSlot;
using microide::workspace::MarkdownImageState;
using microide::workspace::MarkdownLayout;
using microide::workspace::MarkdownLayoutMetrics;
using microide::workspace::MarkdownListMarker;
using microide::workspace::MarkdownRow;
using microide::workspace::MarkdownRowKind;
using microide::workspace::MarkdownSpan;

constexpr float kCell = 8.0f;
constexpr float kCodeCell = 7.0f;

MarkdownLayoutMetrics Metrics(int columns) {
  return MarkdownLayoutMetrics{.width = static_cast<float>(columns) * kCell,
                               .ui = {.cell = kCell, .line = 18.0f},
                               .code = {.cell = kCodeCell, .line = 16.0f},
                               .heading1 = {.cell = 12.0f, .line = 26.0f},
                               .heading2 = {.cell = 10.0f, .line = 22.0f},
                               .block_gap = 9.0f,
                               .item_gap = 2.0f,
                               .list_indent = 3.0f * kCell,
                               .quote_indent = 2.0f * kCell,
                               .cell_pad = kCell,
                               .code_pad = kCell,
                               .edge = 1.0f};
}

std::shared_ptr<const MarkdownDocument> Parse(std::string_view source) {
  auto doc = std::make_shared<MarkdownDocument>();
  MarkdownBlockParser parser;
  parser.Parse(source, *doc);
  return doc;
}

std::string FixtureText() {
  std::ifstream file(FixturePath("markdown/every-construct.md"), std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::string RowText(const MarkdownLayout& layout, const MarkdownRow& row) {
  std::string text;
  for (std::uint32_t s = row.first_span; s < row.first_span + row.span_count; ++s) {
    text.append(layout.spans[s].text);
  }
  return text;
}

void TestNoRowExceedsTheWidth() {
  const auto doc = Parse(FixtureText() + "\n" + std::string(500, 'w') + "\n\n```\n" + std::string(300, 'c') +
                         "\n```\n\n| " + std::string(90, 'a') + " | " + std::string(60, 'b') + " c | d |\n|-|-|-|\n");
  for (const int columns : {40, 80, 200}) {
    const MarkdownLayoutMetrics metrics = Metrics(columns);
    const auto layout = LayOutMarkdown(doc, metrics, {});
    Expect(!layout->rows.empty(), "the fixture lays out");
    float last_bottom = 0.0f;
    for (const MarkdownRow& row : layout->rows) {
      Expect(row.y >= last_bottom - 0.01f, "rows do not overlap");
      last_bottom = row.y + row.height;
      for (std::uint32_t s = row.first_span; s < row.first_span + row.span_count; ++s) {
        const MarkdownSpan& span = layout->spans[s];
        Expect(span.x >= 0.0f && span.x + span.width <= metrics.width + 0.01f,
               "no span leaves the pane at " + std::to_string(columns) + " columns: '" + std::string(span.text) +
                   "' ends at " + std::to_string(span.x + span.width));
      }
      if (row.edge_count > 0) {
        Expect(layout->edges[row.first_edge + row.edge_count - 1] <= metrics.width + 0.01f,
               "a table fits the pane at " + std::to_string(columns) + " columns");
      }
    }
    Expect(layout->height >= last_bottom, "the layout's height covers every row");
  }
}

void TestParagraphWrapsAtWords() {
  const auto layout = LayOutMarkdown(Parse("alpha beta gamma delta\n"), Metrics(12), {});
  std::vector<std::string> rows;
  for (const MarkdownRow& row : layout->rows) {
    rows.push_back(RowText(*layout, row));
  }
  Expect(rows == std::vector<std::string>{"alpha beta ", "gamma delta"} ||
             rows == std::vector<std::string>{"alpha beta", "gamma delta"},
         "words wrap whole and a continuation row starts without a space");
  const auto broken = LayOutMarkdown(Parse(std::string(25, 'x') + "\n"), Metrics(10), {});
  Expect(broken->rows.size() == 3, "a word longer than the pane breaks at the width");
}

void TestWideCharactersTakeTwoCells() {
  const auto pair = LayOutMarkdown(Parse("\xE4\xBD\xA0\xE5\xA5\xBD\n"), Metrics(40), {});
  Expect(pair->spans.size() == 1 && pair->spans[0].width == 4.0f * kCell, "two wide characters are four cells");
  std::string text = "t";
  for (int i = 0; i < 35; ++i) {
    text += "\xE4\xBD\xA0\xE5\xA5\xBD";
  }
  const auto layout = LayOutMarkdown(Parse(text + "\n"), Metrics(10), {});
  Expect(layout->rows.size() > 1 && RowText(*layout, layout->rows[0]) ==
                                         "t\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xBD\xA0\xE5\xA5\xBD",
         "a wide character that would straddle the edge starts the next row");
  for (const MarkdownSpan& span : layout->spans) {
    Expect(span.x + span.width <= 10.0f * kCell + 0.01f, "no row of wide characters leaves the pane");
  }
}

void TestAPaneNarrowerThanItsIndentStillLaysOut() {
  const auto layout = LayOutMarkdown(Parse("> > - - deep\xE4\xBD\xA0 word\n"), Metrics(1), {});
  Expect(!layout->rows.empty() && !layout->spans.empty(), "a quote and list deeper than a one-cell pane still lay out");
}

void TestATableRowIsAsTallAsTheTallestFaceInIt() {
  MarkdownLayoutMetrics metrics = Metrics(80);
  metrics.code.line = 2.0f * metrics.ui.line;
  const auto layout = LayOutMarkdown(Parse("| plain | `code` |\n|--|--|\n| plain | plain |\n| `code` | plain |\n"),
                                     metrics, {});
  Expect(layout->rows.size() == 3, "a header and two body rows");
  Expect(layout->rows[0].height == metrics.code.line && layout->rows[2].height == metrics.code.line,
         "a row with a code span is as tall as the code face's line, whichever cell holds it: " +
             std::to_string(layout->rows[0].height) + ", " + std::to_string(layout->rows[2].height));
  Expect(layout->rows[1].height == metrics.ui.line, "a row of plain cells keeps the text face's line");
  Expect(layout->rows[1].y == layout->rows[0].y + layout->rows[0].height &&
             layout->rows[2].y == layout->rows[1].y + layout->rows[1].height,
         "and the rows below start where the taller one ends");
  const auto paragraph = LayOutMarkdown(Parse("plain `code`\n"), metrics, {});
  Expect(paragraph->rows[0].height == layout->rows[0].height, "as a paragraph's row with a code span is");
}

void TestTableSharesThePane() {
  const auto doc = Parse("| a | b | c |\n|:--|--:|:-:|\n| " + std::string(120, 'x') + " | " + std::string(40, 'y') +
                         " | " + std::string(40, 'z') + " |\n");
  const MarkdownLayoutMetrics metrics = Metrics(80);
  const auto layout = LayOutMarkdown(doc, metrics, {});
  Expect(layout->edges.size() == 4 && layout->edges.back() <= metrics.width, "the table is at most 80 columns wide");
  std::size_t body_rows = 0;
  for (const MarkdownRow& row : layout->rows) {
    if (!row.table_header) {
      ++body_rows;
    }
  }
  Expect(body_rows > 1, "the long cells wrap inside their columns");
  const MarkdownRow& header = layout->rows.front();
  Expect(header.table_header && header.rule_above && header.rule_below && header.span_count == 3,
         "a header row with its rules");
  const MarkdownSpan& right = layout->spans[header.first_span + 1];
  Expect(right.x + right.width > layout->edges[2] - metrics.cell_pad - 1.0f - 0.01f,
         "a right-aligned header ends at its column's right padding");
  const MarkdownSpan& left = layout->spans[header.first_span];
  Expect(left.x == layout->edges[0] + 1.0f + metrics.cell_pad, "a left-aligned header starts at its padding");
}

void TestListsQuotesAndHeadings() {
  const auto doc = Parse("# Big\n\n- outer\n  1. inner\n\n> quoted\n");
  const MarkdownLayoutMetrics metrics = Metrics(80);
  const auto layout = LayOutMarkdown(doc, metrics, {});
  Expect(layout->rows.size() == 4, "four rows");
  Expect(layout->rows[0].face == MarkdownFace::Heading1 && layout->rows[0].height == metrics.heading1.line,
         "a level 1 heading uses the large face");
  Expect(layout->rows[1].marker == MarkdownListMarker::Bullet && layout->rows[1].left == metrics.list_indent &&
             layout->rows[1].marker_x == 0.0f,
         "a bullet item is indented one step with its marker before it");
  Expect(layout->rows[2].marker == MarkdownListMarker::Ordered && layout->rows[2].left == 2.0f * metrics.list_indent &&
             layout->MarkerText(layout->rows[2]) == "1.",
         "the nested numbered item is indented two steps and numbered 1");
  Expect(layout->rows[3].quote_depth == 1 && layout->rows[3].left == metrics.quote_indent, "a quote is indented");
}

void TestSourceLinesMapToRowsAndLinksHit() {
  const auto doc = Parse("# Top\n\npara [link](docs/guide.md)\n\n## Tables\n\ntext\n");
  const auto layout = LayOutMarkdown(doc, Metrics(80), {});
  Expect(layout->TopOfSourceLine(0) == layout->rows[0].y, "line 0 is the first heading");
  Expect(layout->TopOfSourceLine(4) == layout->rows[2].y && layout->TopOfSourceLine(5) == layout->rows[2].y,
         "the line of a heading, and the blank after it, map to that heading's row");
  const MarkdownRow& para = layout->rows[1];
  const MarkdownSpan* link = nullptr;
  for (std::uint32_t s = para.first_span; s < para.first_span + para.span_count; ++s) {
    if (layout->spans[s].link != 0) {
      link = &layout->spans[s];
    }
  }
  Expect(link != nullptr && layout->LinkAt(link->x + 1.0f, para.y + 1.0f) == link->link,
         "a click on the link's text hits the link");
  Expect(layout->LinkAt(0.5f, para.y + 1.0f) == 0, "the text before it does not");
  Expect(MarkdownHeadingSlug("Tables & Charts: v2.0") == "tables--charts-v20", "headings slug as GitHub does");
}

void TestImagesLayOutBySlot() {
  const auto doc = Parse("![shot](a.png)\n\n![](b.png)\n");
  std::vector<MarkdownImageSlot> slots = {
      {.link = 1, .state = MarkdownImageState::Ready, .path = "/n/a.png", .key = 7, .width = 1600, .height = 800},
      {.link = 2, .state = MarkdownImageState::Link, .path = "/n/b.png", .key = 8}};
  const auto layout = LayOutMarkdown(doc, Metrics(100), slots);
  Expect(layout->rows[0].kind == MarkdownRowKind::Image && layout->rows[0].image_width == 800.0f &&
             layout->rows[0].image_height == 400.0f,
         "a 1600 px image in an 800 px pane is drawn 800 px wide with its aspect kept");
  Expect(RowText(*layout, layout->rows[0]) == "shot",
         "an image row carries its alternative text, the placeholder until its texture is resident");
  Expect(layout->rows[1].kind == MarkdownRowKind::Text && RowText(*layout, layout->rows[1]) == "b.png",
         "an image shown as a link without alternative text shows its destination");
  slots[0].width = 64;
  slots[0].height = 32;
  const auto small = LayOutMarkdown(doc, Metrics(100), slots);
  Expect(small->rows[0].image_width == 64.0f, "a small image is never scaled up");
  slots[0].state = MarkdownImageState::Link;
  const auto link = LayOutMarkdown(doc, Metrics(100), slots);
  Expect(link->rows[0].kind == MarkdownRowKind::Text &&
             link->spans[link->rows[0].first_span].link == 1,
         "an image that is not drawn is a link carrying its alternative text");
}

void TestTooLargeIsOneRow() {
  const auto layout = LayOutTooLargeMarkdown(Metrics(80));
  Expect(layout->rows.size() == 1 && layout->rows[0].kind == MarkdownRowKind::TooLarge, "one line, nothing parsed");
}

void TestEachWeightIsMeasuredByItsOwnCell() {
  MarkdownLayoutMetrics metrics = Metrics(80);
  metrics.ui.bold_cell = kCell + 2.0f;
  metrics.ui.italic_cell = kCell + 1.0f;
  metrics.heading1.bold_cell = 15.0f;
  const auto layout = LayOutMarkdown(Parse("# Two words\n\nplain **bold**, *it* end\n"), metrics, {});
  float heading_space = 0.0f;
  for (const auto& row : layout->rows) {
    for (std::uint32_t s = 0; s < row.span_count; ++s) {
      const auto& span = layout->spans[row.first_span + s];
      const float cell = metrics.Face(span.face).Cell(span.bold, span.italic);
      Expect(span.width == static_cast<float>(span.text.size()) * cell,
             "the span '" + std::string(span.text) + "' is measured by the cell of the weight it is drawn in");
      if (s + 1 < row.span_count) {
        Expect(span.x + span.width <= layout->spans[row.first_span + s + 1].x + 1e-3f,
               "the span '" + std::string(span.text) + "' ends before the next one starts");
      }
      if (span.face == MarkdownFace::Heading1 && span.blank) {
        heading_space = span.width;
      }
    }
  }
  Expect(heading_space == 15.0f, "a heading's space is as wide as its bold cell");
  const auto bold = std::find_if(layout->spans.begin(), layout->spans.end(),
                                 [](const auto& span) { return span.text == "bold"; });
  Expect(bold != layout->spans.end() && bold->bold && !bold->italic && bold->width == 4.0f * (kCell + 2.0f),
         "strong text is bold and measured by the bold cell");
}

}

void RegisterMarkdownLayoutTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MarkdownLayout/NoRowExceedsTheWidth", TestNoRowExceedsTheWidth);
  AddTest(tests, "MarkdownLayout/EachWeightIsMeasuredByItsOwnCell", TestEachWeightIsMeasuredByItsOwnCell);
  AddTest(tests, "MarkdownLayout/ParagraphWrapsAtWords", TestParagraphWrapsAtWords);
  AddTest(tests, "MarkdownLayout/WideCharactersTakeTwoCells", TestWideCharactersTakeTwoCells);
  AddTest(tests, "MarkdownLayout/APaneNarrowerThanItsIndentStillLaysOut", TestAPaneNarrowerThanItsIndentStillLaysOut);
  AddTest(tests, "MarkdownLayout/TableSharesThePane", TestTableSharesThePane);
  AddTest(tests, "MarkdownLayout/ListsQuotesAndHeadings", TestListsQuotesAndHeadings);
  AddTest(tests, "MarkdownLayout/SourceLinesMapToRowsAndLinksHit", TestSourceLinesMapToRowsAndLinksHit);
  AddTest(tests, "MarkdownLayout/ImagesLayOutBySlot", TestImagesLayOutBySlot);
  AddTest(tests, "MarkdownLayout/TooLargeIsOneRow", TestTooLargeIsOneRow);
  AddTest(tests, "MarkdownLayout/ATableRowIsAsTallAsTheTallestFaceInIt", TestATableRowIsAsTallAsTheTallestFaceInIt);
}

}
