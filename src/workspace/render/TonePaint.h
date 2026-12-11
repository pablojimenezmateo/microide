#pragma once

#include <SDL3/SDL.h>

#include "render/ColorMath.h"
#include "render/Theme.h"
#include "workspace/StatusTone.h"

namespace microide::workspace {

struct ToneColors {
  SDL_Color foreground{};
  SDL_Color background{};
};

inline constexpr float kToneBackgroundShare = 0.14f;

inline SDL_Color ToneForeground(const render::Theme& theme, StatusTone tone, SDL_Color untoned) {
  switch (tone) {
    case StatusTone::Error:
      return theme.diagnostic_error;
    case StatusTone::Warning:
      return theme.diagnostic_warning;
    case StatusTone::Info:
      return theme.diagnostic_info;
    case StatusTone::Accent:
      return theme.accent;
    case StatusTone::Muted:
      return theme.text_muted;
    case StatusTone::Default:
      break;
  }
  return untoned;
}

inline ToneColors ToneOn(const render::Theme& theme, StatusTone tone, SDL_Color surface, SDL_Color untoned) {
  const SDL_Color foreground = ToneForeground(theme, tone, untoned);
  if (tone == StatusTone::Default || tone == StatusTone::Muted) {
    return ToneColors{.foreground = foreground, .background = surface};
  }
  return ToneColors{.foreground = foreground,
                    .background = render::BlendColors(surface, foreground, kToneBackgroundShare)};
}

}
