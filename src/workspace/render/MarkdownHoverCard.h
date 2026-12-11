#pragma once

#include <SDL3/SDL.h>

#include <string_view>

#include "workspace/render/HoverCardPaint.h"

namespace microide::workspace {

struct HoverPresentation;

struct HoverCardFonts {
  const render::TextRenderer& ui;
  const render::TextRenderer& code;
};

SDL_FPoint MeasureMarkdownHoverCard(const HoverPresentation& hover, const HoverCardFonts& fonts, float max_width);
void LayOutMarkdownHoverCard(const HoverPresentation& hover, const HoverCardFonts& fonts, const render::Theme& theme,
                             const SDL_FRect& rect, CardPaint& card);

}
