#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "render/DevicePixelSnap.h"
#include "render/DrawRecorder.h"
#include "render/PaintElement.h"
#include "render/RendererInfo.h"

namespace microide::render {

struct LineSteps {
  std::int64_t first = 0;
  std::int64_t count = 0;
};

inline LineSteps LineStepsAcross(int x1, int y1, int x2, int y2, const SDL_Rect& bounds) {
  const std::int64_t dx = std::abs(static_cast<std::int64_t>(x2) - x1);
  const std::int64_t dy = std::abs(static_cast<std::int64_t>(y2) - y1);
  const bool x_major = dx >= dy;
  const std::int64_t from = x_major ? x1 : y1;
  const std::int64_t to = x_major ? x2 : y2;
  const std::int64_t low = x_major ? bounds.x : bounds.y;
  const std::int64_t high = low + (x_major ? bounds.w : bounds.h) - 1;
  if (high < low || std::max(from, to) < low || std::min(from, to) > high) {
    return {};
  }
  const std::int64_t entered = from <= to ? std::max(from, low) : std::min(from, high);
  const std::int64_t left = from <= to ? std::min(to, high) : std::max(to, low);
  return LineSteps{.first = std::abs(entered - from), .count = std::abs(left - entered) + 1};
}

template <typename Visit>
inline void ForEachLinePixel(int x1, int y1, int x2, int y2, LineSteps steps, Visit&& visit) {
  const std::int64_t dx = std::abs(static_cast<std::int64_t>(x2) - x1);
  const std::int64_t dy = std::abs(static_cast<std::int64_t>(y2) - y1);
  const bool x_major = dx >= dy;
  const std::int64_t major = x_major ? dx : dy;
  const std::int64_t minor = x_major ? dy : dx;
  const std::int64_t dinc1 = minor * 2;
  const std::int64_t dinc2 = (minor - major) * 2;
  const int major_step = (x_major ? x1 > x2 : y1 > y2) ? -1 : 1;
  const int minor_step = (x_major ? y1 > y2 : x1 > x2) ? -1 : 1;
  const std::int64_t walked = major == 0 ? 0 : 2 * minor * steps.first + major;
  const std::int64_t minor_moves = major == 0 ? 0 : walked / (2 * major);
  std::int64_t d = major == 0 ? 0 : walked % (2 * major) + dinc2;
  int along = (x_major ? x1 : y1) + major_step * static_cast<int>(steps.first);
  int across = (x_major ? y1 : x1) + minor_step * static_cast<int>(minor_moves);
  for (std::int64_t i = 0; i < steps.count; ++i) {
    visit(x_major ? along : across, x_major ? across : along);
    along += major_step;
    if (d < 0) {
      d += dinc1;
    } else {
      d += dinc2;
      across += minor_step;
    }
  }
}

template <typename Visit>
inline void ForEachLinePixel(int x1, int y1, int x2, int y2, Visit&& visit) {
  const std::int64_t dx = std::abs(static_cast<std::int64_t>(x2) - x1);
  const std::int64_t dy = std::abs(static_cast<std::int64_t>(y2) - y1);
  ForEachLinePixel(x1, y1, x2, y2, LineSteps{.first = 0, .count = std::max(dx, dy) + 1}, visit);
}

inline SDL_Rect DrawableBounds(SDL_Renderer* renderer) {
  SDL_Rect bounds{};
  if (!SDL_GetRenderViewport(renderer, &bounds)) {
    return {};
  }
  bounds.x = 0;
  bounds.y = 0;
  SDL_Rect clip{};
  if (SDL_RenderClipEnabled(renderer) && SDL_GetRenderClipRect(renderer, &clip)) {
    SDL_Rect both{};
    return SDL_GetRectIntersection(&bounds, &clip, &both) ? both : SDL_Rect{};
  }
  return bounds;
}

inline bool RendererWalksLinesByPixel(SDL_Renderer* renderer) {
  float scale_x = 1.0f;
  float scale_y = 1.0f;
  SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
  return !RendererIsGpu(renderer) && SDL_GetRenderScale(renderer, &scale_x, &scale_y) && scale_x == 1.0f &&
         scale_y == 1.0f && SDL_GetRenderLogicalPresentation(renderer, nullptr, nullptr, &mode) &&
         mode == SDL_LOGICAL_PRESENTATION_DISABLED;
}

enum class LineStart : std::uint8_t { Drawn, SharedWithTheLineBefore };

template <typename DrawPoints>
void ForEachLinePixelBatch(const SDL_Rect& bounds, SDL_FPoint from, SDL_FPoint to, LineStart start,
                           DrawPoints&& draw_points) {
  if (!std::isfinite(from.x) || !std::isfinite(from.y) || !std::isfinite(to.x) || !std::isfinite(to.y)) {
    return;
  }
  const auto pixel_of = [](float coordinate) {
    return static_cast<int>(std::floor(std::clamp(coordinate, -kSnapCoordinateLimit, kSnapCoordinateLimit)));
  };
  const int x1 = pixel_of(from.x);
  const int y1 = pixel_of(from.y);
  const int x2 = pixel_of(to.x);
  const int y2 = pixel_of(to.y);
  LineSteps steps = LineStepsAcross(x1, y1, x2, y2, bounds);
  if (start == LineStart::SharedWithTheLineBefore && steps.first == 0 && steps.count > 0) {
    ++steps.first;
    --steps.count;
  }
  std::array<SDL_FPoint, 64> batch{};
  std::size_t used = 0;
  ForEachLinePixel(x1, y1, x2, y2, steps, [&](int x, int y) {
    batch[used++] = SDL_FPoint{static_cast<float>(x), static_cast<float>(y)};
    if (used == batch.size()) {
      draw_points(batch.data(), static_cast<int>(used));
      used = 0;
    }
  });
  if (used > 0) {
    draw_points(batch.data(), static_cast<int>(used));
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
  if (!RendererWalksLinesByPixel(renderer)) {
    SDL_RenderLine(renderer, x1, y1, x2, y2);
    return;
  }
  ForEachLinePixelBatch(DrawableBounds(renderer), SDL_FPoint{x1, y1}, SDL_FPoint{x2, y2}, LineStart::Drawn,
                        [renderer](const SDL_FPoint* points, int count) { SDL_RenderPoints(renderer, points, count); });
}

}
