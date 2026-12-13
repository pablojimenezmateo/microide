#include "TestSupport.h"
#include "TestSupportSdl.h"

#include "support/SoftwareCanvas.h"

#include "render/GutterGlyphs.h"
#include "render/DrawRecorder.h"
#include "render/SurfacePrimitives.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include <SDL3/SDL.h>

#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using GlyphPainter = void (*)(SDL_Renderer*, const SDL_FRect&, SDL_Color);

struct NamedGlyph {
  std::string_view name;
  GlyphPainter paint;
};

using workspace::detail::GlyphDirection;

template <GlyphDirection kDirection>
void DrawChevronToward(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  workspace::detail::DrawChevronGlyph(renderer, rect, kDirection, color);
}

constexpr std::array<NamedGlyph, 25> kGlyphs{{
    {"outline", workspace::detail::DrawOutlineGlyph},
    {"note", workspace::detail::DrawNoteGlyph},
    {"list", workspace::detail::DrawListGlyph},
    {"reading view", workspace::detail::DrawReadingViewGlyph},
    {"problems", workspace::detail::DrawProblemsGlyph},
    {"settings", workspace::detail::DrawSettingsGlyph},
    {"watch", workspace::detail::DrawWatchGlyph},
    {"breakpoint", workspace::detail::DrawBreakpointGlyph},
    {"collapse", workspace::detail::DrawCollapseGlyph},
    {"discard", workspace::detail::DrawDiscardGlyph},
    {"comment", workspace::detail::DrawCommentGlyph},
    {"sync", workspace::detail::DrawSyncGlyph},
    {"chevron up", DrawChevronToward<GlyphDirection::Up>},
    {"chevron down", DrawChevronToward<GlyphDirection::Down>},
    {"chevron left", DrawChevronToward<GlyphDirection::Left>},
    {"chevron right", DrawChevronToward<GlyphDirection::Right>},
    {"bolt", render::DrawBoltGlyph},
    {"error", workspace::detail::DrawErrorGlyph},
    {"dirty dot", workspace::detail::DrawDirtyDotGlyph},
    {"host", workspace::detail::DrawHostGlyph},
    {"in selection", workspace::detail::DrawInSelectionGlyph},
    {"replace", workspace::detail::DrawReplaceGlyph},
    {"replace all", workspace::detail::DrawReplaceAllGlyph},
    {"keyboard", workspace::detail::DrawKeyboardGlyph},
    {"close", workspace::detail::DrawCloseGlyph},
}};

constexpr int kCanvasSize = 48;
constexpr SDL_FRect kGlyphRect{12.0f, 13.0f, 24.0f, 22.0f};
constexpr SDL_Color kInk{255, 255, 255, 255};

bool IsInk(SDL_Color pixel) {
  return pixel.r != 0 || pixel.g != 0 || pixel.b != 0;
}

void ClearCanvas(const SoftwareCanvas& canvas) {
  SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255);
  SDL_RenderClear(canvas.renderer());
}

void TestEachGlyphDrawsInsideItsRect() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(kCanvasSize, kCanvasSize);
  const float cx = std::floor(kGlyphRect.x + kGlyphRect.w * 0.5f);
  const float cy = std::floor(kGlyphRect.y + kGlyphRect.h * 0.5f);
  for (const NamedGlyph& glyph : kGlyphs) {
    ClearCanvas(canvas);
    glyph.paint(canvas.renderer(), kGlyphRect, kInk);
    int inked = 0;
    for (int y = 0; y < kCanvasSize; ++y) {
      for (int x = 0; x < kCanvasSize; ++x) {
        if (!IsInk(canvas.PixelAt(x, y))) {
          continue;
        }
        ++inked;
        const float px = static_cast<float>(x);
        const float py = static_cast<float>(y);
        Expect(px >= kGlyphRect.x && px < kGlyphRect.x + kGlyphRect.w && py >= kGlyphRect.y &&
                   py < kGlyphRect.y + kGlyphRect.h,
               std::string(glyph.name) + " inks (" + std::to_string(x) + "," + std::to_string(y) +
                   ") outside its rect");
        Expect(std::fabs(px - cx) <= 6.0f && std::fabs(py - cy) <= 6.0f,
               std::string(glyph.name) + " stays within the shared 11 px glyph box, not at (" +
                   std::to_string(x) + "," + std::to_string(y) + ")");
      }
    }
    Expect(inked >= 8, std::string(glyph.name) + " draws something: " + std::to_string(inked) + " px");
  }
}

void TestEachGlyphRecordsInsteadOfDrawingUnderARecorder() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(kCanvasSize, kCanvasSize);
  for (const NamedGlyph& glyph : kGlyphs) {
    ClearCanvas(canvas);
    std::vector<render::RecordedDraw> draws;
    {
      const render::DrawRecorder recorder(draws);
      glyph.paint(canvas.renderer(), kGlyphRect, kInk);
    }
    Expect(!draws.empty(), std::string(glyph.name) + " goes through the draw recorder");
    for (const render::RecordedDraw& draw : draws) {
      Expect(draw.extent.x >= kGlyphRect.x && draw.extent.y >= kGlyphRect.y &&
                 draw.extent.x + draw.extent.w <= kGlyphRect.x + kGlyphRect.w &&
                 draw.extent.y + draw.extent.h <= kGlyphRect.y + kGlyphRect.h,
             std::string(glyph.name) + " records a draw inside its rect");
    }
    for (int y = 0; y < kCanvasSize; ++y) {
      for (int x = 0; x < kCanvasSize; ++x) {
        Expect(!IsInk(canvas.PixelAt(x, y)), std::string(glyph.name) + " paints nothing while recorded");
      }
    }
  }
}

void TestGlyphsAreDistinct() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(kCanvasSize, kCanvasSize);
  std::vector<std::vector<bool>> masks;
  for (const NamedGlyph& glyph : kGlyphs) {
    ClearCanvas(canvas);
    glyph.paint(canvas.renderer(), kGlyphRect, kInk);
    std::vector<bool> mask;
    mask.reserve(kCanvasSize * kCanvasSize);
    for (int y = 0; y < kCanvasSize; ++y) {
      for (int x = 0; x < kCanvasSize; ++x) {
        mask.push_back(IsInk(canvas.PixelAt(x, y)));
      }
    }
    for (std::size_t i = 0; i < masks.size(); ++i) {
      Expect(masks[i] != mask, std::string(glyph.name) + " differs from " + std::string(kGlyphs[i].name));
    }
    masks.push_back(std::move(mask));
  }
}

constexpr std::array<float, 5> kScales{1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
constexpr int kScaledCanvasSize = 96;
constexpr SDL_FRect kScaledGlyphRect{8.0f, 8.0f, 24.0f, 22.0f};

int ExpectedStroke(float scale) {
  return std::max(1, static_cast<int>(std::lround(scale)));
}

int InkRunAt(const SoftwareCanvas& canvas, int fixed, bool along_column) {
  int run = 0;
  for (int i = 0; i < kScaledCanvasSize; ++i) {
    const SDL_Color pixel = along_column ? canvas.PixelAt(fixed, i) : canvas.PixelAt(i, fixed);
    run += IsInk(pixel) ? 1 : 0;
  }
  return run;
}

void PrepareScaledCanvas(const SoftwareCanvas& canvas, float scale) {
  SDL_SetRenderScale(canvas.renderer(), 1.0f, 1.0f);
  ClearCanvas(canvas);
  SDL_SetRenderScale(canvas.renderer(), scale, scale);
}

int DevicePixel(float logical, float scale) {
  return static_cast<int>(std::floor(logical * scale));
}

void TestGlyphStrokesAreRoundedScaleDevicePixels() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(kScaledCanvasSize, kScaledCanvasSize);
  const float cx = std::floor(kScaledGlyphRect.x + kScaledGlyphRect.w * 0.5f);
  const float cy = std::floor(kScaledGlyphRect.y + kScaledGlyphRect.h * 0.5f);
  for (const float scale : kScales) {
    const std::string at = " at " + std::to_string(scale);
    PrepareScaledCanvas(canvas, scale);
    workspace::detail::DrawPlusGlyph(canvas.renderer(), kScaledGlyphRect, kInk);
    Expect(InkRunAt(canvas, DevicePixel(cx - 3.0f, scale), true) == ExpectedStroke(scale),
           "the plus's horizontal stroke is round(scale) device px" + at);
    Expect(InkRunAt(canvas, DevicePixel(cy - 3.0f, scale), false) == ExpectedStroke(scale),
           "the plus's vertical stroke is round(scale) device px" + at);

    PrepareScaledCanvas(canvas, scale);
    workspace::detail::DrawCollapseGlyph(canvas.renderer(), kScaledGlyphRect, kInk);
    Expect(InkRunAt(canvas, DevicePixel(cy - 2.0f, scale), false) == 2 * ExpectedStroke(scale),
           "an outlined glyph's two sides are each round(scale) device px" + at);

    PrepareScaledCanvas(canvas, scale);
    workspace::detail::DrawCloseGlyph(canvas.renderer(), kScaledGlyphRect, kInk);
    Expect(InkRunAt(canvas, DevicePixel(cy - 3.0f, scale), false) >= 2 * ExpectedStroke(scale),
           "a diagonal stroke is at least round(scale) device px across" + at);

    PrepareScaledCanvas(canvas, scale);
    workspace::detail::DrawGlyphDot(canvas.renderer(), cx, cy, kInk);
    Expect(InkRunAt(canvas, DevicePixel(cx - 1.0f, scale), true) == 2 * ExpectedStroke(scale) &&
               InkRunAt(canvas, DevicePixel(cy - 1.0f, scale), false) == 2 * ExpectedStroke(scale),
           "a dot is twice the stroke on each side" + at);
  }
}

void TestDiagonalStrokesHaveNoGapsAtFractionalScales() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(kScaledCanvasSize, kScaledCanvasSize);
  for (const float scale : kScales) {
    PrepareScaledCanvas(canvas, scale);
    workspace::detail::DrawCloseGlyph(canvas.renderer(), kScaledGlyphRect, kInk);
    int first = -1;
    int last = -1;
    for (int y = 0; y < kScaledCanvasSize; ++y) {
      if (InkRunAt(canvas, y, false) > 0) {
        first = first < 0 ? y : first;
        last = y;
      }
    }
    for (int y = first; y <= last; ++y) {
      Expect(InkRunAt(canvas, y, false) > 0,
             "the close glyph's diagonals have ink on every device row at " + std::to_string(scale));
    }
  }
}

void TestBordersAndHairlinesStayOneDevicePixel() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(kScaledCanvasSize, kScaledCanvasSize);
  for (const float scale : kScales) {
    const std::string at = " at " + std::to_string(scale);
    PrepareScaledCanvas(canvas, scale);
    render::OutlineRect(canvas.renderer(), SDL_FRect{5.0f, 7.0f, 30.0f, 20.0f}, kInk);
    Expect(InkRunAt(canvas, DevicePixel(20.0f, scale), true) == 2, "a border's top and bottom are 1 device px" + at);
    Expect(InkRunAt(canvas, DevicePixel(15.0f, scale), false) == 2, "a border's left and right are 1 device px" + at);

    PrepareScaledCanvas(canvas, scale);
    render::FillHairline(canvas.renderer(), SDL_FRect{4.0f, 11.0f, 40.0f, 1.0f}, kInk);
    render::FillHairline(canvas.renderer(), SDL_FRect{13.0f, 20.0f, 1.0f, 30.0f}, kInk);
    Expect(InkRunAt(canvas, DevicePixel(30.0f, scale), true) == 1, "a horizontal separator is 1 device px" + at);
    Expect(InkRunAt(canvas, DevicePixel(40.0f, scale), false) == 1, "a vertical separator is 1 device px" + at);
  }
}

bool SnapsInside(const SDL_FRect& drawn, const SDL_FRect& element, SDL_FPoint scale) {
  const SDL_Rect outer = render::SnapToDevicePixels(element, scale);
  const SDL_Rect inner = render::SnapToDevicePixels(drawn, scale);
  return inner.x >= outer.x && inner.y >= outer.y && inner.x + inner.w <= outer.x + outer.w &&
         inner.y + inner.h <= outer.y + outer.h;
}

void TestAHairlineSnapsInsideItsSlotAtEveryUiScale() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(64, 64);
  for (const float scale : {0.5f, 0.75f, 0.9f, 1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f}) {
    Expect(SDL_SetRenderScale(canvas.renderer(), scale, scale), "the canvas should take its scale");
    const SDL_FPoint device{scale, scale};
    for (const SDL_FRect& slot : {SDL_FRect{289.0f, 1022.0f, 1631.0f, 1.0f}, SDL_FRect{13.0f, 20.0f, 1.0f, 30.0f},
                                  SDL_FRect{0.0f, 0.0f, 3839.0f, 1.0f}, SDL_FRect{777.0f, 5.0f, 1.0f, 2159.0f}}) {
      Expect(SnapsInside(render::HairlineOf(canvas.renderer(), slot), slot, device),
             "a hairline snaps inside the element its slot is at " + std::to_string(scale) + " for a slot at " +
                 std::to_string(slot.x) + "," + std::to_string(slot.y));
    }
  }
}

}

void RegisterGlyphPrimitivesTests(std::vector<TestCase>& tests) {
  AddTest(tests, "GlyphPrimitives/EachGlyphDrawsInsideItsRect", TestEachGlyphDrawsInsideItsRect);
  AddTest(tests, "GlyphPrimitives/EachGlyphRecordsInsteadOfDrawingUnderARecorder",
          TestEachGlyphRecordsInsteadOfDrawingUnderARecorder);
  AddTest(tests, "GlyphPrimitives/GlyphsAreDistinct", TestGlyphsAreDistinct);
  AddTest(tests, "GlyphPrimitives/GlyphStrokesAreRoundedScaleDevicePixels", TestGlyphStrokesAreRoundedScaleDevicePixels);
  AddTest(tests, "GlyphPrimitives/DiagonalStrokesHaveNoGapsAtFractionalScales",
          TestDiagonalStrokesHaveNoGapsAtFractionalScales);
  AddTest(tests, "GlyphPrimitives/BordersAndHairlinesStayOneDevicePixel", TestBordersAndHairlinesStayOneDevicePixel);
  AddTest(tests, "GlyphPrimitives/AHairlineSnapsInsideItsSlotAtEveryUiScale",
          TestAHairlineSnapsInsideItsSlotAtEveryUiScale);
}

}
