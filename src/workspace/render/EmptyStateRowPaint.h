#pragma once

#include <SDL3/SDL.h>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/EmptyStateRow.h"

namespace microide::workspace {

void PaintEmptyStateRow(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text_renderer,
                        const EmptyStateRowLayout& layout, const EmptyStateRow& row, bool action_hovered,
                        SDL_Color background);

}
