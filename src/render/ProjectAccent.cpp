#include "render/ProjectAccent.h"

#include "render/ColorMath.h"

namespace microide::render {
namespace {

SDL_Color OpaqueBlend(SDL_Color base, SDL_Color tint, float amount) {
  SDL_Color blended = BlendColors(base, tint, amount);
  blended.a = 0xff;
  return blended;
}

SDL_Color WithAlpha(SDL_Color color, Uint8 alpha) {
  color.a = alpha;
  return color;
}

}

void ApplyProjectAccent(Theme& theme, SDL_Color accent) {
  theme.accent = OpaqueBlend(theme.accent, accent, 0.45f);
  theme.chrome_active = OpaqueBlend(theme.chrome_background, accent, 0.14f);
  theme.row_highlight = OpaqueBlend(theme.editor_background, accent, 0.10f);
  theme.selection_fill = WithAlpha(OpaqueBlend(theme.editor_background, accent, 0.30f), 0xa8);
  theme.selection_strong = CompositeOver(theme.selection_fill, theme.surface_background);
  theme.search_match = WithAlpha(OpaqueBlend(theme.editor_background, accent, 0.30f), 0x8f);
  theme.search_match_active = WithAlpha(OpaqueBlend(theme.editor_background, accent, 0.42f), 0xa0);
  theme.terminal_selection = theme.selection_fill;
}

}
