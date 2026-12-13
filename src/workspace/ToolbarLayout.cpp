#include "workspace/ToolbarLayout.h"

#include <algorithm>
#include <array>

#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

namespace {

std::optional<std::size_t> NextToOverflow(std::span<const ToolbarItem> items,
                                          const std::array<bool, kMaxToolbarItems>& shown) {
  std::optional<std::size_t> victim;
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (!shown[i]) {
      continue;
    }
    if (!victim.has_value()) {
      victim = i;
      continue;
    }
    const bool candidate_primary = items[i].kind == ToolbarItemKind::Primary;
    const bool victim_primary = items[*victim].kind == ToolbarItemKind::Primary;
    if (candidate_primary != victim_primary) {
      if (victim_primary) {
        victim = i;
      }
      continue;
    }
    if (items[i].rank <= items[*victim].rank) {
      victim = i;
    }
  }
  return victim;
}

}

float ToolbarItemWidth(const ToolbarItem& item) {
  if (item.glyph != ToolbarGlyph::None && item.kind != ToolbarItemKind::Primary) {
    return ui::kGlyphButtonWidth;
  }
  return item.label_width + 2.0f * ui::kGapL;
}

ToolbarLayout LayoutToolbar(const SDL_FRect& available, std::span<const ToolbarItem> items) {
  ToolbarLayout layout;
  const std::size_t count = std::min(items.size(), kMaxToolbarItems);
  items = items.first(count);
  std::array<bool, kMaxToolbarItems> shown{};
  std::size_t shown_count = 0;
  for (std::size_t i = 0; i < count; ++i) {
    if (items[i].menu_only) {
      layout.overflow.push_back(static_cast<std::uint8_t>(i));
    } else {
      shown[i] = true;
      ++shown_count;
    }
  }
  const auto row_width = [&]() {
    float width = 0.0f;
    std::size_t placed = 0;
    for (std::size_t i = 0; i < count; ++i) {
      if (shown[i]) {
        width += ToolbarItemWidth(items[i]);
        ++placed;
      }
    }
    if (!layout.overflow.empty()) {
      width += ui::kGlyphButtonWidth;
      ++placed;
    }
    return width + ui::kGapS * static_cast<float>(placed > 0 ? placed - 1 : 0);
  };
  while (shown_count > 0 && row_width() > available.w) {
    const std::optional<std::size_t> victim = NextToOverflow(items, shown);
    if (!victim.has_value()) {
      break;
    }
    shown[*victim] = false;
    --shown_count;
    layout.overflow.push_back(static_cast<std::uint8_t>(*victim));
  }
  const float row = row_width();
  if (row > available.w) {
    return layout;
  }
  const float top = available.y + std::max(0.0f, (available.h - ui::kControlHeight) * 0.5f);
  const float height = std::min(ui::kControlHeight, available.h);
  std::optional<std::size_t> first_primary;
  for (std::size_t i = 0; i < count; ++i) {
    if (shown[i] && items[i].kind == ToolbarItemKind::Primary) {
      first_primary = i;
      break;
    }
  }
  float x = available.x + available.w - row;
  const auto place_overflow_button = [&]() {
    layout.overflow_button = SDL_FRect{x, top, ui::kGlyphButtonWidth, height};
    x += ui::kGlyphButtonWidth + ui::kGapS;
  };
  for (std::size_t i = 0; i < count; ++i) {
    if (!shown[i]) {
      continue;
    }
    if (!layout.overflow.empty() && first_primary == i) {
      place_overflow_button();
    }
    const float width = ToolbarItemWidth(items[i]);
    layout.placed.push_back(PlacedToolbarItem{static_cast<std::uint8_t>(i), SDL_FRect{x, top, width, height}});
    x += width + ui::kGapS;
  }
  if (!layout.overflow.empty() && !first_primary.has_value()) {
    place_overflow_button();
  }
  return layout;
}

std::optional<std::size_t> ToolbarLayout::ItemAt(float x, float y) const {
  for (const PlacedToolbarItem& entry : placed) {
    if (Contains(entry.rect, x, y)) {
      return entry.item;
    }
  }
  return std::nullopt;
}

bool ToolbarLayout::OverflowButtonContains(float x, float y) const {
  return Contains(overflow_button, x, y);
}

std::optional<ActionId> ToolbarLayout::HitTest(std::span<const ToolbarItem> items, float x, float y) const {
  const std::optional<std::size_t> item = ItemAt(x, y);
  if (!item.has_value() || *item >= items.size() || !items[*item].enabled) {
    return std::nullopt;
  }
  return items[*item].action;
}

std::optional<SDL_FRect> ToolbarLayout::ControlAt(std::span<const ToolbarItem> items, float x, float y) const {
  if (OverflowButtonContains(x, y)) {
    return overflow_button;
  }
  if (const std::optional<std::size_t> item = ItemAt(x, y); item.has_value() && *item < items.size() &&
                                                             items[*item].enabled) {
    return RectOf(*item);
  }
  return std::nullopt;
}

float ToolbarLayout::LeftEdge(float empty_edge) const {
  float left = empty_edge;
  for (const PlacedToolbarItem& entry : placed) {
    left = std::min(left, entry.rect.x);
  }
  return overflow_button.w > 0.0f ? std::min(left, overflow_button.x) : left;
}

std::optional<SDL_FRect> ToolbarLayout::RectOf(std::size_t item) const {
  for (const PlacedToolbarItem& entry : placed) {
    if (entry.item == item) {
      return entry.rect;
    }
  }
  return std::nullopt;
}

}
