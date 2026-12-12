#pragma once

#include <SDL3/SDL.h>

#include <cstddef>

#include "workspace/UiMetrics.h"

namespace microide::workspace {

inline constexpr float kPopupAnchorGap = ui::kGapXs;
inline constexpr float kPopupEdgeMargin = ui::kGapS;
inline constexpr std::size_t kPopupMaxListRows = 9;
inline constexpr float kPopupListRowStep = ui::kControlHeight;
inline constexpr float kPopupListMinWidth = 260.0f;
inline constexpr float kPopupFooterHeight = ui::kControlHeight;

enum class PopupSide { Below, Above };

struct PopupPlacement {
  SDL_FRect rect{};
  PopupSide side = PopupSide::Below;
};

float PopupMaxWidth(float column_width, const SDL_FRect& bounds);
PopupPlacement PlacePopup(const SDL_FRect& anchor, float width, float height, const SDL_FRect& bounds,
                          PopupSide preferred = PopupSide::Below);
PopupPlacement PlacePopupClearOfAnchor(const SDL_FRect& anchor, float width, float height, const SDL_FRect& bounds,
                                      PopupSide preferred);
SDL_FRect CaretListPopupRect(const SDL_FRect& caret, std::size_t row_count, float list_top, float footer_height,
                             float column_width, const SDL_FRect& bounds);

}
