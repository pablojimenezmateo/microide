#pragma once

#include <SDL3/SDL.h>

#include <cstddef>

#include "workspace/UiMetrics.h"

namespace microide::workspace {

struct WorkspaceLayout;
struct ScrollableListLayout;
enum class OverlayMode;

inline constexpr std::size_t kPickerMaxRows = 12;
inline constexpr float kPickerPad = ui::kGapM;
inline constexpr float kPickerTopMargin = ui::kGapL;
inline constexpr float kPickerRowStep = ui::kControlHeight;
inline constexpr float kPickerListTop = kPickerPad + ui::kHeaderHeight + ui::kGapS;
inline constexpr float kPickerListBottom = ui::kGapL + ui::kGapM;
inline constexpr float kPickerQueryTextInset = ui::kGapM;
inline constexpr float kPickerRowHeight = kPickerRowStep - ui::kGapS;

struct PickerLayout {
  SDL_FRect card{};
  SDL_FRect header{};
  SDL_FRect input{};
  SDL_FRect count{};
  float list_y = 0.0f;
};

SDL_FRect PickerAnchorRect(const WorkspaceLayout& layout);
SDL_FRect PickerCardRect(const SDL_FRect& anchor, std::size_t row_count);
PickerLayout LayoutPicker(const SDL_FRect& card, float count_width);
ScrollableListLayout LayoutPickerList(const SDL_FRect& card, std::size_t row_count, int scroll_row);
float OverlayListFooterHeight(OverlayMode mode);
SDL_FRect OverlayListFooterRect(OverlayMode mode, const SDL_FRect& overlay);
ScrollableListLayout LayoutOverlayList(OverlayMode mode, const SDL_FRect& overlay, std::size_t row_count,
                                       int scroll_row);

}
