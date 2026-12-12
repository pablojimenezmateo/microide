#pragma once

#include <SDL3/SDL.h>

#include "render/Theme.h"
#include "workspace/render/PreparedFrameState.h"

namespace microide::workspace {

void PaintDebugToolbarButtons(SDL_Renderer* renderer, const render::Theme& theme,
                              const PreparedFrameState::DebugToolbarPaint& toolbar);

}
