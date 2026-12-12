#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/EmptyStateRow.h"

namespace microide::workspace {

void PaintEmptyStateRow(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text_renderer,
                        const EmptyStateRowLayout& layout, const EmptyStateRow& row, bool action_hovered,
                        SDL_Color background);

struct EmptyStateOffer {
  ActionId action{};
  std::string_view label;
};

void PrepareEmptyState(PreparedEmptyState& out, const SDL_FRect& area, std::string_view sentence,
                       std::optional<EmptyStateOffer> offer, const render::TextRenderer& text_renderer,
                       const std::function<bool(const SDL_FRect&)>& pointer_over);

std::uint64_t EmptyStateFingerprint(const PreparedEmptyState& prepared, std::uint64_t style);

void PaintPreparedEmptyState(SDL_Renderer* renderer, const render::Theme& theme,
                             const render::TextRenderer& text_renderer, const PreparedEmptyState& prepared,
                             SDL_Color background);

}
