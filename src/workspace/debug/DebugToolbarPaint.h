#pragma once

#include <SDL3/SDL.h>

#include <cstdint>

#include "render/Theme.h"
#include "workspace/render/PreparedFrameState.h"

namespace microide::workspace {

enum class DebugToolbarStyle : std::uint8_t {
  Floating,
  PaneHeader,
};

void PaintDebugToolbarButtons(SDL_Renderer* renderer, const render::Theme& theme,
                              const PreparedFrameState::DebugToolbarPaint& toolbar, DebugToolbarStyle style);

}
