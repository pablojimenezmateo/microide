#include "workspace/render/EditorBannerPaint.h"

#include <algorithm>
#include <cstddef>

#include "render/PaintElement.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/render/TonePaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

namespace microide::workspace {

using namespace detail;

void PaintEditorBanner(SDL_Renderer* renderer, const PreparedFrameState::EditorAreaChromePaint::Banner& banner,
                       const render::Theme& theme, const render::TextRenderer& text_renderer) {
  if (!banner.shown) {
    return;
  }
  const SDL_FRect& strip = banner.strip;
  const render::PaintElement element(renderer, strip, "editor-banner");
  const ToneColors tone = ToneOn(theme, banner.tone, theme.chrome_background, theme.text_secondary);
  FillRect(renderer, strip, tone.background);
  render::FillHairline(renderer,
                 MakeRect(strip.x, strip.y + strip.h - kWorkspaceDividerThickness, strip.w, kWorkspaceDividerThickness),
                 theme.border);

  const EditorBannerButtonLayout& buttons = banner.buttons;
  const float message_width = std::max(0.0f, buttons.controls_left() - strip.x - 2.0f * ui::kGapL);
  const SDL_FRect message_rect = MakeRect(strip.x + ui::kGapL, strip.y, message_width, strip.h);
  DrawVCenteredTextOn(text_renderer, renderer, message_rect, 0.0f, theme.text_primary, tone.background,
                      text_renderer.TruncateToWidthEphemeralView(banner.message, message_rect.w));

  for (std::size_t i = 0; i < buttons.buttons.size(); ++i) {
    DrawTextAction(text_renderer, renderer, theme, buttons.rects[i], buttons.buttons[i].label,
                   TextActionState{.hovered = banner.hovered[i]});
  }
  DrawStripTabCloseGlyph(renderer, strip, buttons.dismiss, banner.dismiss_hovered, theme.text_secondary,
                         theme.text_primary);
}

}
