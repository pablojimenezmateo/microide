#pragma once

#include <SDL3/SDL.h>

#include "workspace/UiMetrics.h"

namespace microide::workspace {

inline constexpr float kSidebarListTopGap = ui::kGapM;
inline constexpr float kSidebarListTopOffset = ui::kHeaderHeight + kSidebarListTopGap;

inline constexpr float kSidebarInset = ui::kGapL;
inline constexpr float kSidebarRowInset = ui::kGapS;
inline constexpr float kSidebarRowLabelInset = kSidebarInset - kSidebarRowInset;
inline constexpr float kWorkspaceSidebarTreeIndentWidth = 14.0f;
inline constexpr float kWorkspaceSidebarTreeChevronSlotWidth = 12.0f;

inline constexpr float SidebarRowMarkOffset(float indent) { return kSidebarRowLabelInset + indent; }

inline constexpr float SidebarRowLabelAfterMark(float mark_x) {
  return mark_x + kWorkspaceSidebarTreeChevronSlotWidth + ui::kGapS;
}

inline constexpr float SidebarRowLabelOffset(int depth, bool marked) {
  return marked ? SidebarRowLabelAfterMark(
                      SidebarRowMarkOffset(static_cast<float>(depth) * kWorkspaceSidebarTreeIndentWidth))
                : kSidebarRowLabelInset;
}

inline float SidebarListTop(const SDL_FRect& sidebar_rect) {
  return sidebar_rect.y + kSidebarListTopOffset;
}

inline SDL_FRect NotesFilterRect(const SDL_FRect& sidebar_rect) {
  return SDL_FRect{sidebar_rect.x + kSidebarInset, SidebarListTop(sidebar_rect),
                   sidebar_rect.w > 2.0f * kSidebarInset ? sidebar_rect.w - 2.0f * kSidebarInset : 0.0f,
                   ui::kControlHeight};
}

inline float NotesListTop(const SDL_FRect& sidebar_rect) {
  return SidebarListTop(sidebar_rect) + ui::kControlHeight + kSidebarListTopGap;
}

}
