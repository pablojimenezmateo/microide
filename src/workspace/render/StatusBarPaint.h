#pragma once

#include <SDL3/SDL.h>

#include <functional>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/render/PreparedFrameState.h"

namespace microide::workspace {

void SettleStatusBarSegments(PreparedFrameState& frame, const render::Theme& theme,
                             const render::TextRenderer& text_renderer,
                             const std::function<bool(const SDL_FRect&)>& pointer_over);

void PaintStatusBar(SDL_Renderer* renderer, const PreparedFrameState& frame, const render::Theme& theme,
                    const render::TextRenderer& text_renderer);

}
