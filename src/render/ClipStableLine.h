#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

#include "render/DevicePixelSnap.h"
#include "render/DrawRecorder.h"
#include "render/PaintElement.h"
#include "render/RendererInfo.h"

namespace microide::render {

template <typename Visit>
inline void ForEachLinePixel(int x1, int y1, int x2, int y2, Visit&& visit) {
  const int dx = std::abs(x2 - x1);
  const int dy = std::abs(y2 - y1);
  const bool x_major = dx >= dy;
  const int count = (x_major ? dx : dy) + 1;
  int d = x_major ? 2 * dy - dx : 2 * dx - dy;
  const int dinc1 = x_major ? dy * 2 : dx * 2;
  const int dinc2 = x_major ? (dy - dx) * 2 : (dx - dy) * 2;
  int xinc1 = x_major ? 1 : 0;
  int xinc2 = 1;
  int yinc1 = x_major ? 0 : 1;
  int yinc2 = 1;
  if (x1 > x2) {
    xinc1 = -xinc1;
    xinc2 = -xinc2;
  }
  if (y1 > y2) {
    yinc1 = -yinc1;
    yinc2 = -yinc2;
  }
  int x = x1;
  int y = y1;
  for (int i = 0; i < count; ++i) {
    visit(x, y);
    if (d < 0) {
      d += dinc1;
      x += xinc1;
      y += yinc1;
    } else {
      d += dinc2;
      x += xinc2;
      y += yinc2;
    }
  }
}

inline void RenderClipStableLine(SDL_Renderer* renderer, float x1, float y1, float x2, float y2) {
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->RectInDrawColor(renderer, DrawRecorder::Op::Line, SDL_FRect{std::min(x1, x2), std::min(y1, y2),
                                                                 std::abs(x2 - x1) + 1.0f, std::abs(y2 - y1) + 1.0f});
    return;
  }
  NotePaint(renderer, SDL_FRect{std::min(x1, x2), std::min(y1, y2), std::abs(x2 - x1) + 1.0f,
                                std::abs(y2 - y1) + 1.0f});
  float scale_x = 1.0f;
  float scale_y = 1.0f;
  SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
  if (RendererIsGpu(renderer) || !SDL_GetRenderScale(renderer, &scale_x, &scale_y) || scale_x != 1.0f ||
      scale_y != 1.0f || !SDL_GetRenderLogicalPresentation(renderer, nullptr, nullptr, &mode) ||
      mode != SDL_LOGICAL_PRESENTATION_DISABLED) {
    SDL_RenderLine(renderer, x1, y1, x2, y2);
    return;
  }
  std::array<SDL_FPoint, 64> batch{};
  std::size_t used = 0;
  if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) || !std::isfinite(y2)) {
    return;
  }
  const auto pixel_of = [](float coordinate) {
    return static_cast<int>(std::floor(std::clamp(coordinate, -kSnapCoordinateLimit, kSnapCoordinateLimit)));
  };
  ForEachLinePixel(pixel_of(x1), pixel_of(y1), pixel_of(x2), pixel_of(y2),
                   [&](int x, int y) {
                     batch[used++] = SDL_FPoint{static_cast<float>(x), static_cast<float>(y)};
                     if (used == batch.size()) {
                       SDL_RenderPoints(renderer, batch.data(), static_cast<int>(used));
                       used = 0;
                     }
                   });
  if (used > 0) {
    SDL_RenderPoints(renderer, batch.data(), static_cast<int>(used));
  }
}

}
