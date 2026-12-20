#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "workspace/render/PreparedFrameState.h"
#include "workspace/services/TabStripService.h"

namespace microide::workspace {

inline void ResetTabStripPaint(PreparedFrameState::TabStripPaint& strip) {
  strip.shown = false;
  strip.placeholder = false;
  strip.tabs.clear();
  strip.text.clear();
  strip.overflow = {};
  strip.dragging = false;
  strip.drag_tabs.clear();
}

struct CloseSlotAlwaysCloses {
  TabCloseSlot operator()(const VisibleStripTab&, bool) const { return TabCloseSlot::Close; }
};

constexpr TabCloseSlot StripTabCloseSlot(bool dirty, bool closes_at_rest, bool hovered) {
  if (hovered) {
    return TabCloseSlot::Close;
  }
  if (dirty) {
    return TabCloseSlot::DirtyDot;
  }
  return closes_at_rest ? TabCloseSlot::Close : TabCloseSlot::Empty;
}

inline constexpr std::size_t kEllipsisBytes = 3;

template <typename FitTitle, typename PointerOver, typename CloseSlotOf = CloseSlotAlwaysCloses>
void SettleTabStripTabs(PreparedFrameState::TabStripPaint& strip, const std::vector<VisibleStripTab>& visible,
                        std::span<const float> slide, std::optional<std::size_t> lifted, bool at_rest,
                        FitTitle&& fit_title, PointerOver&& pointer_over,
                        CloseSlotOf&& close_slot_of = CloseSlotOf{}) {
  strip.tabs.clear();
  strip.text.clear();
  strip.group_divider = {};
  std::size_t text_size = 0;
  for (const VisibleStripTab& tab : visible) {
    text_size += tab.display_title.size() + kEllipsisBytes + tab.badge_text.size() + tab.secondary_title.size();
  }
  strip.text.reserve(text_size);
  const auto own = [&strip](std::string_view text) {
    const std::size_t at = strip.text.size();
    strip.text.append(text);
    return std::string_view(strip.text).substr(at, text.size());
  };
  for (const VisibleStripTab& tab : visible) {
    if (tab.group_divider.w > 0.0f) {
      strip.group_divider = tab.group_divider;
    }
    if (lifted.has_value() && tab.index == *lifted) {
      continue;
    }
    const float dx = tab.index < slide.size() ? slide[tab.index] : 0.0f;
    SDL_FRect rect = tab.rect;
    SDL_FRect close_rect = tab.close_rect;
    rect.x += dx;
    close_rect.x += dx;
    const bool hovered = at_rest && pointer_over(rect);
    strip.tabs.push_back(PreparedFrameState::PanelTabPaint{
        .rect = rect,
        .close_rect = close_rect,
        .title = own(fit_title(tab, rect)),
        .badge_text = own(tab.badge_text),
        .badge_color = tab.badge_color,
        .secondary_title = own(tab.secondary_title),
        .remote_state = tab.remote_state,
        .show_badge = tab.show_badge,
        .active = tab.active,
        .hovered = hovered,
        .close_hovered = at_rest && pointer_over(close_rect),
        .dimmed = tab.dimmed,
        .attention = tab.attention,
        .failed_exit_code = tab.failed_exit_code,
        .close_slot = close_slot_of(tab, hovered),
        .leading_glyph = tab.leading_glyph,
    });
  }
}

template <typename PointerOver>
void SettleTabStripOverflow(PreparedFrameState::TabStripPaint& strip, const TabStripOverflowControls& overflow,
                            PointerOver&& pointer_over) {
  strip.overflow = PreparedFrameState::PanelButtonPaint{
      .rect = overflow.button, .hovered = pointer_over(overflow.button), .hidden = overflow.hidden()};
}

inline void SettleTabStripDrag(PreparedFrameState::TabStripPaint& strip, const std::vector<VisibleStripTab>& source_tabs,
                               const SDL_FRect& source_strip, std::size_t source_index, float pointer_x,
                               float grab_offset_x) {
  strip.dragging = true;
  strip.drag_tabs = source_tabs;
  strip.drag_tabs_strip = source_strip;
  strip.drag_source = source_index;
  strip.drag_pointer_x = pointer_x;
  strip.drag_grab_offset_x = grab_offset_x;
}

}
