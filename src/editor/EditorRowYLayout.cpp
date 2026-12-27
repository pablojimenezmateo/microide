#include "editor/EditorRowYLayout.h"

namespace microide::editor {

float EditorRowYLayout::GapTop(std::size_t gap_index) const {
  const RowGap& gap = gaps_[gap_index];
  const std::size_t row = gap.visual_row - scroll_line_;
  float top = gap.placement == RowGapPlacement::Above ? RowTop(row) - GapAbove(row) : RowTop(row) + line_height_;
  for (const RowGap& earlier : gaps_.first(gap_index)) {
    if (earlier.visual_row == gap.visual_row && earlier.placement == gap.placement) {
      top += earlier.height;
    }
  }
  return top;
}

std::optional<std::size_t> EditorRowYLayout::GapAt(float y) const {
  for (std::size_t i = 0; i < gaps_.size(); ++i) {
    if (gaps_[i].visual_row < scroll_line_) {
      continue;
    }
    const float top = GapTop(i);
    if (y >= top && y < top + gaps_[i].height) {
      return i;
    }
  }
  return std::nullopt;
}

EditorRowYLayout::HitResult EditorRowYLayout::HitTest(float y, std::size_t visible_rows) const {
  if (visible_rows == 0) {
    return HitResult{0, false};
  }
  for (std::size_t row = 0; row < visible_rows; ++row) {
    const float top = RowTop(row);
    const float above = GapAbove(row);
    if (y < top - above) {
      return HitResult{row, false};
    }
    if (above > 0.0f && y < top) {
      return HitResult{row, true};
    }
    if (y < top + line_height_) {
      return HitResult{row, false};
    }
    const float gap = GapHeightBelow(row);
    if (gap > 0.0f && y < top + line_height_ + gap) {
      return HitResult{row, true};
    }
  }
  return HitResult{visible_rows - 1, false};
}

}
