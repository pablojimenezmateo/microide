#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "util/InlineVector.h"
#include "workspace/actions/WorkspaceActionTypes.h"

namespace microide::workspace {

enum class ToolbarItemKind : std::uint8_t {
  Primary,
  Glyph,
  Toggle,
  Text,
};

enum class ToolbarGlyph : std::uint8_t {
  None,
  Back,
  ChevronUp,
  ChevronDown,
  ChevronRight,
  Check,
  Close,
  Collapse,
  Comment,
  Discard,
  Ellipsis,
  Plus,
  Replace,
  ReplaceAll,
  Sync,
};

struct ToolbarItem {
  ActionId action{};
  ToolbarGlyph glyph = ToolbarGlyph::None;
  std::string_view label;
  std::string_view arg;
  float label_width = 0.0f;
  std::uint8_t rank = 0;
  ToolbarItemKind kind = ToolbarItemKind::Glyph;
  bool enabled = true;
  bool toggled = false;
  bool menu_only = false;
};

inline constexpr std::size_t kMaxToolbarItems = 16;

struct PlacedToolbarItem {
  std::uint8_t item = 0;
  SDL_FRect rect{};
};

struct ToolbarMenuButton {
  ToolbarGlyph glyph = ToolbarGlyph::Ellipsis;
  std::string_view tooltip = "More Actions";
};

struct ToolbarLayout {
  util::InlineVector<PlacedToolbarItem, kMaxToolbarItems> placed;
  util::InlineVector<std::uint8_t, kMaxToolbarItems> overflow;
  SDL_FRect overflow_button{};
  ToolbarMenuButton menu_button;

  bool HasOverflow() const { return !overflow.empty(); }
  std::optional<std::size_t> ItemAt(float x, float y) const;
  bool OverflowButtonContains(float x, float y) const;
  std::optional<ActionId> HitTest(std::span<const ToolbarItem> items, float x, float y) const;
  std::optional<SDL_FRect> RectOf(std::size_t item) const;
  std::optional<SDL_FRect> ControlAt(std::span<const ToolbarItem> items, float x, float y) const;
  float LeftEdge(float empty_edge) const;
};

float ToolbarItemWidth(const ToolbarItem& item);

ToolbarLayout LayoutToolbar(const SDL_FRect& available, std::span<const ToolbarItem> items);

}
