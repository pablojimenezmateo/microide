#pragma once

#include <SDL3/SDL.h>

#include <array>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/render/PreparedFrameState.h"

namespace microide::workspace {

void PaintMarkdownViews(SDL_Renderer* renderer,
                        const std::array<PreparedFrameState::MarkdownViewPaint, kMaxEditorGroups>& views,
                        const render::Theme& theme, const render::TextRenderer& ui, const render::TextRenderer& code);

}
