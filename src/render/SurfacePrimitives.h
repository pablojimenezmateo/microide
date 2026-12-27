#pragma once

#include "render/ClipStableLine.h"
#include "render/DevicePixelSnap.h"
#include "render/DrawRecorder.h"
#include "render/PaintElement.h"
#include "render/Theme.h"

#include <algorithm>
#include <array>

namespace microide::render {

enum class CardStyle {
  Raised,
  Overlay,
  Tooltip,
};

inline void SetDrawColor(SDL_Renderer* renderer, SDL_Color color) {
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->SetColor(color);
    return;
  }
  SDL_SetRenderDrawBlendMode(
      renderer, color.a == SDL_ALPHA_OPAQUE ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);
}

inline void FillRect(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr || rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->Rect(renderer, DrawRecorder::Op::Fill, rect, color);
    return;
  }
  NotePaint(renderer, rect);
  SetDrawColor(renderer, color);
  SDL_RenderFillRect(renderer, &rect);
}

struct HairlineRing {
  std::array<SDL_FRect, 4> edges{};
  int count = 0;
};

inline HairlineRing HairlineRingOf(SDL_Renderer* renderer, const SDL_FRect& rect) {
  const SDL_FPoint scale = RendererDeviceScale(renderer);
  const int left = DevicePixelOf(rect.x, scale.x);
  const int top = DevicePixelOf(rect.y, scale.y);
  const int width = std::max(1, DevicePixelOf(rect.x + rect.w, scale.x) - left);
  const int height = std::max(1, DevicePixelOf(rect.y + rect.h, scale.y) - top);
  HairlineRing ring;
  ring.edges[ring.count++] = LogicalRectOfDevicePixels(left, top, width, 1, scale);
  if (height > 1) {
    ring.edges[ring.count++] = LogicalRectOfDevicePixels(left, top + height - 1, width, 1, scale);
  }
  if (height > 2) {
    ring.edges[ring.count++] = LogicalRectOfDevicePixels(left, top + 1, 1, height - 2, scale);
    if (width > 1) {
      ring.edges[ring.count++] = LogicalRectOfDevicePixels(left + width - 1, top + 1, 1, height - 2, scale);
    }
  }
  return ring;
}

inline void OutlineRect(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr || rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->Rect(renderer, DrawRecorder::Op::Outline, rect, color);
    return;
  }
  NotePaint(renderer, rect);
  SetDrawColor(renderer, color);
  const HairlineRing ring = HairlineRingOf(renderer, rect);
  SDL_RenderFillRects(renderer, ring.edges.data(), ring.count);
}

inline SDL_FRect HairlineOf(SDL_Renderer* renderer, const SDL_FRect& slot) {
  const SDL_FPoint scale = RendererDeviceScale(renderer);
  const int left = DevicePixelOf(slot.x, scale.x);
  const int top = DevicePixelOf(slot.y, scale.y);
  if (slot.w >= slot.h) {
    const int length = std::max(1, DevicePixelOf(slot.x + slot.w, scale.x) - left);
    return LogicalRectOfDevicePixels(left, top, length, 1, scale);
  }
  const int length = std::max(1, DevicePixelOf(slot.y + slot.h, scale.y) - top);
  return LogicalRectOfDevicePixels(left, top, 1, length, scale);
}

inline void FillHairline(SDL_Renderer* renderer, const SDL_FRect& slot, SDL_Color color) {
  if (renderer == nullptr || slot.w <= 0.0f || slot.h <= 0.0f) {
    return;
  }
  FillRect(renderer, HairlineOf(renderer, slot), color);
}

inline void FillRectInDrawColor(SDL_Renderer* renderer, const SDL_FRect& rect) {
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->RectInDrawColor(renderer, DrawRecorder::Op::Fill, rect);
    return;
  }
  NotePaint(renderer, rect);
  SDL_RenderFillRect(renderer, &rect);
}

inline void FillRectsInDrawColor(SDL_Renderer* renderer, const SDL_FRect* rects, int count) {
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    for (int i = 0; i < count; ++i) {
      recorder->RectInDrawColor(renderer, DrawRecorder::Op::Fill, rects[i]);
    }
    return;
  }
  if (PaintOverrunRecordingEnabled()) {
    for (int i = 0; i < count; ++i) {
      NotePaint(renderer, rects[i]);
    }
  }
  SDL_RenderFillRects(renderer, rects, count);
}

inline void OutlineRectInDrawColor(SDL_Renderer* renderer, const SDL_FRect& rect) {
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->RectInDrawColor(renderer, DrawRecorder::Op::Outline, rect);
    return;
  }
  NotePaint(renderer, rect);
  const HairlineRing ring = HairlineRingOf(renderer, rect);
  SDL_RenderFillRects(renderer, ring.edges.data(), ring.count);
}

template <typename PointOf>
inline SDL_FRect BoundsOf(int count, PointOf&& point_of) {
  if (count <= 0) {
    return SDL_FRect{};
  }
  SDL_FPoint low = point_of(0);
  SDL_FPoint high = low;
  for (int i = 1; i < count; ++i) {
    const SDL_FPoint p = point_of(i);
    low = SDL_FPoint{std::min(low.x, p.x), std::min(low.y, p.y)};
    high = SDL_FPoint{std::max(high.x, p.x), std::max(high.y, p.y)};
  }
  return SDL_FRect{low.x, low.y, high.x - low.x + 1.0f, high.y - low.y + 1.0f};
}

inline void DrawPolyline(SDL_Renderer* renderer, const SDL_FPoint* points, int count) {
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->Shape(renderer, DrawRecorder::Op::Polyline, BoundsOf(count, [points](int i) { return points[i]; }),
                    DrawContentHash(points, sizeof(SDL_FPoint) * static_cast<std::size_t>(std::max(count, 0))));
    return;
  }
  if (PaintOverrunRecordingEnabled()) {
    NotePaint(renderer, BoundsOf(count, [points](int i) { return points[i]; }));
  }
  if (!RendererWalksLinesByPixel(renderer)) {
    SDL_RenderLines(renderer, points, count);
    return;
  }
  const SDL_Rect bounds = DrawableBounds(renderer);
  for (int i = 1; i < count; ++i) {
    ForEachLinePixelBatch(bounds, points[i - 1], points[i],
                          i == 1 ? LineStart::Drawn : LineStart::SharedWithTheLineBefore,
                          [renderer](const SDL_FPoint* batch, int size) { SDL_RenderPoints(renderer, batch, size); });
  }
}

inline void DrawGeometry(SDL_Renderer* renderer, SDL_Texture* texture, const SDL_Vertex* vertices, int vertex_count,
                         const int* indices, int index_count) {
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    std::uint64_t content = static_cast<std::uint64_t>(vertex_count);
    for (int i = 0; i < vertex_count; ++i) {
      content = content * 0x9E3779B97F4A7C15ull + DrawContentHash(&vertices[i].position, sizeof(SDL_FPoint));
      content = content * 0x9E3779B97F4A7C15ull + DrawContentHash(&vertices[i].color, sizeof(SDL_FColor));
    }
    recorder->Shape(renderer, DrawRecorder::Op::Geometry, BoundsOf(vertex_count, [vertices](int i) { return vertices[i].position; }),
                    content);
    return;
  }
  if (PaintOverrunRecordingEnabled()) {
    NotePaint(renderer, BoundsOf(vertex_count, [vertices](int i) { return vertices[i].position; }));
  }
  SDL_RenderGeometry(renderer, texture, vertices, vertex_count, indices, index_count);
}

inline void DrawTexture(SDL_Renderer* renderer, SDL_Texture* texture, const SDL_FRect* source,
                        const SDL_FRect& destination) {
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->Shape(renderer, DrawRecorder::Op::Texture, destination, 0);
    return;
  }
  NotePaint(renderer, destination);
  SDL_RenderTexture(renderer, texture, source, &destination);
}

inline SDL_Color CardBackground(const Theme& theme, CardStyle style) {
  switch (style) {
    case CardStyle::Overlay:
      return theme.overlay_background;
    case CardStyle::Tooltip:
    case CardStyle::Raised:
    default:
      return theme.surface_raised;
  }
}

inline void DrawCardFrame(SDL_Renderer* renderer,
                          const Theme& theme,
                          const SDL_FRect& rect,
                          CardStyle style) {
  FillRect(renderer, rect, CardBackground(theme, style));
  OutlineRect(renderer, rect, theme.border);
}

inline SDL_FRect DrawTitledCardFrame(SDL_Renderer* renderer,
                                     const Theme& theme,
                                     const SDL_FRect& rect,
                                     float header_height,
                                     CardStyle style) {
  DrawCardFrame(renderer, theme, rect, style);
  const SDL_FRect header = SDL_FRect{rect.x, rect.y, rect.w, std::max(0.0f, header_height)};
  FillRect(renderer, header, theme.chrome_background);
  FillHairline(renderer, SDL_FRect{header.x, header.y + header.h - 1.0f, header.w, 1.0f}, theme.border);
  return header;
}

}
