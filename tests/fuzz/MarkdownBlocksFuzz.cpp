#include "workspace/markdown/MarkdownBlocks.h"
#include "workspace/markdown/MarkdownLayout.h"
#include "workspace/markdown/MarkdownRuns.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <source_location>
#include <string_view>

namespace {

using microide::workspace::MarkdownBlock;
using microide::workspace::MarkdownBlockKind;
using microide::workspace::MarkdownDocument;
using microide::workspace::MarkdownLayout;
using microide::workspace::MarkdownLayoutMetrics;
using microide::workspace::MarkdownLine;
using microide::workspace::MarkdownRow;
using microide::workspace::MarkdownRun;
using microide::workspace::MarkdownText;

void Require(bool condition, std::source_location where = std::source_location::current()) {
  if (!condition) {
    std::fprintf(stderr, "MarkdownBlocksFuzz: invariant at line %u failed\n", static_cast<unsigned>(where.line()));
    std::abort();
  }
}

void CheckText(const MarkdownText& text) {
  for (const MarkdownRun& run : text.runs) {
    Require(run.begin <= run.end && run.end <= text.text.size());
    Require(run.link <= text.links.size());
  }
  for (const MarkdownLine& line : text.lines) {
    Require(line.first_run + line.run_count <= text.runs.size());
  }
  for (const auto& link : text.links) {
    Require(link.begin <= link.end && link.end <= text.destinations.size());
  }
}

void CheckLayout(const MarkdownDocument& document, float columns) {
  constexpr float kCell = 8.0f;
  const MarkdownLayoutMetrics metrics{.width = columns * kCell,
                                      .ui = {.cell = kCell, .line = 18.0f},
                                      .code = {.cell = 7.0f, .line = 16.0f},
                                      .heading1 = {.cell = 12.0f, .line = 26.0f},
                                      .heading2 = {.cell = 10.0f, .line = 22.0f},
                                      .block_gap = 9.0f,
                                      .item_gap = 2.0f,
                                      .list_indent = 3.0f * kCell,
                                      .quote_indent = 2.0f * kCell,
                                      .cell_pad = kCell,
                                      .code_pad = kCell,
                                      .edge = 1.0f};
  const std::shared_ptr<const MarkdownDocument> shared(std::shared_ptr<const MarkdownDocument>{}, &document);
  const std::shared_ptr<const MarkdownLayout> layout = microide::workspace::LayOutMarkdown(shared, metrics, {});
  for (const MarkdownRow& row : layout->rows) {
    Require(row.first_span + row.span_count <= layout->spans.size());
    Require(row.edge_count == 0 || row.first_edge + row.edge_count <= layout->edges.size());
  }
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::string_view source(reinterpret_cast<const char*>(data), size);
  static microide::workspace::MarkdownBlockParser parser;
  static MarkdownDocument document;
  parser.Parse(source, document);
  CheckText(document.text);
  std::size_t source_lines = 1;
  for (const char c : source) {
    source_lines += c == '\n' ? 1 : 0;
  }
  for (const MarkdownBlock& block : document.blocks) {
    Require(block.first_line + block.line_count <= document.text.lines.size());
    Require(block.source_first <= block.source_last && block.source_last < source_lines);
    if (block.kind == MarkdownBlockKind::Table) {
      Require(block.columns > 0 && block.line_count % block.columns == 0);
      Require(block.first_align + block.columns <= document.alignments.size());
    }
    if (block.kind == MarkdownBlockKind::Image) {
      Require(block.image > 0 && block.image <= document.text.links.size() &&
              document.text.links[block.image - 1].image);
    }
  }

  for (const float columns : {1.0f, 7.0f, 80.0f}) {
    CheckLayout(document, columns);
  }

  static microide::workspace::MarkdownRenderer hover;
  static MarkdownText hover_text;
  hover.Render(source, hover_text);
  CheckText(hover_text);
  Require(hover_text.text.size() <= source.size());
  return 0;
}
