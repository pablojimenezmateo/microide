#pragma once

#include <SDL3/SDL.h>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/render/PreparedFrameState.h"

namespace microide::workspace {

SDL_FRect DebugSectionHeaderGlyphRect(const SDL_FRect& header);

void PaintDebugSectionHeader(SDL_Renderer* renderer, const render::Theme& theme,
                             const render::TextRenderer& text_renderer, const DebugSectionHeaderPaint& header);

void PaintDebugPaneHeader(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text_renderer,
                          const PreparedFrameState::DebugToolbarPaint& toolbar, const DebugPaneStatusPaint& status);

}
