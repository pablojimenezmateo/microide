#include "TestSupport.h"
#include "TestSupportSdl.h"

#include "support/RetainedRedraw.h"
#include "support/CounterDelta.h"
#include "support/SoftwareCanvas.h"

#include "editor/DiagnosticsRender.h"
#include "editor/DecoratedTextGridRenderer.h"
#include "editor/EditorViewRenderer.h"
#include "editor/FoldingModel.h"
#include "editor/GutterMetrics.h"
#include "editor/TextViewport.h"
#include "platform/RuntimePaths.h"
#include "util/PerformanceCounters.h"
#include "util/StringUtil.h"
#include <cctype>
#include <cstdint>
#include <cstring>
#include <optional>

#include <type_traits>

#include "render/AsciiGlyphAtlas.h"
#include "render/ClipStableLine.h"
#include "render/DebugTextBackend.h"
#include "render/DrawRecorder.h"
#include "render/GlyphClusterAtlas.h"
#include "render/SurfaceTextureCache.h"
#include "render/GlyphSurfaceFormat.h"
#include "render/PixelAlign.h"
#include "render/SurfacePrimitives.h"
#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/PickerLayout.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "workspace/WorkspaceContext.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cmath>
#include <filesystem>
#include <system_error>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#if MICROIDE_HAS_SDL3_TTF
#include <SDL3_ttf/SDL_ttf.h>
#include "render/SdlTtfTextBackend.h"
#endif

namespace microide::tests {

static_assert(!std::is_copy_constructible_v<microide::render::SdlTtfTextBackend>,
              "SdlTtfTextBackend owns SDL/TTF handles and an intrusive LRU: copying it "
              "double-frees the handles and strands the LRU in the source's map nodes");
static_assert(!std::is_copy_assignable_v<microide::render::SdlTtfTextBackend>,
              "SdlTtfTextBackend must not be copy-assignable either");
static_assert(!std::is_copy_constructible_v<microide::render::AsciiGlyphAtlas>,
              "AsciiGlyphAtlas owns an SDL_Texture");
static_assert(!std::is_copy_constructible_v<microide::render::GlyphClusterAtlas>,
              "GlyphClusterAtlas owns an SDL_Surface and hands out pointers into its slot map");
static_assert(!std::is_copy_constructible_v<microide::render::StringTextureCache>,
              "StringTextureCache owns SDL_Textures and threads an intrusive LRU through its nodes");
static_assert(!std::is_copy_constructible_v<microide::render::SurfaceTextureCache>,
              "SurfaceTextureCache owns SDL_Textures and must stay non-copyable");


struct TextRendererTestAccess {
  static std::size_t FittingPrefixLength(const microide::render::TextRenderer& renderer, std::string_view text,
                                         float max_width) {
    return renderer.FittingPrefixLength(text, max_width);
  }
  static const microide::render::TextRendererBackend* Backend(const microide::render::TextRenderer& renderer) {
    return renderer.backend_.get();
  }
  static void SetBackend(microide::render::TextRenderer& renderer,
                         std::unique_ptr<microide::render::TextRendererBackend> backend) {
    using microide::render::TextRendererBackend;
    auto handed = std::make_shared<std::unique_ptr<TextRendererBackend>>(std::move(backend));
    renderer.pool_ = std::make_shared<microide::render::TextBackendPool>(
        [handed](SDL_Renderer*) -> std::unique_ptr<TextRendererBackend> {
          if (*handed != nullptr) {
            return std::move(*handed);
          }
          return std::make_unique<microide::render::DebugTextBackend>();
        });
    renderer.pool_->Bind(nullptr, 1.0f, 1.0f);
    renderer.initialized_ = true;
    (void) renderer.AcquireBackend();
  }
  static std::size_t TextureCacheSize(const microide::render::TextRenderer& renderer) {
    return renderer.texture_cache_.size();
  }
};

namespace {

void ExpectDimmedOver(SDL_Surface* pixels,
                      int x,
                      int y,
                      SDL_Color source,
                      double dim,
                      SDL_Color beneath,
                      std::string_view message) {
  Uint8 r = 0;
  Uint8 g = 0;
  Uint8 b = 0;
  Uint8 a = 0;
  Expect(SDL_ReadSurfacePixel(pixels, x, y, &r, &g, &b, &a), std::string(message) + " (read)");
  Expect(a == SDL_ALPHA_OPAQUE, std::string(message) + " (must stay opaque)");
  const double alpha =
      std::clamp(std::lround(static_cast<double>(source.a) * dim), 0l, 255l) / 255.0;
  const auto mix = [alpha](Uint8 src, Uint8 dst) {
    return static_cast<int>(std::lround(src * alpha + dst * (1.0 - alpha)));
  };
  const int want_r = mix(source.r, beneath.r);
  const int want_g = mix(source.g, beneath.g);
  const int want_b = mix(source.b, beneath.b);
  Expect(std::abs(static_cast<int>(r) - want_r) <= 2 &&
             std::abs(static_cast<int>(g) - want_g) <= 2 &&
             std::abs(static_cast<int>(b) - want_b) <= 2,
         std::string(message) + " (expected the dimmed mix, got " + std::to_string(r) + "," +
             std::to_string(g) + "," + std::to_string(b) + " want " + std::to_string(want_r) + "," +
             std::to_string(want_g) + "," + std::to_string(want_b) + ")");
}


class CountingTextBackend final : public microide::render::TextRendererBackend {
 public:
  struct DrawCall {
    float x = 0.0f;
    float y = 0.0f;
    SDL_Color color{};
    SDL_Color background{};
    std::string text;
    bool with_background = false;
  };

  const char* Name() const override { return "counting"; }

  void SetPresentationScale(float scale_x, float scale_y) override {
    scale_x_ = scale_x;
    scale_y_ = scale_y;
  }
  void DropTextures() override { ++texture_drops_; }
  int texture_drops() const { return texture_drops_; }

  float CharWidth() const override { return scale_x_; }
  float LineHeight() const override { return 14.0f * scale_y_; }

  float MeasureWidth(std::string_view text) const override {
    ++measure_width_calls_;
    return static_cast<float>(text.size()) * scale_x_;
  }

  void DrawString(SDL_Renderer* renderer,
                  microide::render::StringTextureCache& cache,
                  float x,
                  float y,
                  SDL_Color color,
                  std::string_view text) override {
    (void) renderer;
    (void) cache;
    draw_calls_.push_back(DrawCall{
        .x = x,
        .y = y,
        .color = color,
        .background = SDL_Color{},
        .text = std::string(text),
        .with_background = false,
    });
  }

  void DrawStringOn(SDL_Renderer* renderer,
                    microide::render::StringTextureCache& cache,
                    float x,
                    float y,
                    SDL_Color color,
                    SDL_Color background,
                    std::string_view text) override {
    (void) renderer;
    (void) cache;
    draw_calls_.push_back(DrawCall{
        .x = x,
        .y = y,
        .color = color,
        .background = background,
        .text = std::string(text),
        .with_background = true,
    });
  }

  int measure_width_calls() const { return measure_width_calls_; }
  const std::vector<DrawCall>& draw_calls() const { return draw_calls_; }
  void ResetDrawCalls() { draw_calls_.clear(); }

 private:
  mutable int measure_width_calls_ = 0;
  int texture_drops_ = 0;
  float scale_x_ = 1.0f;
  float scale_y_ = 1.0f;
  std::vector<DrawCall> draw_calls_;
};


const CountingTextBackend::DrawCall* FindDrawCall(const std::vector<CountingTextBackend::DrawCall>& calls,
                                                  std::string_view text,
                                                  bool with_background) {
  const auto it = std::find_if(calls.begin(), calls.end(),
                               [&](const CountingTextBackend::DrawCall& call) {
                                 return call.text == text && call.with_background == with_background;
                               });
  return it == calls.end() ? nullptr : &*it;
}

std::size_t CountDrawCallsWithText(const std::vector<CountingTextBackend::DrawCall>& calls,
                                   std::string_view text) {
  return static_cast<std::size_t>(
      std::count_if(calls.begin(), calls.end(),
                    [&](const CountingTextBackend::DrawCall& call) { return call.text == text; }));
}

const CountingTextBackend::DrawCall* FindDrawCallWithText(
    const std::vector<CountingTextBackend::DrawCall>& calls, std::string_view text) {
  const auto it = std::find_if(
      calls.begin(), calls.end(),
      [&](const CountingTextBackend::DrawCall& call) { return call.text == text; });
  return it == calls.end() ? nullptr : &*it;
}

std::string SummarizeDrawCalls(const std::vector<CountingTextBackend::DrawCall>& calls) {
  std::string summary;
  for (const auto& call : calls) {
    if (!summary.empty()) {
      summary += " | ";
    }
    summary += call.with_background ? "bg:" : "fg:";
    summary += call.text;
  }
  return summary;
}

microide::editor::FoldingModel::ComputeOptions DefaultFoldOptions() {
  microide::editor::FoldingModel::ComputeOptions options;
  options.bracket_pairs = {{'{', '}'}};
  options.use_indent_source = true;
  options.tab_size = 4;
  return options;
}

#if MICROIDE_HAS_SDL3_TTF

bool IsRedDominant(Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
  return a > 0 && r >= 24 && r > g + 12 && r > b + 12;
}

bool IsGreenDominant(Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
  return a > 0 && g >= 24 && g > r + 12 && g > b + 12;
}

struct PixelBounds {
  int left = 0;
  int right = -1;
  int top = 0;
  int bottom = -1;

  bool valid() const { return right >= left && bottom >= top; }
  int width() const { return valid() ? right - left + 1 : 0; }
};

PixelBounds NonBackgroundBounds(SDL_Surface* surface, SDL_Color background) {
  Expect(surface != nullptr, "pixel bounds should receive a readable surface");
  PixelBounds bounds;
  bool found = false;
  for (int y = 0; y < surface->h; ++y) {
    for (int x = 0; x < surface->w; ++x) {
      Uint8 r = 0;
      Uint8 g = 0;
      Uint8 b = 0;
      Uint8 a = 0;
      Expect(SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a),
             "pixel bounds should read software pixels");
      if (r == background.r && g == background.g && b == background.b && a == background.a) {
        continue;
      }
      if (!found) {
        bounds.left = bounds.right = x;
        bounds.top = bounds.bottom = y;
        found = true;
      } else {
        bounds.left = std::min(bounds.left, x);
        bounds.right = std::max(bounds.right, x);
        bounds.top = std::min(bounds.top, y);
        bounds.bottom = std::max(bounds.bottom, y);
      }
    }
  }
  return bounds;
}

struct PixelFootprintComparison {
  std::size_t inked_pixels = 0;
  int max_channel_delta = 0;
};

PixelFootprintComparison CompareInkFootprints(SDL_Surface* lhs, SDL_Surface* rhs,
                                              SDL_Surface* background) {
  Expect(lhs != nullptr && rhs != nullptr && background != nullptr,
         "footprint comparisons should receive readable surfaces");
  Expect(lhs->w == rhs->w && lhs->h == rhs->h && lhs->w == background->w &&
             lhs->h == background->h,
         "footprint comparisons should use canvases with matching dimensions");

  const auto read = [](SDL_Surface* surface, int x, int y) {
    std::array<Uint8, 4> channels{};
    Expect(SDL_ReadSurfacePixel(surface, x, y, &channels[0], &channels[1], &channels[2],
                                &channels[3]),
           "footprint comparisons should read actual pixels");
    return channels;
  };
  const auto delta = [](const std::array<Uint8, 4>& a, const std::array<Uint8, 4>& b) {
    int worst = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
      worst = std::max(worst, std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])));
    }
    return worst;
  };

  PixelFootprintComparison result;
  for (int y = 0; y < lhs->h; ++y) {
    for (int x = 0; x < lhs->w; ++x) {
      const auto lhs_pixel = read(lhs, x, y);
      const auto rhs_pixel = read(rhs, x, y);
      if (delta(lhs_pixel, read(background, x, y)) > 8) {
        ++result.inked_pixels;
      }
      result.max_channel_delta = std::max(result.max_channel_delta, delta(lhs_pixel, rhs_pixel));
    }
  }
  return result;
}

std::size_t CountPixelDifferencesInRect(SDL_Surface* lhs,
                                        SDL_Surface* rhs,
                                        int x,
                                        int y,
                                        int width,
                                        int height) {
  Expect(lhs != nullptr && rhs != nullptr,
         "rect pixel comparisons should receive readable surfaces");
  std::size_t differences = 0;
  for (int row = 0; row < height; ++row) {
    for (int col = 0; col < width; ++col) {
      Uint8 lhs_r = 0;
      Uint8 lhs_g = 0;
      Uint8 lhs_b = 0;
      Uint8 lhs_a = 0;
      Uint8 rhs_r = 0;
      Uint8 rhs_g = 0;
      Uint8 rhs_b = 0;
      Uint8 rhs_a = 0;
      Expect(SDL_ReadSurfacePixel(lhs, x + col, y + row, &lhs_r, &lhs_g, &lhs_b, &lhs_a),
             "rect pixel comparisons should read actual pixels");
      Expect(SDL_ReadSurfacePixel(rhs, x + col, y + row, &rhs_r, &rhs_g, &rhs_b, &rhs_a),
             "rect pixel comparisons should read reference pixels");
      if (lhs_r != rhs_r || lhs_g != rhs_g || lhs_b != rhs_b || lhs_a != rhs_a) {
        ++differences;
      }
    }
  }
  return differences;
}

std::size_t PixelsOfColour(const SoftwareCanvas& canvas, SDL_FRect area, SDL_Color colour) {
  std::size_t count = 0;
  for (int y = static_cast<int>(area.y); y < static_cast<int>(area.y + area.h); ++y) {
    for (int x = static_cast<int>(area.x); x < static_cast<int>(area.x + area.w); ++x) {
      const SDL_Color pixel = canvas.PixelAt(x, y);
      count += pixel.r == colour.r && pixel.g == colour.g && pixel.b == colour.b ? 1 : 0;
    }
  }
  return count;
}

void TestTheFallbackBackendDrawsItsFixedCellsWithoutAFont() {
  microide::render::DebugTextBackend backend;
  Expect(std::string_view(backend.Name()) == "debug", "the backend without a font names itself");
  Expect(backend.MeasureWidth("abc") == 3.0f * backend.CharWidth() &&
             backend.MeasureWidthIfCheap("abc") == std::optional<float>(backend.MeasureWidth("abc")),
         "it measures a cell per character, and that is always cheap");

  SoftwareCanvas canvas{64, 32};
  SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255);
  SDL_RenderClear(canvas.renderer());
  microide::render::StringTextureCache cache;
  const SDL_Color red{255, 0, 0, 255};
  const SDL_FRect whole{0.0f, 0.0f, 64.0f, 32.0f};
  backend.DrawString(canvas.renderer(), cache, 8.0f, 8.0f, red, "");
  backend.DrawString(nullptr, cache, 8.0f, 8.0f, red, "HH");
  Expect(PixelsOfColour(canvas, whole, red) == 0, "an empty string or no renderer draws nothing");

  backend.DrawString(canvas.renderer(), cache, 8.0f, 8.0f, red, "HH");
  const SDL_FRect cells{8.0f, 8.0f, 2.0f * backend.CharWidth(), 8.0f};
  const std::size_t inside = PixelsOfColour(canvas, cells, red);
  Expect(inside > 0, "two characters are drawn in the colour asked for");
  Expect(PixelsOfColour(canvas, whole, red) == inside, "and only inside the two cells they were given");
  const SDL_FRect first_cell{8.0f, 8.0f, backend.CharWidth(), 8.0f};
  Expect(PixelsOfColour(canvas, first_cell, red) * 2 == inside, "each in a cell of the width it measures");
}

void TestTheTestBinaryMeasuresTextInTheFontTheAppShips() {
  std::error_code ec;
  const std::filesystem::path beside = std::filesystem::read_symlink("/proc/self/exe", ec).parent_path() / "assets";
  const std::filesystem::path resolved = platform::ResolveBundledAssetDirectory();
  Expect(!resolved.empty() && std::filesystem::equivalent(resolved, beside, ec) && !ec,
         "the test binary reads the assets built beside it, not whichever other build left some nearby: resolved '" +
             resolved.string() + "', beside '" + beside.string() + "'");
  Expect(std::filesystem::exists(beside / "fonts" / "JetBrainsMono-Regular.ttf", ec),
         "and they hold the bundled font, so every test measures text in the font the app ships");
}

void TestSdlTtfAsciiUiLabelsDoNotIntroduceExtraGlyphGaps() {
  EnsureDummySdlVideoInitialized();
  const SDL_Color background = SDL_Color{0x00, 0x00, 0x00, 0xff};
  const SDL_Color foreground = SDL_Color{0xff, 0xff, 0xff, 0xff};

  const auto expect_label_matches = [&](std::string_view left, std::string_view right) {
    const std::string unsplit_label = std::string(left) + std::string(right);
    SoftwareCanvas unsplit_canvas(640, 96);
    SoftwareCanvas split_canvas(640, 96);

    microide::render::TextRenderer unsplit_renderer;
    microide::render::TextRenderer split_renderer;
    unsplit_renderer.EnsureInitialized(unsplit_canvas.renderer());
    split_renderer.EnsureInitialized(split_canvas.renderer());
    Expect(unsplit_renderer.BackendName() == "sdl3_ttf" &&
               split_renderer.BackendName() == "sdl3_ttf",
           "UI label spacing regression test should exercise the real font backend");

    Expect(SDL_SetRenderDrawColor(unsplit_canvas.renderer(), background.r, background.g,
                                  background.b, background.a),
           "UI label spacing test should set the unsplit canvas background");
    Expect(SDL_RenderClear(unsplit_canvas.renderer()),
           "UI label spacing test should clear the unsplit canvas");
    Expect(SDL_SetRenderDrawColor(split_canvas.renderer(), background.r, background.g,
                                  background.b, background.a),
           "UI label spacing test should set the split canvas background");
    Expect(SDL_RenderClear(split_canvas.renderer()),
           "UI label spacing test should clear the split canvas");

    unsplit_renderer.DrawString(unsplit_canvas.renderer(), 12.0f, 18.0f, foreground,
                                unsplit_label);
    split_renderer.DrawString(split_canvas.renderer(), 12.0f, 18.0f, foreground, left);
    split_renderer.DrawString(split_canvas.renderer(),
                              12.0f + split_renderer.MeasureWidth(left), 18.0f, foreground,
                              right);

    SDL_Surface* unsplit_pixels = SDL_RenderReadPixels(unsplit_canvas.renderer(), nullptr);
    SDL_Surface* split_pixels = SDL_RenderReadPixels(split_canvas.renderer(), nullptr);
    const PixelBounds unsplit_bounds = NonBackgroundBounds(unsplit_pixels, background);
    const PixelBounds split_bounds = NonBackgroundBounds(split_pixels, background);
    const std::size_t pixel_differences = CountPixelDifferences(unsplit_pixels, split_pixels);

    Expect(unsplit_bounds.valid() && split_bounds.valid(),
           "UI label spacing test should see drawn pixels on both canvases");
    Expect(pixel_differences == 0,
           "ASCII string rendering should keep identical glyph placement when a row is split into runs");
    Expect(unsplit_bounds.width() == split_bounds.width(),
           "ASCII string rendering should keep the same overall width when runs are split");

    SDL_DestroySurface(unsplit_pixels);
    SDL_DestroySurface(split_pixels);
  };

  expect_label_matches("bash", "");
  expect_label_matches("example-", "app");
  expect_label_matches("resolve", "InputPath");
  expect_label_matches("return ", "inputPath");
  expect_label_matches("if (path.", "isAbsolute(inputPath))");
}

TTF_Font* OpenTestMonospaceFont() {
  Expect(TTF_Init(), "atlas tests should initialize SDL_ttf");
  std::vector<std::filesystem::path> candidates;
  candidates.push_back(platform::ResolveBundledAssetPath("fonts/JetBrainsMono-Regular.ttf"));
  for (const char* system_candidate : {
           "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
           "/usr/share/fonts/truetype/liberation2/LiberationMono-Regular.ttf",
           "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
           "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
       }) {
    candidates.emplace_back(system_candidate);
  }
  for (const auto& candidate : candidates) {
    if (candidate.empty() || !std::filesystem::exists(candidate)) {
      continue;
    }
    TTF_Font* font = TTF_OpenFont(candidate.string().c_str(), 13.0f);
    if (font != nullptr) {
      TTF_SetFontHinting(font, TTF_HINTING_LIGHT_SUBPIXEL);
      TTF_SetFontKerning(font, false);
      return font;
    }
  }
  return nullptr;
}

void TestAsciiGlyphAtlasMatchesPerColorRendering() {
  EnsureDummySdlVideoInitialized();
  TTF_Font* font = OpenTestMonospaceFont();
  Expect(font != nullptr, "atlas pixel-identity test should find a usable monospace font");

  auto atlas = microide::render::AsciiGlyphAtlas::Build(font, SDL_PIXELFORMAT_RGBA32);
  Expect(atlas != nullptr, "atlas should build from a usable font");

  const std::vector<SDL_Color> colors = {
      SDL_Color{0xff, 0xff, 0xff, 0xff},
      SDL_Color{0xff, 0x00, 0x00, 0xff},
      SDL_Color{0x00, 0xff, 0x00, 0xff},
      SDL_Color{0x56, 0x9c, 0xd6, 0xff},
      SDL_Color{0x80, 0x40, 0x20, 0xff},
  };
  const std::string sample = "Ag0 {}[]();<>/*-_=+!~\"'`";

  for (const SDL_Color color : colors) {
    for (const char ch : sample) {
      SDL_Surface* reference = TTF_RenderText_Blended(font, &ch, 1, color);
      Expect(reference != nullptr, "reference glyph render should succeed");

      SDL_Surface* actual =
          SDL_CreateSurface(reference->w, reference->h, SDL_PIXELFORMAT_RGBA32);
      Expect(actual != nullptr, "atlas blit target surface should allocate");
      Expect(SDL_FillSurfaceRect(actual, nullptr, 0), "atlas target should clear to transparent");

      Expect(atlas->BlitInto(actual, 0, ch, color),
             "atlas should cover every printable ASCII glyph in the sample");
      const std::size_t differences = CountPixelDifferences(actual, reference);
      Expect(differences == 0,
             "tinted atlas glyph must be pixel-identical to a direct colour render");

      SDL_DestroySurface(actual);
      SDL_DestroySurface(reference);
    }
  }

  SDL_Surface* translucent_target = SDL_CreateSurface(32, atlas->FontHeightPx(), SDL_PIXELFORMAT_RGBA32);
  Expect(translucent_target != nullptr, "translucent target should allocate");
  Expect(!atlas->BlitInto(translucent_target, 0, 'A', SDL_Color{0xff, 0xff, 0xff, 0x80}),
         "atlas must decline translucent colours so the backend uses its exact fallback");
  SDL_DestroySurface(translucent_target);

  TTF_CloseFont(font);
}

void TestInsertingAKeyTheFullCacheAlreadyHoldsReplacesItsEntry() {
  microide::render::StringTextureCache cache;
  const SDL_Color white{0xff, 0xff, 0xff, 0xff};
  const auto key = [](std::size_t index) { return "k" + std::to_string(index); };
  for (std::size_t index = 0; index < microide::render::StringTextureCache::kMaxEntries; ++index) {
    (void)cache.Insert(key(index), white, nullptr, 1, 1);
  }
  Expect(cache.size() == microide::render::StringTextureCache::kMaxEntries, "the cache is full");

  const microide::render::StringTextureCache::Entry* replaced = cache.Insert(key(100), white, nullptr, 7, 1);
  Expect(replaced != nullptr && replaced->width == 7,
         "inserting a key the cache holds answers with the new entry, not the one it replaced");
  Expect(cache.size() == microide::render::StringTextureCache::kMaxEntries,
         "and no other entry leaves to make room for a key that was already there (" +
             std::to_string(cache.size()) + " entries)");
  Expect(cache.Find(key(0), white) != nullptr, "the oldest entry is still held");
  const microide::render::StringTextureCache::Entry* found = cache.Find(key(100), white);
  Expect(found != nullptr && found->width == 7, "and the key finds its new entry");

  for (std::size_t index = 0; index < microide::render::StringTextureCache::kMaxEntries; ++index) {
    (void)cache.Insert("n" + std::to_string(index), white, nullptr, 1, 1);
  }
  Expect(cache.size() == microide::render::StringTextureCache::kMaxEntries,
         "the eviction order still walks every entry once after the replacement");
  Expect(cache.Find(key(100), white) == nullptr && cache.Find(key(0), white) == nullptr,
         "and the entries older than a cache's worth of inserts are gone");
}

void TestSdlTtfARegularFileSharingTheOpenStyledFaceKeepsIt() {
  EnsureDummySdlVideoInitialized();
  const std::filesystem::path fonts = "/usr/share/fonts/truetype/dejavu";
  std::error_code missing;
  if (!std::filesystem::exists(fonts / "DejaVuSansMono.ttf", missing) ||
      !std::filesystem::exists(fonts / "DejaVuSansMono-Bold.ttf", missing)) {
    std::fprintf(stderr, "skipped: this machine has no DejaVu Sans Mono files\n");
    return;
  }
  TemporaryDirectory temp;
  std::filesystem::copy_file(fonts / "DejaVuSansMono.ttf", temp.path() / "Probe-Regular.ttf");
  std::filesystem::copy_file(fonts / "DejaVuSansMono.ttf", temp.path() / "Probe-Book.ttf");
  std::filesystem::copy_file(fonts / "DejaVuSansMono-Bold.ttf", temp.path() / "Probe-Bold.ttf");
  SoftwareCanvas canvas(160, 40);
  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "the real SDL_ttf backend builds");
  Expect(backend->SetFontFamily((temp.path() / "Probe-Regular.ttf").string()), "the regular file opens");
  Expect(backend->SetFontStyle(microide::util::FontStyle::Bold), "its bold face is the file beside it");
  const float bold_width = backend->MeasureWidth("mmmmmmmm");
  const float bold_line = backend->LineHeight();
  Expect(!backend->SetFontFamily((temp.path() / "Probe-Book.ttf").string()),
         "another regular file whose bold face is the one already open changes no face");
  Expect(backend->MeasureWidth("mmmmmmmm") == bold_width && backend->LineHeight() == bold_line,
         "and the open face is kept, not replaced by the default font");
  Expect(backend->SetFontStyle(microide::util::FontStyle::Regular), "the regular style then opens a face");
  Expect(!backend->SetFontFamily((temp.path() / "Probe-Book.ttf").string()),
         "of the file that was asked for last: asking for it again changes nothing");
}

std::vector<std::uint32_t> PixelsOfADrawnString(SoftwareCanvas& canvas, microide::render::SdlTtfTextBackend& backend,
                                                microide::render::StringTextureCache& cache, float x,
                                                std::string_view text) {
  Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 0xff) && SDL_RenderClear(canvas.renderer()),
         "the canvas clears");
  backend.DrawString(canvas.renderer(), cache, x, 5.0f, SDL_Color{0xff, 0xff, 0xff, 0xff}, text);
  SDL_Surface* read = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  SDL_Surface* pixels = read != nullptr ? SDL_ConvertSurface(read, SDL_PIXELFORMAT_RGBA32) : nullptr;
  std::vector<std::uint32_t> out;
  for (int y = 0; pixels != nullptr && y < pixels->h; ++y) {
    const auto* row = reinterpret_cast<const std::uint32_t*>(static_cast<const std::uint8_t*>(pixels->pixels) +
                                                             static_cast<std::size_t>(y) * pixels->pitch);
    out.insert(out.end(), row, row + pixels->w);
  }
  SDL_DestroySurface(pixels);
  SDL_DestroySurface(read);
  return out;
}

void TestSdlTtfALineOverThePieceLimitIsDrawnToItsEndInWholeCodePoints() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(160, 40);
  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "the real SDL_ttf backend builds");
  const std::array<std::string_view, 3> marks{"\xE2\x94\x80", "\xE2\x94\x82", "\xE2\x94\xBC"};
  std::string line;
  for (std::size_t i = 0; i < 3000; ++i) {
    line += marks[(i * i + i / 7) % marks.size()];
  }
  const auto drawn_from = [&](std::size_t first_mark) {
    microide::render::StringTextureCache long_cache;
    microide::render::StringTextureCache short_cache;
    const std::string_view shown = std::string_view(line).substr(first_mark * 3, 30 * 3);
    const std::vector<std::uint32_t> of_the_line = PixelsOfADrawnString(
        canvas, *backend, long_cache, -backend->MeasureWidth(std::string_view(line).substr(0, first_mark * 3)), line);
    const std::vector<std::uint32_t> alone = PixelsOfADrawnString(canvas, *backend, short_cache, 0.0f, shown);
    const bool lit = std::any_of(alone.begin(), alone.end(), [&](std::uint32_t pixel) { return pixel != alone[0]; });
    Expect(lit, "fixture: thirty box-drawing marks light the canvas");
    return of_the_line == alone;
  };
  Expect(drawn_from(0), "the start of a 9000-byte line is drawn as those marks alone are");
  Expect(drawn_from(8192 / 3 - 4), "the marks around byte 8192 are whole, none cut inside its three bytes");
  Expect(drawn_from(3000 - 30), "and the line is drawn to its end");
}

std::string LetterWithAMark(std::size_t index) {
  const std::string_view letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
  const std::size_t mark = 0x300 + index / letters.size();
  return std::string{letters[index % letters.size()], static_cast<char>(0xC0 | (mark >> 6)),
                     static_cast<char>(0x80 | (mark & 0x3F))};
}

void TestSdlTtfALeadingCombiningMarkTakesNoCell() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(160, 40);
  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "the real SDL_ttf backend builds");
  microide::render::StringTextureCache cache;
  Expect(PixelsOfADrawnString(canvas, *backend, cache, 0.0f, "\xCC\x81" "abc") ==
             PixelsOfADrawnString(canvas, *backend, cache, 0.0f, "abc"),
         "a mark with no letter before it is left out, and the letters keep their cells");
  std::string line(8191, 'a');
  line += "\xCC\x81" "xyz";
  const float seam = backend->MeasureWidth(std::string_view(line).substr(0, 8188));
  Expect(PixelsOfADrawnString(canvas, *backend, cache, -seam, line) ==
             PixelsOfADrawnString(canvas, *backend, cache, 0.0f, "aaa\xCC\x81" "xyz"),
         "a long line is never cut between a letter and its mark");
}

void TestSdlTtfACombiningMarkIsLookedForInTheSystemFonts() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(160, 40);
  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "the real SDL_ttf backend builds");
  microide::render::StringTextureCache cache;
  (void)PixelsOfADrawnString(canvas, *backend, cache, 0.0f, "\xD7\x90");
  const auto queries = [] {
    return microide::util::ReadPerformanceCounter(microide::util::PerfCounterId::RenderFontFallbackQueries);
  };
  const std::uint64_t before = queries();
  (void)PixelsOfADrawnString(canvas, *backend, cache, 0.0f, "\xD7\x90\xF3\xA0\x87\xAF");
  Expect(queries() > before, "a mark no open face has is asked for, as a letter is");
}

void TestSdlTtfClustersPastTheAtlasAreDrawnAndNoFrameRasterizesThemOneByOne() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(600, 40);
  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "the real SDL_ttf backend builds");
  const std::size_t clusters = 5000;
  const std::size_t per_row = 50;
  const auto rows_from = [&](std::size_t first, std::size_t stride) {
    std::vector<std::string> rows(clusters / per_row);
    for (std::size_t i = 0; i < clusters; ++i) {
      rows[i / per_row] += LetterWithAMark((first + i * stride) % clusters);
    }
    return rows;
  };
  microide::render::StringTextureCache cache;
  const auto rasterized_one_by_one = [&](const std::vector<std::string>& rows) {
    const microide::tests::CounterDelta rasterized(
        microide::util::PerfCounterId::RenderGridCompositeClusterRasterizations);
    std::size_t rows_lit = 0;
    for (const std::string& row : rows) {
      const std::vector<std::uint32_t> pixels = PixelsOfADrawnString(canvas, *backend, cache, 0.0f, row);
      rows_lit += std::any_of(pixels.begin(), pixels.end(), [&](std::uint32_t pixel) { return pixel != pixels[0]; })
                      ? 1
                      : 0;
    }
    Expect(rows_lit == rows.size(), "every row of clusters is drawn, also those past the atlas: " +
                                        std::to_string(rows_lit) + " of " + std::to_string(rows.size()));
    return rasterized();
  };
  const std::uint64_t first = rasterized_one_by_one(rows_from(0, 1));
  Expect(first == 0, "more clusters than the atlas has slots are still all drawn from it: " + std::to_string(first));
  const std::uint64_t scrolled = rasterized_one_by_one(rows_from(4096, 7));
  Expect(scrolled == 0, "rows that were not drawn before, of clusters that found the atlas full, rasterize none "
                        "one by one either: " +
                            std::to_string(scrolled));
}

void TestAGlyphNoFallbackHasIsFoundWithFontconfig() {
  EnsureDummySdlVideoInitialized();
  if (microide::render::SdlTtfTextBackend::FaceCoveringCodepointForTesting(0x274C).empty()) {
    std::fprintf(stderr, "skipped: this machine has no monochrome face with U+274C\n");
    return;
  }
  SoftwareCanvas canvas(160, 40);
  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "the real SDL_ttf backend builds");
  microide::render::StringTextureCache texture_cache;
  const auto lit = [&](std::string_view text) {
    Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 0xff) && SDL_RenderClear(canvas.renderer()),
           "the canvas clears");
    backend->DrawString(canvas.renderer(), texture_cache, 6.0f, 5.0f, SDL_Color{0xff, 0xff, 0xff, 0xff}, text);
    SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
    std::vector<bool> on;
    for (int y = 0; pixels != nullptr && y < pixels->h; ++y) {
      for (int x = 0; x < pixels->w; ++x) {
        Uint8 r = 0, g = 0, b = 0, a = 0;
        SDL_ReadSurfacePixel(pixels, x, y, &r, &g, &b, &a);
        on.push_back(g > 0x40);
      }
    }
    SDL_DestroySurface(pixels);
    return on;
  };
  const std::vector<bool> box = lit("\xee\x80\x80");
  const std::vector<bool> cross = lit("\xe2\x9d\x8c\xef\xb8\x8f");
  Expect(std::count(cross.begin(), cross.end(), true) > 0, "the cross mark draws something");
  Expect(cross != box, "and it is the glyph, not the box a missing one draws");
}

void TestAFallbackQueryIsAskedOncePerCodepoint() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(400, 40);
  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "the real SDL_ttf backend builds");
  microide::render::StringTextureCache texture_cache;
  constexpr char32_t kFirst = 0xF0000;
  constexpr int kCount = 4200;
  constexpr int kPerString = 12;
  const auto draw_all = [&](bool reversed) {
    for (int base = 0; base < kCount; base += kPerString) {
      std::string text;
      for (int i = 0; i < kPerString && base + i < kCount; ++i) {
        const int offset = reversed ? std::min(kCount, base + kPerString) - 1 - i : base + i;
        microide::util::AppendUtf8(text, kFirst + static_cast<char32_t>(offset));
      }
      backend->DrawString(canvas.renderer(), texture_cache, 2.0f, 2.0f, SDL_Color{0xff, 0xff, 0xff, 0xff}, text);
    }
  };
  const auto queries = [] {
    return microide::util::ReadPerformanceCounter(microide::util::PerfCounterId::RenderFontFallbackQueries);
  };
  const std::uint64_t before = queries();
  draw_all(false);
  const std::uint64_t first_pass = queries() - before;
  if (first_pass == 0) {
    std::fprintf(stderr, "skipped: no fontconfig fallback lookup in this build\n");
    return;
  }
  Expect(first_pass <= static_cast<std::uint64_t>(kCount), "at most one query per code point the first time");
  draw_all(true);
  const std::uint64_t second_pass = queries() - before - first_pass;
  Expect(second_pass == 0, "the same code points in new strings ask nothing again (asked " +
                               std::to_string(second_pass) + " times)");
}

void TestEphemeralRunsMatchTheCachedCompositePath() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(160, 40);

  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "ephemeral-run test should build the real SDL_ttf backend");
  microide::render::StringTextureCache texture_cache;

  const SDL_Color color{0x9c, 0xdc, 0xfe, 0xff};
  std::vector<std::string> samples = {"1", "42", "12345", "1000000", "0189"};
  for (char ch = 0x21; ch < 0x7f; ++ch) {
    samples.emplace_back(1, ch);
  }

  for (const std::string& sample_string : samples) {
    const char* sample = sample_string.c_str();
    const std::string_view text{sample_string};

    auto paint = [&](bool ephemeral) {
      Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0x1e, 0x1e, 0x1e, 0xff),
             "ephemeral-run test should set the canvas background");
      Expect(SDL_RenderClear(canvas.renderer()), "ephemeral-run test should clear the canvas");
      if (ephemeral) {
        const microide::render::TextRun run{
            .x = 6.0f, .y = 5.0f, .color = color, .text = text};
        backend->DrawEphemeralRuns(canvas.renderer(), texture_cache, &run, 1);
      } else {
        backend->DrawString(canvas.renderer(), texture_cache, 6.0f, 5.0f, color, text);
      }
      SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
      Expect(pixels != nullptr, "ephemeral-run test should read back software pixels");
      return pixels;
    };

    SDL_Surface* cached = paint(false);
    SDL_Surface* atlas_drawn = paint(true);
    Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0x1e, 0x1e, 0x1e, 0xff),
           "ephemeral-run test should set the canvas background");
    Expect(SDL_RenderClear(canvas.renderer()), "ephemeral-run test should clear the canvas");
    SDL_Surface* blank = SDL_RenderReadPixels(canvas.renderer(), nullptr);
    Expect(blank != nullptr, "ephemeral-run test should read back the blank canvas");

    const PixelFootprintComparison footprint = CompareInkFootprints(atlas_drawn, cached, blank);
    Expect(footprint.inked_pixels > 0,
           std::string("the per-glyph atlas draw must put glyph pixels on the canvas for \"") +
               sample + "\", not nothing");
    Expect(footprint.max_channel_delta <= 1,
           std::string("per-glyph atlas draw must match the cached composite to within SDL's own "
                       "blend rounding for \"") + sample + "\"");

    SDL_DestroySurface(blank);
    SDL_DestroySurface(atlas_drawn);
    SDL_DestroySurface(cached);
  }
}

void TestAsciiGlyphAtlasKeepsCoverageUnderAlphaLessFormat() {
  EnsureDummySdlVideoInitialized();
  TTF_Font* font = OpenTestMonospaceFont();
  Expect(font != nullptr, "alpha-less atlas test should find a usable monospace font");

  auto atlas = microide::render::AsciiGlyphAtlas::Build(font, SDL_PIXELFORMAT_XRGB8888);
  Expect(atlas != nullptr, "atlas should build even when asked for an alpha-less format");

  SDL_Surface* surface = atlas->Surface();
  Expect(surface != nullptr, "atlas should expose its backing surface");
  const SDL_PixelFormatDetails* details = SDL_GetPixelFormatDetails(surface->format);
  Expect(details != nullptr && details->Amask != 0,
         "the atlas must upgrade an alpha-less request: coverage has nowhere else to live");

  SDL_Surface* scratch = SDL_CreateSurface(64, atlas->FontHeightPx(), SDL_PIXELFORMAT_RGBA32);
  Expect(scratch != nullptr, "alpha-less atlas scratch surface should allocate");
  Expect(SDL_FillSurfaceRect(scratch, nullptr, 0), "scratch should clear");
  Expect(atlas->BlitInto(scratch, 0, 'M', SDL_Color{0xff, 0xff, 0xff, 0xff}),
         "atlas should blit a glyph built on an alpha-less request");

  int transparent = 0;
  int opaque = 0;
  Expect(SDL_LockSurface(scratch), "scratch should lock for readback");
  const SDL_PixelFormatDetails* scratch_details = SDL_GetPixelFormatDetails(scratch->format);
  for (int y = 0; y < scratch->h; ++y) {
    for (int x = 0; x < scratch->w; ++x) {
      const auto* row = static_cast<const std::uint8_t*>(scratch->pixels) + y * scratch->pitch;
      std::uint32_t pixel = 0;
      std::memcpy(&pixel, row + x * 4, sizeof(pixel));
      std::uint8_t r = 0, g = 0, b = 0, a = 0;
      SDL_GetRGBA(pixel, scratch_details, nullptr, &r, &g, &b, &a);
      if (a == 0) {
        ++transparent;
      } else if (a == 255) {
        ++opaque;
      }
    }
  }
  SDL_UnlockSurface(scratch);
  SDL_DestroySurface(scratch);

  Expect(opaque > 0, "a rasterized glyph should have fully covered interior pixels");
  Expect(transparent > 0,
         "a rasterized glyph must leave uncovered pixels around its shape -- an all-opaque "
         "cell is the solid-block failure this test exists for");

  TTF_CloseFont(font);
}

void TestGlyphSurfaceFormatChoiceAlwaysCarriesAlpha() {
  using microide::render::ChooseGlyphSurfaceFormat;
  using microide::render::EnsureAlphaCapableFormat;

  const auto has_alpha = [](SDL_PixelFormat format) {
    const SDL_PixelFormatDetails* details = SDL_GetPixelFormatDetails(format);
    return details != nullptr && details->Amask != 0;
  };

  const SDL_PixelFormat software_like[] = {SDL_PIXELFORMAT_XRGB8888, SDL_PIXELFORMAT_XBGR8888,
                                           SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_UNKNOWN};
  Expect(ChooseGlyphSurfaceFormat(software_like) == SDL_PIXELFORMAT_ARGB8888,
         "an alpha-less preferred format should be skipped for the first one with alpha");

  const SDL_PixelFormat gpu_like[] = {SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_XRGB8888,
                                      SDL_PIXELFORMAT_UNKNOWN};
  Expect(ChooseGlyphSurfaceFormat(gpu_like) == SDL_PIXELFORMAT_ARGB8888,
         "a renderer whose preferred format has alpha should keep it");

  const SDL_PixelFormat no_alpha_at_all[] = {SDL_PIXELFORMAT_XRGB8888, SDL_PIXELFORMAT_UNKNOWN};
  Expect(has_alpha(ChooseGlyphSurfaceFormat(no_alpha_at_all)),
         "a list with no alpha format at all must still yield one");
  Expect(has_alpha(ChooseGlyphSurfaceFormat(nullptr)),
         "a missing format list must still yield an alpha-capable format");

  Expect(EnsureAlphaCapableFormat(SDL_PIXELFORMAT_XRGB8888) == SDL_PIXELFORMAT_ARGB8888,
         "XRGB should upgrade to ARGB, preserving channel order");
  Expect(EnsureAlphaCapableFormat(SDL_PIXELFORMAT_XBGR8888) == SDL_PIXELFORMAT_ABGR8888,
         "XBGR should upgrade to ABGR, preserving channel order");
  Expect(EnsureAlphaCapableFormat(SDL_PIXELFORMAT_ARGB8888) == SDL_PIXELFORMAT_ARGB8888,
         "a format that already has alpha should pass through untouched");
}

void TestAsciiGlyphAtlasCoversPrintableRange() {
  EnsureDummySdlVideoInitialized();
  TTF_Font* font = OpenTestMonospaceFont();
  Expect(font != nullptr, "atlas coverage test should find a usable monospace font");

  auto atlas = microide::render::AsciiGlyphAtlas::Build(font, SDL_PIXELFORMAT_RGBA32);
  Expect(atlas != nullptr, "atlas should build from a usable font");

  SDL_Surface* scratch = SDL_CreateSurface(64, atlas->FontHeightPx(), SDL_PIXELFORMAT_RGBA32);
  Expect(scratch != nullptr, "coverage test scratch surface should allocate");
  const SDL_Color color{0xc0, 0xc0, 0xc0, 0xff};
  for (int code = 0x20; code <= 0x7E; ++code) {
    const char ch = static_cast<char>(code);
    Expect(atlas->Covers(ch), "atlas should cover the full printable ASCII range");
    Expect(SDL_FillSurfaceRect(scratch, nullptr, 0), "coverage scratch should clear");
    Expect(atlas->BlitInto(scratch, 0, ch, color),
           "atlas should lazily rasterize and blit every printable glyph");
  }
  SDL_DestroySurface(scratch);

  Expect(!atlas->Covers('\t'), "atlas should not claim to cover control characters");
  Expect(!atlas->Covers(static_cast<char>(0x7F)),
         "atlas should not claim to cover the delete control code");

  TTF_CloseFont(font);
}

void TestGlyphClusterAtlasMatchesDirectRendering() {
  EnsureDummySdlVideoInitialized();
  TTF_Font* font = OpenTestMonospaceFont();
  Expect(font != nullptr, "cluster atlas test should find a usable monospace font");

  const int font_height = std::max(1, TTF_GetFontHeight(font));
  const int slot_width = 64;
  auto atlas = microide::render::GlyphClusterAtlas::Build(font, SDL_PIXELFORMAT_RGBA32, slot_width,
                                                          font_height);
  Expect(atlas != nullptr, "cluster atlas should build from a usable font");

  const std::vector<std::string> clusters = {
      "\xE6\x97\xA5",
      "\xE6\x9C\xAC",
      "\xED\x95\x9C",
      "\xC3\xA9",
      "\xCE\xBB",
      "e\xCC\x81",
  };
  const std::vector<SDL_Color> colors = {
      SDL_Color{0xff, 0xff, 0xff, 0xff},
      SDL_Color{0xd6, 0x9c, 0x56, 0xff},
      SDL_Color{0x20, 0x40, 0x80, 0xff},
  };

  std::size_t served = 0;
  for (const SDL_Color color : colors) {
    for (const std::string& cluster : clusters) {
      SDL_Surface* reference =
          TTF_RenderText_Blended(font, cluster.data(), cluster.size(), color);
      if (reference == nullptr) {
        continue;
      }
      const int width = std::min(reference->w, slot_width);
      const int height = std::min(reference->h, font_height);

      SDL_Surface* expected = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32);
      SDL_Surface* actual = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32);
      Expect(expected != nullptr && actual != nullptr, "cluster comparison surfaces should allocate");
      Expect(SDL_FillSurfaceRect(expected, nullptr, 0), "expected surface should clear");
      Expect(SDL_FillSurfaceRect(actual, nullptr, 0), "actual surface should clear");

      SDL_SetSurfaceBlendMode(reference, SDL_BLENDMODE_NONE);
      SDL_Rect src{0, 0, width, height};
      SDL_Rect dst{0, 0, width, height};
      Expect(SDL_BlitSurface(reference, &src, expected, &dst), "direct cluster blit should succeed");

      if (atlas->BlitInto(actual, 0, width, cluster, color)) {
        ++served;
        Expect(CountPixelDifferences(actual, expected) == 0,
               "an atlas-served cluster must be pixel-identical to a direct colour render");
      }
      SDL_DestroySurface(actual);
      SDL_DestroySurface(expected);
      SDL_DestroySurface(reference);
    }
  }
  Expect(served >= clusters.size(),
         "the cluster atlas should have served at least one full colour pass of the sample");

  const std::size_t resident = atlas->ResidentClusters();
  SDL_Surface* scratch = SDL_CreateSurface(slot_width, font_height, SDL_PIXELFORMAT_RGBA32);
  Expect(scratch != nullptr, "repeat scratch should allocate");
  for (int i = 0; i < 50; ++i) {
    Expect(SDL_FillSurfaceRect(scratch, nullptr, 0), "repeat scratch should clear");
    (void)atlas->BlitInto(scratch, 0, slot_width, clusters.front(), colors.front());
  }
  Expect(atlas->ResidentClusters() == resident,
         "re-blitting a resident cluster must not grow the atlas");

  Expect(!atlas->BlitInto(scratch, 0, slot_width, clusters.front(),
                          SDL_Color{0xff, 0xff, 0xff, 0x80}),
         "the cluster atlas must decline translucent colours");
  SDL_DestroySurface(scratch);

  TTF_CloseFont(font);
}

void TestGlyphClusterAtlasPastItsCapacityReplacesWhatWasNotUsedLately() {
  EnsureDummySdlVideoInitialized();
  TTF_Font* font = OpenTestMonospaceFont();
  Expect(font != nullptr, "cluster cap test should find a usable monospace font");

  const int font_height = std::max(1, TTF_GetFontHeight(font));
  auto atlas =
      microide::render::GlyphClusterAtlas::Build(font, SDL_PIXELFORMAT_RGBA32, 32, font_height);
  Expect(atlas != nullptr, "cluster atlas should build from a usable font");

  SDL_Surface* scratch = SDL_CreateSurface(32, font_height, SDL_PIXELFORMAT_RGBA32);
  Expect(scratch != nullptr, "cap scratch should allocate");
  const auto blit = [&](std::size_t index) {
    Expect(SDL_FillSurfaceRect(scratch, nullptr, 0), "cap scratch should clear");
    return atlas->BlitInto(scratch, 0, 16, LetterWithAMark(index), SDL_Color{0xff, 0xff, 0xff, 0xff});
  };
  const auto pixels_of = [&](std::size_t index) {
    Expect(blit(index), "the cluster is drawn from the atlas: " + std::to_string(index));
    const auto* bytes = static_cast<const std::uint8_t*>(scratch->pixels);
    return std::vector<std::uint8_t>(bytes, bytes + static_cast<std::size_t>(scratch->pitch) * scratch->h);
  };

  const std::size_t capacity = atlas->SlotCapacity();
  const std::size_t past = 64;
  const std::vector<std::uint8_t> first_cluster = pixels_of(0);
  for (std::size_t i = 1; i < capacity; ++i) {
    Expect(blit(i), "fixture: the font draws every cluster of the test: " + std::to_string(i));
  }
  Expect(atlas->ResidentClusters() == capacity && atlas->Rasterizations() == capacity,
         "fixture: the atlas is full, each cluster rasterized once");

  for (std::size_t i = 0; i < past; ++i) {
    Expect(blit(i), "a cluster used again stays in the atlas");
  }
  const std::vector<std::uint8_t> first_past = pixels_of(capacity);
  for (std::size_t i = 1; i < past; ++i) {
    Expect(blit(capacity + i), "a cluster past the capacity is drawn from the atlas too: " + std::to_string(i));
  }
  Expect(atlas->ResidentClusters() == capacity, "the atlas never holds more than its capacity");
  Expect(atlas->Rasterizations() == capacity + past, "each new cluster was rasterized once: " +
                                                         std::to_string(atlas->Rasterizations()));

  for (std::size_t i = 0; i < past; ++i) {
    Expect(blit(i) && blit(capacity + i), "the clusters used lately and the new ones are both still there");
  }
  Expect(atlas->Rasterizations() == capacity + past,
         "drawing them again rasterizes nothing: the slots replaced were ones not used lately: " +
             std::to_string(atlas->Rasterizations()));
  Expect(pixels_of(0) == first_cluster && pixels_of(capacity) == first_past && first_cluster != first_past,
         "a slot that was given to another cluster draws that cluster, and the others draw as before");

  SDL_DestroySurface(scratch);
  TTF_CloseFont(font);
}

void TestSdlTtfNonAsciiMeasuresAndDrawsOnTheCellGrid() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 120);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf", "exercises the SDL_ttf backend");
  const float cw = renderer.CharWidth();
  const auto cells = [&](const char* text) { return renderer.MeasureWidth(text) / cw; };
  Expect(std::abs(cells("\xE4\xB8\xAD") - 2.0f) <= 0.01f, "a CJK glyph is two cells");
  Expect(std::abs(cells("\xF0\x9F\x98\x80") - 2.0f) <= 0.01f, "an emoji is two cells");
  Expect(std::abs(cells("\xC3\xA9") - 1.0f) <= 0.01f, "e-acute is one cell");
  Expect(std::abs(cells("e\xCC\x81") - 1.0f) <= 0.01f, "e + combining acute is one cell");
  Expect(std::abs(cells("ab\xE4\xB8\xAD\x63\x64") - 6.0f) <= 0.01f,
         "ASCII around a wide glyph: 1 + 1 + 2 + 1 + 1");

  const float x = 16.0f;
  const float y = 8.0f;
  const SDL_Color white{255, 255, 255, 255};
  SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255);
  SDL_RenderClear(canvas.renderer());
  renderer.DrawString(canvas.renderer(), x, y, white, "a\xE4\xB8\xAD\x62");
  SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  Expect(pixels != nullptr, "read back the canvas");
  if (pixels == nullptr) {
    return;
  }
  const auto ink_in_cell = [&](std::size_t cell) {
    const int left = static_cast<int>(x + static_cast<float>(cell) * cw);
    const int right = static_cast<int>(x + static_cast<float>(cell + 1) * cw);
    for (int px = left; px < right; ++px) {
      for (int py = 0; py < pixels->h; ++py) {
        Uint8 r = 0;
        Uint8 g = 0;
        Uint8 b = 0;
        Uint8 a = 0;
        SDL_ReadSurfacePixel(pixels, px, py, &r, &g, &b, &a);
        if (r > 64) {
          return true;
        }
      }
    }
    return false;
  };
  Expect(ink_in_cell(0), "`a` paints cell 0");
  Expect(ink_in_cell(1) || ink_in_cell(2), "the wide glyph paints its two cells");
  Expect(ink_in_cell(3), "`b` paints cell 3, after the wide glyph's two cells");
  Expect(!ink_in_cell(4) && !ink_in_cell(5), "nothing is painted past the string's cells");
  SDL_DestroySurface(pixels);
}

void TestSdlTtfAWideSymbolOverhangsIntoTheBlankCellAfterIt() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 120);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf", "exercises the SDL_ttf backend");
  const float cw = renderer.CharWidth();
  const float x = 16.0f;
  const float y = 8.0f;
  const auto columns = [&](const char* text, std::size_t first, std::size_t last) {
    SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255);
    SDL_RenderClear(canvas.renderer());
    renderer.DrawString(canvas.renderer(), x, y, SDL_Color{255, 255, 255, 255}, text);
    std::vector<int> ink;
    SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
    if (pixels == nullptr) {
      return ink;
    }
    const int left = static_cast<int>(x + static_cast<float>(first) * cw);
    const int right = static_cast<int>(x + static_cast<float>(last) * cw);
    for (int px = left; px < right; ++px) {
      int column = 0;
      for (int py = 0; py < pixels->h; ++py) {
        Uint8 r = 0, g = 0, b = 0, a = 0;
        SDL_ReadSurfacePixel(pixels, px, py, &r, &g, &b, &a);
        column += r;
      }
      ink.push_back(column);
    }
    SDL_DestroySurface(pixels);
    return ink;
  };
  const auto any = [](const std::vector<int>& ink) {
    return std::any_of(ink.begin(), ink.end(), [](int v) { return v > 64; });
  };
  const char* const kStar = "\xE2\x9C\xB3";
  Expect(any(columns(kStar, 0, 1)), "a font on this machine covers U+2733, or the test proves nothing");
  const std::vector<int> cell_one = columns((std::string(kStar) + " b").c_str(), 1, 2);
  const std::vector<int> cell_zero = columns((std::string(kStar) + " b").c_str(), 0, 1);
  const bool reaches_edge = !cell_zero.empty() && cell_zero.back() > 64;
  Expect(any(cell_one) || !reaches_edge,
         "the star's right arm reaches into the blank cell after it instead of being cut at its own cell");
  Expect(columns((std::string(kStar) + "b").c_str(), 1, 2) == columns(" b", 1, 2),
         "a symbol never paints over the ink of the cell after it");
}

void TestSdlTtfAsciiRepeatedGlyphsMeasureByCharWidth() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 120);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf",
         "ASCII width regression should exercise the SDL_ttf backend");
  const float char_width = renderer.CharWidth();
  Expect(std::abs(renderer.MeasureWidth("!") - char_width) <= 0.01f,
         "single glyph width should match one character width");
  Expect(std::abs(renderer.MeasureWidth("!!") - (2.0f * char_width)) <= 0.01f,
         "double glyph width should match two character widths");
  Expect(std::abs(renderer.MeasureWidth("!!!") - (3.0f * char_width)) <= 0.01f,
         "triple glyph width should match three character widths");
}

void TestALineOfFactsDropsWholeFactsFromItsEnd() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 120);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  constexpr std::string_view kSeparator = " \xc2\xb7 ";
  constexpr std::string_view kLine = "2 need you \xc2\xb7 qa-local connected";
  const auto fit = [&](std::string_view text) {
    return std::string(renderer.FitWholeSegmentsEphemeralView(kLine, kSeparator, renderer.MeasureWidth(text)));
  };
  Expect(fit(kLine) == kLine, "a line that fits is shown whole");
  Expect(fit("2 need you \xc2\xb7 qa-local con\xe2\x80\xa6") == "2 need you",
         "a fact that does not fit is dropped, not cut: " + fit("2 need you \xc2\xb7 qa-local con\xe2\x80\xa6"));
  Expect(fit("2 need y\xe2\x80\xa6") == "2 need y\xe2\x80\xa6",
         "the first fact is cut only when it alone does not fit: " + fit("2 need y\xe2\x80\xa6"));
}

void TestAPathTooLongIsShortenedInTheMiddle() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 120);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  constexpr std::string_view kPath = "/srv/work/projects/taskflow";
  Expect(renderer.TruncateMiddleEphemeralView(kPath, renderer.MeasureWidth(kPath)) == kPath,
         "a path that fits is shown whole");
  const std::string shown(renderer.TruncateMiddleEphemeralView(kPath, renderer.MeasureWidth("/srv/wor\xe2\x80\xa6" "askflow")));
  Expect(shown.starts_with("/srv/w") && shown.ends_with("flow") && shown.find("\xe2\x80\xa6") != std::string::npos &&
             shown.find("projects") == std::string::npos,
         "a long path keeps its start and its end around the ellipsis: " + shown);
  Expect(renderer.MeasureWidth(shown) <= renderer.MeasureWidth("/srv/wor\xe2\x80\xa6" "askflow"), "and it fits");
}

void TestAPathShortenedInTheMiddleKeepsItsAccentsOnTheirLetters() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 120);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  const std::string path = "/srv/work/projects/cafe\xCC\x81.txt";
  for (std::size_t cells = 2; cells < 24; ++cells) {
    const std::string shown(
        renderer.TruncateMiddleEphemeralView(path, static_cast<float>(cells) * renderer.CharWidth()));
    Expect(shown.find("\xe2\x80\xa6\xCC\x81") == std::string::npos,
           "at " + std::to_string(cells) + " cells no accent sits on the ellipsis: " + shown);
  }
}

void TestSdlTtfTextureCacheLruProtectsARepeatedlyDrawnString() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 96);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf",
         "the texture-cache LRU test must exercise the SDL_ttf backend");

  const SDL_Color color{255, 255, 255, 255};
  constexpr int kDistinct = 5000;
  const std::uint64_t misses_before = microide::util::ReadPerformanceCounter(
      microide::util::PerfCounterId::RenderTextTextureCacheMisses);
  const std::uint64_t evictions_before = microide::util::ReadPerformanceCounter(
      microide::util::PerfCounterId::RenderTextTextureCacheEvictions);

  renderer.DrawString(canvas.renderer(), 0.0f, 0.0f, color, "hot");
  std::string cold;
  for (int i = 0; i < kDistinct; ++i) {
    cold = "cold-";
    cold += std::to_string(i);
    renderer.DrawString(canvas.renderer(), 0.0f, 0.0f, color, cold);
    renderer.DrawString(canvas.renderer(), 0.0f, 0.0f, color, "hot");
  }

  const std::uint64_t misses = microide::util::ReadPerformanceCounter(
                                   microide::util::PerfCounterId::RenderTextTextureCacheMisses) -
                               misses_before;
  const std::uint64_t evictions =
      microide::util::ReadPerformanceCounter(
          microide::util::PerfCounterId::RenderTextTextureCacheEvictions) -
      evictions_before;

  Expect(evictions > 0,
         "5,000 distinct strings against a 4,096-entry cap must evict, or this proves nothing");
  Expect(misses == static_cast<std::uint64_t>(kDistinct) + 1,
         "a string drawn on every pass must never be evicted by the cold ones around it");
}

void TestSdlTtfAsciiPrefixGlyphStaysFixedWhenAppendingMatches() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas single_canvas(320, 96);
  SoftwareCanvas triple_canvas(320, 96);
  microide::render::TextRenderer single_renderer;
  microide::render::TextRenderer triple_renderer;
  single_renderer.EnsureInitialized(single_canvas.renderer());
  triple_renderer.EnsureInitialized(triple_canvas.renderer());
  Expect(single_renderer.BackendName() == "sdl3_ttf" &&
             triple_renderer.BackendName() == "sdl3_ttf",
         "ASCII prefix stability test should exercise the SDL_ttf backend");

  const SDL_Color background = SDL_Color{0, 0, 0, 255};
  const SDL_Color foreground = SDL_Color{255, 0, 0, 255};
  Expect(SDL_SetRenderDrawColor(single_canvas.renderer(), background.r, background.g, background.b,
                                background.a),
         "ASCII prefix stability test should set the single canvas background");
  Expect(SDL_RenderClear(single_canvas.renderer()),
         "ASCII prefix stability test should clear the single canvas");
  Expect(SDL_SetRenderDrawColor(triple_canvas.renderer(), background.r, background.g, background.b,
                                background.a),
         "ASCII prefix stability test should set the triple canvas background");
  Expect(SDL_RenderClear(triple_canvas.renderer()),
         "ASCII prefix stability test should clear the triple canvas");

  single_renderer.DrawString(single_canvas.renderer(), 12.0f, 18.0f, foreground, "!");
  triple_renderer.DrawString(triple_canvas.renderer(), 12.0f, 18.0f, foreground, "!!!");

  SDL_Surface* single_pixels = SDL_RenderReadPixels(single_canvas.renderer(), nullptr);
  SDL_Surface* triple_pixels = SDL_RenderReadPixels(triple_canvas.renderer(), nullptr);
  Expect(single_pixels != nullptr && triple_pixels != nullptr,
         "ASCII prefix stability test should read back both canvases");

  const int cell_width = static_cast<int>(std::ceil(single_renderer.CharWidth()));
  const int cell_height = static_cast<int>(std::ceil(single_renderer.LineHeight()));
  const std::size_t differences =
      CountPixelDifferencesInRect(single_pixels, triple_pixels, 12, 18, cell_width, cell_height);

  SDL_DestroySurface(single_pixels);
  SDL_DestroySurface(triple_pixels);

  Expect(differences == 0,
         "the first glyph cell should be identical whether rendered alone or with appended matches");
}

void TestSdlTtfBlendedTextKeepsTransparentCorners() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(160, 80);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf",
         "blended-corner regression should exercise the SDL_ttf backend");

  Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 0),
         "blended-corner regression should set transparent canvas background");
  Expect(SDL_RenderClear(canvas.renderer()),
         "blended-corner regression should clear the canvas");
  renderer.DrawStringOn(canvas.renderer(), 20.0f, 20.0f, SDL_Color{255, 255, 255, 255},
                        SDL_Color{10, 20, 30, 255}, "abc");

  SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  Expect(pixels != nullptr, "blended-corner regression should read rendered pixels");
  Uint8 r = 0, g = 0, b = 0, a = 0;
  Expect(SDL_ReadSurfacePixel(pixels, 20, 20, &r, &g, &b, &a),
         "blended-corner regression should read top-left pixel");
  Expect(a == 0, "top-left blended text pixel should stay transparent");
  const int right_x = 20 + static_cast<int>(std::ceil(renderer.MeasureWidth("abc"))) - 1;
  const int bottom_y = 20 + static_cast<int>(std::ceil(renderer.LineHeight())) - 1;
  Expect(SDL_ReadSurfacePixel(pixels, std::max(0, right_x), std::max(0, bottom_y), &r, &g, &b, &a),
         "blended-corner regression should read bottom-right pixel");
  Expect(a == 0, "bottom-right blended text pixel should stay transparent");
  SDL_DestroySurface(pixels);
}

void TestTheUiFontFitsAChromeRowAtEveryScale() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(64, 64);
  for (const float scale : {0.5f, 1.0f, 1.05f, 1.1f, 1.25f, 1.5f, 1.75f, 2.0f, 3.0f}) {
    microide::render::TextRenderer renderer;
    renderer.EnsureInitialized(canvas.renderer(), scale, scale);
    Expect(renderer.BackendName() == "sdl3_ttf", "the row test should measure the real font");
    Expect(renderer.LineHeight() + 1.0f / scale <= microide::workspace::ui::kRowHeight,
           "at ui.scale " + std::to_string(scale) + " a line of the UI font (" +
               std::to_string(renderer.LineHeight()) + ") leaves a device pixel in a chrome row");
    for (const auto mode : {microide::workspace::OverlayMode::CommandPalette,
                            microide::workspace::OverlayMode::CommitPicker,
                            microide::workspace::OverlayMode::Completion}) {
      const auto list =
          microide::workspace::LayoutOverlayList(mode, SDL_FRect{0.0f, 0.0f, 600.0f, 400.0f}, 4, 0);
      const float row = microide::workspace::ScrollableListRowRect(list, 0).h;
      Expect(renderer.LineHeight() + 1.0f / scale <= row,
             "at ui.scale " + std::to_string(scale) + " an overlay row (" + std::to_string(row) +
                 ") holds a line of the UI font with a device pixel to spare");
    }
  }
}

void TestSdlTtfAsciiGlyphsStayWithinLineBands() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 160);

  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf",
         "SDL_ttf regression test should exercise the real font backend");

  SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255);
  Expect(SDL_RenderClear(canvas.renderer()),
         "renderer regression test should clear the software canvas");

  const float line_height = std::max(1.0f, renderer.LineHeight());
  const float first_line_y = 6.0f;
  const float second_line_y = first_line_y + line_height;
  renderer.DrawString(canvas.renderer(), 8.0f, first_line_y, SDL_Color{255, 0, 0, 255}, "HELLO");
  renderer.DrawString(canvas.renderer(), 8.0f, second_line_y, SDL_Color{0, 255, 0, 255}, "WORLD");

  SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  Expect(pixels != nullptr, "renderer regression test should read back rendered pixels");

  bool found_red = false;
  bool found_green = false;
  int max_red_y = -1;
  int min_green_y = pixels->h;
  for (int y = 0; y < pixels->h; ++y) {
    for (int x = 0; x < pixels->w; ++x) {
      Uint8 r = 0;
      Uint8 g = 0;
      Uint8 b = 0;
      Uint8 a = 0;
      Expect(SDL_ReadSurfacePixel(pixels, x, y, &r, &g, &b, &a),
             "renderer regression test should read software pixels");
      if (IsRedDominant(r, g, b, a)) {
        found_red = true;
        max_red_y = std::max(max_red_y, y);
      }
      if (IsGreenDominant(r, g, b, a)) {
        found_green = true;
        min_green_y = std::min(min_green_y, y);
      }
    }
  }

  SDL_DestroySurface(pixels);

  Expect(found_red, "first ASCII line should render red pixels");
  Expect(found_green, "second ASCII line should render green pixels");
  Expect(max_red_y < static_cast<int>(std::floor(second_line_y)),
         "ASCII glyph rendering should stay inside its line band instead of spilling into the next row");
  Expect(min_green_y >= static_cast<int>(std::floor(second_line_y)),
         "the second ASCII line should begin at its own row band");
}

void TestSdlTtfSetFontPointSizeResizesGlyphMetrics() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 160);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf",
         "font-size regression should exercise the SDL_ttf backend");

  const float base_char_width = renderer.CharWidth();
  const float base_line_height = renderer.LineHeight();
  Expect(base_char_width > 0.0f && base_line_height > 0.0f,
         "baseline font metrics should be positive");

  const std::size_t base_generation = renderer.MetricsGeneration();

  renderer.SetFontPointSize(24.0f);
  Expect(renderer.MetricsGeneration() != base_generation,
         "changing the point size must advance the metrics generation");
  const std::size_t large_generation = renderer.MetricsGeneration();
  const float large_char_width = renderer.CharWidth();
  const float large_line_height = renderer.LineHeight();
  Expect(large_char_width > base_char_width,
         "a larger point size should widen the monospace glyph advance");
  Expect(large_line_height > base_line_height,
         "a larger point size should increase the line height");
  Expect(std::abs(renderer.MeasureWidth("MM") - 2.0f * large_char_width) <= 0.5f,
         "measured ASCII width should track the resized monospace advance");

  renderer.SetFontPointSize(13.0f);
  Expect(renderer.MetricsGeneration() != large_generation,
         "restoring the point size must advance the metrics generation again");
  Expect(std::abs(renderer.CharWidth() - base_char_width) <= 0.5f,
         "restoring the default point size should restore the baseline char width");
  Expect(std::abs(renderer.LineHeight() - base_line_height) <= 0.5f,
         "restoring the default point size should restore the baseline line height");

  renderer.SetFontPointSize(1000.0f);
  Expect(renderer.CharWidth() > base_char_width,
         "an oversized request should clamp to the max supported size, not zero metrics");
}

void TestSdlTtfFontSizeSetBeforeInitializeIsKept() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 160);
  microide::render::TextRenderer reference;
  reference.EnsureInitialized(canvas.renderer());
  reference.SetFontPointSize(24.0f);

  microide::render::TextRenderer early;
  early.SetFontPointSize(24.0f);
  early.EnsureInitialized(canvas.renderer());
  Expect(early.BackendName() == "sdl3_ttf", "the test should exercise the SDL_ttf backend");
  Expect(std::abs(early.LineHeight() - reference.LineHeight()) <= 0.5f &&
             std::abs(early.CharWidth() - reference.CharWidth()) <= 0.5f,
         "a size set before initialisation should survive it: line height " +
             std::to_string(early.LineHeight()) + " vs " + std::to_string(reference.LineHeight()));
}

void TestSdlTtfStyledFacesResolveToTheFamilysFilesOrSynthesize() {
  using microide::util::FontStyle;
  using microide::render::SdlTtfTextBackend;
  TemporaryDirectory temp_dir;
  const microide::render::FontFace regular{.file = temp_dir.path() / "Fam-Regular.ttf"};
  WriteFile(regular.file, "");
  WriteFile(temp_dir.path() / "Fam-Bold.ttf", "");
  WriteFile(temp_dir.path() / "Fam-Oblique.ttf", "");
  Expect(SdlTtfTextBackend::StyledFace(regular, util::FontStyle::Bold).file == temp_dir.path() / "Fam-Bold.ttf",
         "-Regular's bold sibling is -Bold");
  Expect(SdlTtfTextBackend::StyledFace(regular, util::FontStyle::Italic).file == temp_dir.path() / "Fam-Oblique.ttf",
         "an -Oblique sibling is the italic");
  Expect(SdlTtfTextBackend::StyledFace(regular, util::FontStyle::BoldItalic).empty(),
         "no bold italic file: synthesized");
  Expect(SdlTtfTextBackend::StyledFace(regular, util::FontStyle::Regular).empty(), "regular is the file itself");

  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 60);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  const auto ink = [&](const microide::render::TextRenderer& face) {
    Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 0xff) && SDL_RenderClear(canvas.renderer()),
           "the canvas clears");
    face.DrawString(canvas.renderer(), 4.0f, 4.0f, SDL_Color{0xff, 0xff, 0xff, 0xff}, "WMWMWMWM");
    SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
    long total = 0;
    for (int y = 0; pixels != nullptr && y < pixels->h; ++y) {
      for (int x = 0; x < pixels->w; ++x) {
        Uint8 r = 0, g = 0, b = 0, a = 0;
        SDL_ReadSurfacePixel(pixels, x, y, &r, &g, &b, &a);
        total += g;
      }
    }
    SDL_DestroySurface(pixels);
    return total;
  };
  const long regular_ink = ink(renderer);
  const long bold_ink = ink(renderer.Face(util::FontStyle::Bold));
  Expect(regular_ink > 0 && bold_ink > regular_ink + regular_ink / 20,
         "the bold face draws heavier: regular " + std::to_string(regular_ink) + ", bold " +
             std::to_string(bold_ink));
}

void TestSdlTtfAFamilyInsideAFontCollectionOpensItsOwnFace() {
#if MICROIDE_HAS_SDL3_TTF
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(64, 32);
  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "the real SDL_ttf backend builds");
  if (!std::filesystem::exists("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc")) {
    std::fprintf(stderr, "skipped: this machine has no Noto Sans CJK collection\n");
    return;
  }
  Expect(backend->SetFontFamily("Noto Sans CJK JP"), "the first family of the collection opens");
  const float proportional = backend->CharWidth();
  Expect(backend->SetFontFamily("Noto Sans Mono CJK JP"), "another family of the same file is another face");
  Expect(backend->CharWidth() < proportional,
         "with its own cell: " + std::to_string(backend->CharWidth()) + " of " + std::to_string(proportional));
#endif
}

void TestSdlTtfAHyphenInAFamilyNameIsPartOfIt() {
  const std::filesystem::path fonts = "/usr/share/fonts/truetype/dejavu";
  std::error_code missing;
  if (!std::filesystem::exists(fonts / "DejaVuSansMono.ttf", missing) ||
      !std::filesystem::exists(fonts / "DejaVuSansMono-Bold.ttf", missing)) {
    std::fprintf(stderr, "skipped: this machine has no DejaVu Sans Mono files\n");
    return;
  }
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp;
  std::filesystem::copy_file(fonts / "DejaVuSansMono.ttf", temp.path() / "plain.ttf");
  std::filesystem::copy_file(fonts / "DejaVuSansMono-Bold.ttf", temp.path() / "hyphen.ttf");
  const auto renamed = [&](std::string_view file, std::string_view family) {
    return "<match target=\"scan\"><test name=\"file\"><string>" + (temp.path() / file).string() +
           "</string></test><edit name=\"family\" mode=\"assign_replace\"><string>" + std::string(family) +
           "</string></edit></match>";
  };
  WriteFile(temp.path() / "fonts.conf",
            "<?xml version=\"1.0\"?><!DOCTYPE fontconfig SYSTEM \"fonts.dtd\"><fontconfig><dir>" + temp.path().string() +
                "</dir><cachedir>" + (temp.path() / "cache").string() + "</cachedir>" +
                renamed("plain.ttf", "Probe Mono") + renamed("hyphen.ttf", "Probe Mono-g") + "</fontconfig>");
  ScopedEnvVar config("FONTCONFIG_FILE", (temp.path() / "fonts.conf").string());
  SoftwareCanvas canvas(160, 40);
  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "the real SDL_ttf backend builds");
  Expect(backend->SetFontFamily("Probe Mono"), "the plain family opens");
  Expect(backend->SetFontFamily("Probe Mono-g"), "the family with a hyphen is another font, not the plain one again");
}

void TestSdlTtfSetFontFamilyResilientToUnresolved() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 160);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf",
         "font-family test should exercise the SDL_ttf backend");

  const float base_char_width = renderer.CharWidth();
  Expect(base_char_width > 0.0f, "baseline metrics should be positive");

  Expect(!renderer.SetFontFamily("this-font-does-not-exist-zzz"),
         "an unresolved font family should report no change");
  Expect(std::abs(renderer.CharWidth() - base_char_width) <= 0.01f,
         "an unresolved font family must keep the current font metrics");
  Expect(renderer.MeasureWidth("MM") > 0.0f,
         "text rendering stays functional after an unresolved family request");

  Expect(!renderer.SetFontFamily(""),
         "empty family resolves to the current default and reports no change");
}

void TestSdlTtfAnUnknownFamilyIsTheDefaultFontWhateverWasOpen() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 160);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf", "the unknown-family test should exercise the SDL_ttf backend");
  renderer.SetFontPointSize(20.0f);
  const float default_line = renderer.LineHeight();
  const float default_width = renderer.CharWidth();
  Expect(renderer.SetFontFamily("DejaVu Sans Mono"), "a family other than the default opens");
  Expect(renderer.LineHeight() != default_line || renderer.CharWidth() != default_width,
         "and its metrics are not the default font's");
  Expect(renderer.SetFontFamily("this-font-does-not-exist-zzz"),
         "a family that does not exist replaces the family that was open");
  Expect(renderer.LineHeight() == default_line && renderer.CharWidth() == default_width,
         "with the default font: line " + std::to_string(renderer.LineHeight()) + " for " +
             std::to_string(default_line));
  const microide::render::TextRenderer& bold = renderer.Face(microide::util::FontStyle::Bold);
  Expect(bold.LineHeight() == default_line,
         "and a styled face made afterwards is a face of the same font: bold line " +
             std::to_string(bold.LineHeight()) + " for " + std::to_string(default_line));
  renderer.SetFontFamily("");
}

void TestSdlTtfAFragmentOfAFamilyNameIsNoFamily() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 160);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf", "the fragment test should exercise the SDL_ttf backend");
  const float base_char_width = renderer.CharWidth();
  Expect(!renderer.SetFontFamily("x"), "a one-letter fragment names no family");
  Expect(std::abs(renderer.CharWidth() - base_char_width) <= 0.01f, "and the font stays as it was");
  const std::vector<std::string> families = renderer.FixedWidthFontFamilies();
  for (const std::string& family : families) {
    std::string letters;
    for (const char c : family) {
      if (std::isalpha(static_cast<unsigned char>(c)) != 0) {
        letters.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
      }
    }
    if (letters.size() < 10) {
      continue;
    }
    const std::string fragment = letters.substr(letters.size() / 2 - 2, 4);
    bool names_a_family = false;
    for (const std::string& other : families) {
      std::string other_letters;
      for (const char c : other) {
        if (std::isalpha(static_cast<unsigned char>(c)) != 0) {
          other_letters.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
      }
      names_a_family = names_a_family || other_letters.starts_with(fragment);
    }
    if (names_a_family) {
      continue;
    }
    Expect(!renderer.SetFontFamily(fragment),
           "'" + fragment + "', from inside '" + family + "', names no family");
    break;
  }
}

void TestSdlTtfRepeatedFontFamilySwapsStayFunctional() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 160);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf",
         "font-family swap test should exercise the SDL_ttf backend");

  const std::vector<std::string> families = renderer.FixedWidthFontFamilies();
  std::vector<std::string> cycle = {"", "DejaVu Sans Mono", "Liberation Mono", ""};
  for (std::size_t i = 0; i < families.size() && i < 6; ++i) {
    cycle.push_back(families[i]);
  }
  for (int round = 0; round < 4; ++round) {
    for (const std::string& family : cycle) {
      renderer.SetFontFamily(family);
      Expect(renderer.CharWidth() > 0.0f,
             "metrics stay valid across repeated font-family swaps");
      Expect(renderer.MeasureWidth("Mg") > 0.0f,
             "text rendering stays functional across repeated font-family swaps");
    }
  }
  renderer.SetFontFamily("");
}

void TestSdlTtfFixedWidthFontFamiliesDrawLatinAtOneWidth() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 160);
  microide::render::TextRenderer renderer;
  renderer.EnsureInitialized(canvas.renderer());
  Expect(renderer.BackendName() == "sdl3_ttf",
         "font enumeration test should exercise the SDL_ttf backend");
  const std::vector<std::string> families = renderer.FixedWidthFontFamilies();
  for (const std::string& family : families) {
    Expect(!family.empty(), "enumerated font families must be non-empty names");
    Expect(family.find("Emoji") == std::string::npos, "an emoji font that claims mono is not listed: " + family);
    Expect(renderer.SetFontFamily(family) || renderer.CharWidth() > 0.0f, "a listed family opens: " + family);
    const float narrow = renderer.MeasureWidth("iiii");
    const float wide = renderer.MeasureWidth("WWWW");
    Expect(narrow > 0.0f && std::abs(narrow - wide) <= 0.5f,
           "a listed family draws Latin letters at one width: " + family + " (iiii " + std::to_string(narrow) +
               ", WWWW " + std::to_string(wide) + ")");
  }
  renderer.SetFontFamily("");
}

void TestSdlTtfFontDisplayNameCollapsesWeightVariants() {
  using microide::render::SdlTtfTextBackend;
  const auto name = [](std::string_view stem) {
    return SdlTtfTextBackend::FontDisplayNameFromStemForTesting(stem);
  };

  Expect(name("C059-Roman") == "C 059", "C059-Roman should map to 'C 059'");
  Expect(name("C059-Bold") == "C 059", "C059-Bold should map to 'C 059'");
  Expect(name("C059-Italic") == "C 059", "C059-Italic should map to 'C 059'");
  Expect(name("C059-BdIta") == "C 059", "C059-BdIta (abbrev) should map to 'C 059'");

  Expect(name("DejaVuSansMono") == "Deja Vu Sans Mono", "base DejaVu stem splits camelCase");
  Expect(name("DejaVuSansMono-Bold") == "Deja Vu Sans Mono", "-Bold tail stripped");
  Expect(name("DejaVuSansMono-BoldOblique") == "Deja Vu Sans Mono",
         "concatenated BoldOblique tail stripped");

  Expect(name("SomeFont-Bold-Italic") == "Some Font", "multiple separated style tails stripped");

  Expect(name("Source-Code") == "Source Code", "non-style tail kept");
}

#endif

void TestDecoratedTextGridRendererPaintsRowFillAndUnderline() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(160, 48);

  Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255),
         "decorated text grid test should set the software canvas background");
  Expect(SDL_RenderClear(canvas.renderer()),
         "decorated text grid test should clear the software canvas");

  microide::render::TextRenderer text_renderer;
  microide::editor::DecoratedTextGridRenderer renderer;
  microide::editor::DecoratedTextRow row;
  row.fills.push_back(microide::editor::DecoratedTextFill{
      .rect = SDL_FRect{8.0f, 6.0f, 112.0f, 14.0f},
      .color = SDL_Color{0x10, 0x40, 0x70, 0xff},
  });
  row.underlines.push_back(microide::editor::DecoratedUnderline{
      .rect = SDL_FRect{32.0f, 18.0f, 32.0f, 1.0f},
      .color = SDL_Color{0xd0, 0x30, 0x20, 0xff},
  });

  renderer.RenderRow(canvas.renderer(), text_renderer, row);

  SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  Expect(pixels != nullptr, "decorated text grid test should read software pixels");

  Uint8 r = 0;
  Uint8 g = 0;
  Uint8 b = 0;
  Uint8 a = 0;
  Expect(SDL_ReadSurfacePixel(pixels, 12, 10, &r, &g, &b, &a),
         "decorated text grid test should read the row fill pixel");
  Expect(r == 0x10 && g == 0x40 && b == 0x70 && a == 0xff,
         "decorated text grid renderer should paint the full row fill before text");

  Expect(SDL_ReadSurfacePixel(pixels, 40, 17, &r, &g, &b, &a),
         "decorated text grid test should read the pixel above the underline");
  Expect(r == 0x10 && g == 0x40 && b == 0x70 && a == 0xff,
         "decorated text grid renderer should preserve the row fill above the underline band");

  ExpectDimmedOver(pixels, 40, 18, SDL_Color{0xd0, 0x30, 0x20, 0xff}, 0.55,
                   SDL_Color{0x10, 0x40, 0x70, 0xff},
                   "decorated text grid renderer should paint the underline without recoloring the "
                   "whole row");

  Expect(SDL_ReadSurfacePixel(pixels, 132, 10, &r, &g, &b, &a),
         "decorated text grid test should read a pixel outside the fill");
  Expect(r == 0x00 && g == 0x00 && b == 0x00 && a == 0xff,
         "decorated text grid renderer should leave pixels outside the row fill untouched");

  SDL_DestroySurface(pixels);
}

void TestEditorViewRendererPaintsSelectedRowsAndInlineHighlightsThroughDecoratedGrid() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 72);

  Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255),
         "editor renderer test should set the software canvas background");
  Expect(SDL_RenderClear(canvas.renderer()),
         "editor renderer test should clear the software canvas");

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  theme.editor_background = SDL_Color{0x08, 0x08, 0x08, 0xff};
  theme.gutter_background = SDL_Color{0x12, 0x12, 0x12, 0xff};
  theme.row_highlight = SDL_Color{0x24, 0x44, 0x64, 0xff};
  theme.selection_fill = SDL_Color{0x74, 0x24, 0x24, 0xff};
  theme.search_match = SDL_Color{0x24, 0x74, 0x24, 0xff};
  theme.search_match_active = SDL_Color{0x24, 0x24, 0x74, 0xff};

  microide::editor::TextViewport viewport;
  viewport.LoadContent("alpha beta gamma\nomega\n", "/tmp/editor-render.cpp");
  viewport.MoveCursorTo(0, 6);
  viewport.MoveCursorTo(0, 10, true);

  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport,
                  SDL_FRect{0.0f, 0.0f, 220.0f, 72.0f}, false, "alpha",
                  microide::editor::SelectionRange{
                      .start = microide::editor::TextPosition{0, 0},
                      .end = microide::editor::TextPosition{0, 5},
                  });

  SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  Expect(pixels != nullptr, "editor renderer test should read software pixels");

  Uint8 r = 0;
  Uint8 g = 0;
  Uint8 b = 0;
  Uint8 a = 0;
  Expect(SDL_ReadSurfacePixel(pixels, 5, 10, &r, &g, &b, &a),
         "editor renderer test should read the selected gutter pixel");
  Expect(r == theme.row_highlight.r && g == theme.row_highlight.g &&
             b == theme.row_highlight.b && a == theme.row_highlight.a,
         "selected editor rows should paint the whole row highlight across the gutter");

  Expect(SDL_ReadSurfacePixel(pixels, 69, 10, &r, &g, &b, &a),
         "editor renderer test should read the active search pixel");
  Expect(r == theme.search_match_active.r && g == theme.search_match_active.g &&
             b == theme.search_match_active.b && a == theme.search_match_active.a,
         "active search matches should sit above the row fill inside the shared decorated grid");

  Expect(SDL_ReadSurfacePixel(pixels, 75, 10, &r, &g, &b, &a),
         "editor renderer test should read the selection pixel");
  Expect(r == theme.selection_fill.r && g == theme.selection_fill.g &&
             b == theme.selection_fill.b && a == theme.selection_fill.a,
         "editor selections should paint as inline fills on top of the selected-row background");

  Expect(SDL_ReadSurfacePixel(pixels, 79, 10, &r, &g, &b, &a),
         "editor renderer test should read the plain selected-row pixel");
  Expect(r == theme.row_highlight.r && g == theme.row_highlight.g &&
             b == theme.row_highlight.b && a == theme.row_highlight.a,
         "editor text outside inline highlights should preserve the whole-row selected background");

  Expect(SDL_ReadSurfacePixel(pixels, 5, 24, &r, &g, &b, &a),
         "editor renderer test should read the unselected gutter pixel");
  Expect(r == theme.gutter_background.r && g == theme.gutter_background.g &&
             b == theme.gutter_background.b && a == theme.gutter_background.a,
         "unselected editor rows should keep the gutter background when no row fill is present");

  SDL_DestroySurface(pixels);
}

void TestEditorViewRendererReadsLinesWithoutMaterializingThem() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 240);
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  const microide::render::Theme theme = microide::render::MakeDefaultTheme();

  std::string content;
  for (int i = 0; i < 400; ++i) {
    content += "int value_" + std::to_string(i) + " = compute(" + std::to_string(i) + ");\n";
  }
  microide::editor::TextViewport viewport;
  viewport.LoadContent(content, "/tmp/editor-render-zero-copy.cpp");

  microide::editor::EditorViewRenderer renderer;
  for (std::size_t top = 0; top < 300; top += 20) {
    viewport.SetScrollLine(top);
    renderer.Render(canvas.renderer(), text_renderer, theme, viewport,
                    SDL_FRect{0.0f, 0.0f, 320.0f, 240.0f}, false, "", std::nullopt);
  }

  Expect(viewport.lines().materialized_line_count() == 0,
         "the editor render path must read lines through LineView, not the copying "
         "operator[] accessor (materialized " +
             std::to_string(viewport.lines().materialized_line_count()) + " lines)");
}

void TestEditorViewRendererUsesWrappedRowsAndSuppressesContinuationGutterNumbers() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(84, 90);

  microide::render::TextRenderer text_renderer;
  auto backend = std::make_unique<CountingTextBackend>();
  auto* backend_ptr = backend.get();
  TextRendererTestAccess::SetBackend(text_renderer, std::move(backend));

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  microide::editor::TextViewport viewport;
  viewport.LoadContent("abcdefghijklmnopqrst\nxy", "/tmp/editor-wrap-render.cpp");
  viewport.SetSoftWrap(true);

  const SDL_FRect rect{0.0f, 0.0f, 84.0f, 90.0f};
  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false);

  const auto& calls = backend_ptr->draw_calls();
  const std::string draw_summary = SummarizeDrawCalls(calls);
  Expect(FindDrawCall(calls, "abcdefgh", false) != nullptr, draw_summary);
  Expect(FindDrawCall(calls, "ijklmnop", false) != nullptr, draw_summary);
  Expect(FindDrawCall(calls, "qrst", false) != nullptr, draw_summary);
  Expect(FindDrawCall(calls, "xy", false) != nullptr, draw_summary);

  Expect(CountDrawCallsWithText(calls, "1") == 1,
         "the gutter should draw the logical line number only on the first wrapped row");
  Expect(CountDrawCallsWithText(calls, "2") == 1,
         "the gutter should still draw later logical line numbers once each");
}

void TestEditorViewRendererSearchHighlightsTrackHorizontalScroll() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 72);

  Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255),
         "horizontal-scroll search renderer test should set the software canvas background");
  Expect(SDL_RenderClear(canvas.renderer()),
         "horizontal-scroll search renderer test should clear the software canvas");

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  theme.editor_background = SDL_Color{0x08, 0x08, 0x08, 0xff};
  theme.row_highlight = theme.editor_background;
  theme.search_match = SDL_Color{0x24, 0x74, 0x24, 0xff};
  theme.search_match_active = SDL_Color{0x24, 0x24, 0x74, 0xff};

  microide::editor::TextViewport viewport;
  viewport.LoadContent("0123456789 target suffix\n", "/tmp/editor-scroll-search.cpp");
  viewport.SetHorizontalScroll(7);

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 72.0f};
  const auto metrics =
      microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);
  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "target");

  SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  Expect(pixels != nullptr,
         "horizontal-scroll search renderer test should read software pixels");

  const int row_y = static_cast<int>(metrics.first_line_y + 2.0f);
  const std::size_t match_start_column = viewport.lines().front().find("target");
  const std::size_t match_start_visual = microide::editor::TextLayout::VisualColumnForTextColumn(
      viewport.lines().front(), match_start_column, viewport.tab_size());
  const int expected_start_x = static_cast<int>(
      metrics.text_x + static_cast<float>(match_start_visual - viewport.horizontal_scroll()));
  const int expected_end_x = expected_start_x + static_cast<int>(std::string_view("target").size()) - 1;
  Uint8 r = 0;
  Uint8 g = 0;
  Uint8 b = 0;
  Uint8 a = 0;

  Expect(SDL_ReadSurfacePixel(pixels, expected_start_x, row_y, &r, &g, &b, &a),
         "horizontal-scroll search renderer test should read the scrolled match pixel");
  Expect(r == theme.search_match.r && g == theme.search_match.g &&
             b == theme.search_match.b && a == theme.search_match.a,
         "search highlight should move left with the horizontally scrolled text");

  int first_highlight_x = -1;
  int last_highlight_x = -1;
  for (int x = 0; x < pixels->w; ++x) {
    Expect(SDL_ReadSurfacePixel(pixels, x, row_y, &r, &g, &b, &a),
           "horizontal-scroll search renderer test should scan rendered row pixels");
    if (r == theme.search_match.r && g == theme.search_match.g && b == theme.search_match.b &&
        a == theme.search_match.a) {
      if (first_highlight_x < 0) {
        first_highlight_x = x;
      }
      last_highlight_x = x;
    }
  }
  Expect(first_highlight_x == expected_start_x,
         "search highlight should start at the horizontally scrolled text position");
  Expect(last_highlight_x == expected_end_x,
         "search highlight width should stay anchored to the scrolled match span");

  SDL_DestroySurface(pixels);
}

#ifndef NDEBUG
void TestEditorViewRendererReusesWrapCacheAcrossFrames() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(84, 90);

  microide::render::TextRenderer text_renderer;
  auto backend = std::make_unique<CountingTextBackend>();
  auto* backend_ptr = backend.get();
  TextRendererTestAccess::SetBackend(text_renderer, std::move(backend));

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  microide::editor::TextViewport viewport;
  viewport.LoadContent("abcdefghijklmnopqrst\nxy", "/tmp/editor-wrap-cache.cpp");
  viewport.SetSoftWrap(true);

  const SDL_FRect rect{0.0f, 0.0f, 84.0f, 90.0f};
  microide::editor::EditorViewRenderer renderer;
  const std::size_t before_frames = viewport.WrappedRowLayoutBuildCountForDebug();
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false);
  const std::size_t after_first_frame = viewport.WrappedRowLayoutBuildCountForDebug();
  backend_ptr->ResetDrawCalls();

  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false);
  const std::size_t after_second_frame = viewport.WrappedRowLayoutBuildCountForDebug();

  Expect(after_second_frame - before_frames <= 1,
         "two consecutive wrapped renders without edits or resize should rebuild the wrap cache at most once");
  Expect(after_second_frame == after_first_frame,
         "a second wrapped render without edits or resize should reuse the cached wrap layout");
}
#endif

void TestEditorViewRendererAdvancesPastWrappedEmptyLines() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(84, 90);

  microide::render::TextRenderer text_renderer;
  auto backend = std::make_unique<CountingTextBackend>();
  auto* backend_ptr = backend.get();
  TextRendererTestAccess::SetBackend(text_renderer, std::move(backend));

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  microide::editor::TextViewport viewport;
  viewport.LoadContent("\nabcdefghijk", "/tmp/editor-wrap-empty-line.cpp");
  viewport.SetSoftWrap(true);

  const SDL_FRect rect{0.0f, 0.0f, 84.0f, 90.0f};
  const auto metrics = microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);
  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false);

  const auto& calls = backend_ptr->draw_calls();
  const auto* line_two_gutter = FindDrawCallWithText(calls, "2");
  const auto* wrapped_text = FindDrawCall(calls, "abcdefgh", false);
  const auto* wrapped_tail = FindDrawCall(calls, "ijk", false);
  Expect(line_two_gutter != nullptr,
         "rendering an empty wrapped line should still advance the gutter to the next logical line");
  Expect(wrapped_text != nullptr && std::fabs(wrapped_text->y - (metrics.first_line_y + metrics.line_height)) < 0.01f,
         "text after an empty wrapped line should render on the next visual row");
  Expect(wrapped_tail != nullptr && std::fabs(wrapped_tail->y - (metrics.first_line_y + 2.0f * metrics.line_height)) < 0.01f,
         "wrapped text after an empty line should continue onto subsequent wrapped rows");
}

void TestEditorViewRendererFillsEveryCaretsSelection() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 72);
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  theme.selection_fill = SDL_Color{0x74, 0x24, 0x24, 0xff};

  microide::editor::TextViewport viewport;
  viewport.LoadContent("alpha beta\nalpha beta\n", "/tmp/editor-carets.txt");
  viewport.MoveCursorTo(0, 6);
  viewport.MoveCursorTo(0, 10, true);

  const microide::editor::EditorViewRenderer renderer;
  const auto selected_pixels = [&]() {
    renderer.Render(canvas.renderer(), text_renderer, theme, viewport, SDL_FRect{0.0f, 0.0f, 220.0f, 72.0f},
                    false);
    SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
    Expect(pixels != nullptr, "the canvas can be read");
    std::size_t count = 0;
    for (int y = 0; y < pixels->h; ++y) {
      for (int x = 0; x < pixels->w; ++x) {
        Uint8 r = 0;
        Uint8 g = 0;
        Uint8 b = 0;
        Uint8 a = 0;
        Expect(SDL_ReadSurfacePixel(pixels, x, y, &r, &g, &b, &a), "the pixel can be read");
        count += r == theme.selection_fill.r && g == theme.selection_fill.g && b == theme.selection_fill.b;
      }
    }
    SDL_DestroySurface(pixels);
    return count;
  };
  const std::size_t one_selection = selected_pixels();
  Expect(one_selection > 0, "the primary selection is filled");
  viewport.AddSecondaryCaretWithRange({.start = {1, 6}, .end = {1, 10}});
  Expect(selected_pixels() == 2 * one_selection, "a second caret's equal selection is filled like the first");
}

std::vector<microide::editor::EditorRowRecordFingerprint> FingerprintEditorRowsWithCarets(
    const microide::render::TextRenderer& text_renderer,
    const microide::render::Theme& theme,
    microide::editor::TextViewport& viewport,
    const SDL_FRect& rect) {
  const std::optional<microide::editor::SelectionRange> no_range;
  const std::optional<microide::editor::EditorBlameOverlay> no_blame;
  const microide::editor::EditorViewRenderer renderer;
  std::vector<microide::editor::EditorRowRecordFingerprint> rows;
  renderer.FingerprintRows(
      microide::editor::EditorViewRenderer::RowsArgs{
          .text_renderer = text_renderer,
          .theme = theme,
          .viewport = viewport,
          .rect = rect,
          .draw_caret = true,
          .active_search_match = no_range,
          .blame_overlay = no_blame,
          .find_scope = no_range,
      },
      rows);
  return rows;
}

std::string CaretPartText(const std::vector<microide::editor::EditorRowRecordFingerprint>& rows, std::size_t row) {
  return std::to_string(rows[row].parts[microide::editor::EditorRowRecordFingerprint::kCarets]);
}

void TestEditorViewRendererPaintsASecondaryCaretOnAnEmptyLine() {
  using Fingerprint = microide::editor::EditorRowRecordFingerprint;
  EnsureDummySdlVideoInitialized();
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  const microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent("ab\n\nab\n", "/tmp/editor-empty-line-caret.txt");
  viewport.MoveCursorTo(0, 0);
  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 120.0f};
  const auto metrics = microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);
  viewport.SetViewportSize(metrics.visible_rows, metrics.visible_columns);

  const std::vector<Fingerprint> before = FingerprintEditorRowsWithCarets(text_renderer, theme, viewport, rect);
  viewport.AddSecondaryCaret(1, 0);
  const std::vector<Fingerprint> after = FingerprintEditorRowsWithCarets(text_renderer, theme, viewport, rect);

  Expect(viewport.secondary_carets().size() == 1 &&
             viewport.secondary_carets().front() == microide::editor::TextPosition{1, 0},
         "fixture: one secondary caret sits on the empty line; carets: " +
             std::to_string(viewport.secondary_carets().size()));
  Expect(before.size() >= 3 && after.size() == before.size(),
         "fixture: the three text rows are fingerprinted; before " + std::to_string(before.size()) + ", after " +
             std::to_string(after.size()));
  if (before.size() < 3 || after.size() != before.size()) {
    return;
  }
  Expect(after[0].parts[Fingerprint::kCarets] == before[0].parts[Fingerprint::kCarets],
         "fixture: the primary caret's row is unchanged; before " + CaretPartText(before, 0) + ", after " +
             CaretPartText(after, 0));
  Expect(after[1].parts[Fingerprint::kCarets] != before[1].parts[Fingerprint::kCarets],
         "a secondary caret on an empty line is painted on its row; caret part before " + CaretPartText(before, 1) +
             ", after " + CaretPartText(after, 1));
}

void TestEditorViewRendererPaintsASecondaryCaretAtTheEndOfALineScrolledOutOfView() {
  using Fingerprint = microide::editor::EditorRowRecordFingerprint;
  EnsureDummySdlVideoInitialized();
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  const microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent("abc\n" + std::string(1000, 'x') + "\n", "/tmp/editor-scrolled-line-end-caret.txt");
  viewport.MoveCursorTo(1, 6);
  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 120.0f};
  const auto metrics = microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);
  viewport.SetViewportSize(metrics.visible_rows, metrics.visible_columns);
  viewport.SetHorizontalScroll(3);
  Expect(viewport.horizontal_scroll() == 3,
         "fixture: the view is scrolled three columns right; scroll " +
             std::to_string(viewport.horizontal_scroll()));

  const std::vector<Fingerprint> before = FingerprintEditorRowsWithCarets(text_renderer, theme, viewport, rect);
  viewport.AddSecondaryCaret(0, 3);
  const std::vector<Fingerprint> after = FingerprintEditorRowsWithCarets(text_renderer, theme, viewport, rect);

  Expect(viewport.horizontal_scroll() == 3,
         "fixture: adding the caret keeps the scroll; scroll " + std::to_string(viewport.horizontal_scroll()));
  Expect(viewport.secondary_carets().size() == 1 &&
             viewport.secondary_carets().front() == microide::editor::TextPosition{0, 3},
         "fixture: one secondary caret sits at the end of the short line; carets: " +
             std::to_string(viewport.secondary_carets().size()));
  Expect(before.size() >= 2 && after.size() == before.size(),
         "fixture: both text rows are fingerprinted; before " + std::to_string(before.size()) + ", after " +
             std::to_string(after.size()));
  if (before.size() < 2 || after.size() != before.size()) {
    return;
  }
  Expect(after[0].parts[Fingerprint::kCarets] != before[0].parts[Fingerprint::kCarets],
         "a secondary caret at the end of a line whose text is scrolled out is painted at the left edge; caret part "
         "before " +
             CaretPartText(before, 0) + ", after " + CaretPartText(after, 0));
}

void TestEditorViewRendererPaintsASecondaryCaretAtTheRightEdgeAndNoneBeyondIt() {
  using Fingerprint = microide::editor::EditorRowRecordFingerprint;
  EnsureDummySdlVideoInitialized();
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  const microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  const std::string long_line(1000, 'x');
  viewport.LoadContent(long_line + "\n" + long_line + "\n", "/tmp/editor-right-edge-caret.txt");
  viewport.MoveCursorTo(1, 2);
  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 120.0f};
  const auto metrics = microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);
  viewport.SetViewportSize(metrics.visible_rows, metrics.visible_columns);
  const std::size_t edge = viewport.visible_columns();
  Expect(viewport.horizontal_scroll() == 0 && edge > 2, "fixture: the view starts at column 0");

  const std::vector<Fingerprint> none = FingerprintEditorRowsWithCarets(text_renderer, theme, viewport, rect);
  viewport.AddSecondaryCaret(0, edge);
  const std::vector<Fingerprint> at_the_edge = FingerprintEditorRowsWithCarets(text_renderer, theme, viewport, rect);
  viewport.ClearSecondaryCarets();
  viewport.AddSecondaryCaret(0, edge + 1);
  const std::vector<Fingerprint> beyond = FingerprintEditorRowsWithCarets(text_renderer, theme, viewport, rect);
  Expect(viewport.horizontal_scroll() == 0, "fixture: adding the carets keeps the scroll");
  Expect(!none.empty() && at_the_edge.size() == none.size() && beyond.size() == none.size(),
         "fixture: the rows are fingerprinted");
  if (none.empty() || at_the_edge.size() != none.size() || beyond.size() != none.size()) {
    return;
  }
  Expect(at_the_edge[0].parts[Fingerprint::kCarets] != none[0].parts[Fingerprint::kCarets],
         "a secondary caret right after the last visible cell is painted, as the primary is there");
  Expect(beyond[0].parts[Fingerprint::kCarets] == none[0].parts[Fingerprint::kCarets],
         "and one a column further is not");
}

void TestEditorViewRendererShowsAnEndOfLineTextOnTheLastRowOfAWrappedLine() {
  using Fingerprint = microide::editor::EditorRowRecordFingerprint;
  EnsureDummySdlVideoInitialized();
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  const microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent("short\n", "/tmp/editor-wrapped-end-of-line-text.txt");
  viewport.SetSoftWrap(true);
  const SDL_FRect rect{0.0f, 0.0f, 400.0f, 120.0f};
  const auto metrics = microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);
  viewport.SetViewportSize(metrics.visible_rows, metrics.visible_columns);
  viewport.MoveCursorTo(0, 5);
  viewport.InsertText(std::string(metrics.visible_columns + 2, 'x'));
  Expect(viewport.visual_line_count() >= 2 && viewport.WrappedVisualRowLayout(1).line_index == 0,
         "fixture: the first line takes two rows");

  const std::optional<microide::editor::SelectionRange> no_range;
  const std::optional<microide::editor::EditorBlameOverlay> no_blame;
  const microide::editor::EditorViewRenderer renderer;
  const auto fingerprint = [&](const microide::editor::FileDecorations* decorations) {
    std::vector<Fingerprint> rows;
    renderer.FingerprintRows(
        microide::editor::EditorViewRenderer::RowsArgs{
            .text_renderer = text_renderer,
            .theme = theme,
            .viewport = viewport,
            .rect = rect,
            .active_search_match = no_range,
            .blame_overlay = no_blame,
            .plugin_decorations = decorations,
            .find_scope = no_range,
        },
        rows);
    return rows;
  };
  microide::editor::FileDecorations decorations;
  decorations.inline_texts = {microide::editor::InlineTextDecoration{.line = 0, .text = "note"}};
  const std::vector<Fingerprint> plain = fingerprint(nullptr);
  const std::vector<Fingerprint> decorated = fingerprint(&decorations);
  Expect(plain.size() >= 2 && decorated.size() == plain.size(), "fixture: both rows are fingerprinted");
  if (plain.size() < 2 || decorated.size() != plain.size()) {
    return;
  }
  Expect(decorated[1].parts[Fingerprint::kTrailing] != plain[1].parts[Fingerprint::kTrailing],
         "the text after the line is on the row where the line ends");
  Expect(decorated[0].parts[Fingerprint::kTrailing] == plain[0].parts[Fingerprint::kTrailing],
         "and not on the row it started on");
}

void TestEditorViewRendererPaintsAPreviousRowSecondaryCaretOnOneWrappedRow() {
  using Fingerprint = microide::editor::EditorRowRecordFingerprint;
  EnsureDummySdlVideoInitialized();
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  const microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent("abcdefghijklmnopqrstuvwxyz\nz", "/tmp/editor-wrap-secondary-caret.cpp");
  viewport.SetSoftWrap(true);
  const SDL_FRect rect{0.0f, 0.0f, 84.0f, 120.0f};
  const auto metrics = microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);
  viewport.SetViewportSize(metrics.visible_rows, metrics.visible_columns);
  Expect(metrics.visible_columns == 8,
         "fixture: the pane is eight columns wide; columns " + std::to_string(metrics.visible_columns));

  viewport.MoveCursorTo(1, 0);
  viewport.MoveCursorLineEnd(false);
  const std::vector<Fingerprint> plain = FingerprintEditorRowsWithCarets(text_renderer, theme, viewport, rect);

  viewport.MoveCursorTo(1, 0);
  viewport.AddSecondaryCaret(0, 10);
  viewport.MoveCursorLineEnd(false);
  const auto secondaries = viewport.secondary_caret_range_view();
  Expect(secondaries.size() == 1, "fixture: one secondary caret; carets: " + std::to_string(secondaries.size()));
  if (secondaries.size() != 1) {
    return;
  }
  Expect(secondaries[0].position.line == 0 && secondaries[0].position.column == 16,
         "fixture: End puts the secondary caret at the end of its wrapped row; column " +
             std::to_string(secondaries[0].position.column));
  Expect(secondaries[0].wrap_affinity == microide::editor::WrapRowAffinity::kPreviousRow,
         "fixture: the secondary caret belongs to the row that ends at it");
  const std::vector<Fingerprint> with = FingerprintEditorRowsWithCarets(text_renderer, theme, viewport, rect);

  Expect(plain.size() >= 5 && with.size() == plain.size(),
         "fixture: the five wrapped rows are fingerprinted; plain " + std::to_string(plain.size()) + ", with " +
             std::to_string(with.size()));
  if (plain.size() < 5 || with.size() != plain.size()) {
    return;
  }
  Expect(with[1].parts[Fingerprint::kCarets] != plain[1].parts[Fingerprint::kCarets],
         "the secondary caret is painted at the end of the row it belongs to; caret part plain " +
             CaretPartText(plain, 1) + ", with " + CaretPartText(with, 1));
  Expect(with[0].parts[Fingerprint::kCarets] == plain[0].parts[Fingerprint::kCarets],
         "a secondary caret at the end of the second wrapped row is not painted on the first; caret part plain " +
             CaretPartText(plain, 0) + ", with " + CaretPartText(with, 0));
  Expect(with[2].parts[Fingerprint::kCarets] == plain[2].parts[Fingerprint::kCarets],
         "a secondary caret that belongs to the previous row is not painted on the next; caret part plain " +
             CaretPartText(plain, 2) + ", with " + CaretPartText(with, 2));
}

void TestEditorViewRendererClipsWrappedSelectionsPerRow() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(84, 90);

  Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255),
         "wrapped selection renderer test should set the software canvas background");
  Expect(SDL_RenderClear(canvas.renderer()),
         "wrapped selection renderer test should clear the software canvas");

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  theme.editor_background = SDL_Color{0x08, 0x08, 0x08, 0xff};
  theme.row_highlight = theme.editor_background;
  theme.selection_fill = SDL_Color{0x74, 0x24, 0x24, 0xff};

  microide::editor::TextViewport viewport;
  viewport.LoadContent("abcdefghijklmnopqrst", "/tmp/editor-wrap-selection.cpp");
  viewport.SetSoftWrap(true);
  viewport.MoveCursorTo(0, 6);
  viewport.MoveCursorTo(0, 18, true);

  const SDL_FRect rect{0.0f, 0.0f, 84.0f, 90.0f};
  const auto metrics = microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);
  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false);

  SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  Expect(pixels != nullptr, "wrapped selection renderer test should read software pixels");

  Uint8 r = 0;
  Uint8 g = 0;
  Uint8 b = 0;
  Uint8 a = 0;
  const int row0_y = static_cast<int>(metrics.first_line_y + 2.0f);
  const int row1_y = static_cast<int>(metrics.first_line_y + metrics.line_height + 2.0f);
  const int row2_y = static_cast<int>(metrics.first_line_y + 2.0f * metrics.line_height + 2.0f);
  const int text_x = static_cast<int>(metrics.text_x);

  Expect(SDL_ReadSurfacePixel(pixels, text_x + 5, row0_y, &r, &g, &b, &a),
         "wrapped selection renderer test should read a pixel before the row-0 selection");
  Expect(r == theme.editor_background.r && g == theme.editor_background.g &&
             b == theme.editor_background.b && a == theme.editor_background.a,
         "wrapped selections should not backfill pixels before the row's clipped start");

  Expect(SDL_ReadSurfacePixel(pixels, text_x + 7, row0_y, &r, &g, &b, &a),
         "wrapped selection renderer test should read a row-0 selected pixel");
  Expect(r == theme.selection_fill.r && g == theme.selection_fill.g &&
             b == theme.selection_fill.b && a == theme.selection_fill.a,
         "wrapped selections should paint the visible tail of the first wrapped row");

  Expect(SDL_ReadSurfacePixel(pixels, text_x + 7, row1_y, &r, &g, &b, &a),
         "wrapped selection renderer test should read a continuation-row selected pixel");
  Expect(r == theme.selection_fill.r && g == theme.selection_fill.g &&
             b == theme.selection_fill.b && a == theme.selection_fill.a,
         "wrapped selections should fill the fully covered continuation row");

  Expect(SDL_ReadSurfacePixel(pixels, text_x + 1, row2_y, &r, &g, &b, &a),
         "wrapped selection renderer test should read a tail-row selected pixel");
  Expect(r == theme.selection_fill.r && g == theme.selection_fill.g &&
             b == theme.selection_fill.b && a == theme.selection_fill.a,
         "wrapped selections should paint the visible head of the final wrapped row");

  Expect(SDL_ReadSurfacePixel(pixels, text_x + 3, row2_y, &r, &g, &b, &a),
         "wrapped selection renderer test should read a pixel after the tail-row selection");
  Expect(r == theme.editor_background.r && g == theme.editor_background.g &&
             b == theme.editor_background.b && a == theme.editor_background.a,
         "wrapped selections should clip at the wrapped row end instead of spilling into the row tail");

  SDL_DestroySurface(pixels);
}

void TestEditorViewRendererPaintsDiagnosticUnderlines() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 72);

  Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255),
         "diagnostic underline renderer test should set the software canvas background");
  Expect(SDL_RenderClear(canvas.renderer()),
         "diagnostic underline renderer test should clear the software canvas");

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  theme.editor_background = SDL_Color{0x08, 0x08, 0x08, 0xff};
  theme.gutter_background = SDL_Color{0x12, 0x12, 0x12, 0xff};
  theme.diagnostic_warning = SDL_Color{0xe0, 0xbc, 0x6d, 0xff};

  microide::editor::TextViewport viewport;
  viewport.LoadContent("alpha beta\nomega\n", "/tmp/editor-diagnostics.cpp");
  viewport.MoveCursorTo(1, 0);

  const std::vector<microide::editor::PublishedDiagnostic> diagnostics = {
      microide::editor::PublishedDiagnostic{
          .owner = "eslint",
          .path = "/tmp/editor-diagnostics.cpp",
          .range =
              microide::editor::SelectionRange{
                  .start = microide::editor::TextPosition{0, 6},
                  .end = microide::editor::TextPosition{0, 10},
              },
          .severity = microide::editor::DiagnosticSeverity::Warning,
          .message = "unused value",
      },
  };

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 72.0f};
  const auto metrics = microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);

  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "", std::nullopt,
                  std::nullopt, diagnostics);

  SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  Expect(pixels != nullptr, "diagnostic underline renderer test should read software pixels");

  const int underline_x = static_cast<int>(metrics.text_x) + 7;
  const int underline_y =
      static_cast<int>(metrics.first_line_y + metrics.line_height - 2.0f);

  Uint8 r = 0;
  Uint8 g = 0;
  Uint8 b = 0;
  Uint8 a = 0;
  Expect(SDL_ReadSurfacePixel(pixels, underline_x, underline_y - 1, &r, &g, &b, &a),
         "diagnostic underline renderer test should read the pixel above the underline");
  Expect(r == theme.editor_background.r && g == theme.editor_background.g &&
             b == theme.editor_background.b && a == theme.editor_background.a,
         "diagnostic underlines should not recolor the whole editor row");

  ExpectDimmedOver(pixels, underline_x, underline_y, theme.diagnostic_warning, 0.55,
                   theme.editor_background,
                   "diagnostic underlines should use the severity color from the theme");

  SDL_DestroySurface(pixels);
}

void TestHighestDiagnosticSeverityForLinePrefersTheMostSevereMatch() {
  const std::vector<microide::editor::PublishedDiagnostic> diagnostics = {
      microide::editor::PublishedDiagnostic{
          .owner = "lint",
          .path = "/tmp/line-severity.cpp",
          .range =
              microide::editor::SelectionRange{
                  .start = microide::editor::TextPosition{0, 0},
                  .end = microide::editor::TextPosition{0, 4},
              },
          .severity = microide::editor::DiagnosticSeverity::Warning,
          .message = "warning",
      },
      microide::editor::PublishedDiagnostic{
          .owner = "lint",
          .path = "/tmp/line-severity.cpp",
          .range =
              microide::editor::SelectionRange{
                  .start = microide::editor::TextPosition{0, 2},
                  .end = microide::editor::TextPosition{1, 2},
              },
          .severity = microide::editor::DiagnosticSeverity::Error,
          .message = "error",
      },
      microide::editor::PublishedDiagnostic{
          .owner = "lint",
          .path = "/tmp/line-severity.cpp",
          .range =
              microide::editor::SelectionRange{
                  .start = microide::editor::TextPosition{2, 0},
                  .end = microide::editor::TextPosition{2, 1},
              },
          .severity = microide::editor::DiagnosticSeverity::Hint,
          .message = "hint",
      },
  };

  Expect(microide::editor::HighestDiagnosticSeverityForLine(diagnostics, 0).has_value() &&
             *microide::editor::HighestDiagnosticSeverityForLine(diagnostics, 0) ==
                 microide::editor::DiagnosticSeverity::Error,
         "line severity should prefer the most severe overlapping diagnostic");
  Expect(microide::editor::HighestDiagnosticSeverityForLine(diagnostics, 1).has_value() &&
             *microide::editor::HighestDiagnosticSeverityForLine(diagnostics, 1) ==
                 microide::editor::DiagnosticSeverity::Error,
         "line severity should treat multi-line diagnostics as covering each intersected line");
  Expect(microide::editor::HighestDiagnosticSeverityForLine(diagnostics, 3) == std::nullopt,
         "line severity should report no marker when a line has no diagnostics");
}

void TestDiagnosticRangesAreHalfOpenAtLineEnd() {
  using microide::editor::DiagnosticSeverity;
  using microide::editor::DiagnosticUnderlineRect;
  using microide::editor::HighestDiagnosticSeverityForLine;
  using microide::editor::PublishedDiagnostic;
  using microide::editor::SelectionRange;
  using microide::editor::TextPosition;

  const PublishedDiagnostic multi_line_to_col0{
      .owner = "lsp",
      .path = "/tmp/half-open.cpp",
      .range = SelectionRange{.start = TextPosition{0, 2}, .end = TextPosition{1, 0}},
      .severity = DiagnosticSeverity::Error,
      .message = "spans line 0 only",
  };
  const PublishedDiagnostic single_line_zero_width{
      .owner = "lsp",
      .path = "/tmp/half-open.cpp",
      .range = SelectionRange{.start = TextPosition{3, 1}, .end = TextPosition{3, 1}},
      .severity = DiagnosticSeverity::Warning,
      .message = "empty range marker",
  };
  const PublishedDiagnostic normal_single_line{
      .owner = "lsp",
      .path = "/tmp/half-open.cpp",
      .range = SelectionRange{.start = TextPosition{2, 0}, .end = TextPosition{2, 5}},
      .severity = DiagnosticSeverity::Info,
      .message = "normal underline",
  };
  const std::vector<PublishedDiagnostic> diagnostics = {
      multi_line_to_col0, single_line_zero_width, normal_single_line};

  Expect(HighestDiagnosticSeverityForLine(diagnostics, 0) == DiagnosticSeverity::Error,
         "a range (0,2)->(1,0) must cover its start line");
  Expect(HighestDiagnosticSeverityForLine(diagnostics, 1) == std::nullopt,
         "a multi-line range ending at column 0 must NOT cover that end line");
  Expect(HighestDiagnosticSeverityForLine(diagnostics, 2) == DiagnosticSeverity::Info,
         "a normal single-line range must cover its line");
  Expect(HighestDiagnosticSeverityForLine(diagnostics, 3) == DiagnosticSeverity::Warning,
         "a single-line zero-width range must still surface a marker");

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());

  const std::string line_text = "hello world";
  constexpr float kTextX = 0.0f;
  constexpr float kY = 0.0f;
  constexpr float kLineHeight = 16.0f;
  constexpr std::size_t kScroll = 0;
  constexpr std::size_t kVisibleColumns = 80;
  constexpr std::size_t kTabSize = 4;

  const auto rect_for = [&](std::size_t line_index, const PublishedDiagnostic& diagnostic) {
    return DiagnosticUnderlineRect(text_renderer, kTextX, kY, kLineHeight, line_text, line_index,
                                   kScroll, kVisibleColumns, kTabSize, diagnostic);
  };

  Expect(rect_for(0, multi_line_to_col0).has_value(),
         "the half-open range must underline its start line");
  Expect(!rect_for(1, multi_line_to_col0).has_value(),
         "the half-open range must NOT underline the end line it stops before");
  Expect(rect_for(2, normal_single_line).has_value(),
         "a normal single-line range must underline its line");
  Expect(rect_for(3, single_line_zero_width).has_value(),
         "a single-line zero-width range must still underline its line");
}

void TestEditorViewRendererPaintsDiagnosticGutterMarkers() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 72);

  Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255),
         "diagnostic gutter renderer test should set the software canvas background");
  Expect(SDL_RenderClear(canvas.renderer()),
         "diagnostic gutter renderer test should clear the software canvas");

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  theme.editor_background = SDL_Color{0x08, 0x08, 0x08, 0xff};
  theme.gutter_background = SDL_Color{0x12, 0x12, 0x12, 0xff};
  theme.diagnostic_error = SDL_Color{0xd9, 0x64, 0x64, 0xff};

  microide::editor::TextViewport viewport;
  viewport.LoadContent("alpha\nomega\n", "/tmp/editor-diagnostic-gutter.cpp");
  viewport.MoveCursorTo(1, 0);

  const std::vector<microide::editor::PublishedDiagnostic> diagnostics = {
      microide::editor::PublishedDiagnostic{
          .owner = "eslint",
          .path = "/tmp/editor-diagnostic-gutter.cpp",
          .range =
              microide::editor::SelectionRange{
                  .start = microide::editor::TextPosition{0, 1},
                  .end = microide::editor::TextPosition{0, 4},
              },
          .severity = microide::editor::DiagnosticSeverity::Error,
          .message = "unexpected token",
      },
  };

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 72.0f};
  const auto metrics =
      microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);
  const SDL_FRect marker_rect = microide::editor::DiagnosticGutterMarkerRect(
      rect.x, metrics.first_line_y, metrics.gutter_width, metrics.line_height);

  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "", std::nullopt,
                  std::nullopt, diagnostics);

  SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  Expect(pixels != nullptr, "diagnostic gutter renderer test should read software pixels");

  Uint8 r = 0;
  Uint8 g = 0;
  Uint8 b = 0;
  Uint8 a = 0;
  const int marker_x = static_cast<int>(std::floor(marker_rect.x + marker_rect.w * 0.5f));
  const int marker_y = static_cast<int>(std::floor(marker_rect.y + marker_rect.h * 0.5f));
  Expect(SDL_ReadSurfacePixel(pixels, marker_x, marker_y, &r, &g, &b, &a),
         "diagnostic gutter renderer test should read the marker pixel");
  Expect(r == theme.diagnostic_error.r && g == theme.diagnostic_error.g &&
             b == theme.diagnostic_error.b && a == theme.diagnostic_error.a,
         "diagnostic gutter markers should use the severity color");

  Expect(SDL_ReadSurfacePixel(pixels, static_cast<int>(marker_rect.x + marker_rect.w + 3.0f),
                              marker_y, &r, &g, &b, &a),
         "diagnostic gutter renderer test should read the plain gutter pixel");
  Expect(r == theme.gutter_background.r && g == theme.gutter_background.g &&
             b == theme.gutter_background.b && a == theme.gutter_background.a,
         "diagnostic gutter markers should not recolor the whole gutter");

  SDL_DestroySurface(pixels);
}

void TestEditorViewRendererFoldGutterColumnClearsWideLineNumbers() {
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());

  const SDL_FRect rect{12.0f, 0.0f, 260.0f, 120.0f};
  for (const std::size_t line_count : {99u, 100u, 9999u, 10000u}) {
    std::string content;
    content.reserve(line_count * 2);
    for (std::size_t i = 0; i < line_count; ++i) {
      if (i > 0) {
        content.push_back('\n');
      }
      content.push_back('x');
    }

    microide::editor::TextViewport viewport;
    viewport.LoadContent(content, "/tmp/editor-fold-gutter-wide-lines.cpp");

    const microide::editor::EditorViewMetrics metrics =
        microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect);
    const SDL_FRect marker = microide::editor::FoldGutterMarkerRect(
        rect.x, metrics.gutter_width, metrics.first_line_y, metrics.line_height);
    const std::string widest_number = std::to_string(std::max<std::size_t>(1, line_count));
    const float number_left = rect.x + microide::editor::kGutterLineNumberInset;
    const float number_right = number_left + text_renderer.MeasureWidth(widest_number);
    const float hit_left =
        microide::editor::kGutterFoldHitLeft(rect.x, metrics.gutter_width);
    const float marker_right = marker.x + marker.w;
    const float gutter_right = rect.x + metrics.gutter_width;

    Expect(hit_left >= number_right - 0.01f,
           "fold gutter hit target should not overlap the widest line number");
    Expect(marker.x >= number_right + microide::editor::kGutterFoldGap - 0.01f,
           "fold gutter marker should clear the widest line number");
    Expect(marker_right <= gutter_right - microide::editor::kGutterFoldRightPad + 0.01f,
           "fold gutter marker should stay inside the reserved gutter column");
  }

  microide::editor::TextViewport viewport;
  viewport.LoadContent("x\n", "/tmp/editor-fold-gutter-no-line-numbers.cpp");
  const microide::editor::EditorViewMetrics metrics =
      microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect, 0,
                                                           false);
  const SDL_FRect marker = microide::editor::FoldGutterMarkerRect(
      rect.x, metrics.gutter_width, metrics.first_line_y, metrics.line_height);
  Expect(metrics.gutter_width >=
             microide::editor::kGutterLineNumberInset +
                 microide::editor::kGutterFoldColumnWidth - 0.01f,
         "line-number-disabled gutter should still reserve marker and fold columns");
  Expect(marker.x >= rect.x + microide::editor::kGutterLineNumberInset - 0.01f,
         "fold marker should remain clear of the marker strip when line numbers are hidden");
}

void TestEditorViewRendererDrawsNoLineNumbersWhenTheyAreOff() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 72);

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  const microide::render::Theme theme = microide::render::MakeDefaultTheme();
  microide::editor::TextViewport viewport;
  viewport.LoadContent("alpha\nbeta\ngamma\n", "/tmp/editor-line-numbers.txt");
  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 72.0f};
  const microide::editor::EditorViewRenderer renderer;

  const auto draws_text = [&](bool show_line_numbers, std::string_view text) {
    std::vector<microide::render::RecordedDraw> draws;
    {
      const microide::render::DrawRecorder recorder(draws, true);
      renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "", std::nullopt,
                      std::nullopt, {}, nullptr, false, false, false, nullptr, nullptr, nullptr,
                      show_line_numbers);
    }
    return std::ranges::any_of(draws, [text](const microide::render::RecordedDraw& draw) {
      return draw.what.starts_with(std::string(text) + " at ");
    });
  };

  Expect(draws_text(true, "2"), "the second row draws its number when line numbers are on");
  Expect(draws_text(false, "beta"), "the rows are drawn when line numbers are off");
  Expect(!draws_text(false, "2"), "no row draws a number when line numbers are off");
}

void TestEditorViewRendererPaintsFoldGutterMarkers() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 72);

  Expect(SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255),
         "fold gutter renderer test should set the software canvas background");
  Expect(SDL_RenderClear(canvas.renderer()),
         "fold gutter renderer test should clear the software canvas");

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  theme.gutter_background = SDL_Color{0x12, 0x12, 0x12, 0xff};
  theme.line_number = SDL_Color{0xc8, 0xd2, 0xe6, 0xff};

  microide::editor::TextViewport viewport;
  viewport.LoadContent("void f() {\n  body();\n}\n", "/tmp/editor-fold-gutter.cpp");
  microide::editor::FoldingModel folding_model;
  Expect(folding_model.Compute(viewport.lines().Snapshot(), DefaultFoldOptions()),
         "fold gutter renderer test should compute fold ranges");

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 72.0f};
  microide::editor::EditorViewModel view_model;
  view_model.fold_gutter_marks.push_back(
      microide::editor::FoldGutterMark{.line_index = 0, .visual_row_index = 0, .collapsed = false});

  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "", std::nullopt,
                  std::nullopt, {}, &view_model, false, false, false, &folding_model);

  const auto& marks = renderer.last_fold_gutter_marks();
  Expect(marks.size() == 1, "renderer should cache one expanded fold gutter mark");
  Expect(marks.front().line_index == 0 && marks.front().visual_row_index == 0,
         "expanded fold gutter mark should target the opener row");
  Expect(renderer.last_fold_gutter_marks().size() == 1 &&
             !renderer.last_fold_gutter_marks().front().collapsed,
         "renderer should cache one expanded fold gutter mark for the visible opener row");
}

void TestEditorViewRendererFoldGutterMarkerTracksCollapsedState() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 72);

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  theme.gutter_background = SDL_Color{0x12, 0x12, 0x12, 0xff};
  theme.line_number = SDL_Color{0xc8, 0xd2, 0xe6, 0xff};

  microide::editor::TextViewport viewport;
  viewport.LoadContent("void f() {\n  body();\n}\n", "/tmp/editor-fold-gutter-collapse.cpp");
  microide::editor::FoldingModel folding_model;
  Expect(folding_model.Compute(viewport.lines().Snapshot(), DefaultFoldOptions()),
         "collapsed fold gutter renderer test should compute fold ranges");
  Expect(folding_model.Collapse(0),
         "collapsed fold gutter renderer test should collapse the fold");
  viewport.SetFoldingModel(&folding_model);

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 72.0f};
  microide::editor::EditorViewModel view_model;
  view_model.fold_gutter_marks.push_back(
      microide::editor::FoldGutterMark{.line_index = 0, .visual_row_index = 0, .collapsed = true});

  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "", std::nullopt,
                  std::nullopt, {}, &view_model, false, false, false, &folding_model);

  Expect(renderer.last_fold_gutter_marks().size() == 1 &&
             renderer.last_fold_gutter_marks().front().collapsed,
         "renderer should cache one collapsed fold gutter mark for the visible opener row");
}

void TestEditorViewRendererBracketMatchCacheReusesAcrossFramesWithoutChange() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 120);

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent("if (a) {\n  return 1;\n}\n", "/tmp/sample.cpp");
  viewport.MoveCursorTo(0, 7);

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 120.0f};
  microide::editor::EditorViewRenderer renderer;

  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr,
                  true);
  Expect(renderer.bracket_match_cache_misses() == 1,
         "first frame with bracket-match enabled should populate the cache");
  Expect(renderer.last_bracket_match_pair().has_value(),
         "first frame should compute and cache a bracket-match pair");
  Expect(renderer.last_bracket_match_pair()->open_line == 0 &&
             renderer.last_bracket_match_pair()->open_column == 7,
         "cached pair should reflect the brace at line 0 col 7");

  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr,
                  true);
  Expect(renderer.bracket_match_cache_hits() == 1,
         "second frame with unchanged caret/layout should reuse the cached pair");
  Expect(renderer.bracket_match_cache_misses() == 1,
         "second frame should not recompute the bracket-match pair");
}

void TestEditorViewRendererBracketMatchCacheInvalidatesOnCaretMove() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 120);

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent("if (a) {\n  return 1;\n}\n", "/tmp/sample.cpp");
  viewport.MoveCursorTo(0, 7);

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 120.0f};
  microide::editor::EditorViewRenderer renderer;

  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr,
                  true);
  Expect(renderer.bracket_match_cache_misses() == 1,
         "first frame should compute the pair");

  viewport.MoveCursorTo(0, 0);
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr,
                  true);
  Expect(renderer.bracket_match_cache_misses() == 2,
         "moving the caret should invalidate the cache and force a fresh compute");
  Expect(!renderer.last_bracket_match_pair().has_value(),
         "no bracket adjacent to the caret at line 0 col 0 should yield no pair");
}

void TestEditorViewRendererBracketMatchCacheClearsWhenToggleOff() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 120);

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent("if (a) {\n  return 1;\n}\n", "/tmp/sample.cpp");
  viewport.MoveCursorTo(0, 7);

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 120.0f};
  microide::editor::EditorViewRenderer renderer;

  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr,
                  true);
  Expect(renderer.last_bracket_match_pair().has_value(),
         "toggle-on frame should compute a bracket-match pair");

  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr,
                  false);
  Expect(!renderer.last_bracket_match_pair().has_value(),
         "toggle-off frame should clear the cached pair so no paint occurs");
  Expect(renderer.bracket_match_cache_misses() == 1,
         "toggle-off frame should not run a fresh bracket-match compute");
  Expect(renderer.bracket_match_cache_hits() == 0,
         "toggle-off frame should not record a cache hit either");
}

void TestEditorViewRendererIndentGuidesCacheReusesAcrossUnchangedFrames() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 120);

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent("if (x) {\n    a();\n        b();\n    }\n}\n",
                        "/tmp/indent.cpp");
  viewport.SetTabSize(4);
  viewport.SetIndentWidth(4);
  viewport.MoveCursorTo(2, 8);

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 120.0f};
  microide::editor::EditorViewRenderer renderer;

  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr,
                  false,
                  true,
                  false);
  Expect(renderer.indent_guides_cache_misses() == 1,
         "first frame with indent guides enabled should populate the cache");
  Expect(!renderer.last_indent_guide_runs().empty(),
         "first frame should compute at least one indent-guide run");

  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr,
                  false,
                  true,
                  false);
  Expect(renderer.indent_guides_cache_hits() == 1,
         "second frame with unchanged caret/scroll should reuse the indent-guide runs");
}

void TestEditorViewRendererIndentGuidesCacheInvalidatesOnCaretMove() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 120);

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent("if (x) {\n    a();\n        b();\n    }\n}\n",
                        "/tmp/indent.cpp");
  viewport.SetTabSize(4);
  viewport.SetIndentWidth(4);
  viewport.MoveCursorTo(2, 8);

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 120.0f};
  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr, false, true, false);

  viewport.MoveCursorTo(0, 0);
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr, false, true, false);
  Expect(renderer.indent_guides_cache_misses() == 2,
         "moving the caret should invalidate the indent-guides cache");
}

void TestEditorViewRendererIndentGuidesFollowTheRowsAWrapMoves() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(400, 60);
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  const microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  std::string long_line;
  while (long_line.size() < 250) {
    long_line += "word ";
  }
  viewport.LoadContent(long_line + "\n        deep();\n    shallow();\nflat\nflat\nflat\nflat\n",
                       "/tmp/indent.cpp");
  viewport.SetTabSize(4);
  viewport.SetIndentWidth(4);
  viewport.SetSoftWrap(true);
  const auto guides = [&](const microide::editor::EditorViewRenderer& renderer, float width) {
    const SDL_FRect rect{0.0f, 0.0f, width, 60.0f};
    renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                    std::nullopt, std::nullopt, {}, nullptr, false, true, false);
    std::string runs;
    for (const microide::editor::IndentGuideRun& run : renderer.last_indent_guide_runs()) {
      runs += std::to_string(run.column) + ":" + std::to_string(run.start_row) + "-" + std::to_string(run.end_row) + " ";
    }
    return runs;
  };

  const microide::editor::EditorViewRenderer kept;
  const std::string unwrapped = guides(kept, 400.0f);
  const std::string wrapped = guides(kept, 200.0f);
  const microide::editor::EditorViewRenderer fresh;
  const std::string expected = guides(fresh, 200.0f);
  Expect(unwrapped != expected, "the wrap puts other lines in the rows: " + unwrapped);
  Expect(wrapped == expected, "the guides follow them, got " + wrapped + "for " + expected);
}

void TestEditorViewRendererIndentGuidesClearOnToggleOff() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(220, 120);

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent("if (x) {\n    a();\n}\n", "/tmp/indent.cpp");
  viewport.SetTabSize(4);
  viewport.SetIndentWidth(4);

  const SDL_FRect rect{0.0f, 0.0f, 220.0f, 120.0f};
  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr, false, true, false);
  Expect(!renderer.last_indent_guide_runs().empty(),
         "toggle-on frame should populate guide runs");

  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "",
                  std::nullopt, std::nullopt, {}, nullptr, false, false, false);
  Expect(renderer.last_indent_guide_runs().empty(),
         "toggle-off frame should clear cached guide runs so no paint occurs");
  Expect(renderer.indent_guides_cache_misses() == 1,
         "toggle-off frame should not run a fresh indent-guides compute");
}

void TestMeasureWidthCachesRepeatedStrings() {
  microide::render::TextRenderer renderer;
  auto backend = std::make_unique<CountingTextBackend>();
  auto* backend_ptr = backend.get();
  TextRendererTestAccess::SetBackend(renderer, std::move(backend));

  const float first = renderer.MeasureWidth("status");
  const float second = renderer.MeasureWidth("status");

  Expect(first == second, "text renderer should return the cached width for repeated labels");
  Expect(backend_ptr->measure_width_calls() == 1,
         "text renderer should only ask the backend once for the same string");
}

void TestMeasureWidthCacheClearsWhenPresentationScaleChanges() {
  microide::render::TextRenderer renderer;
  auto backend = std::make_unique<CountingTextBackend>();
  auto* backend_ptr = backend.get();
  TextRendererTestAccess::SetBackend(renderer, std::move(backend));

  renderer.EnsureInitialized(nullptr, 1.0f, 1.0f);
  const float base_width = renderer.MeasureWidth("sidebar");
  renderer.EnsureInitialized(nullptr, 2.0f, 1.0f);
  const float scaled_width = renderer.MeasureWidth("sidebar");

  Expect(base_width == 7.0f, "baseline width should use the initial presentation scale");
  Expect(scaled_width == 14.0f, "cache should invalidate when presentation scale changes");
  Expect(backend_ptr->measure_width_calls() == 2,
         "scale changes should force a fresh backend measurement");
}

class FontTrackingBackend final : public microide::render::TextRendererBackend {
 public:
  const char* Name() const override { return "font-tracking"; }
  void SetPresentationScale(float scale_x, float scale_y) override {
    (void) scale_y;
    scale_x_ = scale_x;
  }
  void SetFontPointSize(float points) override { point_size_ = points; }
  bool SetFontFamily(std::string_view family) override {
    if (family_ == family) {
      return false;
    }
    family_ = std::string(family);
    return true;
  }
  bool SetFontStyle(microide::util::FontStyle style) override {
    if (style_ == style) {
      return false;
    }
    style_ = style;
    return true;
  }
  microide::util::FontStyle style() const { return style_; }
  const std::string& family() const { return family_; }
  float point_size() const { return point_size_; }
  float CharWidth() const override { return point_size_ * scale_x_; }
  float LineHeight() const override { return 2.0f * point_size_ * scale_x_; }
  float MeasureWidth(std::string_view text) const override {
    ++measure_width_calls_;
    return static_cast<float>(text.size()) * CharWidth();
  }
  void DrawString(SDL_Renderer*, microide::render::StringTextureCache&, float, float, SDL_Color,
                  std::string_view) override {}

  std::size_t measure_width_calls() const { return measure_width_calls_; }

 private:
  float point_size_ = microide::render::kDefaultFontPointSize;
  float scale_x_ = 1.0f;
  std::string family_;
  microide::util::FontStyle style_ = microide::util::FontStyle::Regular;
  mutable std::size_t measure_width_calls_ = 0;
};

struct FontTrackingPool {
  std::shared_ptr<std::size_t> created = std::make_shared<std::size_t>(0);
  std::shared_ptr<microide::render::TextBackendPool> pool =
      std::make_shared<microide::render::TextBackendPool>(
          [created = created](SDL_Renderer*) -> std::unique_ptr<microide::render::TextRendererBackend> {
            ++*created;
            return std::make_unique<FontTrackingBackend>();
          });
};

void TestTextBackendPoolSharesABackendWhileFontsMatch() {
  FontTrackingPool fixture;
  microide::render::TextRenderer chrome(fixture.pool);
  microide::render::TextRenderer editor(fixture.pool);
  editor.SetFontPointSize(microide::render::kDefaultFontPointSize);
  chrome.EnsureInitialized(nullptr);
  editor.EnsureInitialized(nullptr);
  Expect(*fixture.created == 1 && fixture.pool->LiveBackendCount() == 1,
         "two renderers asking for the default font should share one backend, created " +
             std::to_string(*fixture.created));
  Expect(editor.CharWidth() == chrome.CharWidth(), "a shared backend has one set of metrics");

  Expect(editor.SetFontPointSize(20.0f), "a new size changes the editor's glyphs");
  Expect(fixture.pool->LiveBackendCount() == 2, "a different font gets a backend of its own");
  Expect(editor.CharWidth() == 20.0f && chrome.CharWidth() == 13.0f,
         "the editor's size must not reach the chrome through a shared backend: editor " +
             std::to_string(editor.CharWidth()) + ", chrome " + std::to_string(chrome.CharWidth()));

  Expect(editor.SetFontPointSize(24.0f), "a second size change changes the glyphs again");
  Expect(*fixture.created == 2 && editor.CharWidth() == 24.0f,
         "a renderer that is a backend's only user changes it in place, created " +
             std::to_string(*fixture.created));
  Expect(!editor.SetFontPointSize(24.0f), "an unchanged size is not a change");

  Expect(editor.SetFontPointSize(microide::render::kDefaultFontPointSize),
         "returning to the chrome's font changes the glyphs");
  Expect(fixture.pool->LiveBackendCount() == 1 && *fixture.created == 2,
         "a font that matches again shares again, and the backend it left is released");

  Expect(chrome.SetFontFamily("Mono B"), "a new family changes the chrome's glyphs");
  Expect(fixture.pool->LiveBackendCount() == 2, "the chrome's new family takes its own backend");
  Expect(editor.SetFontFamily("Mono B"), "the editor follows to the same family");
  Expect(fixture.pool->LiveBackendCount() == 1 && *fixture.created == 3,
         "the same family at the same size is shared again");
}

void TestTextRendererFacesAreMadeOnFirstUseAndFollowTheFont() {
  using microide::util::FontStyle;
  FontTrackingPool fixture;
  microide::render::TextRenderer terminal(fixture.pool);
  terminal.EnsureInitialized(nullptr);
  Expect(*fixture.created == 1, "the regular face alone at first");
  Expect(&terminal.Face(util::FontStyle::Regular) == &terminal, "the regular face is the renderer itself");
  const auto backend_of = [](const microide::render::TextRenderer& renderer) {
    return static_cast<const FontTrackingBackend*>(
        microide::tests::TextRendererTestAccess::Backend(renderer));
  };
  const microide::render::TextRenderer& bold = terminal.Face(util::FontStyle::Bold);
  Expect(*fixture.created == 2 && backend_of(bold)->style() == util::FontStyle::Bold,
         "asking for bold makes one bold backend");
  Expect(&terminal.Face(util::FontStyle::Bold) == &bold && *fixture.created == 2, "and keeps it");
  Expect(terminal.SetFontPointSize(18.0f) && terminal.SetFontFamily("Mono B"), "the font changes");
  const auto* bold_backend = backend_of(terminal.Face(util::FontStyle::Bold));
  Expect(bold_backend->point_size() == 18.0f && bold_backend->family() == "Mono B" &&
             bold_backend->style() == util::FontStyle::Bold,
         "the bold face follows the size and family, and stays bold");
  Expect(fixture.pool->LiveBackendCount() == 2, "no face nobody asked for was made");
  microide::render::TextRenderer other(fixture.pool);
  other.EnsureInitialized(nullptr);
  (void) other.SetFontPointSize(18.0f);
  (void) other.SetFontFamily("Mono B");
  Expect(backend_of(other.Face(util::FontStyle::Bold)) == bold_backend,
         "two renderers' bold faces of one font share a backend");
}

void TestTextBackendPoolKeepsEachRenderersCompositesApart() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 80);
  const auto pool = std::make_shared<microide::render::TextBackendPool>();
  microide::render::TextRenderer chrome(pool);
  microide::render::TextRenderer editor(pool);
  chrome.EnsureInitialized(canvas.renderer());
  editor.EnsureInitialized(canvas.renderer());
  Expect(chrome.BackendName() == "sdl3_ttf", "the test should exercise the SDL_ttf backend");
  Expect(pool->LiveBackendCount() == 1, "both renderers draw with one backend");

  const SDL_Color white{255, 255, 255, 255};
  chrome.DrawString(canvas.renderer(), 4.0f, 4.0f, white, "File");
  editor.DrawString(canvas.renderer(), 4.0f, 24.0f, white, "\xE4\xB8\xAD\xE6\x96\x87 row");
  editor.DrawString(canvas.renderer(), 4.0f, 44.0f, white, "int value = 0;");
  Expect(TextRendererTestAccess::TextureCacheSize(chrome) == 1 &&
             TextRendererTestAccess::TextureCacheSize(editor) == 2,
         "each renderer caches only what it drew: chrome " +
             std::to_string(TextRendererTestAccess::TextureCacheSize(chrome)) + ", editor " +
             std::to_string(TextRendererTestAccess::TextureCacheSize(editor)));

  editor.SetFontPointSize(20.0f);
  editor.DrawString(canvas.renderer(), 4.0f, 44.0f, white, "int value = 0;");
  Expect(TextRendererTestAccess::TextureCacheSize(chrome) == 1 &&
             TextRendererTestAccess::TextureCacheSize(editor) == 1,
         "a font change clears only its own renderer's composites");
}

void TestTextBackendPoolResolvesEarlyRequestsOnBind() {
  FontTrackingPool fixture;
  microide::render::TextRenderer chrome(fixture.pool);
  microide::render::TextRenderer editor(fixture.pool);
  editor.SetFontPointSize(18.0f);
  Expect(*fixture.created == 0, "nothing is created before the pool is bound");
  chrome.EnsureInitialized(nullptr);
  editor.EnsureInitialized(nullptr);
  Expect(editor.CharWidth() == 18.0f && chrome.CharWidth() == 13.0f,
         "each renderer draws at the size it asked for before the first frame");
  Expect(*fixture.created == 2, "two fonts, two backends");
}

void TestTextBackendPoolRescaleInvalidatesEverySharersWidthCache() {
  FontTrackingPool fixture;
  microide::render::TextRenderer chrome(fixture.pool);
  microide::render::TextRenderer editor(fixture.pool);
  chrome.EnsureInitialized(nullptr, 1.0f, 1.0f);
  editor.EnsureInitialized(nullptr, 1.0f, 1.0f);
  const float before = editor.MeasureWidth("status");
  const std::size_t generation = editor.MetricsGeneration();

  chrome.EnsureInitialized(nullptr, 2.0f, 2.0f);
  Expect(editor.MetricsGeneration() != generation,
         "a rescale by another renderer must move this renderer's metrics generation");
  Expect(editor.MeasureWidth("status") == 2.0f * before,
         "a width memoized before another renderer's rescale must not be returned after it");
}

void TestDroppingTexturesReachesTheBackendAndEveryCache() {
  microide::render::TextRenderer renderer;
  auto owned = std::make_unique<CountingTextBackend>();
  const CountingTextBackend& backend = *owned;
  TextRendererTestAccess::SetBackend(renderer, std::move(owned));
  (void)renderer.MeasureWidth("status");
  const std::size_t generation = renderer.MetricsGeneration();

  renderer.backend_pool()->DropTextures();
  Expect(backend.texture_drops() == 1, "the glyph atlas belongs to the device that went away");
  Expect(renderer.MetricsGeneration() != generation, "and so do the string textures of each renderer that shares it");
}

void TestMeasureWidthCacheStatsTrackQueriesAndHits() {
  microide::render::TextRenderer renderer;
  auto backend = std::make_unique<CountingTextBackend>();
  TextRendererTestAccess::SetBackend(renderer, std::move(backend));

  renderer.ResetCacheStats();
  (void)renderer.MeasureWidth("status");
  (void)renderer.MeasureWidth("status");
  (void)renderer.MeasureWidth("branch");

  const auto stats = renderer.CacheStats();
  Expect(stats.width_cache_queries == 3,
         "width cache stats should count every measure-width query");
  Expect(stats.width_cache_hits == 1,
         "width cache stats should count repeated lookups as cache hits");
}

class MonospacedishTextBackend final : public microide::render::TextRendererBackend {
 public:
  const char* Name() const override { return "monospacedish"; }
  float CharWidth() const override { return 7.0f; }
  float LineHeight() const override { return 14.0f; }
  float MeasureWidth(std::string_view text) const override {
    ++measure_width_calls_;
    return static_cast<float>(text.size()) * 7.0f;
  }
  std::optional<float> MeasureWidthIfCheap(std::string_view text) const override {
    for (const unsigned char ch : text) {
      if (ch < 0x20 || ch > 0x7E) {
        return std::nullopt;
      }
    }
    return static_cast<float>(text.size()) * 7.0f;
  }
  void DrawString(SDL_Renderer*, microide::render::StringTextureCache&, float, float, SDL_Color,
                  std::string_view) override {}

  std::size_t measure_width_calls() const { return measure_width_calls_; }

 private:
  mutable std::size_t measure_width_calls_ = 0;
};

void TestCheapMeasurementsDoNotEvictShapedEntries() {
  microide::render::TextRenderer renderer;
  auto backend = std::make_unique<MonospacedishTextBackend>();
  auto* backend_ptr = backend.get();
  TextRendererTestAccess::SetBackend(renderer, std::move(backend));

  const std::string shaped_label = "Branch \xE2\x80\xA6 main";
  (void)renderer.MeasureWidth(shaped_label);
  const std::size_t after_shaped = backend_ptr->measure_width_calls();

  for (int row = 0; row < 20000; ++row) {
    const std::string line = "    const auto value_" + std::to_string(row) + " = compute(row);";
    (void)renderer.MeasureWidth(line);
  }
  Expect(backend_ptr->measure_width_calls() == after_shaped,
         "an arithmetically-measurable string must not reach the shaping backend");

  renderer.ResetCacheStats();
  (void)renderer.MeasureWidth(shaped_label);
  Expect(renderer.CacheStats().width_cache_hits == 1,
         "20k measured document rows must not evict a shaped label from the width cache");

  renderer.ResetCacheStats();
  (void)renderer.MeasureWidth("    const auto value_0 = compute(row);");
  Expect(renderer.CacheStats().width_cache_queries == 1,
         "a cheap measurement still counts as a width query");
}

void TestTruncateToWidthUsesUtf8BoundariesAndFewMeasurements() {
  microide::render::TextRenderer renderer;
  auto backend = std::make_unique<CountingTextBackend>();
  auto* backend_ptr = backend.get();
  TextRendererTestAccess::SetBackend(renderer, std::move(backend));

  const std::string truncated = renderer.TruncateToWidth("abcdefghijklmnop", 10.0f);

  Expect(truncated == "abcdefg\xE2\x80\xA6",
         "truncate-to-width should keep the longest fitting prefix plus ellipsis");
  Expect(backend_ptr->measure_width_calls() <= 8,
         "truncate-to-width should avoid probing every prefix width linearly");
}

void TestRenderViewModelBuilderOccurrencesScansVisibleLinesOnly() {
  microide::workspace::WorkspaceContext ctx;
  microide::workspace::RenderViewModelBuilder builder(ctx);
  microide::editor::TextViewport viewport;
  std::string content;
  for (int i = 0; i < 40; ++i) {
    content += "aaa\n";
  }
  content += "name\n";
  for (int i = 0; i < 40; ++i) {
    content += "bbb\n";
  }
  viewport.LoadContent(content, "/tmp/occ-viewport.txt");
  viewport.MoveCursorTo(40, 2, false);
  viewport.SetScrollLine(0);
  viewport.SetViewportSize(10, 120);

  const auto vm_disabled =
      builder.BuildEditorViewModel(viewport, 10, nullptr, false, false);
  Expect(vm_disabled.occurrence_ranges.empty(),
         "occurrence ranges should stay empty when highlighting is disabled");

  const auto vm_top =
      builder.BuildEditorViewModel(viewport, 10, nullptr, true, false);
  Expect(vm_top.occurrence_ranges.empty(),
         "caret line outside the viewport should yield no in-viewport matches");

  viewport.SetScrollLine(35);
  const auto vm_visible =
      builder.BuildEditorViewModel(viewport, 10, nullptr, true, false);
  Expect(!vm_visible.occurrence_ranges.empty(),
         "scrolling the seeded line into view should surface occurrence ranges");
  std::size_t primary = 0;
  for (const auto& occ : vm_visible.occurrence_ranges) {
    if (occ.line_index == 40 && occ.start_column == 0 && occ.end_column == 4 &&
        occ.is_primary_seed) {
      ++primary;
    }
  }
  Expect(primary == 1, "exactly one primary occurrence should match the seed span");
}

void TestRenderViewModelBuilderOccurrencesMatchWordInstancesInView() {
  microide::workspace::WorkspaceContext ctx;
  microide::workspace::RenderViewModelBuilder builder(ctx);
  microide::editor::TextViewport viewport;
  viewport.LoadContent("name bob name\nother\n", "/tmp/occ-double.txt");
  viewport.MoveCursorTo(0, 2, false);
  viewport.SetScrollLine(0);
  viewport.SetViewportSize(8, 120);
  const auto vm = builder.BuildEditorViewModel(viewport, 8, nullptr, true, false);
  Expect(vm.occurrence_ranges.size() == 2,
         "visible logical line should surface every viewport-visible textual match");
}

void TestRenderViewModelBuilderOccurrencesOfARepeatingSelectionDoNotOverlap() {
  microide::workspace::WorkspaceContext ctx;
  microide::workspace::RenderViewModelBuilder builder(ctx);
  microide::editor::TextViewport viewport;
  viewport.LoadContent(std::string(3000, 'y') + "\nxyxyxyx\n", "/tmp/occ-repeating.txt");
  viewport.SetScrollLine(0);
  viewport.SetViewportSize(8, 120);
  viewport.MoveCursorTo(0, 100, false);
  viewport.MoveCursorTo(0, 600, true);
  const auto vm = builder.BuildEditorViewModel(viewport, 8, nullptr, true, false);
  const auto ranges = vm.occurrence_ranges;
  Expect(ranges.size() == 3,
         "a selection that repeats at every column is one run split around the selection; got " +
             std::to_string(ranges.size()));
  std::size_t primary = 0;
  for (std::size_t i = 0; i < ranges.size(); ++i) {
    if (ranges[i].is_primary_seed) {
      ++primary;
      Expect(ranges[i].start_column == 100 && ranges[i].end_column == 600,
             "the primary occurrence is the selection itself");
    }
    if (i > 0 && ranges[i].line_index == ranges[i - 1].line_index) {
      Expect(ranges[i].start_column >= ranges[i - 1].end_column,
             "occurrence ranges on a line do not overlap");
    }
  }
  Expect(primary == 1, "the selection is the one primary occurrence");

  viewport.MoveCursorTo(1, 2, false);
  viewport.MoveCursorTo(1, 5, true);
  const auto alternating = builder.BuildEditorViewModel(viewport, 8, nullptr, true, false);
  Expect(alternating.occurrence_ranges.size() == 3 &&
             alternating.occurrence_ranges[0].start_column == 0 &&
             alternating.occurrence_ranges[0].end_column == 2 &&
             alternating.occurrence_ranges[1].is_primary_seed &&
             alternating.occurrence_ranges[2].start_column == 5 &&
             alternating.occurrence_ranges[2].end_column == 7,
         "an occurrence that overlaps the selection shows only the part outside it");
}

void TestRenderViewModelBuilderOccurrenceSeedAndScanCachesHitOnStableFrames() {
  microide::workspace::WorkspaceContext ctx;
  microide::workspace::RenderViewModelBuilder builder(ctx);
  microide::editor::TextViewport viewport;

  std::string content;
  for (int i = 0; i < 20; ++i) {
    content += "aaa\n";
  }
  content += "name bob name\n";
  for (int i = 0; i < 30; ++i) {
    content += "zzz\n";
  }
  viewport.LoadContent(content, "/tmp/occ-cache-hit.txt");
  viewport.SetViewportSize(8, 120);
  viewport.MoveCursorTo(20, 2, false);

  microide::workspace::RenderViewModelBuilder::ResetOccurrenceCachesForTesting();
  const auto first_vm = builder.BuildEditorViewModel(viewport, 8, nullptr, true, false);
  const auto second_vm = builder.BuildEditorViewModel(viewport, 8, nullptr, true, false);
  Expect(!first_vm.occurrence_ranges.empty() &&
             second_vm.occurrence_ranges.size() == first_vm.occurrence_ranges.size(),
         "cached builds should keep the same visible occurrence projections");
  Expect(microide::workspace::RenderViewModelBuilder::OccurrenceSeedCacheMissesForTesting() == 1,
         "first frame should refill the occurrence seed detection cache exactly once");
  Expect(microide::workspace::RenderViewModelBuilder::OccurrenceSeedCacheHitsForTesting() == 1,
         "identical successive frames should hit the occurrence seed detection cache once");
  Expect(microide::workspace::RenderViewModelBuilder::OccurrenceScanCacheMissesForTesting() == 1,
         "first frame should refill the viewport occurrence scan once");
  Expect(microide::workspace::RenderViewModelBuilder::OccurrenceScanCacheHitsForTesting() == 1,
         "stable scroll + visible-rows count should reuse the scanned occurrence ranges");

  viewport.ScrollVertical(4);
  (void)builder.BuildEditorViewModel(viewport, 8, nullptr, true, false);
  Expect(microide::workspace::RenderViewModelBuilder::OccurrenceScanCacheMissesForTesting() == 2,
         "scroll changes must rebuild the occurrence scan even when caret is stable");
  Expect(microide::workspace::RenderViewModelBuilder::OccurrenceSeedCacheHitsForTesting() == 2,
         "seed detection should remain cached while the caret stays put");

  microide::workspace::RenderViewModelBuilder::ResetOccurrenceCachesForTesting();
  viewport.MoveCursorTo(20, 11, false);
  (void)builder.BuildEditorViewModel(viewport, 8, nullptr, true, false);
  (void)builder.BuildEditorViewModel(viewport, 8, nullptr, true, false);
  Expect(microide::workspace::RenderViewModelBuilder::OccurrenceSeedCacheMissesForTesting() == 1 &&
             microide::workspace::RenderViewModelBuilder::OccurrenceSeedCacheHitsForTesting() == 1,
         "caret moves that change the seed word should refill once then hit");
}

void TestParseStickyScrollMaxDepthSettingClamp() {
  using microide::workspace::ParseStickyScrollMaxDepthSetting;
  Expect(ParseStickyScrollMaxDepthSetting(std::nullopt) == 3,
         "unset sticky depth defaults to three");
  Expect(ParseStickyScrollMaxDepthSetting(std::string()) == 3,
         "empty sticky depth defaults to three");
  Expect(ParseStickyScrollMaxDepthSetting(std::string("8")) == 8, "Eight should clamp to eight");
  Expect(ParseStickyScrollMaxDepthSetting(std::string("0")) == 1, "Too-small values clamp up");
  Expect(ParseStickyScrollMaxDepthSetting(std::string("99")) == 8,
         "Too-large values clamp down");
  Expect(ParseStickyScrollMaxDepthSetting(std::string("abc")) == 3,
         "non-numeric setting should fall back to the default sticky depth");
  Expect(ParseStickyScrollMaxDepthSetting(std::string("3xyz")) == 3,
         "trailing garbage should fall back to the default sticky depth");
}

void TestComputeStickyScrollLinesRespectsNestingAndDepth() {
  using microide::editor::FoldingModel;
  using microide::workspace::ComputeStickyScrollLinesUncached;
  FoldingModel::ComputeOptions options;
  options.bracket_pairs = {{'{', '}'}};
  options.use_indent_source = false;
  options.tab_size = 4;
  FoldingModel model;
  const std::vector<std::string> lines = {
      "void a() {",
      "  void b() {",
      "    body();",
      "  }",
      "}",
  };
  Expect(model.Compute(lines, options), "fold model should compute");
  microide::editor::TextViewport viewport;
  viewport.LoadContent(
      "void a() {\n"
      "  void b() {\n"
      "    body();\n"
      "  }\n"
      "}\n",
      "/tmp/sticky-nested.cpp");
  viewport.SetViewportSize(3, 120);
  viewport.SetScrollLine(2);
  std::vector<std::size_t> sticky;
  ComputeStickyScrollLinesUncached(viewport, &model, true, 3, 3, sticky);
  Expect(sticky.size() == 2 && sticky[0] == 0 && sticky[1] == 1,
         "sticky band should list outer then inner opener lines for the nested block");

  std::vector<std::size_t> depth1;
  ComputeStickyScrollLinesUncached(viewport, &model, true, 1, 3, depth1);
  Expect(depth1.size() == 1 && depth1[0] == 1,
         "depth cap one should keep only the innermost enclosing opener");
}

void TestRenderViewModelBuilderStickyScrollCacheHitsUntilScrollOrFoldRevision() {
  microide::workspace::WorkspaceContext ctx;
  microide::workspace::RenderViewModelBuilder builder(ctx);
  using microide::editor::FoldingModel;
  FoldingModel::ComputeOptions options;
  options.bracket_pairs = {{'{', '}'}};
  options.use_indent_source = false;
  options.tab_size = 4;
  FoldingModel model;
  const std::vector<std::string> lines = {
      "void a() {",
      "  void b() {",
      "    body();",
      "  }",
      "}",
  };
  Expect(model.Compute(lines, options), "fold model should compute");
  microide::editor::TextViewport viewport;
  viewport.LoadContent(
      "void a() {\n"
      "  void b() {\n"
      "    body();\n"
      "  }\n"
      "}\n",
      "/tmp/sticky-cache.cpp");
  viewport.SetViewportSize(3, 120);
  viewport.SetScrollLine(2);

  microide::workspace::RenderViewModelBuilder::ResetStickyScrollCacheForTesting();
  (void)builder.BuildEditorViewModel(viewport, 8, &model, false, false, true, 3);
  (void)builder.BuildEditorViewModel(viewport, 8, &model, false, false, true, 3);
  Expect(microide::workspace::RenderViewModelBuilder::StickyScrollCacheMissesForTesting() == 1,
         "first sticky build should miss the cache once");
  Expect(microide::workspace::RenderViewModelBuilder::StickyScrollCacheHitsForTesting() == 1,
         "unchanged scroll and fold revision should hit the sticky cache");

  viewport.SetScrollLine(3);
  (void)builder.BuildEditorViewModel(viewport, 8, &model, false, false, true, 3);
  Expect(microide::workspace::RenderViewModelBuilder::StickyScrollCacheMissesForTesting() == 2,
         "scroll change should invalidate the sticky cache");

  microide::workspace::RenderViewModelBuilder::ResetStickyScrollCacheForTesting();
  viewport.SetScrollLine(2);
  (void)builder.BuildEditorViewModel(viewport, 8, &model, false, false, false, 3);
  const auto vm_off = builder.BuildEditorViewModel(viewport, 8, &model, false, false, false, 3);
  Expect(vm_off.sticky_lines.empty(),
         "sticky scroll disabled should leave sticky_lines empty every frame");
}

void TestEditorEssentialsDisablingLayersClearsRendererCaches() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(360, 220);

  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  microide::render::Theme theme = microide::render::MakeDefaultTheme();

  microide::editor::TextViewport viewport;
  viewport.LoadContent(
      "void a() {\n"
      "  void b() {\n"
      "    if (true) {\n"
      "      hello hello;\n"
      "      hello hello;\n"
      "      hello hello;\n"
      "      hello hello;\n"
      "    }\n"
      "    hello hello;\n"
      "    hello hello;\n"
      "    hello hello;\n"
      "  }\n"
      "}\n",
      "/tmp/essentials-cap-toggle.cpp");
  viewport.SetTabSize(4);
  viewport.SetIndentWidth(4);
  viewport.SetViewportSize(8, 120);
  viewport.MoveCursorTo(3, 6);
  viewport.SetScrollLine(2);

  microide::editor::FoldingModel folding_model;
  Expect(folding_model.Compute(viewport.lines().Snapshot(), DefaultFoldOptions()),
         "essentials toggle fixture should compute folds");

  microide::workspace::WorkspaceContext ctx;
  microide::workspace::RenderViewModelBuilder builder(ctx);
  const auto vm_on = builder.BuildEditorViewModel(viewport, 8, &folding_model, true, false, true, 3,
                                                   true);
  Expect(!vm_on.fold_gutter_marks.empty(),
         "fixture should emit fold gutter marks for visible openers");
  Expect(!vm_on.occurrence_ranges.empty(),
         "fixture should emit occurrences for the repeated word under the caret");
  Expect(!vm_on.sticky_lines.empty(),
         "fixture should emit sticky ancestors while scrolled inside nested folds");
  Expect(!vm_on.whitespace_glyph_runs.empty(),
         "fixture should emit whitespace glyphs when the VM builder enables them");

  const SDL_FRect rect{0.0f, 0.0f, 360.0f, 220.0f};
  microide::editor::EditorViewRenderer renderer;
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "hello",
                  std::nullopt, std::nullopt, {}, &vm_on,
                  true,
                  true,
                  true,
                  &folding_model);
  Expect(!renderer.last_fold_gutter_marks().empty(),
         "enabled render pass should mirror fold gutter marks");

  microide::editor::EditorViewModel vm_empty{};
  renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false, "", std::nullopt,
                  std::nullopt, {}, &vm_empty,
                  false,
                  false,
                  false,
                  nullptr);

  Expect(renderer.last_fold_gutter_marks().empty(),
         "all-off render should leave no cached fold gutter marks");
  Expect(!renderer.last_bracket_match_pair().has_value(),
         "bracket-match off should clear the cached pair");
  Expect(renderer.last_indent_guide_runs().empty(),
         "indent guides off should clear cached guide runs");
}

void TestTextBlitsAreClipInvariantAtFractionalScale() {
  EnsureDummySdlVideoInitialized();
  constexpr float kScale = 1.75f;
  constexpr int kWidth = 420;
  constexpr int kHeight = 48;
  SoftwareCanvas canvas(kWidth, kHeight);
  Expect(SDL_SetRenderScale(canvas.renderer(), kScale, kScale), "clip test should set the scale");
  auto backend = microide::render::SdlTtfTextBackend::Create(canvas.renderer());
  Expect(backend != nullptr, "clip test should build the real SDL_ttf backend");
  backend->SetPresentationScale(kScale, kScale);
  microide::render::StringTextureCache texture_cache;
  const SDL_Color color{0xd4, 0xd4, 0xd4, 0xff};
  constexpr std::uint32_t kOutside = 0xff00ffff;

  auto paint = [&](std::string_view text, float x, bool ephemeral, const SDL_Rect* clip) {
    SDL_SetRenderClipRect(canvas.renderer(), nullptr);
    SDL_SetRenderDrawColor(canvas.renderer(), 0xff, 0x00, 0xff, 0xff);
    SDL_RenderClear(canvas.renderer());
    SDL_SetRenderClipRect(canvas.renderer(), clip);
    SDL_SetRenderDrawColor(canvas.renderer(), 0x1e, 0x1e, 0x1e, 0xff);
    SDL_RenderFillRect(canvas.renderer(), nullptr);
    if (ephemeral) {
      const microide::render::TextRun run{.x = x, .y = 5.0f, .color = color, .text = text};
      backend->DrawEphemeralRuns(canvas.renderer(), texture_cache, &run, 1);
    } else {
      backend->DrawString(canvas.renderer(), texture_cache, x, 5.0f, color, text);
    }
    SDL_SetRenderClipRect(canvas.renderer(), nullptr);
    SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
    Expect(pixels != nullptr, "clip test should read back software pixels");
    SDL_Surface* rgba = SDL_ConvertSurface(pixels, SDL_PIXELFORMAT_RGBA8888);
    SDL_DestroySurface(pixels);
    return rgba;
  };
  auto at = [](SDL_Surface* s, int x, int y) {
    return static_cast<const std::uint32_t*>(
        static_cast<const void*>(static_cast<const std::uint8_t*>(s->pixels) + y * s->pitch))[x];
  };

  const std::string alphabet = "Wm{fold}=0x1e; // Ag|_j ";
  int compared = 0;
  for (const bool ephemeral : {false, true}) {
    for (const std::size_t length : {1u, 2u, 3u, 5u, 8u, 13u, 24u}) {
      const std::string text = alphabet.substr(0, length);
      for (const float x : {6.0f, 9.5f}) {
        SDL_Surface* full = paint(text, x, ephemeral, nullptr);
        const int right = static_cast<int>(x + backend->MeasureWidth(text)) + 1;
        for (int edge = static_cast<int>(x); edge <= right; ++edge) {
          for (const bool keep_right : {true, false}) {
            const SDL_Rect clip = keep_right ? SDL_Rect{edge, 0, kWidth, kHeight}
                                             : SDL_Rect{0, 0, edge, kHeight};
            SDL_Surface* part = paint(text, x, ephemeral, &clip);
            for (int py = 0; py < full->h; ++py) {
              for (int px = 0; px < full->w; ++px) {
                const std::uint32_t kept = at(part, px, py);
                if (kept == kOutside) {
                  continue;
                }
                ++compared;
                if (kept != at(full, px, py)) {
                  Expect(false, std::string(ephemeral ? "atlas" : "composite") + " run \"" + text +
                                    "\" at x=" + std::to_string(x) + " clipped at " +
                                    std::to_string(edge) + (keep_right ? " (left edge)" : " (right edge)") +
                                    " painted device pixel " + std::to_string(px) + "," +
                                    std::to_string(py) + " differently from the unclipped draw");
                  SDL_DestroySurface(part);
                  SDL_DestroySurface(full);
                  return;
                }
              }
            }
            SDL_DestroySurface(part);
          }
        }
        SDL_DestroySurface(full);
      }
    }
  }
  Expect(compared > 0, "clip test must compare some pixels");
}

void TestDeviceAlignedOriginSnapsToPhysicalPixelGrid() {
  using microide::render::DeviceAlignedOrigin;

  for (const float scale : {1.25f, 1.5f, 1.75f, 2.5f, 1.1f, 3.0f}) {
    for (int px = -600; px <= 4000; ++px) {
      const float logical = microide::render::DeviceExactLogical(static_cast<float>(px), scale);
      if (static_cast<int>(logical * scale) != px) {
        Expect(false, "DeviceExactLogical(" + std::to_string(px) + ", " + std::to_string(scale) +
                          ") must truncate back to the same device pixel");
        return;
      }
    }
  }

  Expect(DeviceAlignedOrigin(18.0f, 1.0f) == 18.0f,
         "scale 1.0 must leave the origin unchanged");
  Expect(DeviceAlignedOrigin(123.0f, 2.0f) == 123.0f,
         "integer scale must leave an aligned origin unchanged");
  Expect(DeviceAlignedOrigin(0.0f, 1.25f) == 0.0f, "zero origin stays at zero");

  Expect(DeviceAlignedOrigin(17.3f, 0.0f) == 17.3f,
         "non-positive scale must not divide by zero");

  const float scales[] = {1.25f, 1.5f, 1.75f, 2.5f};
  const float origins[] = {10.0f, 18.0f, 26.0f, 134.5f, 207.0f};
  for (const float scale : scales) {
    for (const float origin : origins) {
      const float aligned = DeviceAlignedOrigin(origin, scale);
      const float physical = aligned * scale;
      Expect(std::fabs(physical - std::round(physical)) < 1e-3f,
             "snapped origin must land on an integer physical pixel");
      Expect(std::fabs(aligned - origin) * scale <= 0.5f + 1e-3f,
             "snap must stay within half a physical pixel of the request");
    }
  }
}

void TestTextLayoutIdentifierRangeAt() {
  using microide::editor::TextLayout;

  const std::string line = "  int count_2 = other->x;";
  const std::size_t c = line.find("count_2");
  for (std::size_t off = 0; off < std::string("count_2").size(); ++off) {
    const auto r = TextLayout::IdentifierRangeAt(line, c + off);
    Expect(!r.empty() && r.start == c && r.end == c + 7,
           "any byte inside count_2 resolves to the whole identifier");
  }

  Expect(TextLayout::IdentifierRangeAt(line, 0).empty(), "leading space is not an identifier");
  Expect(TextLayout::IdentifierRangeAt(line, line.find('=')).empty(),
         "operator byte is not an identifier");
  Expect(TextLayout::IdentifierRangeAt(line, line.size()).empty(),
         "past end-of-line is empty");
  Expect(TextLayout::IdentifierRangeAt("", 0).empty(), "empty line is empty");

  const std::size_t x = line.find("->x") + 2;
  const auto rx = TextLayout::IdentifierRangeAt(line, x);
  Expect(!rx.empty() && line.substr(rx.start, rx.end - rx.start) == "other->x",
         "member access absorbs the `->` chain to the left of the hovered member");

  const std::string umlaut = "x = gr\xc3\xb6\xc3\x9f" "e + 1";
  const std::size_t g = umlaut.find("gr");
  const std::size_t word_end = g + std::string("gr\xc3\xb6\xc3\x9f" "e").size();
  for (std::size_t off = 0; off < word_end - g; ++off) {
    const auto r = TextLayout::IdentifierRangeAt(umlaut, g + off);
    Expect(!r.empty() && r.start == g && r.end == word_end,
           "every byte of a non-ASCII identifier resolves to the whole word");
  }
  Expect(TextLayout::IdentifierRangeAt(umlaut, umlaut.find('+')).empty(),
         "operator after a non-ASCII identifier is not an identifier");
  const std::string cjk_chain = "obj.\xe5\xa4\x89\xe6\x95\xb0";
  const auto rc = TextLayout::IdentifierRangeAt(cjk_chain, 4);
  Expect(!rc.empty() && rc.start == 0 && rc.end == cjk_chain.size(),
         "a member chain through a CJK member resolves the whole expression");

  const std::string tabbed = "\t\tvalue";
  const auto rt = TextLayout::IdentifierRangeAt(tabbed, 3);
  Expect(!rt.empty() && rt.start == 2 && rt.end == tabbed.size(),
         "identifier after tabs resolves by byte offset");

  const auto dot = [](std::string_view s, std::string_view member) {
    const std::size_t pos = s.find(member) + member.size() - 1;
    return TextLayout::IdentifierRangeAt(s, pos);
  };
  {
    const std::string s = "foo.bar";
    const auto r = dot(s, "bar");
    Expect(s.substr(r.start, r.end - r.start) == "foo.bar", "a.b resolves the whole dot chain");
  }
  {
    const std::string s = "ptr->field";
    const auto r = dot(s, "field");
    Expect(s.substr(r.start, r.end - r.start) == "ptr->field",
           "a->b resolves the whole arrow chain");
  }
  {
    const std::string s = "a.b.c";
    const auto tail = dot(s, "c");
    Expect(s.substr(tail.start, tail.end - tail.start) == "a.b.c",
           "hovering the last member of a.b.c resolves the full nested dot chain");
    const auto mid = dot(s, "b");
    Expect(s.substr(mid.start, mid.end - mid.start) == "a.b",
           "hovering an interior member extends leftward only (a.b, not a.b.c)");
  }
  {
    const std::string s = "a->b->c";
    const auto tail = dot(s, "c");
    Expect(s.substr(tail.start, tail.end - tail.start) == "a->b->c",
           "hovering the last member of a->b->c resolves the full nested arrow chain");
  }
  {
    const std::string s = "obj.ptr->name";
    const auto r = dot(s, "name");
    Expect(s.substr(r.start, r.end - r.start) == "obj.ptr->name",
           "mixed `.`/`->` chains resolve end to end");
  }
  {
    const std::string s = "a>b";
    const auto r = dot(s, "b");
    Expect(s.substr(r.start, r.end - r.start) == "b",
           "a bare `>` (not `->`) does not extend the identifier range");
  }
  {
    const std::string s = std::string("\xC3\xA9") + ".field";
    const std::size_t pos = s.find("field") + 4;
    const auto r = TextLayout::IdentifierRangeAt(s, pos);
    Expect(s.substr(r.start, r.end - r.start) == s,
           "a non-ASCII letter before `.` is part of the chain");
    const std::string arrow = std::string("\xE2\x86\x92") + ".field";
    const auto ra = TextLayout::IdentifierRangeAt(arrow, arrow.find("field") + 4);
    Expect(arrow.substr(ra.start, ra.end - ra.start) == "field",
           "a non-ASCII symbol before `.` bounds the chain");
  }
}

void ExpectWhitespaceMarkerParity(std::string_view content,
                                  int canvas_width,
                                  int canvas_height,
                                  bool soft_wrap,
                                  bool expect_wrapped_rows,
                                  const char* what) {
  EnsureDummySdlVideoInitialized();
  const SDL_Color background{0x08, 0x08, 0x08, 0xff};
  const SDL_FRect rect{0.0f, 0.0f, static_cast<float>(canvas_width),
                       static_cast<float>(canvas_height)};

  microide::editor::TextViewport viewport;
  viewport.LoadContent(std::string(content), "/tmp/ws-parity.cpp");
  viewport.SetTabSize(4);
  viewport.SetIndentWidth(4);
  viewport.SetSoftWrap(soft_wrap);
  viewport.SetScrollLine(0);

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  theme.editor_background = background;
  theme.gutter_background = SDL_Color{0x12, 0x12, 0x12, 0xff};

  const auto render_to = [&](SoftwareCanvas& canvas, const microide::editor::EditorViewModel* view_model) {
    microide::render::TextRenderer text_renderer;
    TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
    Expect(SDL_SetRenderDrawColor(canvas.renderer(), background.r, background.g, background.b,
                                  background.a),
           "whitespace parity test should set the canvas background");
    Expect(SDL_RenderClear(canvas.renderer()), "whitespace parity test should clear the canvas");
    microide::editor::EditorViewRenderer renderer;
    renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false,
                    {}, std::nullopt,
                    std::nullopt, {}, view_model,
                    false, false,
                    true);
  };

  SoftwareCanvas warmup_canvas(canvas_width, canvas_height);
  render_to(warmup_canvas, nullptr);
  const std::size_t visible_rows = viewport.visible_lines();
  Expect(expect_wrapped_rows == (viewport.visual_line_count() > viewport.lines().size()),
         "whitespace parity fixture must wrap exactly when the case says it does");

  microide::workspace::WorkspaceContext ctx;
  microide::workspace::RenderViewModelBuilder builder(ctx);
  microide::workspace::RenderViewModelBuilder::ResetOccurrenceCachesForTesting();
  microide::workspace::RenderViewModelBuilder::ResetStickyScrollCacheForTesting();
  microide::editor::EditorViewModel vm;
  builder.BuildEditorViewModelInto(vm, viewport, visible_rows, nullptr,
                                   false,
                                   false,
                                   false,
                                   3,
                                   true);
  Expect(!vm.whitespace_glyph_runs.empty(),
         "whitespace parity test should produce glyph runs to exercise the view-model path");

  SoftwareCanvas vm_canvas(canvas_width, canvas_height);
  SoftwareCanvas fallback_canvas(canvas_width, canvas_height);
  render_to(vm_canvas, &vm);
  render_to(fallback_canvas, nullptr);

  SDL_Surface* vm_pixels = SDL_RenderReadPixels(vm_canvas.renderer(), nullptr);
  SDL_Surface* fallback_pixels = SDL_RenderReadPixels(fallback_canvas.renderer(), nullptr);
  Expect(vm_pixels != nullptr && fallback_pixels != nullptr,
         "whitespace parity test should read software pixels");
  Expect(NonBackgroundBounds(vm_pixels, background).valid(),
         "whitespace parity test should paint visible content");
  Expect(CountPixelDifferences(vm_pixels, fallback_pixels) == 0, what);
  SDL_DestroySurface(vm_pixels);
  SDL_DestroySurface(fallback_pixels);
}

void TestEditorViewRendererWhitespaceMarkersMatchAcrossViewModelAndFallbackPaths() {
  ExpectWhitespaceMarkerParity("\tint x = 1;\n  two  spaces\ncaf\xc3\xa9  au lait\n",
                               320, 96, false,
                               false,
                               "view-model whitespace path and text-iteration fallback must paint "
                               "identical pixels");
}

struct WhitespaceWalkReading {
  std::uint64_t walk_bytes = 0;
  std::uint64_t prefix_bytes = 0;
  std::uint64_t rows_carried = 0;
  std::size_t rows = 0;
  std::size_t visible_rows = 0;
};

void ExpectWhitespaceWalkBytes(std::string_view content,
                               bool use_view_model,
                               WhitespaceWalkReading& out) {
  EnsureDummySdlVideoInitialized();
  const SDL_Color background{0x08, 0x08, 0x08, 0xff};
  const SDL_FRect rect{0.0f, 0.0f, 96.0f, 700.0f};

  microide::editor::TextViewport viewport;
  viewport.LoadContent(std::string(content), "/tmp/ws-walk.txt");
  viewport.SetTabSize(4);
  viewport.SetIndentWidth(4);
  viewport.SetSoftWrap(true);
  viewport.SetScrollLine(0);

  microide::render::Theme theme = microide::render::MakeDefaultTheme();
  theme.editor_background = background;

  const auto render_to = [&](SoftwareCanvas& canvas, const microide::editor::EditorViewModel* vm) {
    microide::render::TextRenderer text_renderer;
    TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
    microide::editor::EditorViewRenderer renderer;
    renderer.Render(canvas.renderer(), text_renderer, theme, viewport, rect, false,
                    {}, std::nullopt,
                    std::nullopt, {}, vm,
                    false, false,
                    true);
  };

  SoftwareCanvas canvas(96, 700);
  render_to(canvas, nullptr);
  out.rows = viewport.visual_line_count();
  out.visible_rows = viewport.visible_lines();
  Expect(out.rows > viewport.lines().size(), "the walk-bytes fixture must actually wrap");

  const std::uint64_t before = microide::util::ReadPerformanceCounter(
      microide::util::PerfCounterId::EditorWhitespaceMarkerWalkBytes);
  const std::uint64_t prefix_before = microide::util::ReadPerformanceCounter(
      microide::util::PerfCounterId::EditorWhitespaceMarkerPrefixBytesScanned);
  const std::uint64_t carried_before = microide::util::ReadPerformanceCounter(
      microide::util::PerfCounterId::EditorWhitespaceMarkerRowsCarried);
  if (use_view_model) {
    microide::workspace::WorkspaceContext ctx;
    microide::workspace::RenderViewModelBuilder builder(ctx);
    microide::workspace::RenderViewModelBuilder::ResetOccurrenceCachesForTesting();
    microide::workspace::RenderViewModelBuilder::ResetStickyScrollCacheForTesting();
    microide::editor::EditorViewModel vm;
    builder.BuildEditorViewModelInto(vm, viewport, viewport.visible_lines(),
                                     nullptr,
                                     false,
                                     false,
                                     false,
                                     3,
                                     true);
    Expect(!vm.whitespace_glyph_runs.empty(), "the view-model walk must produce runs");
  } else {
    render_to(canvas, nullptr);
  }
  out.walk_bytes = microide::util::ReadPerformanceCounter(
                       microide::util::PerfCounterId::EditorWhitespaceMarkerWalkBytes) -
                   before;
  out.prefix_bytes =
      microide::util::ReadPerformanceCounter(
          microide::util::PerfCounterId::EditorWhitespaceMarkerPrefixBytesScanned) -
      prefix_before;
  out.rows_carried = microide::util::ReadPerformanceCounter(
                         microide::util::PerfCounterId::EditorWhitespaceMarkerRowsCarried) -
                     carried_before;
}

void TestEditorViewRendererWhitespaceWalkResumesAtTheRow() {
  std::string plain;
  for (int i = 0; i < 120; ++i) {
    plain += "word ";
  }
  plain += "\n";
  const std::string tabbed = "\t" + plain;

  for (const bool use_view_model : {false, true}) {
    WhitespaceWalkReading plain_read;
    WhitespaceWalkReading tabbed_read;
    ExpectWhitespaceWalkBytes(plain, use_view_model, plain_read);
    ExpectWhitespaceWalkBytes(tabbed, use_view_model, tabbed_read);

    Expect(plain_read.rows > 8 && tabbed_read.rows > 8,
           "the fixtures must wrap into enough rows for the bound below to mean anything");
    Expect(plain_read.walk_bytes <= plain.size() * 2,
           "a resuming whitespace walk must cost about one pass over the line, not one per row");
    Expect(tabbed_read.walk_bytes <= tabbed.size() * 2,
           "a leading tab must not cost a walk from byte 0 on every row");
    Expect(plain_read.prefix_bytes <= plain.size() && tabbed_read.prefix_bytes <= tabbed.size(),
           "the resume probe must be paid once per line, not once per row");
    Expect(plain_read.visible_rows > 8 && tabbed_read.visible_rows > 8,
           "the visible window must hold enough rows of one line for a carry to happen");
    Expect(plain_read.rows_carried + 4 >= plain_read.visible_rows &&
               tabbed_read.rows_carried + 4 >= tabbed_read.visible_rows,
           "all but each line's first visible row must resume from the previous row");
  }

  const microide::editor::WhitespaceWalkStart cold =
      microide::editor::ResolveWhitespaceWalkStart(tabbed, 400,
                                                   microide::editor::WhitespaceRowResume{});
  Expect(cold.byte == 0 && cold.visual_col == 0,
         "without a cursor a tabbed line has no cheap start, which is the cost being removed");
  microide::editor::WhitespaceWalkCursor cursor{7, 321, 400,
                                                true};
  const microide::editor::WhitespaceWalkStart warm =
      microide::editor::ResolveWhitespaceWalkStart(
          tabbed, 400,
          microide::editor::WhitespaceRowResume{&cursor, 7});
  Expect(warm.byte == 321 && warm.visual_col == 400,
         "a cursor on the same line hands the row its start with no reading at all");
  const microide::editor::WhitespaceWalkStart other_line =
      microide::editor::ResolveWhitespaceWalkStart(
          tabbed, 400,
          microide::editor::WhitespaceRowResume{&cursor, 8});
  Expect(other_line.byte == 0,
         "a cursor from a DIFFERENT line must not be carried onto this one");
}

void TestEditorViewRendererWhitespaceMarkersMatchUnderSoftWrap() {
  ExpectWhitespaceMarkerParity(
      "aaa bbb ccc ddd eee fff ggg hhh iii jjj kkk lll mmm nnn ooo ppp qqq\n"
      "\txx yy zz ww vv uu tt ss rr qq pp oo nn mm ll kk jj hh gg ff dd ss\n"
      "caf\xc3\xa9 one two three four five six seven eight nine ten eleven twelve\n",
      96, 224, true,
      true,
      "under soft wrap the two whitespace producers must still paint identical pixels -- the "
      "row-resume condition has to match on both sides");
}

void TestAWordWiderThanTheLineWrapsAtACharacter() {
  microide::render::TextRenderer renderer;
  const std::string text = "Install plugins into ~/.config/microide/plugins/<plugin>/ \xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9 then";
  const float max_width = renderer.MeasureWidth("Install plugins");
  std::string joined;
  std::string failures;
  renderer.ForEachWrappedLine(text, max_width, {}, [&](std::string_view line) {
    if (renderer.MeasureWidth(line) > max_width) {
      failures += " [" + std::string(line) + "]";
    }
    joined += line;
    return true;
  });
  Expect(failures.empty(), "every wrapped line fits the width; these do not:" + failures);
  std::string expected = text;
  std::erase(expected, ' ');
  std::erase(joined, ' ');
  Expect(joined == expected, "the wrapped lines keep every character, in order: " + joined);
}

void TestTheFittingPrefixIsTheLongestPrefixThatFits() {
  microide::render::TextRenderer renderer;
  const std::vector<std::string> texts{std::string(), "a", "expected a semicolon after this statement",
                                       "\xc3\xb1" "and\xc3\xba \xe6\xbc\xa2\xe5\xad\x97 \xc3\xa9\xc3\xa9\xc3\xa9 ok",
                                       std::string(300, 'x')};
  for (const std::string& text : texts) {
    const float full = renderer.MeasureWidth(text);
    for (float max_width = -1.0f; max_width <= full + 8.0f; max_width += std::max(1.0f, full / 37.0f)) {
      std::size_t expected = 0;
      for (std::size_t at = 0; at < text.size();) {
        at += microide::util::Utf8SequenceLength(text, at);
        if (renderer.MeasureWidth(std::string_view(text).substr(0, at)) <= max_width) {
          expected = at;
        }
      }
      const std::size_t got = TextRendererTestAccess::FittingPrefixLength(renderer, text, max_width);
      Expect(got == expected, "the fit of '" + text.substr(0, 40) + "' in " + std::to_string(max_width) + " is " +
                                  std::to_string(expected) + " bytes, got " + std::to_string(got));
    }
  }
}

void TestAWordMuchWiderThanTheLineCostsItsLinesNotItsLengthSquared() {
  microide::render::TextRenderer renderer;
  const std::string word(20000, 'x');
  const float max_width = renderer.MeasureWidth(std::string(40, 'x'));
  renderer.ResetCacheStats();
  std::size_t lines = 0;
  std::size_t kept = 0;
  renderer.ForEachWrappedLine(word, max_width, {}, [&](std::string_view line) {
    ++lines;
    kept += line.size();
    return true;
  });
  const std::size_t measured = renderer.CacheStats().measured_bytes;
  Expect(kept == word.size() && lines >= word.size() / 40, "the word is cut into lines that keep all of it");
  Expect(measured < 16 * word.size(), [&] {
    return "cutting a " + std::to_string(word.size()) + "-byte word into " + std::to_string(lines) +
           " lines measures a few bytes per line, not the rest of the word each time: measured " +
           std::to_string(measured) + " bytes";
  });

  renderer.ResetCacheStats();
  std::vector<std::string_view> taken;
  renderer.ForEachWrappedLine(word, max_width, {}, [&](std::string_view line) {
    taken.push_back(line);
    return taken.size() < 2;
  });
  Expect(taken.size() == 2 && renderer.CacheStats().measured_bytes < 8192 + 2048, [&] {
    return "a reader that keeps two lines stops the wrap there: " + std::to_string(taken.size()) + " lines, " +
           std::to_string(renderer.CacheStats().measured_bytes) + " bytes measured";
  });
}

void TestTextStartingWithASpaceBeforeALongWordWrapsWithoutAnEmptyLine() {
  microide::render::TextRenderer renderer;
  const float max_width = renderer.MeasureWidth(std::string(5, 'x'));
  std::vector<std::string> lines;
  renderer.ForEachWrappedLine(" " + std::string(12, 'x'), max_width, {}, [&](std::string_view line) {
    lines.emplace_back(line);
    return true;
  });
  std::string joined;
  bool any_empty = false;
  for (const std::string& line : lines) {
    any_empty = any_empty || line.empty();
    joined += line;
  }
  Expect(!any_empty, "no line of the wrap is empty: " + std::to_string(lines.size()) + " lines, the first of " +
                         std::to_string(lines.empty() ? 0 : lines.front().size()) + " bytes");
  Expect(joined == std::string(12, 'x'), "and the word is all there: " + joined);
}

void TestAFactThatFitsALineIsNotBrokenAcrossTwo() {
  microide::render::TextRenderer renderer;
  const auto lines_of = [&](std::string_view text, float max_width) {
    std::string lines;
    renderer.ForEachWrappedLine(text, max_width, " \xc2\xb7 ", [&](std::string_view line) {
      lines.append("[").append(line).append("]");
      return true;
    });
    return lines;
  };
  const std::string named = "Port fix review \xc2\xb7 2 of 2";
  std::string lines = lines_of(named, renderer.MeasureWidth("Port fix review \xc2\xb7 2 of"));
  Expect(lines == "[Port fix review][\xc2\xb7 2 of 2]", "a place that does not fit moves whole to the next line: " + lines);
  lines = lines_of(named, renderer.MeasureWidth(named));
  Expect(lines == "[" + named + "]", "a row that fits stays one line: " + lines);
  lines = lines_of("a \xc2\xb7 bbb ccc ddd", renderer.MeasureWidth("a \xc2\xb7 bbb"));
  Expect(lines == "[a \xc2\xb7 bbb][ccc ddd]", "a fact longer than a line wraps between its words: " + lines);
}

void TestTruncateToWidthEphemeralViewIsInvalidatedByNextCall() {
  microide::render::TextRenderer renderer;

  const std::string long_a(80, 'a');
  const std::string long_b(80, 'b');
  const float max_width = 80.0f;

  const std::string_view view_a = renderer.TruncateToWidthEphemeralView(long_a, max_width);
  Expect(!view_a.empty() && view_a.substr(view_a.size() - 3) == "\xE2\x80\xA6",
         "a too-wide string truncates with an ellipsis");
  Expect(view_a.front() == 'a', "the first ephemeral view initially reflects string A");
  const std::string captured_a(view_a);

  const std::string_view view_b = renderer.TruncateToWidthEphemeralView(long_b, max_width);
  Expect(view_b.front() == 'b', "the second view reflects string B");
  Expect(view_a == view_b,
         "the first view now aliases the scratch overwritten by the second call");
  Expect(std::string(view_a) != captured_a,
         "the first ephemeral view is invalidated (no longer equals its original content)");
}

void TestMeasureWidthDoesNotCacheOversizedStrings() {
  microide::render::TextRenderer renderer;

  renderer.ResetCacheStats();
  const std::string normal(64, 'a');
  renderer.MeasureWidth(normal);
  renderer.MeasureWidth(normal);
  Expect(renderer.CacheStats().width_cache_hits >= 1,
         "a normal string must be cached (its second measure hits)");

  renderer.ResetCacheStats();
  const std::string huge(100000, 'b');
  const float first = renderer.MeasureWidth(huge);
  const float second = renderer.MeasureWidth(huge);
  Expect(renderer.CacheStats().width_cache_hits == 0,
         "an over-budget string must never be retained in the width cache");
  Expect(first == second, "clipped-width measurement is deterministic");
}


void TestClipStableLineKeepsItsPixelsUnderAClip() {
  constexpr int kSize = 24;
  const auto paint = [&](bool stable, std::optional<SDL_Rect> clip) {
    SoftwareCanvas canvas(kSize, kSize);
    SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255);
    SDL_RenderClear(canvas.renderer());
    SDL_SetRenderClipRect(canvas.renderer(), clip ? &*clip : nullptr);
    SDL_SetRenderDrawColor(canvas.renderer(), 255, 255, 255, 255);
    for (const auto& [x1, y1, x2, y2] : {std::array<float, 4>{2.0f, 3.0f, 21.0f, 11.0f},
                                         std::array<float, 4>{18.5f, 2.0f, 9.0f, 20.7f},
                                         std::array<float, 4>{3.0f, 20.0f, 20.0f, 20.0f}}) {
      if (stable) {
        render::RenderClipStableLine(canvas.renderer(), x1, y1, x2, y2);
      } else {
        SDL_RenderLine(canvas.renderer(), x1, y1, x2, y2);
      }
    }
    std::vector<std::uint8_t> lit(kSize * kSize);
    for (int y = 0; y < kSize; ++y) {
      for (int x = 0; x < kSize; ++x) {
        lit[static_cast<std::size_t>(y * kSize + x)] = canvas.PixelAt(x, y).r;
      }
    }
    return lit;
  };
  const SDL_Rect clip{11, 5, 9, 13};
  const auto inside = [&](const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    for (int y = clip.y; y < clip.y + clip.h; ++y) {
      for (int x = clip.x; x < clip.x + clip.w; ++x) {
        if (a[static_cast<std::size_t>(y * kSize + x)] != b[static_cast<std::size_t>(y * kSize + x)]) {
          return false;
        }
      }
    }
    return true;
  };
  Expect(paint(true, std::nullopt) == paint(false, std::nullopt),
         "unclipped, the stable line draws exactly SDL's own pixels");
  Expect(!inside(paint(false, clip), paint(false, std::nullopt)),
         "the negative control: SDL's software line moves under a clip through it");
  Expect(inside(paint(true, clip), paint(true, std::nullopt)),
         "under a clip, the stable line keeps the pixels it has unclipped");
}
void TestAPolylineKeepsItsPixelsUnderAClip() {
  constexpr int kSize = 24;
  const auto paint = [&](std::optional<SDL_Rect> clip, SDL_Color color) {
    SoftwareCanvas canvas(kSize, kSize);
    SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255);
    SDL_RenderClear(canvas.renderer());
    SDL_SetRenderClipRect(canvas.renderer(), clip ? &*clip : nullptr);
    SDL_SetRenderDrawBlendMode(canvas.renderer(), SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(canvas.renderer(), color.r, color.g, color.b, color.a);
    const std::array<SDL_FPoint, 4> points{SDL_FPoint{2.0f, 3.0f}, SDL_FPoint{21.0f, 11.0f}, SDL_FPoint{9.0f, 20.7f},
                                           SDL_FPoint{3.0f, 14.0f}};
    render::DrawPolyline(canvas.renderer(), points.data(), static_cast<int>(points.size()));
    std::vector<std::uint8_t> lit;
    for (int y = 0; y < kSize; ++y) {
      for (int x = 0; x < kSize; ++x) {
        lit.push_back(canvas.PixelAt(x, y).r);
      }
    }
    return lit;
  };
  const SDL_Rect clip{11, 5, 9, 13};
  const std::vector<std::uint8_t> whole = paint(std::nullopt, SDL_Color{255, 255, 255, 255});
  const std::vector<std::uint8_t> clipped = paint(clip, SDL_Color{255, 255, 255, 255});
  bool same = true;
  for (int y = clip.y; y < clip.y + clip.h; ++y) {
    for (int x = clip.x; x < clip.x + clip.w; ++x) {
      const std::size_t at = static_cast<std::size_t>(y * kSize + x);
      same = same && whole[at] == clipped[at];
    }
  }
  Expect(same, "under a clip, a polyline keeps the pixels it has unclipped");
  const std::vector<std::uint8_t> translucent = paint(std::nullopt, SDL_Color{255, 255, 255, 128});
  std::vector<std::uint8_t> tones = translucent;
  std::sort(tones.begin(), tones.end());
  tones.erase(std::unique(tones.begin(), tones.end()), tones.end());
  Expect(tones.size() == 2, "and a translucent one blends each joint once, not twice");
}

void TestAStickyBandThatCannotSettleTakesItsSmallerSize() {
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  std::string text;
  for (int line = 0; line < 60; ++line) {
    text += "line " + std::to_string(line) + "\n";
  }
  const SDL_FRect rect{0.0f, 0.0f, 400.0f, 12.0f + 6.0f * text_renderer.LineHeight()};
  for (const bool band_first : {true, false}) {
    microide::editor::TextViewport viewport;
    viewport.LoadContent(text, "/tmp/sticky-band-cycle.cpp");
    const std::size_t pane_rows =
        microide::editor::EditorViewRenderer::ComputeMetrics(text_renderer, viewport, rect, 0, true).visible_rows;
    Expect(pane_rows == 6, "the pane holds six rows");
    int asked = 0;
    const auto metrics = microide::editor::EditorViewRenderer::SizeViewportWithStickyBand(
        text_renderer, viewport, rect, true,
        [&](const microide::editor::TextViewport& view, std::size_t rows) -> std::size_t {
          Expect(rows == pane_rows, "the band is asked for with the pane's rows");
          if (asked++ == 0 && !band_first) {
            return 0;
          }
          return view.visible_lines() == pane_rows ? 2 : 0;
        });
    const std::string what = band_first ? " (asked first at the full height)" : " (asked first with no band)";
    Expect(asked < 12, "a band that never settles is not asked for without end" + what);
    Expect(metrics.sticky_scroll_rows == 0 && metrics.visible_rows == pane_rows,
           "a band that shows only while it is absent settles on its smaller size" + what);
    Expect(viewport.visible_lines() == metrics.visible_rows && viewport.sticky_band_rows() == metrics.sticky_scroll_rows,
           "and the viewport is sized as the metrics say" + what);
  }

  microide::editor::TextViewport viewport;
  viewport.LoadContent(text, "/tmp/sticky-band-settles.cpp");
  const auto settled = microide::editor::EditorViewRenderer::SizeViewportWithStickyBand(
      text_renderer, viewport, rect, true,
      [](const microide::editor::TextViewport&, std::size_t) -> std::size_t { return 2; });
  Expect(settled.sticky_scroll_rows == 2 && settled.visible_rows == 4 && viewport.visible_lines() == 4,
         "a band that holds is kept");
}

void TestACaretMoveThatGrowsTheStickyBandKeepsTheCaretInView() {
  microide::render::TextRenderer text_renderer;
  TextRendererTestAccess::SetBackend(text_renderer, std::make_unique<CountingTextBackend>());
  std::string text;
  for (int line = 0; line < 60; ++line) {
    text += "line " + std::to_string(line) + "\n";
  }
  const auto pane_of_rows = [&](float rows) { return SDL_FRect{0.0f, 0.0f, 400.0f, 12.0f + rows * text_renderer.LineHeight()}; };
  microide::editor::TextViewport viewport;
  viewport.LoadContent(text, "/tmp/sticky-band-caret.cpp");
  const auto size = [&](float rows) {
    return microide::editor::EditorViewRenderer::SizeViewportWithStickyBand(
        text_renderer, viewport, pane_of_rows(rows), true,
        [](const microide::editor::TextViewport& view, std::size_t) -> std::size_t {
          return view.scroll_line() >= 10 ? 4 : 0;
        });
  };
  const auto caret_in_view = [&] {
    const std::size_t row = viewport.cursor_visual_row();
    return row >= viewport.scroll_line() && row < viewport.scroll_line() + viewport.visible_lines();
  };
  Expect(size(6.0f).visible_rows == 6, "above the band's scopes the pane shows its six rows");

  viewport.MoveCursorTo(20, 0);
  Expect(viewport.scroll_line() == 17, "the move scrolls the six rows to the caret");
  const auto metrics = size(6.0f);
  Expect(metrics.sticky_scroll_rows == 4 && metrics.visible_rows == 2, "the band takes four rows there");
  Expect(caret_in_view(), "and the caret that brought the view there is still in it, not under row " +
                              std::to_string(viewport.scroll_line() + viewport.visible_lines()));

  viewport.SetScrollLine(30);
  (void)size(6.0f);
  Expect(viewport.scroll_line() == 30 && !caret_in_view(), "a view scrolled away from its caret stays there");

  viewport.MoveCursorTo(5, 0);
  (void)size(6.0f);
  Expect(caret_in_view(), "a move back shows the caret");
  viewport.MoveCursorTo(6, 0);
  (void)size(6.0f);
  const std::size_t scroll = viewport.scroll_line();
  Expect(caret_in_view() && viewport.cursor_visual_row() > scroll, "and a move down leaves it under the top row");
  (void)size(1.0f);
  Expect(viewport.scroll_line() == scroll && !caret_in_view(), "a pane made shorter afterwards does not move the view");
}

}

void RegisterTextRendererTests(std::vector<TestCase>& tests) {
  AddTest(tests, "TextRenderer/ACaretMoveThatGrowsTheStickyBandKeepsTheCaretInView",
          TestACaretMoveThatGrowsTheStickyBandKeepsTheCaretInView);
  AddTest(tests, "TextRenderer/TheFallbackBackendDrawsItsFixedCellsWithoutAFont",
          TestTheFallbackBackendDrawsItsFixedCellsWithoutAFont);
  AddTest(tests, "TextRenderer/TheTestBinaryMeasuresTextInTheFontTheAppShips",
          TestTheTestBinaryMeasuresTextInTheFontTheAppShips);
  AddTest(tests, "TextRenderer/APolylineKeepsItsPixelsUnderAClip",
          TestAPolylineKeepsItsPixelsUnderAClip);
  AddTest(tests, "TextRenderer clip-stable line keeps its pixels under a clip",
          TestClipStableLineKeepsItsPixelsUnderAClip);
  AddTest(tests, "TextRenderer/SdlTtfALeadingCombiningMarkTakesNoCell",
          TestSdlTtfALeadingCombiningMarkTakesNoCell);
  AddTest(tests, "TextRenderer/SdlTtfACombiningMarkIsLookedForInTheSystemFonts",
          TestSdlTtfACombiningMarkIsLookedForInTheSystemFonts);
  AddTest(tests, "TextRenderer/AGlyphNoFallbackHasIsFoundWithFontconfig", TestAGlyphNoFallbackHasIsFoundWithFontconfig);
  AddTest(tests, "TextRenderer/AFallbackQueryIsAskedOncePerCodepoint", TestAFallbackQueryIsAskedOncePerCodepoint);
  AddTest(tests, "TextRenderer/FontSizeSetBeforeInitializeIsKept", TestSdlTtfFontSizeSetBeforeInitializeIsKept);
  AddTest(tests, "TextRenderer/NonAsciiMeasuresAndDrawsOnTheCellGrid",
          TestSdlTtfNonAsciiMeasuresAndDrawsOnTheCellGrid);
  AddTest(tests, "TextRenderer/AWideSymbolOverhangsIntoTheBlankCellAfterIt",
          TestSdlTtfAWideSymbolOverhangsIntoTheBlankCellAfterIt);
  AddTest(tests, "TextRenderer/MeasureWidthDoesNotCacheOversizedStrings",
          TestMeasureWidthDoesNotCacheOversizedStrings);
  AddTest(tests, "TextRenderer/AWordWiderThanTheLineWrapsAtACharacter", TestAWordWiderThanTheLineWrapsAtACharacter);
  AddTest(tests, "TextRenderer/TheFittingPrefixIsTheLongestPrefixThatFits",
          TestTheFittingPrefixIsTheLongestPrefixThatFits);
  AddTest(tests, "TextRenderer/AWordMuchWiderThanTheLineCostsItsLinesNotItsLengthSquared",
          TestAWordMuchWiderThanTheLineCostsItsLinesNotItsLengthSquared);
  AddTest(tests, "TextRenderer/TextStartingWithASpaceBeforeALongWordWrapsWithoutAnEmptyLine",
          TestTextStartingWithASpaceBeforeALongWordWrapsWithoutAnEmptyLine);
  AddTest(tests, "TextRenderer/AFactThatFitsALineIsNotBrokenAcrossTwo", TestAFactThatFitsALineIsNotBrokenAcrossTwo);
  AddTest(tests, "TextRenderer/TruncateToWidthEphemeralViewIsInvalidatedByNextCall",
          TestTruncateToWidthEphemeralViewIsInvalidatedByNextCall);
  AddTest(tests, "TextLayout identifier range at cursor", TestTextLayoutIdentifierRangeAt);
  AddTest(tests,
          "TextRenderer decorated grid paints row fills and underlines separately",
          TestDecoratedTextGridRendererPaintsRowFillAndUnderline);
  AddTest(tests,
          "TextRenderer editor view composes selected rows and inline highlights through decorated rows",
          TestEditorViewRendererPaintsSelectedRowsAndInlineHighlightsThroughDecoratedGrid);
  AddTest(tests,
          "TextRenderer editor view uses wrapped rows and suppresses continuation gutter numbers",
          TestEditorViewRendererUsesWrappedRowsAndSuppressesContinuationGutterNumbers);
  AddTest(tests, "TextRenderer/EditorViewRendererReadsLinesWithoutMaterializingThem",
          TestEditorViewRendererReadsLinesWithoutMaterializingThem);
  AddTest(tests,
          "TextRenderer editor view search highlights track horizontal scroll",
          TestEditorViewRendererSearchHighlightsTrackHorizontalScroll);
#ifndef NDEBUG
  AddTest(tests,
          "TextRenderer editor view reuses wrap cache across frames",
          TestEditorViewRendererReusesWrapCacheAcrossFrames);
#endif
  AddTest(tests,
          "TextRenderer editor view advances past wrapped empty lines",
          TestEditorViewRendererAdvancesPastWrappedEmptyLines);
  AddTest(tests, "TextRenderer editor view fills every caret's selection",
          TestEditorViewRendererFillsEveryCaretsSelection);
  AddTest(tests, "TextRenderer editor view paints a secondary caret on an empty line",
          TestEditorViewRendererPaintsASecondaryCaretOnAnEmptyLine);
  AddTest(tests, "TextRenderer editor view paints a secondary caret at the end of a line scrolled out of view",
          TestEditorViewRendererPaintsASecondaryCaretAtTheEndOfALineScrolledOutOfView);
  AddTest(tests, "TextRenderer editor view shows an end-of-line text on the last row of a wrapped line",
          TestEditorViewRendererShowsAnEndOfLineTextOnTheLastRowOfAWrappedLine);
  AddTest(tests, "TextRenderer editor view paints a secondary caret at the right edge and none beyond it",
          TestEditorViewRendererPaintsASecondaryCaretAtTheRightEdgeAndNoneBeyondIt);
  AddTest(tests, "TextRenderer editor view paints a previous-row secondary caret on one wrapped row",
          TestEditorViewRendererPaintsAPreviousRowSecondaryCaretOnOneWrappedRow);
  AddTest(tests,
          "TextRenderer editor view clips wrapped selections per row",
          TestEditorViewRendererClipsWrappedSelectionsPerRow);
  AddTest(tests,
          "TextRenderer editor view paints diagnostic underlines",
          TestEditorViewRendererPaintsDiagnosticUnderlines);
  AddTest(tests,
          "TextRenderer editor view whitespace markers match across view-model and fallback paths",
          TestEditorViewRendererWhitespaceMarkersMatchAcrossViewModelAndFallbackPaths);
  AddTest(tests,
          "TextRenderer editor view whitespace markers match under soft wrap",
          TestEditorViewRendererWhitespaceMarkersMatchUnderSoftWrap);
  AddTest(tests,
          "TextRenderer editor view whitespace walk resumes at the row",
          TestEditorViewRendererWhitespaceWalkResumesAtTheRow);
  AddTest(tests,
          "TextRenderer diagnostic line severity prefers the most severe match",
          TestHighestDiagnosticSeverityForLinePrefersTheMostSevereMatch);
  AddTest(tests,
          "TextRenderer diagnostic ranges are half-open at the end line",
          TestDiagnosticRangesAreHalfOpenAtLineEnd);
  AddTest(tests, "TextRenderer editor view a sticky band that cannot settle takes its smaller size",
          TestAStickyBandThatCannotSettleTakesItsSmallerSize);
  AddTest(tests,
          "TextRenderer editor view paints diagnostic gutter markers",
          TestEditorViewRendererPaintsDiagnosticGutterMarkers);
  AddTest(tests,
          "TextRenderer editor view fold gutter column clears wide line numbers",
          TestEditorViewRendererFoldGutterColumnClearsWideLineNumbers);
  AddTest(tests,
          "TextRenderer editor view draws no line numbers when they are off",
          TestEditorViewRendererDrawsNoLineNumbersWhenTheyAreOff);
  AddTest(tests,
          "TextRenderer editor view paints fold gutter markers",
          TestEditorViewRendererPaintsFoldGutterMarkers);
  AddTest(tests,
          "TextRenderer editor view fold gutter markers track collapsed state",
          TestEditorViewRendererFoldGutterMarkerTracksCollapsedState);
  AddTest(tests,
          "TextRenderer editor view bracket-match cache reuses pair across unchanged frames",
          TestEditorViewRendererBracketMatchCacheReusesAcrossFramesWithoutChange);
  AddTest(tests,
          "TextRenderer editor view bracket-match cache invalidates on caret move",
          TestEditorViewRendererBracketMatchCacheInvalidatesOnCaretMove);
  AddTest(tests,
          "TextRenderer editor view bracket-match cache clears when highlight toggle is off",
          TestEditorViewRendererBracketMatchCacheClearsWhenToggleOff);
  AddTest(tests,
          "TextRenderer editor view indent-guides cache reuses runs across unchanged frames",
          TestEditorViewRendererIndentGuidesCacheReusesAcrossUnchangedFrames);
  AddTest(tests,
          "TextRenderer editor view indent-guides cache invalidates on caret move",
          TestEditorViewRendererIndentGuidesCacheInvalidatesOnCaretMove);
  AddTest(tests, "TextRenderer/EditorViewRendererIndentGuidesFollowTheRowsAWrapMoves",
          TestEditorViewRendererIndentGuidesFollowTheRowsAWrapMoves);
  AddTest(tests,
          "TextRenderer editor view indent-guides clear cached runs when toggle is off",
          TestEditorViewRendererIndentGuidesClearOnToggleOff);
  AddTest(tests,
          "TextRenderer editor presentation layers clear caches when toggles turn off",
          TestEditorEssentialsDisablingLayersClearsRendererCaches);
  AddTest(tests,
          "TextRenderer render view model occurrence scan stays viewport-bounded",
          TestRenderViewModelBuilderOccurrencesScansVisibleLinesOnly);
  AddTest(tests,
          "TextRenderer render view model occurrence scan lists every visible match on a line",
          TestRenderViewModelBuilderOccurrencesMatchWordInstancesInView);
  AddTest(tests,
          "TextRenderer render view model occurrences of a repeating selection do not overlap",
          TestRenderViewModelBuilderOccurrencesOfARepeatingSelectionDoNotOverlap);
  AddTest(tests,
          "TextRenderer render view model occurrence scan cache hits stable frames then invalidates",
          TestRenderViewModelBuilderOccurrenceSeedAndScanCachesHitOnStableFrames);
  AddTest(tests,
          "TextRenderer sticky-scroll max-depth setting parses into 1..8 range",
          TestParseStickyScrollMaxDepthSettingClamp);
  AddTest(tests,
          "TextRenderer sticky-scroll unresolved openers nest with innermost capped by depth",
          TestComputeStickyScrollLinesRespectsNestingAndDepth);
  AddTest(tests,
          "TextRenderer render view model sticky-scroll cache hits until scroll moves",
          TestRenderViewModelBuilderStickyScrollCacheHitsUntilScrollOrFoldRevision);
  AddTest(tests, "TextRenderer caches repeated width lookups", TestMeasureWidthCachesRepeatedStrings);
  AddTest(tests,
          "TextRenderer invalidates width cache on scale changes",
          TestMeasureWidthCacheClearsWhenPresentationScaleChanges);
  AddTest(tests, "TextRenderer backend pool shares a backend while fonts match",
          TestTextBackendPoolSharesABackendWhileFontsMatch);
  AddTest(tests, "TextRenderer/FacesAreMadeOnFirstUseAndFollowTheFont",
          TestTextRendererFacesAreMadeOnFirstUseAndFollowTheFont);
  AddTest(tests, "TextRenderer backend pool keeps each renderer's composites apart",
          TestTextBackendPoolKeepsEachRenderersCompositesApart);
  AddTest(tests, "TextRenderer backend pool resolves early font requests on bind",
          TestTextBackendPoolResolvesEarlyRequestsOnBind);
  AddTest(tests, "TextRenderer backend pool rescale invalidates every sharer's width cache",
          TestTextBackendPoolRescaleInvalidatesEverySharersWidthCache);
  AddTest(tests, "TextRenderer/DroppingTexturesReachesTheBackendAndEveryCache",
          TestDroppingTexturesReachesTheBackendAndEveryCache);
  AddTest(tests,
          "TextRenderer cache stats track width queries and hits",
          TestMeasureWidthCacheStatsTrackQueriesAndHits);
  AddTest(tests,
          "TextRenderer cheap measurements never evict shaped width-cache entries",
          TestCheapMeasurementsDoNotEvictShapedEntries);
  AddTest(tests,
          "TextRenderer truncation uses bounded width probes",
          TestTruncateToWidthUsesUtf8BoundariesAndFewMeasurements);
  AddTest(tests,
          "TextRenderer device-aligned origin snaps text to the physical pixel grid",
          TestDeviceAlignedOriginSnapsToPhysicalPixelGrid);
#if MICROIDE_HAS_SDL3_TTF
  AddTest(tests,
          "TextRenderer SDL_ttf ASCII UI labels avoid extra glyph gaps",
          TestSdlTtfAsciiUiLabelsDoNotIntroduceExtraGlyphGaps);
  AddTest(tests, "TextRenderer/TheUiFontFitsAChromeRowAtEveryScale", TestTheUiFontFitsAChromeRowAtEveryScale);
  AddTest(tests, "TextRenderer/SdlTtfARegularFileSharingTheOpenStyledFaceKeepsIt",
          TestSdlTtfARegularFileSharingTheOpenStyledFaceKeepsIt);
  AddTest(tests, "TextRenderer/SdlTtfALineOverThePieceLimitIsDrawnToItsEndInWholeCodePoints",
          TestSdlTtfALineOverThePieceLimitIsDrawnToItsEndInWholeCodePoints);
  AddTest(tests, "TextRenderer/SdlTtfClustersPastTheAtlasAreDrawnAndNoFrameRasterizesThemOneByOne",
          TestSdlTtfClustersPastTheAtlasAreDrawnAndNoFrameRasterizesThemOneByOne);
  AddTest(tests,
          "TextRenderer SDL_ttf ASCII glyphs stay within line bands",
          TestSdlTtfAsciiGlyphsStayWithinLineBands);
  AddTest(tests,
          "TextRenderer SDL_ttf repeated glyphs measure by char width",
          TestSdlTtfAsciiRepeatedGlyphsMeasureByCharWidth);
  AddTest(tests, "TextRenderer/ALineOfFactsDropsWholeFactsFromItsEnd", TestALineOfFactsDropsWholeFactsFromItsEnd);
  AddTest(tests, "TextRenderer/InsertingAKeyTheFullCacheAlreadyHoldsReplacesItsEntry",
          TestInsertingAKeyTheFullCacheAlreadyHoldsReplacesItsEntry);
  AddTest(tests, "TextRenderer/APathShortenedInTheMiddleKeepsItsAccentsOnTheirLetters",
          TestAPathShortenedInTheMiddleKeepsItsAccentsOnTheirLetters);
  AddTest(tests, "TextRenderer/APathTooLongIsShortenedInTheMiddle", TestAPathTooLongIsShortenedInTheMiddle);
  AddTest(tests,
          "TextRenderer SDL_ttf texture cache LRU protects a repeatedly drawn string",
          TestSdlTtfTextureCacheLruProtectsARepeatedlyDrawnString);
  AddTest(tests,
          "TextRenderer SDL_ttf SetFontPointSize resizes glyph metrics",
          TestSdlTtfSetFontPointSizeResizesGlyphMetrics);
  AddTest(tests, "TextRenderer SDL_ttf a family inside a font collection opens its own face",
          TestSdlTtfAFamilyInsideAFontCollectionOpensItsOwnFace);
  AddTest(tests, "TextRenderer SDL_ttf a hyphen in a family name is part of it", TestSdlTtfAHyphenInAFamilyNameIsPartOfIt);
  AddTest(tests,
          "TextRenderer SDL_ttf SetFontFamily resilient to unresolved family",
          TestSdlTtfSetFontFamilyResilientToUnresolved);
  AddTest(tests, "TextRenderer SDL_ttf an unknown family is the default font whatever was open",
          TestSdlTtfAnUnknownFamilyIsTheDefaultFontWhateverWasOpen);
  AddTest(tests, "TextRenderer SDL_ttf a fragment of a family name is no family",
          TestSdlTtfAFragmentOfAFamilyNameIsNoFamily);
  AddTest(tests, "TextRenderer SDL_ttf styled faces resolve to the family's files or synthesize",
          TestSdlTtfStyledFacesResolveToTheFamilysFilesOrSynthesize);
  AddTest(tests,
          "TextRenderer SDL_ttf repeated font-family swaps stay functional",
          TestSdlTtfRepeatedFontFamilySwapsStayFunctional);
  AddTest(tests,
          "TextRenderer SDL_ttf FixedWidthFontFamilies draw Latin at one width",
          TestSdlTtfFixedWidthFontFamiliesDrawLatinAtOneWidth);
  AddTest(tests,
          "TextRenderer SDL_ttf font display name collapses weight variants",
          TestSdlTtfFontDisplayNameCollapsesWeightVariants);
  AddTest(tests,
          "TextRenderer SDL_ttf ASCII prefix glyph stays fixed when appending matches",
          TestSdlTtfAsciiPrefixGlyphStaysFixedWhenAppendingMatches);
  AddTest(tests,
          "TextRenderer SDL_ttf blended text keeps transparent corners",
          TestSdlTtfBlendedTextKeepsTransparentCorners);
  AddTest(tests,
          "AsciiGlyphAtlas tinted blit matches direct per-color rendering",
          TestAsciiGlyphAtlasMatchesPerColorRendering);
  AddTest(tests,
          "TextRenderer ephemeral runs match the cached composite path",
          TestEphemeralRunsMatchTheCachedCompositePath);
  AddTest(tests,
          "TextRenderer text blits are clip-invariant at a fractional scale",
          TestTextBlitsAreClipInvariantAtFractionalScale);
  AddTest(tests,
          "AsciiGlyphAtlas covers the printable ASCII range",
          TestAsciiGlyphAtlasCoversPrintableRange);
  AddTest(tests,
          "AsciiGlyphAtlas keeps glyph coverage when asked for an alpha-less format",
          TestAsciiGlyphAtlasKeepsCoverageUnderAlphaLessFormat);
  AddTest(tests,
          "GlyphClusterAtlas tinted blit matches a direct cluster render",
          TestGlyphClusterAtlasMatchesDirectRendering);
  AddTest(tests,
          "GlyphClusterAtlas past its capacity replaces what was not used lately",
          TestGlyphClusterAtlasPastItsCapacityReplacesWhatWasNotUsedLately);
  AddTest(tests,
          "Glyph surface format choice always carries alpha",
          TestGlyphSurfaceFormatChoiceAlwaysCarriesAlpha);
#endif
}

}
