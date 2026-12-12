#pragma once

#include <SDL3/SDL.h>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/render/RenderViewModelBuilder.h"

namespace microide::workspace {

void PaintOverlaySurface(SDL_Renderer* renderer, const SDL_FRect& backdrop, const OverlaySurfaceViewModel& overlay_vm,
                         const PreparedFrameState::OverlayPointerPaint& pointer, const render::Theme& theme,
                         const render::TextRenderer& text_renderer);

void PaintFindWidget(SDL_Renderer* renderer, const OverlayFindWidgetViewModel& fw_vm,
                     const PreparedFrameState::FindWidgetPointerPaint& pointer, const render::Theme& theme,
                     const render::TextRenderer& text_renderer);

}
