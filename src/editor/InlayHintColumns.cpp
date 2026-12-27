#include "editor/InlayHintColumns.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <memory>

#include "editor/TextViewport.h"
#include "util/Fnv1a.h"
#include "util/SaturatingMath.h"

namespace microide::editor {

namespace {
constexpr std::size_t kMaxInlayHintCells = 1u << 16;
}

std::size_t InlayHintCellWidth(const render::TextRenderer& text_renderer, std::string_view text,
                               float char_width) {
  const float width = text_renderer.MeasureWidth(text);
  const float cell = std::max(1.0f, char_width);
  const std::size_t cells = static_cast<std::size_t>(std::ceil(width / cell - 1e-4f));
  return std::clamp<std::size_t>(cells, 1, kMaxInlayHintCells);
}

void BuildInlayRowSpans(std::span<const InlineTextDecoration> inline_texts,
                        const LayoutLine* layout,
                        const TextLayout::LineVisualColumnMap* visual_map,
                        std::size_t row_visual_start, std::size_t row_visual_end,
                        const render::TextRenderer& text_renderer, float char_width,
                        std::vector<InlayCellSpan>& out_spans) {
  out_spans.clear();
  for (std::size_t i = 0; i < inline_texts.size(); ++i) {
    const InlineTextDecoration& inl = inline_texts[i];
    if (inl.anchor_column == kInlineTextEndOfLine) {
      continue;
    }
    const std::size_t width = InlayHintCellWidth(text_renderer, inl.text, char_width);
    const TextLayout::RowColumn anchor = TextLayout::ResolveRowColumn(
        layout, visual_map, row_visual_start, row_visual_end, inl.anchor_column);
    if (!anchor.on_row()) {
      continue;
    }
    out_spans.push_back(InlayCellSpan{.anchor_visual_column = anchor.visual - row_visual_start,
                                      .cell_width = width,
                                      .source_index = i});
  }
  std::stable_sort(out_spans.begin(), out_spans.end(),
                   [](const InlayCellSpan& a, const InlayCellSpan& b) {
                     return a.anchor_visual_column < b.anchor_visual_column;
                   });
}

void BuildShownRowInlaySpans(const TextViewport& viewport, std::size_t visual_row,
                             std::span<const InlineTextDecoration> line_inline_texts,
                             const render::TextRenderer& text_renderer, float char_width,
                             std::vector<InlayCellSpan>& out_spans) {
  const TextViewport::WrappedVisualRow row = viewport.WrappedVisualRowLayout(visual_row);
  if (!viewport.soft_wrap()) {
    BuildInlayRowSpans(line_inline_texts, &viewport.VisibleLineLayoutRef(row.line_index), nullptr,
                       viewport.horizontal_scroll(), row.visual_end, text_renderer, char_width, out_spans);
    return;
  }
  out_spans.clear();
  const std::span<const RowInset> insets = viewport.RowInsetsOfLine(row.line_index);
  if (insets.empty()) {
    return;
  }
  const bool ends_the_line = viewport.RowShowsTheEndOfItsLine(row.line_index, row.visual_end);
  for (const RowInset& inset : insets) {
    if (inset.visual_column >= row.visual_start && (ends_the_line || inset.visual_column < row.visual_end)) {
      out_spans.push_back(InlayCellSpan{.anchor_visual_column = inset.visual_column - row.visual_start,
                                        .cell_width = inset.cells,
                                        .source_index = inset.source_index});
    }
  }
}

namespace {

std::uint64_t RowInsetSourceKey(const TextViewport& viewport, const FileDecorations& decorations,
                                const render::TextRenderer& text_renderer) {
  std::uint64_t key = util::Fnv1aValue(util::kFnv1aOffsetBasis, decorations.inline_text_hash);
  key = util::Fnv1aBytes(key, text_renderer.font_request().family);
  key = util::Fnv1aValue(key, std::bit_cast<std::uint32_t>(text_renderer.CharWidth()));
  return util::Fnv1aValue(key, viewport.tab_size());
}

std::vector<RowInset> MeasureRowInsets(const TextViewport& viewport, std::span<const InlineTextDecoration> inline_texts,
                                       const render::TextRenderer& text_renderer) {
  std::vector<RowInset> insets;
  insets.reserve(inline_texts.size());
  const float char_width = text_renderer.CharWidth();
  for (std::size_t next = 0; next < inline_texts.size();) {
    const std::size_t line = inline_texts[next].line;
    if (line >= viewport.line_count()) {
      break;
    }
    const std::string_view text = viewport.lines().LineView(line);
    const std::size_t line_begin = next;
    std::size_t measured_column = 0;
    std::size_t visual_column = 0;
    for (; next < inline_texts.size() && inline_texts[next].line == line; ++next) {
      if (inline_texts[next].anchor_column == kInlineTextEndOfLine) {
        continue;
      }
      const std::size_t column = TextLayout::ClampTextColumn(text, inline_texts[next].anchor_column);
      visual_column = TextLayout::AdvanceVisualColumnsOver(
          visual_column, text.substr(measured_column, column - measured_column), viewport.tab_size());
      measured_column = column;
      insets.push_back(RowInset{.line = line,
                                .visual_column = visual_column,
                                .cells = InlayHintCellWidth(text_renderer, inline_texts[next].text, char_width),
                                .source_index = next - line_begin});
    }
  }
  return insets;
}

}

void SyncRowInsets(TextViewport& viewport, const FileDecorations* shown_decorations,
                   const render::TextRenderer& text_renderer) {
  if (!viewport.soft_wrap() || shown_decorations == nullptr || shown_decorations->inline_texts.empty()) {
    viewport.SetRowInsets(nullptr);
    return;
  }
  const std::uint64_t key = RowInsetSourceKey(viewport, *shown_decorations, text_renderer);
  const std::shared_ptr<const RowInsets>& held = viewport.row_insets();
  if (held != nullptr && held->content_revision == viewport.content_revision() && held->source_key == key) {
    return;
  }
  viewport.SetRowInsets(std::make_shared<const RowInsets>(
      RowInsets{.content_revision = viewport.content_revision(),
                .source_key = key,
                .by_line = MeasureRowInsets(viewport, shown_decorations->inline_texts, text_renderer)}));
}

std::size_t InlayRowDisplacement::CellsInsertedBefore(std::size_t visual_column) const {
  std::size_t sum = 0;
  for (const InlayCellSpan& span : spans_) {
    if (span.anchor_visual_column > visual_column) {
      break;
    }
    sum = util::SaturatingAdd(sum, span.cell_width);
  }
  return sum;
}

std::size_t InlayRowDisplacement::TotalInsertedCells() const {
  std::size_t sum = 0;
  for (const InlayCellSpan& span : spans_) {
    sum = util::SaturatingAdd(sum, span.cell_width);
  }
  return sum;
}

std::size_t InlayRowDisplacement::NextAnchorAtOrAfter(std::size_t visual_column) const {
  for (const InlayCellSpan& span : spans_) {
    if (span.anchor_visual_column >= visual_column) {
      return span.anchor_visual_column;
    }
  }
  return std::numeric_limits<std::size_t>::max();
}

std::size_t InlayRowDisplacement::VisualColumnForDisplayColumn(std::size_t display_column) const {
  std::size_t v = 0;
  std::size_t disp = 0;
  for (const InlayCellSpan& span : spans_) {
    const std::size_t gap = span.anchor_visual_column - v;
    if (display_column < disp + gap) {
      return v + (display_column - disp);
    }
    v = span.anchor_visual_column;
    disp += gap;
    if (display_column < disp + span.cell_width) {
      return v;
    }
    disp += span.cell_width;
  }
  return v + (display_column - disp);
}

}
