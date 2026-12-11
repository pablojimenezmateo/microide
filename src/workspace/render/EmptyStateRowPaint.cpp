#include "workspace/render/EmptyStateRowPaint.h"

#include "render/PaintElement.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include <algorithm>
#include <cmath>

namespace microide::workspace {

using namespace detail;

void PaintEmptyStateRow(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text_renderer,
                        const EmptyStateRowLayout& layout, const EmptyStateRow& row, bool action_hovered,
                        SDL_Color background) {
  if (layout.row.w <= 0.0f || layout.row.h <= 0.0f) {
    return;
  }
  const render::PaintElement element(renderer, layout.row, "empty-state-row");
  const std::string_view fitted = text_renderer.TruncateToWidthEphemeralView(row.sentence, layout.sentence.w);
  const float y = layout.sentence.y + std::floor(std::max(0.0f, layout.sentence.h - text_renderer.LineHeight()) * 0.5f);
  text_renderer.DrawStringOn(renderer, layout.sentence.x, y, theme.text_secondary, background, fitted);
  if (layout.action.has_value() && row.action.has_value()) {
    DrawTextAction(text_renderer, renderer, theme, *layout.action, row.action->label,
                   TextActionState{.enabled = true, .hovered = action_hovered});
  }
}

}
