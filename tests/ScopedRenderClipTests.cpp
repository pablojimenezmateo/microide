#include "TestSupport.h"
#include "TestSupportSdl.h"
#include "render/ClipStableLine.h"
#include "render/DevicePixelSnap.h"
#include "render/PaintElement.h"
#include "render/SurfacePrimitives.h"
#include "render/ScopedRenderClip.h"
#include "support/SoftwareCanvas.h"
#include "workspace/render/PreparedFrameState.h"

#include <algorithm>
#include <cstdlib>
#include <random>
#include <utility>
#include <string>
#include <cmath>
#include <vector>

namespace microide::tests {
namespace {

bool SameRect(const SDL_Rect& lhs, const SDL_Rect& rhs) {
  return lhs.x == rhs.x && lhs.y == rhs.y && lhs.w == rhs.w && lhs.h == rhs.h;
}

SDL_Rect CurrentClip(SDL_Renderer* renderer) {
  SDL_Rect clip{};
  SDL_GetRenderClipRect(renderer, &clip);
  return clip;
}

void TestNarrowsToTheOuterClip() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(200, 100);
  SDL_Renderer* renderer = canvas.renderer();

  const SDL_Rect outer{10, 10, 50, 50};
  SDL_SetRenderClipRect(renderer, &outer);
  {
    const render::ScopedRenderClip inner(renderer, SDL_Rect{40, 0, 100, 30});
    Expect(SameRect(CurrentClip(renderer), SDL_Rect{40, 10, 20, 20}),
           "a nested clip is the intersection with the outer one");
  }
  Expect(SameRect(CurrentClip(renderer), outer), "leaving the scope restores the outer clip");

  {
    const render::ScopedRenderClip disjoint(renderer, SDL_Rect{120, 70, 30, 20});
    Expect(SDL_RenderClipEnabled(renderer) && CurrentClip(renderer).w == 0,
           "a nested clip outside the outer one clips everything, not nothing");
    SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
    const SDL_FRect fill{0.0f, 0.0f, 200.0f, 100.0f};
    SDL_RenderFillRect(renderer, &fill);
  }
  const SDL_Color pixel = canvas.PixelAt(130, 75);
  Expect(pixel.r != 255, "a draw under a disjoint nested clip must not reach the canvas");

  SDL_SetRenderClipRect(renderer, nullptr);
  {
    const render::ScopedRenderClip only(renderer, SDL_Rect{5, 6, 7, 8});
    Expect(SameRect(CurrentClip(renderer), SDL_Rect{5, 6, 7, 8}),
           "with no outer clip the scope's own clip applies as given");
  }
  Expect(!SDL_RenderClipEnabled(renderer), "and leaving it restores no clip at all");
}

void TestNarrowsInDevicePixelsAtAFractionalScale() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(300, 150);
  SDL_Renderer* renderer = canvas.renderer();
  Expect(SDL_SetRenderLogicalPresentation(renderer, 200, 100, SDL_LOGICAL_PRESENTATION_STRETCH),
         "the canvas takes a 1.5x logical presentation");
  const auto fill_red_under = [&](const SDL_Rect& outer, const SDL_Rect& inner) {
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_SetRenderClipRect(renderer, nullptr);
    SDL_RenderClear(renderer);
    SDL_SetRenderClipRect(renderer, &outer);
    {
      const render::ScopedRenderClip scope(renderer, inner);
      SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
      const SDL_FRect all{0.0f, 0.0f, 200.0f, 100.0f};
      SDL_RenderFillRect(renderer, &all);
    }
    SDL_SetRenderClipRect(renderer, nullptr);
  };
  const auto red = [&](int x, int y) { return canvas.PixelAt(x, y).r == 255; };

  fill_red_under(SDL_Rect{0, 0, 200, 23}, SDL_Rect{0, 11, 50, 80});
  Expect(red(10, 34), "the outer clip's last device row is painted under the nested clip");
  Expect(red(10, 17) && !red(10, 16), "and the nested clip's first, its edge (16.5) rounded to device row 17");
  Expect(!red(10, 35), "nothing past the outer clip (device row 35 on)");
  Expect(!red(10, 12), "nothing far above the nested clip");
  Expect(!red(80, 20), "nothing right of the nested clip (device column 75 on)");

  fill_red_under(SDL_Rect{0, 0, 200, 11}, SDL_Rect{0, 11, 50, 80});
  Expect(!red(10, 16) && !red(10, 17), "clips that only touch share no device row: nothing is painted");

  fill_red_under(SDL_Rect{0, 46, 200, 28}, SDL_Rect{0, 27, 50, 30});
  Expect(!red(10, 68), "nothing above the outer clip (device row 69 on)");
  Expect(red(10, 69) && red(10, 84), "and the rows the two share are painted");

  fill_red_under(SDL_Rect{0, 0, 200, 10}, SDL_Rect{0, 40, 50, 20});
  Expect(!red(10, 61) && !red(10, 5), "clips with no device row in common draw nothing");
}

void TestPartialAndFullFramesClipASurfaceAlikeAt125() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(250, 125);
  SDL_Renderer* renderer = canvas.renderer();
  Expect(SDL_SetRenderLogicalPresentation(renderer, 200, 100, SDL_LOGICAL_PRESENTATION_STRETCH),
         "the canvas takes a 1.25x logical presentation");
  const SDL_Rect sidebar{0, 10, 41, 80};
  const auto paint = [&](const SDL_Rect* damage) {
    SDL_SetRenderClipRect(renderer, nullptr);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    if (damage != nullptr) {
      const SDL_Rect aligned = render::AlignClipToDevicePixels(renderer, *damage);
      SDL_SetRenderClipRect(renderer, &aligned);
    }
    {
      const render::ScopedRenderClip scope(renderer, sidebar);
      SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
      const SDL_FRect all{0.0f, 0.0f, 200.0f, 100.0f};
      SDL_RenderFillRect(renderer, &all);
    }
    SDL_SetRenderClipRect(renderer, nullptr);
  };
  paint(nullptr);
  std::vector<bool> full;
  for (int x = 40; x < 70; ++x) {
    full.push_back(canvas.PixelAt(x, 60).r == 255);
  }
  const SDL_Rect damage{41, 20, 100, 50};
  paint(&damage);
  const SDL_Rect aligned = render::AlignClipToDevicePixels(renderer, damage);
  for (int x = 40; x < 70; ++x) {
    const bool in_damage = static_cast<float>(x) >= static_cast<float>(aligned.x) * 1.25f &&
                           static_cast<float>(x) < static_cast<float>(aligned.x + aligned.w) * 1.25f;
    if (in_damage) {
      Expect((canvas.PixelAt(x, 60).r == 255) == full[static_cast<std::size_t>(x - 40)],
             "device column " + std::to_string(x) + " is painted as the full frame paints it");
    }
  }
}

void TestAPaneClipReachesNoFurtherThanThePane() {
  EnsureDummySdlVideoInitialized();
  for (const float scale : {0.75f, 1.25f, 1.8f}) {
    const int logical_w = 400;
    const int logical_h = 300;
    const int device_w = static_cast<int>(std::lround(static_cast<float>(logical_w) * scale));
    const int device_h = static_cast<int>(std::lround(static_cast<float>(logical_h) * scale));
    SoftwareCanvas canvas(device_w, device_h);
    SDL_Renderer* renderer = canvas.renderer();
    Expect(SDL_SetRenderLogicalPresentation(renderer, logical_w, logical_h, SDL_LOGICAL_PRESENTATION_STRETCH),
           "the canvas takes a logical presentation");
    for (const float bottom : {201.0f, 202.5f, 203.0f}) {
      const SDL_FRect pane{37.0f, 41.0f, 101.0f, bottom - 41.0f};
      SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
      SDL_RenderClear(renderer);
      {
        const render::ScopedRenderClip scope(renderer, pane);
        SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
        const SDL_FRect beyond{0.0f, 0.0f, static_cast<float>(logical_w), static_cast<float>(logical_h)};
        SDL_RenderFillRect(renderer, &beyond);
      }
      const int pane_right = static_cast<int>(std::ceil((pane.x + pane.w) * scale));
      const int pane_bottom = static_cast<int>(std::ceil((pane.y + pane.h) * scale));
      int outside = 0;
      for (int y = 0; y < device_h; ++y) {
        for (int x = 0; x < device_w; ++x) {
          if (canvas.PixelAt(x, y).r == 255 && (x > pane_right || y > pane_bottom)) {
            ++outside;
          }
        }
      }
      Expect(outside == 0, "at " + std::to_string(scale) + " a pane ending at " + std::to_string(bottom) +
                               " paints " + std::to_string(outside) +
                               " device pixel(s) more than one past its own edge");
    }
  }
}

void TestAPaneClipKeepsEveryDevicePixelInsideThePane() {
  EnsureDummySdlVideoInitialized();
  for (const float scale : {1.0f, 1.25f, 1.8f}) {
    const int logical_w = 400;
    const int logical_h = 300;
    const int device_w = static_cast<int>(std::lround(static_cast<float>(logical_w) * scale));
    const int device_h = static_cast<int>(std::lround(static_cast<float>(logical_h) * scale));
    SoftwareCanvas canvas(device_w, device_h);
    SDL_Renderer* renderer = canvas.renderer();
    Expect(SDL_SetRenderLogicalPresentation(renderer, logical_w, logical_h, SDL_LOGICAL_PRESENTATION_STRETCH),
           "the canvas takes a logical presentation");
    for (const SDL_FRect pane : {SDL_FRect{37.889f, 41.556f, 100.0f, 60.0f}, SDL_FRect{37.5f, 41.5f, 100.6f, 60.6f},
                                 SDL_FRect{37.0f, 41.0f, 100.0f, 60.0f}}) {
      SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
      SDL_RenderClear(renderer);
      {
        const render::ScopedRenderClip scope(renderer, pane);
        SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
        const SDL_FRect beyond{0.0f, 0.0f, static_cast<float>(logical_w), static_cast<float>(logical_h)};
        SDL_RenderFillRect(renderer, &beyond);
      }
      const int first_x = static_cast<int>(std::ceil(pane.x * scale));
      const int first_y = static_cast<int>(std::ceil(pane.y * scale));
      const int end_x = static_cast<int>(std::floor((pane.x + pane.w) * scale));
      const int end_y = static_cast<int>(std::floor((pane.y + pane.h) * scale));
      int missing = 0;
      for (int y = first_y; y < end_y; ++y) {
        for (int x = first_x; x < end_x; ++x) {
          if (canvas.PixelAt(x, y).r != 255) {
            ++missing;
          }
        }
      }
      Expect(missing == 0, "at " + std::to_string(scale) + " a pane from " + std::to_string(pane.x) + "," +
                               std::to_string(pane.y) + " of " + std::to_string(pane.w) + "x" +
                               std::to_string(pane.h) + " clips away " + std::to_string(missing) +
                               " device pixel(s) that lie wholly inside it");
    }
  }
}

void TestAFractionalPaneClipsAlikeUnderAnyDamage() {
  EnsureDummySdlVideoInitialized();
  for (const float scale : {1.8f, 1.75f, 1.5f, 1.25f}) {
    const int logical_w = 711;
    const int logical_h = 400;
    const int device_w = static_cast<int>(std::lround(static_cast<float>(logical_w) * scale));
    const int device_h = static_cast<int>(std::lround(static_cast<float>(logical_h) * scale));
    SoftwareCanvas canvas(device_w, device_h);
    SDL_Renderer* renderer = canvas.renderer();
    Expect(SDL_SetRenderLogicalPresentation(renderer, logical_w, logical_h, SDL_LOGICAL_PRESENTATION_STRETCH),
           "the canvas takes a logical presentation");
    for (const float bottom : {189.0f, 188.556f, 189.444f, 190.2f}) {
      const SDL_FRect pane{384.889f, 50.556f, 326.111f, bottom - 50.556f};
      for (const SDL_Rect damage : {SDL_Rect{5, 135, 385, 61}, SDL_Rect{380, 150, 60, 45}, SDL_Rect{0, 180, 711, 20}}) {
        const auto paint = [&](const SDL_Rect* clip) {
          SDL_SetRenderClipRect(renderer, nullptr);
          SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
          SDL_RenderClear(renderer);
          if (clip != nullptr) {
            const SDL_Rect aligned = render::AlignClipToDevicePixels(renderer, *clip);
            SDL_SetRenderClipRect(renderer, &aligned);
          }
          {
            const render::ScopedRenderClip scope(renderer, pane);
            SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
            const SDL_FRect all{0.0f, 0.0f, static_cast<float>(logical_w), static_cast<float>(logical_h)};
            SDL_RenderFillRect(renderer, &all);
          }
          SDL_SetRenderClipRect(renderer, nullptr);
        };
        paint(nullptr);
        std::vector<bool> full(static_cast<std::size_t>(device_w * device_h));
        for (int y = 0; y < device_h; ++y) {
          for (int x = 0; x < device_w; ++x) {
            full[static_cast<std::size_t>(y * device_w + x)] = canvas.PixelAt(x, y).r == 255;
          }
        }
        paint(&damage);
        SDL_SetRenderClipRect(renderer, nullptr);
        const SDL_Rect aligned = render::AlignClipToDevicePixels(renderer, damage);
        const int x0 = static_cast<int>(std::floor(static_cast<float>(aligned.x) * scale));
        const int y0 = static_cast<int>(std::floor(static_cast<float>(aligned.y) * scale));
        const int x1 = x0 + static_cast<int>(std::ceil(static_cast<float>(aligned.w) * scale));
        const int y1 = y0 + static_cast<int>(std::ceil(static_cast<float>(aligned.h) * scale));
        int wrong = 0;
        std::string first;
        for (int y = std::max(0, y0); y < std::min(device_h, y1); ++y) {
          for (int x = std::max(0, x0); x < std::min(device_w, x1); ++x) {
            if ((canvas.PixelAt(x, y).r == 255) != full[static_cast<std::size_t>(y * device_w + x)]) {
              if (wrong++ == 0) {
                first = std::to_string(x) + "," + std::to_string(y);
              }
            }
          }
        }
        Expect(wrong == 0, "at " + std::to_string(scale) + " a pane ending at " + std::to_string(bottom) +
                               " under damage " + std::to_string(damage.x) + "," + std::to_string(damage.y) + " " +
                               std::to_string(damage.w) + "x" + std::to_string(damage.h) + " paints " +
                               std::to_string(wrong) + " device pixel(s) the full frame does not (first " + first +
                               ")");
      }
    }
  }
}

void TestAdjacentFillsTileASoftwareCanvasAtAFractionalScale() {
  EnsureDummySdlVideoInitialized();
  for (const float scale : {1.25f, 1.5f, 1.75f, 1.1f}) {
    const float logical_w = 965.0f;
    const int device_w = static_cast<int>(std::floor(logical_w * scale));
    SoftwareCanvas canvas(device_w, 4);
    SDL_Renderer* renderer = canvas.renderer();
    Expect(SDL_SetRenderScale(renderer, scale, scale), "the canvas takes a render scale");
    for (const float split : {730.0f, 677.0f, 448.4f, 101.3f}) {
      SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
      SDL_RenderClear(renderer);
      SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
      const SDL_FRect left{0.0f, 0.0f, split, 2.0f};
      SDL_RenderFillRect(renderer, &left);
      SDL_SetRenderDrawColor(renderer, 0, 255, 0, 255);
      const SDL_FRect right{split, 0.0f, logical_w - split, 2.0f};
      SDL_RenderFillRect(renderer, &right);
      int gaps = 0;
      int first_gap = -1;
      for (int x = 0; x < device_w; ++x) {
        const SDL_Color pixel = canvas.PixelAt(x, 1);
        if (pixel.r == 0 && pixel.g == 0) {
          first_gap = gaps++ == 0 ? x : first_gap;
        }
      }
      Expect(gaps == 0, "at " + std::to_string(scale) + " two fills meeting at " + std::to_string(split) +
                            " leave " + std::to_string(gaps) + " device column(s) of " + std::to_string(device_w) +
                            " unpainted (first " + std::to_string(first_gap) +
                            "): a fill ending at the window's edge must reach its last column (soak 5fbfb0050e96)");
    }
  }
}

void TestPartialAndFullFramesClipASurfaceAlikeAtWideGrids() {
  EnsureDummySdlVideoInitialized();
  for (const float scale : {1.1f, 1.65f, 1.3f}) {
    const int device_w = static_cast<int>(std::lround(200.0f * scale));
    const int device_h = static_cast<int>(std::lround(100.0f * scale));
    SoftwareCanvas canvas(device_w, device_h);
    SDL_Renderer* renderer = canvas.renderer();
    Expect(SDL_SetRenderLogicalPresentation(renderer, 200, 100, SDL_LOGICAL_PRESENTATION_STRETCH),
           "the canvas takes a logical presentation");
    for (const int edge : {41, 87, 174 / 2}) {
      const SDL_Rect sidebar{0, 10, edge, 80};
      const auto paint = [&](const SDL_Rect* damage) {
        SDL_SetRenderClipRect(renderer, nullptr);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        if (damage != nullptr) {
          const SDL_Rect aligned = render::AlignClipToDevicePixels(renderer, *damage);
          SDL_SetRenderClipRect(renderer, &aligned);
        }
        {
          const render::ScopedRenderClip scope(renderer, sidebar);
          SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
          const SDL_FRect all{0.0f, 0.0f, 200.0f, 100.0f};
          SDL_RenderFillRect(renderer, &all);
        }
        SDL_SetRenderClipRect(renderer, nullptr);
      };
      paint(nullptr);
      std::vector<bool> full;
      for (int x = 0; x < device_w; ++x) {
        full.push_back(canvas.PixelAt(x, device_h / 2).r == 255);
      }
      const SDL_Rect damage{edge, 20, 100, 50};
      paint(&damage);
      const SDL_Rect aligned = render::AlignClipToDevicePixels(renderer, damage);
      for (int x = 0; x < device_w; ++x) {
        const bool in_damage = static_cast<float>(x) >= std::floor(static_cast<float>(aligned.x) * scale) &&
                               static_cast<float>(x) < static_cast<float>(aligned.x + aligned.w) * scale;
        if (in_damage) {
          Expect((canvas.PixelAt(x, device_h / 2).r == 255) == full[static_cast<std::size_t>(x)],
                 "at " + std::to_string(scale) + "x, a sidebar ending at " + std::to_string(edge) +
                     ": device column " + std::to_string(x) + " is painted as the full frame paints it");
        }
      }
    }
  }
}


void TestSnapToDevicePixelsIsWholeIdempotentAndKeepsEmptyEmpty() {
  using microide::render::SnapToDevicePixels;
  const auto whole = [](int logical, float scale) {
    const float device = static_cast<float>(logical) * scale;
    return std::fabs(device - std::round(device)) < 1e-3f;
  };
  const float nan = std::nanf("");
  for (const float scale : {1.0f, 1.1f, 1.25f, 1.5f, 1.75f, 2.0f, 0.75f, 3.0f}) {
    const SDL_FPoint s{scale, scale};
    for (const SDL_FRect rect : {SDL_FRect{10.3f, 7.6f, 33.2f, 18.9f}, SDL_FRect{0.0f, 0.0f, 1.0f, 1.0f},
                                 SDL_FRect{-5.5f, 3.0f, 12.0f, 0.4f}, SDL_FRect{1437.0f, 59.0f, 6.0f, 339.0f}}) {
      const SDL_Rect snapped = SnapToDevicePixels(rect, s);
      const std::string at = " at scale " + std::to_string(scale);
      Expect(whole(snapped.x, scale) && whole(snapped.y, scale) && whole(snapped.x + snapped.w, scale) &&
                 whole(snapped.y + snapped.h, scale),
             "every edge is a whole device pixel" + at);
      Expect(snapped.x <= rect.x && snapped.y <= rect.y &&
                 static_cast<float>(snapped.x + snapped.w) >= rect.x + rect.w &&
                 static_cast<float>(snapped.y + snapped.h) >= rect.y + rect.h,
             "the snapped rect covers the rect" + at);
      const SDL_Rect twice = SnapToDevicePixels(
          SDL_FRect{static_cast<float>(snapped.x), static_cast<float>(snapped.y), static_cast<float>(snapped.w),
                    static_cast<float>(snapped.h)},
          s);
      Expect(SameRect(twice, snapped), "snapping twice is snapping once" + at);
    }
    for (const SDL_FRect empty : {SDL_FRect{5.0f, 5.0f, 0.0f, 10.0f}, SDL_FRect{5.0f, 5.0f, 10.0f, -1.0f},
                                  SDL_FRect{nan, 0.0f, 4.0f, 4.0f}, SDL_FRect{0.0f, 0.0f, nan, 4.0f}}) {
      Expect(SameRect(SnapToDevicePixels(empty, s), SDL_Rect{0, 0, 0, 0}),
             "an empty, inverted or NaN rect snaps to nothing at scale " + std::to_string(scale));
    }
  }
  const SDL_FPoint s{1.25f, 1.25f};
  const SDL_Rect track = SnapToDevicePixels(SDL_FRect{1695.0f, 812.0f, 10.0f, 124.0f}, s);
  const SDL_Rect thumb = SnapToDevicePixels(SDL_FRect{1695.0f, 882.857178f, 10.0f, 53.1428566f}, s);
  Expect(thumb.y + thumb.h <= track.y + track.h,
         "a rect ending on another's edge plus float noise snaps to that edge (thumb ends " +
             std::to_string(thumb.y + thumb.h) + ", track " + std::to_string(track.y + track.h) + ")");
}

void TestSnapToDevicePixelsKeepsARectFarOutsideInRange() {
  constexpr int kLimit = 1 << 24;
  const SDL_Rect far_right = render::SnapToDevicePixels(SDL_FRect{1.0e30f, -1.0e30f, 10.0f, 10.0f}, SDL_FPoint{1.0f, 1.0f});
  Expect(far_right.x > 0 && far_right.x <= kLimit && far_right.y < 0 && far_right.y >= -kLimit && far_right.w >= 1 &&
             far_right.h >= 1,
         "a rect far outside snaps to the edge of the snappable range, on its own side: " +
             std::to_string(far_right.x) + "," + std::to_string(far_right.y) + " " + std::to_string(far_right.w) +
             "x" + std::to_string(far_right.h));
  const SDL_Rect huge = render::SnapToDevicePixels(SDL_FRect{-5.0f, -5.0f, 1.0e30f, 3.0e9f}, SDL_FPoint{1.25f, 1.25f});
  Expect(huge.x <= -5 && huge.y <= -5 && huge.w > 0 && huge.w <= 2 * kLimit && huge.h > 0 && huge.h <= 2 * kLimit,
         "a rect of a huge size keeps its near edge and ends inside the range: " + std::to_string(huge.w) + "x" +
             std::to_string(huge.h));
}

void TestAClipStableLineAboveTheCanvasPaintsNoRowOfIt() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(40, 20);
  SDL_Renderer* renderer = canvas.renderer();
  SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
  SDL_RenderClear(renderer);
  SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
  render::RenderClipStableLine(renderer, 2.0f, -0.5f, 30.0f, -0.5f);
  render::RenderClipStableLine(renderer, -0.5f, 2.0f, -0.5f, 15.0f);
  render::RenderClipStableLine(renderer, 3.0f, 5.5f, 9.0f, 5.5f);
  int on_first_row = 0;
  int on_first_column = 0;
  for (int x = 0; x < 40; ++x) {
    on_first_row += canvas.PixelAt(x, 0).r == 255 ? 1 : 0;
  }
  for (int y = 0; y < 20; ++y) {
    on_first_column += canvas.PixelAt(0, y).r == 255 ? 1 : 0;
  }
  Expect(on_first_row == 0, "a line half a pixel above the canvas is on row -1, not row 0: " +
                                std::to_string(on_first_row) + " pixel(s)");
  Expect(on_first_column == 0, "a line half a pixel left of the canvas is on column -1, not column 0: " +
                                   std::to_string(on_first_column) + " pixel(s)");
  Expect(canvas.PixelAt(3, 5).r == 255 && canvas.PixelAt(9, 5).r == 255, "a line inside is on the row it starts in");
}

void TestALineIsWalkedOnlyAcrossTheBoundsAndKeepsItsPixels() {
  std::mt19937 rng(20261228u);
  const auto between = [&rng](int low, int high) {
    return low + static_cast<int>(rng() % static_cast<unsigned>(high - low + 1));
  };
  for (int round = 0; round < 2000; ++round) {
    const SDL_Rect bounds{between(-20, 20), between(-20, 20), between(0, 60), between(0, 60)};
    const int x1 = between(-300, 300);
    const int y1 = between(-300, 300);
    const int x2 = between(-300, 300);
    const int y2 = between(-300, 300);
    const bool x_major = std::abs(x2 - x1) >= std::abs(y2 - y1);
    const auto in_the_band = [&](int x, int y) {
      return x_major ? x >= bounds.x && x < bounds.x + bounds.w : y >= bounds.y && y < bounds.y + bounds.h;
    };
    std::vector<std::pair<int, int>> whole;
    render::ForEachLinePixel(x1, y1, x2, y2, [&](int x, int y) {
      if (in_the_band(x, y)) {
        whole.emplace_back(x, y);
      }
    });
    std::vector<std::pair<int, int>> across;
    const render::LineSteps steps = render::LineStepsAcross(x1, y1, x2, y2, bounds);
    render::ForEachLinePixel(x1, y1, x2, y2, steps, [&](int x, int y) { across.emplace_back(x, y); });
    if (across != whole || steps.count > std::max(bounds.w, bounds.h)) {
      Expect(false, "round " + std::to_string(round) + ": the walk across the bounds visits " +
                        std::to_string(across.size()) + " pixels, the whole line has " + std::to_string(whole.size()) +
                        " there");
      return;
    }
  }
}

void TestAClipStableLineFarLongerThanTheCanvasWalksOnlyTheCanvas() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(40, 20);
  SDL_Renderer* renderer = canvas.renderer();
  const int far = 1'000'000;
  const render::LineSteps steps = render::LineStepsAcross(-far, -far / 3, far, far / 3 + 17, SDL_Rect{0, 0, 40, 20});
  Expect(steps.count <= 40, "a line of two million pixels is walked for the canvas's forty columns: " +
                                std::to_string(steps.count));
  SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
  SDL_RenderClear(renderer);
  SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
  render::RenderClipStableLine(renderer, static_cast<float>(-far), static_cast<float>(-far / 3),
                               static_cast<float>(far), static_cast<float>(far / 3 + 17));
  int lit = 0;
  int expected = 0;
  bool same = true;
  render::ForEachLinePixel(-far, -far / 3, far, far / 3 + 17, [&](int x, int y) {
    if (x >= 0 && x < 40 && y >= 0 && y < 20) {
      ++expected;
      same = same && canvas.PixelAt(x, y).r == 255;
    }
  });
  for (int y = 0; y < 20; ++y) {
    for (int x = 0; x < 40; ++x) {
      lit += canvas.PixelAt(x, y).r == 255 ? 1 : 0;
    }
  }
  Expect(expected > 0 && same && lit == expected,
         "and it lights the pixels the whole line has on the canvas: " + std::to_string(lit) + " of " +
             std::to_string(expected));
  const SDL_Rect clip{10, 0, 5, 20};
  SDL_SetRenderClipRect(renderer, &clip);
  Expect(render::LineStepsAcross(-far, 3, far, 3, render::DrawableBounds(renderer)).count == 5,
         "under a clip it is walked for the clip's columns");
  SDL_SetRenderClipRect(renderer, nullptr);
}

void TestAClipAndItsExtentRoundAnEdgeAlike() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(100, 60);
  for (const float noise : {0.0f, 0.0005f, -0.0005f}) {
    const SDL_FRect pane{10.0f, 10.0f, 20.0f + noise, 20.0f + noise};
    const render::ScopedRenderClip clip(canvas.renderer(), pane);
    Expect(SameRect(CurrentClip(canvas.renderer()), render::SnapToDevicePixels(pane, SDL_FPoint{1.0f, 1.0f})),
           "a pane whose edge carries the noise of a division is clipped where its damage and extent end: " +
               std::to_string(CurrentClip(canvas.renderer()).w) + " wide");
  }
}

void TestADrawThatRoundsIntoItsElementIsNoOverrun() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(420, 420);
  SDL_Renderer* renderer = canvas.renderer();
  Expect(SDL_SetRenderScale(renderer, 1.05f, 1.05f), "the canvas takes a render scale");
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  const auto overran = [&](float height) {
    (void)render::TakePaintOverruns();
    const render::PaintElement row(renderer, SDL_FRect{44.0f, 122.0f, 133.714f, 18.0f}, "row");
    render::NotePaint(renderer, SDL_FRect{50.0f, 122.0f, 38.095f, height});
    return !render::TakePaintOverruns().empty();
  };
  const bool same_pixels = overran(19.0f / 1.05f);
  const bool one_row_more = overran(20.0f / 1.05f);
  render::SetPaintOverrunRecording(was);
  Expect(!same_pixels, "a line of 19 device rows in a row that has them is inside it");
  Expect(one_row_more, "and one device row more is not");
}

void TestAPaintElementClipsAndReportsADrawPastItsRect() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(100, 60);
  SDL_Renderer* renderer = canvas.renderer();
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  {
    const render::PaintElement tab(renderer, SDL_FRect{10.0f, 10.0f, 20.0f, 20.0f}, "tab:0/main.cpp",
                                   SDL_Color{0, 0, 255, 255});
    render::FillRect(renderer, SDL_FRect{12.0f, 12.0f, 10.0f, 10.0f}, SDL_Color{0, 255, 0, 255});
  }
  Expect(render::TakePaintOverruns().empty(), "a draw inside its element is no overrun");
  {
    const render::PaintElement tab(renderer, SDL_FRect{10.0f, 10.0f, 20.0f, 20.0f}, "tab:0/main.cpp");
    render::FillRect(renderer, SDL_FRect{10.0f, 10.0f, 21.0f, 20.0f}, SDL_Color{255, 0, 0, 255});
  }
  SDL_FlushRenderer(renderer);
  const std::vector<render::PaintOverrun> overruns = render::TakePaintOverruns();
  render::SetPaintOverrunRecording(was);
  Expect(overruns.size() == 1 && overruns.front().element == "tab:0/main.cpp" &&
             overruns.front().draw_rect.w == 21 && overruns.front().element_rect.w == 20,
         "a fill one pixel past its element is reported, naming it");
  Expect(!overruns.empty() && overruns.front().stack.size() >= 2,
         "with the stack of the draw that overran: a pass-level overrun names no element, and the soak "
         "could not tell which painter drew it");
  Expect(canvas.PixelAt(30, 15).r != 255, "and clipped: the pixel past the element is not drawn");
  Expect(canvas.PixelAt(29, 15).r == 255, "while the element's own last column is");
  Expect(canvas.PixelAt(25, 25).b == 255 || canvas.PixelAt(25, 25).r == 255,
         "an opaque element fills its rect first");
}
}

namespace {

bool CoversOnlyTheLeftEighty(const void*, const SDL_FRect& drawn, SDL_FPoint) {
  return drawn.x >= 0.0f && drawn.x + drawn.w <= 80.0f + 1.0f;
}

void TestAPassIsHeldToWhatItDrawsInsideTheWindow() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(100, 60);
  SDL_Renderer* renderer = canvas.renderer();
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  {
    const render::PaintPassScope pass(renderer, "editor", &CoversOnlyTheLeftEighty, nullptr);
    render::FillRect(renderer, SDL_FRect{0.0f, 0.0f, 100.0f, 10.0f}, SDL_Color{0, 255, 0, 255});
  }
  const std::vector<render::PaintOverrun> inside = render::TakePaintOverruns();
  {
    const render::PaintPassScope pass(renderer, "editor", &CoversOnlyTheLeftEighty, nullptr);
    render::FillRect(renderer, SDL_FRect{0.0f, 20.0f, 79.0f, 10.0f}, SDL_Color{0, 255, 0, 255});
    render::FillRect(renderer, SDL_FRect{100.0f, 20.0f, 30.0f, 10.0f}, SDL_Color{0, 255, 0, 255});
  }
  const std::vector<render::PaintOverrun> beyond = render::TakePaintOverruns();
  render::SetPaintOverrunRecording(was);
  Expect(inside.size() == 1, "a pass drawing over the window's last twenty columns, outside its extent, is reported");
  Expect(beyond.empty(), "but a draw past the window's edge paints nothing and is not an overrun");
}


std::vector<render::PaintOverrun> OverrunsOfAPassDrawing(SDL_Renderer* renderer, const SDL_FRect& extent,
                                                         const SDL_FRect& drawn) {
  workspace::PaintPassExtent pass_extent;
  pass_extent.Add(extent);
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  {
    const render::PaintPassScope pass(renderer, "editor", &workspace::PaintPassExtent::CoversThunk, &pass_extent);
    render::FillRect(renderer, drawn, SDL_Color{0, 255, 0, 255});
  }
  std::vector<render::PaintOverrun> overruns = render::TakePaintOverruns();
  render::SetPaintOverrunRecording(was);
  return overruns;
}

void TestAPassIsHeldToTheDevicePixelsItsExtentSnapsTo() {
  EnsureDummySdlVideoInitialized();
  {
    SoftwareCanvas canvas(1250, 500);
    Expect(SDL_SetRenderLogicalPresentation(canvas.renderer(), 1000, 400, SDL_LOGICAL_PRESENTATION_STRETCH),
           "the canvas should take a 1.25x presentation");
    const SDL_FRect pane{393.0f, 118.0f, 280.0f, 200.0f};
    Expect(OverrunsOfAPassDrawing(canvas.renderer(), pane, SDL_FRect{584.0f, 125.0f, 92.0f, 37.6f}).empty(),
           "at 1.25 a pane ending at 673 clips and damages through 676, so text drawn to 676 stays inside the pass");
    Expect(OverrunsOfAPassDrawing(canvas.renderer(), pane, SDL_FRect{584.0f, 125.0f, 93.0f, 10.0f}).size() == 1,
           "but a draw past 676 leaves what any clip of the pane repaints, and is an overrun");
  }
  {
    SoftwareCanvas canvas(200, 100);
    const SDL_FRect pane{10.0f, 10.0f, 80.0f, 20.0f};
    Expect(OverrunsOfAPassDrawing(canvas.renderer(), pane, SDL_FRect{10.0f, 10.0f, 80.0f, 20.0f}).empty(),
           "at scale 1 a draw filling the pane is inside it");
    Expect(OverrunsOfAPassDrawing(canvas.renderer(), pane, SDL_FRect{10.0f, 10.0f, 80.5f, 20.0f}).size() == 1,
           "and half a pixel past it reaches a device pixel no clip of the pane repaints");
  }
  for (const float scale : {1.0f, 1.25f, 1.5f, 1.75f, 2.0f}) {
    SoftwareCanvas canvas(static_cast<int>(std::ceil(200.0f * scale)), static_cast<int>(std::ceil(100.0f * scale)));
    Expect(SDL_SetRenderScale(canvas.renderer(), scale, scale), "the canvas should take its scale");
    const SDL_FRect strip{12.0f, 10.0f, 80.0f, 20.0f};
    const SDL_FRect hairline = render::HairlineOf(canvas.renderer(), SDL_FRect{strip.x, strip.y + strip.h - 1.0f,
                                                                               strip.w, 1.0f});
    const SDL_Rect below{0, static_cast<int>(strip.y + strip.h), 200, 40};
    const SDL_Rect right_of{static_cast<int>(strip.x + strip.w), 0, 40, 100};
    for (const SDL_Rect& damage : {below, right_of}) {
      Expect(SDL_SetRenderClipRect(canvas.renderer(), &damage), "the canvas should take a damage clip");
      Expect(OverrunsOfAPassDrawing(canvas.renderer(), SDL_FRect{}, hairline).empty(),
             "a hairline snapped to its strip's last device row draws nothing into damage that starts past the strip, "
             "so a pass with nothing to paint there is not overrun at " + std::to_string(scale));
    }
    Expect(SDL_SetRenderClipRect(canvas.renderer(), &below), "the canvas should take a damage clip");
    Expect(OverrunsOfAPassDrawing(canvas.renderer(), SDL_FRect{}, SDL_FRect{hairline.x, hairline.y + 1.0f, hairline.w,
                                                                          hairline.h}).size() == 1,
           "but a draw that reaches a device row of the damage is reported at " + std::to_string(scale));
  }
}

}

void RegisterScopedRenderClipTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ScopedRenderClip/NarrowsToTheOuterClip", TestNarrowsToTheOuterClip);
  AddTest(tests, "ScopedRenderClip/AClipAndItsExtentRoundAnEdgeAlike", TestAClipAndItsExtentRoundAnEdgeAlike);
  AddTest(tests, "ScopedRenderClip/ADrawThatRoundsIntoItsElementIsNoOverrun",
          TestADrawThatRoundsIntoItsElementIsNoOverrun);
  AddTest(tests, "ScopedRenderClip/SnapToDevicePixelsKeepsARectFarOutsideInRange",
          TestSnapToDevicePixelsKeepsARectFarOutsideInRange);
  AddTest(tests, "ScopedRenderClip/AClipStableLineAboveTheCanvasPaintsNoRowOfIt",
          TestAClipStableLineAboveTheCanvasPaintsNoRowOfIt);
  AddTest(tests, "ScopedRenderClip/ALineIsWalkedOnlyAcrossTheBoundsAndKeepsItsPixels",
          TestALineIsWalkedOnlyAcrossTheBoundsAndKeepsItsPixels);
  AddTest(tests, "ScopedRenderClip/AClipStableLineFarLongerThanTheCanvasWalksOnlyTheCanvas",
          TestAClipStableLineFarLongerThanTheCanvasWalksOnlyTheCanvas);
  AddTest(tests, "ScopedRenderClip/NarrowsInDevicePixelsAtAFractionalScale",
          TestNarrowsInDevicePixelsAtAFractionalScale);
  AddTest(tests, "ScopedRenderClip/PartialAndFullFramesClipASurfaceAlikeAtWideGrids",
          TestPartialAndFullFramesClipASurfaceAlikeAtWideGrids);
  AddTest(tests, "ScopedRenderClip/APaneClipKeepsEveryDevicePixelInsideThePane",
          TestAPaneClipKeepsEveryDevicePixelInsideThePane);
  AddTest(tests, "ScopedRenderClip/APaneClipReachesNoFurtherThanThePane",
          TestAPaneClipReachesNoFurtherThanThePane);
  AddTest(tests, "ScopedRenderClip/AdjacentFillsTileASoftwareCanvasAtAFractionalScale",
          TestAdjacentFillsTileASoftwareCanvasAtAFractionalScale);
  AddTest(tests, "ScopedRenderClip/AFractionalPaneClipsAlikeUnderAnyDamage",
          TestAFractionalPaneClipsAlikeUnderAnyDamage);
  AddTest(tests, "ScopedRenderClip/PartialAndFullFramesClipASurfaceAlikeAt125",
          TestPartialAndFullFramesClipASurfaceAlikeAt125);
  AddTest(tests, "ScopedRenderClip/SnapToDevicePixelsIsWholeIdempotentAndKeepsEmptyEmpty",
          TestSnapToDevicePixelsIsWholeIdempotentAndKeepsEmptyEmpty);
  AddTest(tests, "ScopedRenderClip/APaintElementClipsAndReportsADrawPastItsRect",
          TestAPaintElementClipsAndReportsADrawPastItsRect);
  AddTest(tests, "ScopedRenderClip/APassIsHeldToWhatItDrawsInsideTheWindow", TestAPassIsHeldToWhatItDrawsInsideTheWindow);
  AddTest(tests, "ScopedRenderClip/APassIsHeldToTheDevicePixelsItsExtentSnapsTo",
          TestAPassIsHeldToTheDevicePixelsItsExtentSnapsTo);
}

}
