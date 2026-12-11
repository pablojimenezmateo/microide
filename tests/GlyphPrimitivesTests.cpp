#include "TestSupport.h"
#include "TestSupportSdl.h"

#include "support/SoftwareCanvas.h"

#include "render/DrawRecorder.h"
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

constexpr std::array<NamedGlyph, 22> kGlyphs{{
    {"outline", workspace::detail::DrawOutlineGlyph},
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
    {"bolt", workspace::detail::DrawBoltGlyph},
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

}

void RegisterGlyphPrimitivesTests(std::vector<TestCase>& tests) {
  AddTest(tests, "GlyphPrimitives/EachGlyphDrawsInsideItsRect", TestEachGlyphDrawsInsideItsRect);
  AddTest(tests, "GlyphPrimitives/EachGlyphRecordsInsteadOfDrawingUnderARecorder",
          TestEachGlyphRecordsInsteadOfDrawingUnderARecorder);
  AddTest(tests, "GlyphPrimitives/GlyphsAreDistinct", TestGlyphsAreDistinct);
}

}
