#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "util/InlineVector.h"
#include "workspace/ToolbarLayout.h"
#include "workspace/render/DerivedDamage.h"

namespace microide::workspace {

struct ToolbarButtonPaint {
  SDL_FRect rect{};
  ToolbarGlyph glyph = ToolbarGlyph::None;
  ToolbarItemKind kind = ToolbarItemKind::Glyph;
  std::string_view label;
  bool enabled = true;
  bool hovered = false;
  bool active = false;
};

inline constexpr std::size_t kMaxToolbarButtons = kMaxToolbarItems + 1;

void PrepareToolbarPaint(util::InlineVector<ToolbarButtonPaint, kMaxToolbarButtons>& paint,
                         const ToolbarLayout& layout,
                         std::span<const ToolbarItem> items,
                         const std::function<bool(const SDL_FRect&)>& pointer_over,
                         bool overflow_menu_open);

void PrepareToolbarPaint(util::InlineVector<ToolbarButtonPaint, kMaxToolbarButtons>& paint,
                         const ToolbarLayout& layout,
                         std::span<const ToolbarItem> items,
                         const std::optional<SDL_FPoint>& pointer,
                         bool overflow_menu_open);

SDL_FPoint SmallestButtonHolding(ToolbarGlyph glyph);

std::uint64_t ToolbarButtonFingerprint(const ToolbarButtonPaint& button, std::uint64_t style);

void AppendToolbarUnits(std::vector<DerivedDamage::Unit>& units,
                        const ToolbarLayout& layout,
                        std::span<const ToolbarItem> items,
                        const std::optional<SDL_FPoint>& pointer,
                        bool overflow_menu_open,
                        std::uint64_t style);

void PaintToolbarButton(SDL_Renderer* renderer,
                        const ToolbarButtonPaint& button,
                        const render::Theme& theme,
                        const render::TextRenderer& text_renderer);

void PaintToolbar(SDL_Renderer* renderer,
                  const ToolbarLayout& layout,
                  std::span<const ToolbarItem> items,
                  const std::optional<SDL_FPoint>& pointer,
                  bool overflow_menu_open,
                  const render::Theme& theme,
                  const render::TextRenderer& text_renderer);

}
