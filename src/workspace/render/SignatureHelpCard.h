#pragma once

#include <SDL3/SDL.h>

#include <cstddef>

#include "workspace/render/HoverCardPaint.h"
#include "workspace/render/MarkdownHoverCard.h"

namespace microide::workspace {

struct SignatureHelpView;

inline constexpr std::size_t kSignatureHelpMaxSignatureLines = 3;
inline constexpr std::size_t kSignatureHelpMaxDocLines = 2;

SDL_FPoint MeasureSignatureHelpCard(const SignatureHelpView& view, const HoverCardFonts& fonts, float max_width);
void LayOutSignatureHelpCard(const SignatureHelpView& view, const HoverCardFonts& fonts, const render::Theme& theme,
                             const SDL_FRect& rect, CardPaint& card);

}
