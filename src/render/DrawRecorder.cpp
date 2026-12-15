#include "render/DrawRecorder.h"

#include <cstring>
#include <string>

namespace microide::render {

namespace detail {
DrawRecorder* active_draw_recorder = nullptr;
}

namespace {

constexpr std::uint64_t kSeed = 0x452821E638D01377ull;
constexpr std::uint64_t kMultiplier = 0x9E3779B97F4A7C15ull;

std::uint64_t Mix(std::uint64_t hash, std::uint64_t word) {
  hash = (hash ^ word) * kMultiplier;
  return hash ^ (hash >> 32);
}

std::uint64_t FloatPair(float first, float second) {
  std::uint32_t low = 0;
  std::uint32_t high = 0;
  std::memcpy(&low, &first, sizeof(low));
  std::memcpy(&high, &second, sizeof(high));
  return (static_cast<std::uint64_t>(high) << 32) | low;
}

std::uint64_t ColorWord(SDL_Color color) {
  return (static_cast<std::uint64_t>(color.r) << 24) | (static_cast<std::uint64_t>(color.g) << 16) |
         (static_cast<std::uint64_t>(color.b) << 8) | color.a;
}

std::uint64_t MixRect(std::uint64_t hash, const SDL_FRect& rect) {
  return Mix(Mix(hash, FloatPair(rect.x, rect.y)), FloatPair(rect.w, rect.h));
}

}

std::uint64_t DrawContentHash(const void* bytes, std::size_t size) {
  const auto* cursor = static_cast<const unsigned char*>(bytes);
  std::uint64_t hash = Mix(kSeed, size);
  while (size >= sizeof(std::uint64_t)) {
    std::uint64_t word = 0;
    std::memcpy(&word, cursor, sizeof(word));
    hash = Mix(hash, word);
    cursor += sizeof(word);
    size -= sizeof(word);
  }
  if (size > 0) {
    std::uint64_t word = 0;
    std::memcpy(&word, cursor, size);
    hash = Mix(hash, word);
  }
  return hash;
}

DrawRecorder::DrawRecorder(std::vector<RecordedDraw>& draws, bool describe)
    : draws_(draws), describe_(describe), previous_(detail::active_draw_recorder) {
  draws_.clear();
  detail::active_draw_recorder = this;
}

DrawRecorder::~DrawRecorder() { detail::active_draw_recorder = previous_; }

void DrawRecorder::Keep(SDL_Renderer* renderer, const SDL_FRect& extent, std::uint64_t hash, std::string_view what,
                        SDL_Color color) {
  SDL_FRect visible = extent;
  if (renderer != nullptr && SDL_RenderClipEnabled(renderer)) {
    SDL_Rect clip{};
    SDL_GetRenderClipRect(renderer, &clip);
    const SDL_FRect clip_rect{static_cast<float>(clip.x), static_cast<float>(clip.y), static_cast<float>(clip.w),
                              static_cast<float>(clip.h)};
    if (!SDL_GetRectIntersectionFloat(&extent, &clip_rect, &visible)) {
      return;
    }
  }
  RecordedDraw& draw = draws_.emplace_back();
  draw.hash = hash;
  draw.extent = visible;
  if (describe_) {
    draw.what = std::string(what) + " at " + std::to_string(extent.x) + "," + std::to_string(extent.y) + " " +
                std::to_string(extent.w) + "x" + std::to_string(extent.h) + " color " +
                std::to_string(ColorWord(color));
  }
}

void DrawRecorder::Rect(SDL_Renderer* renderer, Op op, const SDL_FRect& rect, SDL_Color color) {
  Keep(renderer, rect, Mix(MixRect(Mix(kSeed, static_cast<std::uint64_t>(op)), rect), ColorWord(color)),
       op == Op::Fill ? "fill" : "outline", color);
}

void DrawRecorder::Shape(SDL_Renderer* renderer, Op op, const SDL_FRect& bounds, std::uint64_t content) {
  Keep(renderer, bounds,
       Mix(Mix(MixRect(Mix(kSeed, static_cast<std::uint64_t>(op)), bounds), ColorWord(color_)), content), "shape",
       color_);
}

void DrawRecorder::Text(SDL_Renderer* renderer, Op op, const TextDraw& draw) {
  std::uint64_t hash = Mix(Mix(kSeed, static_cast<std::uint64_t>(op)), FloatPair(draw.x, draw.y));
  hash = Mix(Mix(hash, ColorWord(draw.color)), ColorWord(draw.background));
  hash = Mix(hash, DrawContentHash(draw.text.data(), draw.text.size()));
  Keep(renderer, draw.extent.value_or(SDL_FRect{draw.x, draw.y, draw.width < 1.0f ? 1.0f : draw.width, 1.0f}), hash,
       draw.text, draw.color);
}

}
