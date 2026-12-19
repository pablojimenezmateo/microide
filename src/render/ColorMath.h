#pragma once

#include <SDL3/SDL.h>

#include "render/SdlConvert.h"
#include "util/ColorMath.h"

namespace microide::render {

inline float RelativeLuminance(SDL_Color color) { return util::RelativeLuminance(ToRgba8(color)); }

inline float Contrast(SDL_Color c1, SDL_Color c2) { return util::Contrast(ToRgba8(c1), ToRgba8(c2)); }

inline SDL_Color BlendColors(SDL_Color base, SDL_Color tint, float amount) {
  return ToSdlColor(util::BlendColors(ToRgba8(base), ToRgba8(tint), amount));
}

inline SDL_Color CompositeOver(SDL_Color foreground, SDL_Color background) {
  return ToSdlColor(util::CompositeOver(ToRgba8(foreground), ToRgba8(background)));
}

inline SDL_Color EnsureContrast(SDL_Color foreground, SDL_Color background, float minimum_contrast) {
  return ToSdlColor(util::EnsureContrast(ToRgba8(foreground), ToRgba8(background), minimum_contrast));
}

inline SDL_Color ToneWash(SDL_Color surface, SDL_Color tone) {
  return ToSdlColor(util::ToneWash(ToRgba8(surface), ToRgba8(tone)));
}

inline SDL_Color TerminalDim(SDL_Color foreground, SDL_Color background) {
  return ToSdlColor(util::TerminalDim(ToRgba8(foreground), ToRgba8(background)));
}

inline SDL_Color PrimaryActionHoverFill(SDL_Color accent, SDL_Color text) {
  return ToSdlColor(util::PrimaryActionHoverFill(ToRgba8(accent), ToRgba8(text)));
}

}
