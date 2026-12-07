#pragma once

#include <SDL3/SDL.h>

#include "render/DevicePixelSnap.h"

#include <algorithm>
#include <cmath>

namespace microide::render {

inline SDL_Rect AlignClipToDevicePixels(SDL_Renderer* renderer, const SDL_Rect& rect) {
  return SnapToDevicePixels(renderer, SDL_FRect{static_cast<float>(rect.x), static_cast<float>(rect.y),
                                                static_cast<float>(rect.w), static_cast<float>(rect.h)});
}

inline SDL_Rect NarrowToCurrentClip(SDL_Renderer* renderer, const SDL_Rect& requested) {
  const SDL_Rect clip = AlignClipToDevicePixels(renderer, requested);
  if (!SDL_RenderClipEnabled(renderer)) {
    return clip;
  }
  SDL_Rect outer{};
  SDL_GetRenderClipRect(renderer, &outer);
  SDL_Rect narrowed{};
  if (!SDL_GetRectIntersection(&outer, &clip, &narrowed)) {
    return SDL_Rect{outer.x, outer.y, 0, 0};
  }
  return narrowed;
}

class ScopedRenderClip {
 public:
  ScopedRenderClip(SDL_Renderer* renderer, const SDL_FRect& pane)
      : ScopedRenderClip(renderer, SDL_Rect{static_cast<int>(std::floor(pane.x)),
                                            static_cast<int>(std::floor(pane.y)),
                                            static_cast<int>(std::ceil(pane.w)),
                                            static_cast<int>(std::ceil(pane.h))}) {}
  ScopedRenderClip(SDL_Renderer* renderer, const SDL_Rect& clip) : renderer_(renderer) {
    had_clip_ = SDL_RenderClipEnabled(renderer_);
    if (had_clip_) {
      SDL_GetRenderClipRect(renderer_, &previous_clip_);
    }
    const SDL_Rect narrowed = NarrowToCurrentClip(renderer_, clip);
    SDL_SetRenderClipRect(renderer_, &narrowed);
  }

  ~ScopedRenderClip() {
    if (had_clip_) {
      SDL_SetRenderClipRect(renderer_, &previous_clip_);
    } else {
      SDL_SetRenderClipRect(renderer_, nullptr);
    }
  }

  ScopedRenderClip(const ScopedRenderClip&) = delete;
  ScopedRenderClip& operator=(const ScopedRenderClip&) = delete;

 private:
  SDL_Renderer* renderer_;
  bool had_clip_ = false;
  SDL_Rect previous_clip_{};
};

}
