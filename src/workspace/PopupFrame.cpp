#include "workspace/PopupFrame.h"

#include <algorithm>
#include <cmath>

namespace microide::workspace {

float PopupMaxWidth(float column_width, const SDL_FRect& bounds) {
  return std::max(0.0f, std::min(ui::kPopupMaxColumns * column_width, bounds.w - 2.0f * kPopupEdgeMargin));
}

PopupPlacement PlacePopup(const SDL_FRect& anchor, float width, float height, const SDL_FRect& bounds,
                          PopupSide preferred) {
  const float left = bounds.x + kPopupEdgeMargin;
  const float right = bounds.x + bounds.w - kPopupEdgeMargin;
  const float top = bounds.y + kPopupEdgeMargin;
  const float bottom = bounds.y + bounds.h - kPopupEdgeMargin;
  const float w = std::max(0.0f, std::min(width, right - left));
  const float x = std::max(left, std::min(anchor.x, right - w));
  const float below_y = anchor.y + anchor.h + kPopupAnchorGap;
  const float above_y = anchor.y - kPopupAnchorGap - height;
  const bool fits_below = below_y + height <= bottom;
  const bool fits_above = above_y >= top;
  PopupSide side = preferred;
  if (preferred == PopupSide::Below ? !fits_below && fits_above : !fits_above && fits_below) {
    side = preferred == PopupSide::Below ? PopupSide::Above : PopupSide::Below;
  } else if (!fits_below && !fits_above) {
    side = bottom - below_y >= anchor.y - kPopupAnchorGap - top ? PopupSide::Below : PopupSide::Above;
  }
  const float lowest_top = std::max(top, bottom - height);
  const float y = std::clamp(side == PopupSide::Below ? below_y : above_y, top, lowest_top);
  return PopupPlacement{
      .rect = SDL_FRect{std::floor(x), std::floor(y), std::floor(w), std::floor(height)},
      .side = side,
  };
}

PopupPlacement PlacePopupClearOfAnchor(const SDL_FRect& anchor, float width, float height, const SDL_FRect& bounds,
                                      PopupSide preferred) {
  PopupPlacement placed = PlacePopup(anchor, width, height, bounds, preferred);
  SDL_FRect& rect = placed.rect;
  if (placed.side == PopupSide::Below) {
    const float top = std::ceil(anchor.y + anchor.h + kPopupAnchorGap);
    const float bottom = std::min(rect.y + rect.h, bounds.y + bounds.h - kPopupEdgeMargin);
    rect.y = std::max(rect.y, top);
    rect.h = std::max(0.0f, std::floor(bottom - rect.y));
  } else {
    const float bottom = std::floor(anchor.y - kPopupAnchorGap);
    const float top = std::max(rect.y, bounds.y + kPopupEdgeMargin);
    rect.y = std::ceil(top);
    rect.h = std::max(0.0f, std::floor(std::min(rect.y + rect.h, bottom) - rect.y));
  }
  return placed;
}

SDL_FRect CaretListPopupRect(const SDL_FRect& caret, std::size_t row_count, float list_top, float footer_height,
                             float column_width, const SDL_FRect& bounds) {
  const float rows = static_cast<float>(std::clamp<std::size_t>(row_count, 1, kPopupMaxListRows));
  const float height = list_top + ui::kGapL + rows * kPopupListRowStep + ui::kGapM + footer_height;
  const float width = std::min(PopupMaxWidth(column_width, bounds), std::max(kPopupListMinWidth, bounds.w * 0.42f));
  return PlacePopup(caret, width, height, bounds).rect;
}

}
