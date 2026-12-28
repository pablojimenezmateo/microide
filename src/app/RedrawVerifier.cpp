#include "app/RedrawVerifier.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "util/TraceFlags.h"

namespace microide::app {

namespace {

bool Diffable(const SDL_Surface* surface) {
  return surface != nullptr && SDL_BYTESPERPIXEL(surface->format) == 4 && !SDL_MUSTLOCK(surface);
}

render::PixelImageView View(const SDL_Surface* surface) {
  return render::PixelImageView{static_cast<const std::uint8_t*>(surface->pixels), surface->w,
                                surface->h, surface->pitch};
}

bool SameImageLayout(const SDL_Surface* a, const SDL_Surface* b) {
  return Diffable(a) && Diffable(b) && a->format == b->format && a->w == b->w && a->h == b->h;
}

SDL_Rect DevicePixelsOf(const SDL_FRect& rect, float scale, const SDL_Surface* within) {
  const float factor = scale > 0.0f ? scale : 1.0f;
  const int left = std::clamp(static_cast<int>(std::floor(rect.x * factor)), 0, within->w);
  const int top = std::clamp(static_cast<int>(std::floor(rect.y * factor)), 0, within->h);
  const int right = std::clamp(static_cast<int>(std::ceil((rect.x + rect.w) * factor)), left, within->w);
  const int bottom = std::clamp(static_cast<int>(std::ceil((rect.y + rect.h) * factor)), top, within->h);
  return SDL_Rect{left, top, right - left, bottom - top};
}

bool PixelsDifferIn(const SDL_Surface* a, const SDL_Surface* b, const SDL_Rect& area) {
  const std::size_t row_bytes = static_cast<std::size_t>(area.w) * 4;
  for (int y = area.y; y < area.y + area.h; ++y) {
    const auto* row_a = static_cast<const std::uint8_t*>(a->pixels) + static_cast<std::size_t>(y) * a->pitch +
                        static_cast<std::size_t>(area.x) * 4;
    const auto* row_b = static_cast<const std::uint8_t*>(b->pixels) + static_cast<std::size_t>(y) * b->pitch +
                        static_cast<std::size_t>(area.x) * 4;
    if (std::memcmp(row_a, row_b, row_bytes) != 0) {
      return true;
    }
  }
  return false;
}

bool AnyIntersects(std::span<const SDL_FRect> rects, const SDL_FRect& rect) {
  return std::any_of(rects.begin(), rects.end(),
                     [&rect](const SDL_FRect& other) { return SDL_HasRectIntersectionFloat(&other, &rect); });
}

bool ShowsOneColourOnly(SDL_Surface* scene) {
  constexpr int kSameColourTolerance = 4;
  const auto* rows = static_cast<const Uint8*>(scene->pixels);
  for (int y = 0; y < scene->h; ++y) {
    const Uint8* row = rows + static_cast<std::ptrdiff_t>(y) * scene->pitch;
    for (int byte = 0; byte < scene->w * SDL_BYTESPERPIXEL(scene->format); ++byte) {
      if (std::abs(row[byte] - rows[byte % SDL_BYTESPERPIXEL(scene->format)]) > kSameColourTolerance) {
        return false;
      }
    }
  }
  return true;
}

bool SameRect(const SDL_FRect& a, const SDL_FRect& b) {
  return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

}

std::string FormatOverdamageReport(const SDL_FRect& rect, std::size_t frames, const VerifiedFrameInfo& frame) {
  char report[256];
  std::snprintf(report, sizeof(report), "QA-OVERDAMAGE frame=%llu reason=%s frames=%zu rect=%d,%d,%d,%d scale=%g",
                static_cast<unsigned long long>(frame.frame_index), frame.reason != nullptr ? frame.reason : "?",
                frames, static_cast<int>(std::floor(rect.x)), static_cast<int>(std::floor(rect.y)),
                static_cast<int>(std::ceil(rect.w)), static_cast<int>(std::ceil(rect.h)),
                static_cast<double>(frame.scale));
  return report;
}

std::string FormatStaleFrameReport(const render::PixelDiffResult& diff,
                                   const VerifiedFrameInfo& frame) {
  char head[256];
  std::snprintf(head, sizeof(head),
                "QA-STALE frame=%llu reason=%s pixels=%zu bbox=%d,%d,%d,%d first=%d,%d clips=",
                static_cast<unsigned long long>(frame.frame_index),
                frame.reason != nullptr ? frame.reason : "?", diff.count, diff.min_x, diff.min_y,
                diff.box_width, diff.box_height, diff.first_x, diff.first_y);
  std::string report(head);
  bool first = true;
  for (const SDL_Rect& clip : frame.clips) {
    char rect[64];
    std::snprintf(rect, sizeof(rect), "%s%d,%d,%d,%d", first ? "" : ";", clip.x, clip.y, clip.w,
                  clip.h);
    report += rect;
    first = false;
  }
  if (first) {
    report += "none";
  }
  char scale[32];
  std::snprintf(scale, sizeof(scale), " scale=%g", static_cast<double>(frame.scale));
  report += scale;
  return report;
}

void RedrawVerifier::Configure(bool enabled) {
  enabled_ = enabled;
  if (!enabled_) {
    Destroy();
  }
}

void RedrawVerifier::ForgetScene() {
  previous_scene_.reset();
  unchanged_damage_.clear();
}

void RedrawVerifier::ObserveScene(render::SurfacePtr scene, const VerifiedFrameInfo& frame) {
  std::vector<UnchangedDamage> unchanged;
  if (SameImageLayout(previous_scene_.get(), scene.get())) {
    for (const SDL_FRect& rect : frame.damage) {
      const SDL_Rect area = DevicePixelsOf(rect, frame.scale, scene.get());
      if (area.w <= 0 || area.h <= 0 || PixelsDifferIn(previous_scene_.get(), scene.get(), area) ||
          AnyIntersects(frame.changed_draws, rect) || AnyIntersects(frame.occluders, rect)) {
        continue;
      }
      const auto before = std::find_if(unchanged_damage_.begin(), unchanged_damage_.end(),
                                       [&rect](const UnchangedDamage& seen) { return SameRect(seen.rect, rect); });
      const std::size_t frames = (before != unchanged_damage_.end() ? before->frames : 0) + 1;
      if (std::none_of(unchanged.begin(), unchanged.end(),
                       [&rect](const UnchangedDamage& seen) { return SameRect(seen.rect, rect); })) {
        unchanged.push_back(UnchangedDamage{rect, frames});
        if (frames == kOverdamageFrames && !ShowsOneColourOnly(scene.get())) {
          ++overdamage_count_;
          last_overdamage_report_ = FormatOverdamageReport(rect, frames, frame);
          SDL_Log("%s", last_overdamage_report_.c_str());
        }
      }
    }
  }
  unchanged_damage_ = std::move(unchanged);
  previous_scene_ = std::move(scene);
}

bool RedrawVerifier::BindReference(SDL_Renderer* renderer, const RenderPresentation& presentation) {
  if (!reference_.Ensure(renderer, presentation) ||
      !SDL_SetRenderTarget(renderer, reference_.texture())) {
    return false;
  }
  reference_.ApplyRenderTargetPresentation(renderer);
  SDL_SetRenderClipRect(renderer, nullptr);
  return true;
}

std::optional<render::PixelDiffResult> RedrawVerifier::CompareWithReference(
    SDL_Renderer* renderer,
    SDL_Texture* scene,
    SDL_Surface* retained,
    const VerifiedFrameInfo& frame) {
  SDL_SetRenderClipRect(renderer, nullptr);
  const render::SurfacePtr reference(SDL_RenderReadPixels(renderer, nullptr));
  SDL_SetRenderTarget(renderer, scene);
  std::optional<render::PixelDiffResult> result;
  if (Diffable(retained) && Diffable(reference.get()) && retained->format == reference->format) {
    result = render::DiffPixels(View(retained), View(reference.get()));
    ++verified_frame_count_;
    if (frame.clips.empty()) {
      ++undamaged_frame_count_;
    }
    if (!result->identical()) {
      ++stale_frame_count_;
      last_report_ = FormatStaleFrameReport(*result, frame);
      SDL_Log("%s", last_report_.c_str());
      if (!dump_directory_.empty() && stale_frame_count_ <= kMaxDumpedFrames) {
        const std::string stem =
            dump_directory_ + "/frame-" + std::to_string(frame.frame_index);
        (void)SDL_SaveBMP(retained, (stem + "-retained.bmp").c_str());
        (void)SDL_SaveBMP(reference.get(), (stem + "-reference.bmp").c_str());
      }
    }
  }
  return result;
}

}
