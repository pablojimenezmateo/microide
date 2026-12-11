#pragma once

#include <SDL3/SDL.h>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/render/PreparedFrameState.h"

namespace microide::workspace {

void PaintPromptDialog(SDL_Renderer* renderer, const SDL_FRect& full,
                       const PreparedFrameState::PromptDialogPaint& prompt, const render::Theme& theme,
                       const render::TextRenderer& text_renderer);

void PaintDirtyPromptDialog(SDL_Renderer* renderer, const SDL_FRect& full,
                            const PreparedFrameState::PromptDialogPaint& dirty, const render::Theme& theme,
                            const render::TextRenderer& text_renderer);

}
