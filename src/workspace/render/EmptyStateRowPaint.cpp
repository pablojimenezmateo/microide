#include "workspace/render/EmptyStateRowPaint.h"

#include "render/PaintElement.h"
#include "workspace/render/DerivedDamage.h"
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

void PrepareEmptyState(PreparedEmptyState& out, const SDL_FRect& area, std::string_view sentence,
                       std::optional<EmptyStateOffer> offer, const render::TextRenderer& text_renderer,
                       const std::function<bool(const SDL_FRect&)>& pointer_over) {
  out.shown = !sentence.empty() && area.w > 0.0f && area.h > 0.0f && area.h >= text_renderer.LineHeight();
  if (!out.shown) {
    out.sentence.clear();
    out.action.reset();
    out.action_hovered = false;
    out.layout = {};
    return;
  }
  out.sentence.assign(sentence);
  out.sentence_width = text_renderer.MeasureWidth(sentence);
  out.line_height = text_renderer.LineHeight();
  out.action.reset();
  if (offer.has_value()) {
    out.action = EmptyStateAction{
        .action = offer->action, .label = offer->label, .label_width = text_renderer.MeasureWidth(offer->label)};
  }
  out.layout = LayOutEmptyStateRow(area, out.Row());
  out.action_hovered = out.layout.action.has_value() && pointer_over && pointer_over(*out.layout.action);
}

std::uint64_t EmptyStateFingerprint(const PreparedEmptyState& prepared, std::uint64_t style) {
  PaintFingerprint key;
  key.Add(style).Add(prepared.shown).Add(prepared.layout.row).Add(prepared.layout.sentence).Add(prepared.sentence);
  if (prepared.action.has_value() && prepared.layout.action.has_value()) {
    key.Add(*prepared.layout.action).Add(prepared.action->label).Add(prepared.action_hovered);
  }
  return key.value();
}

void PaintPreparedEmptyState(SDL_Renderer* renderer, const render::Theme& theme,
                             const render::TextRenderer& text_renderer, const PreparedEmptyState& prepared,
                             SDL_Color background) {
  if (!prepared.shown) {
    return;
  }
  PaintEmptyStateRow(renderer, theme, text_renderer, prepared.layout, prepared.Row(), prepared.action_hovered,
                     background);
}

}
