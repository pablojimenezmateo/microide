#include "render/ColorMath.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cmath>

namespace microide::render {

float RelativeLuminance(SDL_Color color) {
  static const std::array<float, 256> kLinear = [] {
    std::array<float, 256> table{};
    for (std::size_t value = 0; value < table.size(); ++value) {
      const float v = static_cast<float>(value) / 255.0f;
      table[value] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    }
    return table;
  }();
  return 0.2126f * kLinear[color.r] + 0.7152f * kLinear[color.g] + 0.0722f * kLinear[color.b];
}

float Contrast(SDL_Color c1, SDL_Color c2) {
  float l1 = RelativeLuminance(c1);
  float l2 = RelativeLuminance(c2);
  if (l1 < l2) {
    std::swap(l1, l2);
  }
  return (l1 + 0.05f) / (l2 + 0.05f);
}

SDL_Color BlendColors(SDL_Color base, SDL_Color tint, float amount) {
  const float clamped = std::clamp(amount, 0.0f, 1.0f);
  const auto blend = [&](Uint8 a, Uint8 b) -> Uint8 {
    return static_cast<Uint8>(std::lround(static_cast<float>(a) * (1.0f - clamped) +
                                          static_cast<float>(b) * clamped));
  };
  return SDL_Color{
      blend(base.r, tint.r),
      blend(base.g, tint.g),
      blend(base.b, tint.b),
      blend(base.a, tint.a),
  };
}

SDL_Color CompositeOver(SDL_Color foreground, SDL_Color background) {
  const float alpha = static_cast<float>(foreground.a) / 255.0f;
  const auto over = [&](Uint8 fg, Uint8 bg) -> Uint8 {
    return static_cast<Uint8>(
        std::clamp(std::lround(static_cast<float>(fg) * alpha +
                               static_cast<float>(bg) * (1.0f - alpha)),
                   0l, 255l));
  };
  return SDL_Color{
      over(foreground.r, background.r),
      over(foreground.g, background.g),
      over(foreground.b, background.b),
      0xff,
  };
}

SDL_Color EnsureContrast(SDL_Color foreground, SDL_Color background, float minimum_contrast) {
  if (Contrast(foreground, background) >= minimum_contrast) {
    return foreground;
  }

  const SDL_Color target =
      RelativeLuminance(background) >= 0.179f
          ? SDL_Color{0x00, 0x00, 0x00, foreground.a}
          : SDL_Color{0xff, 0xff, 0xff, foreground.a};
  SDL_Color best = foreground;
  float best_contrast = Contrast(foreground, background);
  for (int step = 1; step <= 24; ++step) {
    const float t = static_cast<float>(step) / 24.0f;
    SDL_Color candidate = BlendColors(foreground, target, t);
    candidate.a = foreground.a;
    const float candidate_contrast = Contrast(candidate, background);
    if (candidate_contrast > best_contrast) {
      best = candidate;
      best_contrast = candidate_contrast;
    }
    if (candidate_contrast >= minimum_contrast) {
      return candidate;
    }
  }
  return best;
}

SDL_Color ToneWash(SDL_Color surface, SDL_Color tone) {
  return BlendColors(surface, tone, 0.14f);
}

SDL_Color TerminalDim(SDL_Color foreground, SDL_Color background) {
  return BlendColors(foreground, background, 0.40f);
}

SDL_Color PrimaryActionHoverFill(SDL_Color accent, SDL_Color text) {
  return BlendColors(accent, text, 0.18f);
}

}
