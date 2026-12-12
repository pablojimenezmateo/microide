#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cmath>

#include "render/GlyphPen.h"

namespace microide::render {

inline void DrawBoltGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  GlyphPen pen(renderer, color);
  const SDL_FPoint c{std::floor(rect.x + rect.w * 0.5f), std::floor(rect.y + rect.h * 0.5f)};
  constexpr std::array<std::array<float, 2>, 11> kSpans{{
      {1.0f, 3.0f},
      {0.0f, 2.0f},
      {-1.0f, 1.0f},
      {-2.0f, 0.0f},
      {-3.0f, 3.0f},
      {0.0f, 2.0f},
      {-1.0f, 1.0f},
      {-1.0f, 0.0f},
      {-2.0f, -1.0f},
      {-2.0f, -2.0f},
      {-3.0f, -3.0f},
  }};
  float y = c.y - 5.0f;
  for (const std::array<float, 2>& span : kSpans) {
    pen.FillRow(c.x + span[0], c.x + span[1], y);
    y += 1.0f;
  }
}

}
