#include "workspace/EmptyStateRow.h"

#include "workspace/UiMetrics.h"

#include <algorithm>

namespace microide::workspace {

EmptyStateRowLayout LayOutEmptyStateRow(const SDL_FRect& area, const EmptyStateRow& row) {
  EmptyStateRowLayout layout;
  if (area.h < row.line_height) {
    return layout;
  }
  const float width = std::max(0.0f, area.w);
  const float row_height = std::max(ui::kControlHeight, row.line_height);
  layout.row = SDL_FRect{area.x, area.y, width, std::min(std::max(0.0f, area.h), row_height)};
  const float action_width = row.action.has_value() ? row.action->label_width + 2.0f * ui::kGapL : 0.0f;
  const bool action_fits = row.action.has_value() && action_width + ui::kGapS <= width;
  const float sentence_room = action_fits ? width - action_width - ui::kGapS : width;
  const float sentence_width = std::min(std::max(0.0f, row.sentence_width), sentence_room);
  layout.sentence = SDL_FRect{area.x, layout.row.y, sentence_width, layout.row.h};
  if (action_fits) {
    layout.action = SDL_FRect{area.x + sentence_width + ui::kGapS, layout.row.y, action_width, layout.row.h};
  }
  return layout;
}

std::optional<ActionId> EmptyStateActionAt(const EmptyStateRowLayout& layout, const EmptyStateRow& row,
                                           SDL_FPoint point) {
  if (!layout.action.has_value() || !row.action.has_value() || !SDL_PointInRectFloat(&point, &*layout.action)) {
    return std::nullopt;
  }
  return row.action->action;
}

std::optional<ActionId> EmptyStateActionAt(const PreparedEmptyState& prepared, SDL_FPoint point) {
  if (!prepared.shown) {
    return std::nullopt;
  }
  return EmptyStateActionAt(prepared.layout, prepared.Row(), point);
}

}
