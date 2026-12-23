#include "editor/EolDecorationLayout.h"

#include <algorithm>

namespace microide::editor {
namespace {

constexpr float kEolGapColumns = 8.0f;
constexpr float kEolInterSegmentGapColumns = 2.0f;

bool AppendSegment(const render::TextRenderer& text_renderer,
                   EolDecorationSegment::Kind kind,
                   std::uint32_t index,
                   std::string_view text,
                   const EolDecorationRow& row,
                   float inter_gap,
                   float* x_cursor,
                   std::vector<EolDecorationSegment>& out) {
  if (text.empty()) {
    return true;
  }
  const float width = text_renderer.MeasureWidth(text);
  if (width <= 0.0f) {
    return true;
  }
  if (*x_cursor + width > row.right_limit) {
    return false;
  }
  if (*x_cursor >= row.text_x) {
    out.push_back(EolDecorationSegment{
        .kind = kind,
        .index = index,
        .rect = SDL_FRect{*x_cursor, row.y, width, row.line_height},
    });
  }
  *x_cursor += width + inter_gap;
  return true;
}

}

void BuildEolDecorationSegments(const render::TextRenderer& text_renderer,
                                std::span<const InlineTextDecoration> inline_texts,
                                std::span<const CodeLensDecoration> code_lenses,
                                const EolDecorationRow& row,
                                std::vector<EolDecorationSegment>& out) {
  out.clear();
  if (inline_texts.empty() && code_lenses.empty()) {
    return;
  }
  const float char_width = std::max(1.0f, text_renderer.CharWidth());
  const float inter_gap = kEolInterSegmentGapColumns * char_width;
  float x_cursor =
      row.text_x +
      (static_cast<float>(row.line_cells) - static_cast<float>(row.first_visible_cell) + kEolGapColumns) * char_width;

  for (std::size_t i = 0; i < code_lenses.size(); ++i) {
    if (!AppendSegment(text_renderer, EolDecorationSegment::Kind::CodeLens,
                       static_cast<std::uint32_t>(i), code_lenses[i].text, row, inter_gap, &x_cursor, out)) {
      return;
    }
  }
  for (std::size_t i = 0; i < inline_texts.size(); ++i) {
    if (inline_texts[i].anchor_column != kInlineTextEndOfLine) {
      continue;
    }
    if (!AppendSegment(text_renderer, EolDecorationSegment::Kind::InlineText,
                       static_cast<std::uint32_t>(i), inline_texts[i].text, row, inter_gap, &x_cursor, out)) {
      return;
    }
  }
}

}
