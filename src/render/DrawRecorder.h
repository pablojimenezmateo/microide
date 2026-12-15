#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace microide::render {

struct RecordedDraw {
  std::uint64_t hash = 0;
  SDL_FRect extent{};
  std::string what;
};

class DrawRecorder {
 public:
  enum class Op : std::uint64_t { Fill = 1, Outline, Line, Polyline, Geometry, Texture, Text, TextOn };

  explicit DrawRecorder(std::vector<RecordedDraw>& draws, bool describe = false);
  ~DrawRecorder();
  DrawRecorder(const DrawRecorder&) = delete;
  DrawRecorder& operator=(const DrawRecorder&) = delete;

  void SetColor(SDL_Color color) { color_ = color; }
  void Rect(SDL_Renderer* renderer, Op op, const SDL_FRect& rect, SDL_Color color);
  void RectInDrawColor(SDL_Renderer* renderer, Op op, const SDL_FRect& rect) { Rect(renderer, op, rect, color_); }
  void Shape(SDL_Renderer* renderer, Op op, const SDL_FRect& bounds, std::uint64_t content);
  struct TextDraw {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    SDL_Color color{};
    SDL_Color background{};
    std::string_view text;
    std::optional<SDL_FRect> extent;
  };
  void Text(SDL_Renderer* renderer, Op op, const TextDraw& draw);

 private:
  void Keep(SDL_Renderer* renderer, const SDL_FRect& extent, std::uint64_t hash, std::string_view what,
            SDL_Color color);

  std::vector<RecordedDraw>& draws_;
  SDL_Color color_{};
  bool describe_ = false;
  DrawRecorder* previous_ = nullptr;
};

std::uint64_t DrawContentHash(const void* bytes, std::size_t size);

namespace detail {
extern DrawRecorder* active_draw_recorder;
}

inline DrawRecorder* ActiveDrawRecorder() { return detail::active_draw_recorder; }

}
