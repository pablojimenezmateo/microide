#pragma once

#include "util/Rgba8.h"

namespace microide::util {

float RelativeLuminance(Rgba8 color);

float Contrast(Rgba8 c1, Rgba8 c2);

Rgba8 BlendColors(Rgba8 base, Rgba8 tint, float amount);

Rgba8 CompositeOver(Rgba8 foreground, Rgba8 background);

Rgba8 EnsureContrast(Rgba8 foreground, Rgba8 background, float minimum_contrast);

Rgba8 ToneWash(Rgba8 surface, Rgba8 tone);

Rgba8 TerminalDim(Rgba8 foreground, Rgba8 background);

Rgba8 PrimaryActionHoverFill(Rgba8 accent, Rgba8 text);

}
