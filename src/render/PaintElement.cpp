#include "render/PaintElement.h"

#include <execinfo.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "render/DevicePixelSnap.h"
#include "render/SurfacePrimitives.h"

namespace microide::render {
namespace {

bool InitialRecording() {
  const char* value = std::getenv("MICROIDE_QA_VERIFY_REDRAW");
  return value != nullptr && value[0] != '\0' && value[0] != '0';
}

bool& RecordingFlag() {
  static bool enabled = InitialRecording();
  return enabled;
}

thread_local PaintElement* t_innermost = nullptr;
thread_local PaintPassScope* t_pass = nullptr;
thread_local std::vector<PaintOverrun> t_overruns;

std::vector<void*> CallerStack() {
  constexpr int kFrames = 16;
  std::vector<void*> frames(kFrames);
  frames.resize(static_cast<std::size_t>(std::max(0, ::backtrace(frames.data(), kFrames))));
  return frames;
}

bool Contains(const SDL_Rect& outer, const SDL_Rect& inner) {
  return inner.x >= outer.x && inner.y >= outer.y && inner.x + inner.w <= outer.x + outer.w &&
         inner.y + inner.h <= outer.y + outer.h;
}

SDL_Rect DevicePixelsLit(const SDL_FRect& logical, SDL_FPoint scale) {
  const auto first_centre = [](float edge) { return static_cast<int>(std::ceil(edge - 0.5f - kSnapEdgeNoise)); };
  const int left = first_centre(logical.x * scale.x);
  const int top = first_centre(logical.y * scale.y);
  return SDL_Rect{left, top, first_centre((logical.x + logical.w) * scale.x) - left,
                  first_centre((logical.y + logical.h) * scale.y) - top};
}

}

bool PaintOverrunRecordingEnabled() { return RecordingFlag(); }

void SetPaintOverrunRecording(bool enabled) { RecordingFlag() = enabled; }

void NotePaint(SDL_Renderer* renderer, const SDL_FRect& logical) {
  if (!RecordingFlag()) {
    return;
  }
  if (t_pass != nullptr) {
    t_pass->Check(renderer, logical);
  }
  if (t_innermost == nullptr) {
    return;
  }
  const SDL_Rect drawn = SnapToDevicePixels(renderer, logical);
  if (drawn.w == 0 || drawn.h == 0 || Contains(t_innermost->snapped(), drawn)) {
    return;
  }
  const SDL_FPoint scale = device_pixel_snap_detail::DeviceScale(renderer);
  if (Contains(DevicePixelsLit(t_innermost->logical(), scale), DevicePixelsLit(logical, scale))) {
    return;
  }
  const std::string_view name = t_innermost->name();
  if (std::none_of(t_overruns.begin(), t_overruns.end(),
                   [name](const PaintOverrun& seen) { return seen.element == name; })) {
    t_overruns.push_back(PaintOverrun{std::string(name), t_innermost->snapped(), drawn, t_innermost->logical(), logical,
                                      scale, std::string(), CallerStack()});
  }
}

std::vector<PaintOverrun> TakePaintOverruns() {
  std::vector<PaintOverrun> taken;
  taken.swap(t_overruns);
  return taken;
}

PaintPassScope::PaintPassScope(SDL_Renderer* renderer, std::string_view name, Covers covers, const void* context,
                               Describe describe)
    : covers_(covers), describe_(describe), context_(context), parent_(t_pass) {
  (void)renderer;
  if (RecordingFlag()) {
    name_ = "pass:";
    name_ += name;
    t_pass = this;
  }
}

PaintPassScope::~PaintPassScope() {
  if (t_pass == this) {
    t_pass = parent_;
  }
}

void PaintPassScope::Check(SDL_Renderer* renderer, const SDL_FRect& logical) const {
  SDL_FRect visible = logical;
  const auto intersect = [&visible](const SDL_FRect& with) {
    SDL_FRect both{};
    if (!SDL_GetRectIntersectionFloat(&visible, &with, &both)) {
      return false;
    }
    visible = both;
    return true;
  };
  if (t_innermost != nullptr && !intersect(t_innermost->logical())) {
    return;
  }
  if (int width = 0, height = 0; SDL_GetCurrentRenderOutputSize(renderer, &width, &height)) {
    const SDL_FPoint scale = device_pixel_snap_detail::DeviceScale(renderer);
    if (scale.x > 0.0f && scale.y > 0.0f &&
        !intersect(SDL_FRect{0.0f, 0.0f, static_cast<float>(width) / scale.x, static_cast<float>(height) / scale.y})) {
      return;
    }
  }
  if (SDL_RenderClipEnabled(renderer)) {
    SDL_Rect clip{};
    if (SDL_GetRenderClipRect(renderer, &clip) &&
        !intersect(SDL_FRect{static_cast<float>(clip.x), static_cast<float>(clip.y), static_cast<float>(clip.w),
                             static_cast<float>(clip.h)})) {
      return;
    }
  }
  const SDL_FRect interior{visible.x + kSnapEdgeNoise, visible.y + kSnapEdgeNoise, visible.w - 2.0f * kSnapEdgeNoise,
                          visible.h - 2.0f * kSnapEdgeNoise};
  if (interior.w <= 0.0f || interior.h <= 0.0f ||
      covers_(context_, interior, device_pixel_snap_detail::DeviceScale(renderer))) {
    return;
  }
  if (std::none_of(t_overruns.begin(), t_overruns.end(),
                   [this](const PaintOverrun& seen) { return seen.element == name_; })) {
    t_overruns.push_back(PaintOverrun{name_, SDL_Rect{}, SnapToDevicePixels(renderer, visible), SDL_FRect{}, visible,
                                      device_pixel_snap_detail::DeviceScale(renderer),
                                      describe_ != nullptr ? describe_(context_) : std::string(), CallerStack()});
  }
}

PaintElement::PaintElement(SDL_Renderer* renderer, const SDL_FRect& rect, std::string_view name,
                           std::optional<SDL_Color> opaque_background)
    : logical_(rect),
      snapped_(SnapToDevicePixels(renderer, rect)),
      name_(name),
      parent_(t_innermost),
      clip_(renderer, snapped_) {
  t_innermost = this;
  if (opaque_background.has_value()) {
    FillRect(renderer, rect, *opaque_background);
  }
}

PaintElement::~PaintElement() {
  t_innermost = parent_;
}

}
