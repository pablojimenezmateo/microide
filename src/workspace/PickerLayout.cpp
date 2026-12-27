#include "workspace/PickerLayout.h"

#include <algorithm>
#include <cmath>

#include "workspace/PopupFrame.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

SDL_FRect PickerAnchorRect(const WorkspaceLayout& layout) {
  const float top = layout.menu_bar.h > 0.0f ? layout.menu_bar.y + layout.menu_bar.h : layout.full.y;
  const float bottom =
      layout.status_bar.h > 0.0f ? layout.status_bar.y : layout.full.y + layout.full.h;
  return SDL_FRect{layout.full.x, top, layout.full.w, std::max(0.0f, bottom - top)};
}

SDL_FRect PickerCardRect(const SDL_FRect& anchor, std::size_t row_count) {
  const float rows = static_cast<float>(std::clamp<std::size_t>(row_count, 1, kPickerMaxRows));
  const float wanted_width =
      std::clamp(anchor.w * 0.5f, ui::kPickerMinWidth, ui::kPickerMaxWidth);
  const float width = std::min(wanted_width, std::max(0.0f, anchor.w - 2.0f * kPickerTopMargin));
  const float wanted_height = kPickerListTop + rows * kPickerRowStep + kPickerListBottom;
  const float height =
      std::min(wanted_height, std::max(0.0f, anchor.h - 2.0f * kPickerTopMargin));
  const float x = anchor.x + (anchor.w - width) * 0.5f;
  const float y = anchor.y + kPickerTopMargin;
  return SDL_FRect{std::floor(x), std::floor(y), std::floor(width), std::floor(height)};
}

PickerLayout LayoutPicker(const SDL_FRect& card, float count_width) {
  PickerLayout layout;
  layout.card = card;
  const float inner_x = card.x + kPickerPad;
  const float inner_w = std::max(0.0f, card.w - 2.0f * kPickerPad);
  layout.header = SDL_FRect{inner_x, card.y + kPickerPad, inner_w, ui::kHeaderHeight};
  const float shown_count = count_width > 0.0f ? std::min(count_width, inner_w * 0.5f) : 0.0f;
  const float count_slot = shown_count > 0.0f ? shown_count + ui::kGapL : 0.0f;
  const float field_inset = (ui::kHeaderHeight - ui::kControlHeight) * 0.5f;
  layout.input = SDL_FRect{inner_x, layout.header.y + field_inset,
                           std::max(0.0f, inner_w - count_slot), ui::kControlHeight};
  layout.count = SDL_FRect{inner_x + inner_w - shown_count, layout.header.y, shown_count,
                           ui::kHeaderHeight};
  layout.list_y = card.y + kPickerListTop;
  return layout;
}

ScrollableListLayout LayoutPickerList(const SDL_FRect& card, std::size_t row_count, int scroll_row) {
  return ComputeScrollableListLayout(card, card.y + kPickerListTop, row_count, scroll_row, kPickerPad,
                                     kPickerRowStep, kPickerRowHeight, kPickerListBottom, ui::kGapL - ui::kGapS);
}

float OverlayListFooterHeight(OverlayMode mode) {
  return mode == OverlayMode::Completion ? kPopupFooterHeight : 0.0f;
}

SDL_FRect OverlayListFooterRect(OverlayMode mode, const SDL_FRect& overlay) {
  const float height = OverlayListFooterHeight(mode);
  return SDL_FRect{overlay.x, overlay.y + overlay.h - height, overlay.w, height};
}

ScrollableListLayout LayoutOverlayList(OverlayMode mode, const SDL_FRect& overlay, std::size_t row_count,
                                       int scroll_row) {
  if (OverlayIsQuickOpen(mode)) {
    return LayoutPickerList(overlay, row_count, scroll_row);
  }
  return ComputeScrollableListLayout(overlay, overlay.y + OverlayListStartOffset(mode), row_count, scroll_row,
                                     18.0f, 22.0f, ui::kRowHeight, ui::kGapM + ui::kGapL + OverlayListFooterHeight(mode),
                                     2.0f * ui::kGapS + OverlayListFooterHeight(mode));
}

}
