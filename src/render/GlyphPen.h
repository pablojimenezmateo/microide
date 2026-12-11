#pragma once

#include <SDL3/SDL.h>

#include "render/ClipStableLine.h"
#include "render/DevicePixelSnap.h"
#include "render/DrawRecorder.h"
#include "render/SurfacePrimitives.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace microide::render {

class GlyphPen {
 public:
  GlyphPen(SDL_Renderer* renderer, SDL_Color color)
      : renderer_(renderer),
        color_(color),
        scale_(RendererDeviceScale(renderer)),
        stroke_(StrokeDevicePixels(std::min(scale_.x, scale_.y))) {}

  GlyphPen(const GlyphPen&) = delete;
  GlyphPen& operator=(const GlyphPen&) = delete;

  ~GlyphPen() { Flush(); }

  [[nodiscard]] int StrokePixels() const { return stroke_; }

  void Line(float x1, float y1, float x2, float y2) {
    if (Recorded(DrawRecorder::Op::Line, SDL_FRect{std::min(x1, x2), std::min(y1, y2), std::abs(x2 - x1) + 1.0f,
                                                   std::abs(y2 - y1) + 1.0f})) {
      return;
    }
    const int dx1 = X(x1);
    const int dy1 = Y(y1);
    const int dx2 = X(x2);
    const int dy2 = Y(y2);
    if (dy1 == dy2) {
      Stamp(std::min(dx1, dx2), dy1, std::abs(dx2 - dx1) + stroke_, stroke_);
      return;
    }
    if (dx1 == dx2) {
      Stamp(dx1, std::min(dy1, dy2), stroke_, std::abs(dy2 - dy1) + stroke_);
      return;
    }
    ForEachLinePixel(dx1, dy1, dx2, dy2, [this](int x, int y) { Stamp(x, y, stroke_, stroke_); });
  }

  void Span(float left, float right, float y) { Line(left, y, right, y); }

  void Point(float x, float y) {
    if (Recorded(DrawRecorder::Op::Fill, SDL_FRect{x, y, 1.0f, 1.0f})) {
      return;
    }
    Stamp(X(x), Y(y), stroke_, stroke_);
  }

  void Dot(float cx, float cy) {
    if (Recorded(DrawRecorder::Op::Fill, SDL_FRect{std::floor(cx) - 1.0f, std::floor(cy) - 1.0f, 2.0f, 2.0f})) {
      return;
    }
    Stamp(X(std::floor(cx) - 1.0f), Y(std::floor(cy) - 1.0f), 2 * stroke_, 2 * stroke_);
  }

  void Fill(const SDL_FRect& area) {
    if (area.w <= 0.0f || area.h <= 0.0f || Recorded(DrawRecorder::Op::Fill, area)) {
      return;
    }
    const int left = X(area.x);
    const int top = Y(area.y);
    Stamp(left, top, std::max(1, X(area.x + area.w) - left), std::max(1, Y(area.y + area.h) - top));
  }

  void FillRow(float left, float right, float y) { Fill(SDL_FRect{left, y, right - left + 1.0f, 1.0f}); }

  void Outline(const SDL_FRect& rect) {
    if (Recorded(DrawRecorder::Op::Outline, rect)) {
      return;
    }
    const int left = X(rect.x);
    const int top = Y(rect.y);
    const int right = std::max(left, X(rect.x + rect.w - 1.0f));
    const int bottom = std::max(top, Y(rect.y + rect.h - 1.0f));
    const int width = right - left + stroke_;
    Stamp(left, top, width, stroke_);
    if (bottom > top) {
      Stamp(left, bottom, width, stroke_);
    }
    const int inner_top = top + stroke_;
    const int inner_height = bottom - inner_top;
    if (inner_height > 0) {
      Stamp(left, inner_top, stroke_, inner_height);
      if (right > left) {
        Stamp(right, inner_top, stroke_, inner_height);
      }
    }
  }

  void Arc(float cx, float cy, float radius, float start_rad, float end_rad) {
    if (radius <= 0.0f) {
      return;
    }
    if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
      recorder->SetColor(color_);
      recorder->Shape(renderer_, DrawRecorder::Op::Geometry,
                      SDL_FRect{cx - radius, cy - radius, 2.0f * radius + 1.0f, 2.0f * radius + 1.0f},
                      std::bit_cast<std::uint32_t>(start_rad) |
                          (static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(end_rad)) << 32U));
      return;
    }
    const float device_radius = radius * std::max(scale_.x, scale_.y);
    const float sweep = std::fabs(end_rad - start_rad);
    constexpr int kMaxSamples = 320;
    const int count = std::min(kMaxSamples, std::max(12, static_cast<int>(sweep * device_radius * 2.0f) + 2));
    for (int i = 0; i < count; ++i) {
      const float t = static_cast<float>(i) / static_cast<float>(count - 1);
      const float angle = start_rad + (end_rad - start_rad) * t;
      Stamp(static_cast<int>(std::floor((cx + radius * std::cos(angle)) * scale_.x)),
            static_cast<int>(std::floor((cy + radius * std::sin(angle)) * scale_.y)), stroke_, stroke_);
    }
  }

 private:
  [[nodiscard]] int X(float logical) const { return DevicePixelOf(logical, scale_.x); }
  [[nodiscard]] int Y(float logical) const { return DevicePixelOf(logical, scale_.y); }

  bool Recorded(DrawRecorder::Op op, const SDL_FRect& extent) {
    DrawRecorder* recorder = ActiveDrawRecorder();
    if (recorder == nullptr) [[likely]] {
      return false;
    }
    recorder->Rect(renderer_, op, extent, color_);
    return true;
  }

  void Stamp(int x, int y, int w, int h) {
    if (used_ == batch_.size()) {
      Flush();
    }
    batch_[used_++] = LogicalRectOfDevicePixels(x, y, w, h, scale_);
  }

  void Flush() {
    if (used_ > 0) {
      SetDrawColor(renderer_, color_);
      FillRectsInDrawColor(renderer_, batch_.data(), static_cast<int>(used_));
      used_ = 0;
    }
  }

  SDL_Renderer* renderer_ = nullptr;
  SDL_Color color_{};
  SDL_FPoint scale_{1.0f, 1.0f};
  int stroke_ = 1;
  std::array<SDL_FRect, 64> batch_{};
  std::size_t used_ = 0;
};

}
