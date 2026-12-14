#include "workspace/SidebarRail.h"

#include <algorithm>
#include <array>

#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"

namespace microide::workspace {

namespace {

constexpr std::array<SidebarMode, 7> kRailPlaceModes{
    SidebarMode::Tree,     SidebarMode::Search, SidebarMode::Git,   SidebarMode::Outline,
    SidebarMode::Problems, SidebarMode::Tests,  SidebarMode::Notes,
};

constexpr float kDividerBand = 2.0f * ui::kGapS + 1.0f;

}

std::span<const SidebarMode> RailPlaceModes() {
  return kRailPlaceModes;
}

SidebarRailLayout ComputeSidebarRail(const SDL_FRect& rail,
                                     std::span<const SidebarViewInfo> ordered_views,
                                     std::string_view active_view_id, bool dock_item) {
  SidebarRailLayout layout;
  layout.rail = rail;
  for (const SidebarViewInfo& view : ordered_views) {
    if (view.id == active_view_id) {
      layout.title = view.label;
    }
  }
  if (const SidebarViewSpec* spec = FindBuiltinSidebarView(active_view_id); layout.title.empty() && spec != nullptr) {
    layout.title = spec->label;
  }
  util::InlineVector<RailItem, kMaxRailViews> ranked;
  std::size_t places = 0;
  const auto listed = [&](std::string_view id) {
    return std::ranges::any_of(ordered_views, [id](const SidebarViewInfo& view) { return view.id == id; });
  };
  for (const SidebarMode mode : kRailPlaceModes) {
    if (const SidebarViewSpec* spec = FindBuiltinSidebarView(mode); spec != nullptr && listed(spec->id)) {
      ranked.push_back(RailItem{.kind = RailItemKind::Place, .view_id = spec->id, .label = spec->label, .mode = mode});
      ++places;
    }
  }
  for (const SidebarViewInfo& view : ordered_views) {
    if (view.mode == SidebarMode::Plugin && ranked.size() < ranked.capacity()) {
      ranked.push_back(RailItem{.kind = RailItemKind::Plugin, .view_id = view.id, .label = view.label, .mode = view.mode});
    }
  }
  const float item_height = ui::kRailItemHeight;
  const SidebarViewSpec* dock_spec = dock_item ? FindBuiltinSidebarView(SidebarMode::Agents) : nullptr;
  const std::optional<RailItem> dock =
      dock_spec != nullptr ? std::optional<RailItem>(RailItem{.kind = RailItemKind::Dock,
                                                              .view_id = dock_spec->id,
                                                              .label = dock_spec->label,
                                                              .mode = SidebarMode::Agents})
                           : std::nullopt;
  if (rail.w <= 0.0f || rail.h < item_height) {
    for (const RailItem& item : ranked) {
      layout.overflow.push_back(item);
    }
    if (dock.has_value()) {
      layout.overflow.push_back(*dock);
    }
    return layout;
  }
  const bool dock_fits = dock.has_value() && rail.h >= 3.0f * item_height;
  const float list_room = rail.h - (dock_fits ? 2.0f : 1.0f) * item_height;
  const auto needed = [&](std::size_t shown, bool overflow) {
    const bool divider = shown > places;
    return static_cast<float>(shown + (overflow ? 1 : 0)) * item_height + (divider ? kDividerBand : 0.0f);
  };
  std::size_t shown = ranked.size();
  bool overflow = false;
  while (shown > 0 && needed(shown, overflow) > list_room) {
    --shown;
    overflow = true;
  }
  const RailItem settings{.kind = RailItemKind::Settings,
                          .label = kRailSettingsLabel,
                          .rect = SDL_FRect{rail.x, rail.y + rail.h - item_height, rail.w, item_height}};
  if (overflow && needed(shown, true) > list_room) {
    for (const RailItem& item : ranked) {
      layout.overflow.push_back(item);
    }
    if (dock.has_value()) {
      layout.overflow.push_back(*dock);
    }
    RailItem settings_in_menu = settings;
    settings_in_menu.rect = SDL_FRect{};
    layout.overflow.push_back(settings_in_menu);
    layout.items.push_back(RailItem{.kind = RailItemKind::Overflow, .label = kRailOverflowLabel, .rect = settings.rect});
    return layout;
  }
  float y = rail.y;
  for (std::size_t i = 0; i < ranked.size(); ++i) {
    RailItem item = ranked[i];
    if (i >= shown) {
      layout.overflow.push_back(item);
      continue;
    }
    if (i == places) {
      layout.divider = SDL_FRect{rail.x + ui::kGapM, y + ui::kGapS, rail.w - 2.0f * ui::kGapM, 1.0f};
      y += kDividerBand;
    }
    item.rect = SDL_FRect{rail.x, y, rail.w, item_height};
    layout.items.push_back(item);
    y += item_height;
  }
  if (overflow) {
    layout.items.push_back(RailItem{.kind = RailItemKind::Overflow,
                                    .label = kRailOverflowLabel,
                                    .rect = SDL_FRect{rail.x, y, rail.w, item_height}});
  }
  if (dock_fits) {
    RailItem placed = *dock;
    placed.rect = SDL_FRect{rail.x, settings.rect.y - item_height, rail.w, item_height};
    layout.items.push_back(placed);
  } else if (dock.has_value()) {
    layout.overflow.push_back(*dock);
  }
  layout.items.push_back(settings);
  return layout;
}

std::optional<std::size_t> SidebarRailLayout::ItemAt(float x, float y) const {
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (Contains(items[i].rect, x, y)) {
      return i;
    }
  }
  return std::nullopt;
}

const RailItem* SidebarRailLayout::FindView(std::string_view view_id) const {
  for (const RailItem& item : items) {
    if (!view_id.empty() && item.view_id == view_id) {
      return &item;
    }
  }
  return nullptr;
}

}
