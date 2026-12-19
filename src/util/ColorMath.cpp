#include "util/ColorMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace microide::util {

float RelativeLuminance(Rgba8 color) {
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

float Contrast(Rgba8 c1, Rgba8 c2) {
  float l1 = RelativeLuminance(c1);
  float l2 = RelativeLuminance(c2);
  if (l1 < l2) {
    std::swap(l1, l2);
  }
  return (l1 + 0.05f) / (l2 + 0.05f);
}

Rgba8 BlendColors(Rgba8 base, Rgba8 tint, float amount) {
  const float clamped = std::clamp(amount, 0.0f, 1.0f);
  const auto blend = [&](std::uint8_t a, std::uint8_t b) -> std::uint8_t {
    return static_cast<std::uint8_t>(std::lround(static_cast<float>(a) * (1.0f - clamped) +
                                          static_cast<float>(b) * clamped));
  };
  return Rgba8{
      blend(base.r, tint.r),
      blend(base.g, tint.g),
      blend(base.b, tint.b),
      blend(base.a, tint.a),
  };
}

Rgba8 CompositeOver(Rgba8 foreground, Rgba8 background) {
  const float alpha = static_cast<float>(foreground.a) / 255.0f;
  const auto over = [&](std::uint8_t fg, std::uint8_t bg) -> std::uint8_t {
    return static_cast<std::uint8_t>(
        std::clamp(std::lround(static_cast<float>(fg) * alpha +
                               static_cast<float>(bg) * (1.0f - alpha)),
                   0l, 255l));
  };
  return Rgba8{
      over(foreground.r, background.r),
      over(foreground.g, background.g),
      over(foreground.b, background.b),
      0xff,
  };
}

Rgba8 EnsureContrast(Rgba8 foreground, Rgba8 background, float minimum_contrast) {
  if (Contrast(foreground, background) >= minimum_contrast) {
    return foreground;
  }

  const Rgba8 target =
      RelativeLuminance(background) >= 0.179f
          ? Rgba8{0x00, 0x00, 0x00, foreground.a}
          : Rgba8{0xff, 0xff, 0xff, foreground.a};
  Rgba8 best = foreground;
  float best_contrast = Contrast(foreground, background);
  for (int step = 1; step <= 24; ++step) {
    const float t = static_cast<float>(step) / 24.0f;
    Rgba8 candidate = BlendColors(foreground, target, t);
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

Rgba8 ToneWash(Rgba8 surface, Rgba8 tone) {
  return BlendColors(surface, tone, 0.14f);
}

Rgba8 TerminalDim(Rgba8 foreground, Rgba8 background) {
  return BlendColors(foreground, background, 0.40f);
}

Rgba8 PrimaryActionHoverFill(Rgba8 accent, Rgba8 text) {
  return BlendColors(accent, text, 0.18f);
}

}
