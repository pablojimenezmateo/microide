#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "util/InlineVector.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

struct SidebarViewInfo;

enum class RailItemKind : std::uint8_t {
  Place,
  Plugin,
  Overflow,
  Dock,
  Settings,
};

struct RailItem {
  RailItemKind kind = RailItemKind::Place;
  std::string_view view_id;
  std::string_view label;
  SidebarMode mode = SidebarMode::None;
  SDL_FRect rect{};
};

inline constexpr std::size_t kMaxRailViews = 24;
inline constexpr std::size_t kMaxRailItems = kMaxRailViews + 3;

struct SidebarRailLayout {
  SDL_FRect rail{};
  util::InlineVector<RailItem, kMaxRailItems> items;
  util::InlineVector<RailItem, kMaxRailViews + 2> overflow;
  SDL_FRect divider{};
  std::string_view title;

  std::optional<std::size_t> ItemAt(float x, float y) const;
  const RailItem* FindView(std::string_view view_id) const;
};

inline constexpr std::string_view kRailOverflowLabel = "More Views";
inline constexpr std::string_view kRailSettingsLabel = "Settings";

std::span<const SidebarMode> RailPlaceModes();

SidebarRailLayout ComputeSidebarRail(const SDL_FRect& rail,
                                     std::span<const SidebarViewInfo> ordered_views,
                                     std::string_view active_view_id, bool dock_item);

}
