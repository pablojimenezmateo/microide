#include "workspace/render/EditorTextRow.h"

#include <algorithm>
#include <cmath>
#include <span>

#include "editor/EditorViewRenderer.h"
#include "editor/TextViewport.h"
#include "render/TextRenderer.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

std::optional<std::size_t> EditorTextRow::ColumnAtX(float x) const {
  if (x < text_x) {
    return std::nullopt;
  }
  const auto display_column = static_cast<std::size_t>(std::floor((x - text_x) / char_width));
  const std::size_t column = editor::InlayRowDisplacement(hints).VisualColumnForDisplayColumn(display_column);
  return column < visible_columns ? std::optional<std::size_t>(first_column + column) : std::nullopt;
}

SDL_FRect EditorTextRow::RectOfColumns(std::size_t start, std::size_t end) const {
  const editor::InlayRowDisplacement displacement(hints);
  const auto x_of = [&](std::size_t column) {
    const std::size_t shown = column > first_column ? column - first_column : 0;
    return text_x + static_cast<float>(shown + displacement.CellsInsertedBefore(shown)) * char_width;
  };
  const float left = x_of(start);
  const float right = x_of(std::max(end, start + 1) - 1) + char_width;
  return MakeRect(left, top, std::max(char_width, right - left), line_height);
}

EditorTextRow PlaceEditorTextRow(const render::TextRenderer& text_renderer, const editor::TextViewport& viewport,
                                 const editor::EditorViewMetrics& metrics,
                                 const editor::FileDecorations* decorations, std::size_t visual_row, float top) {
  const auto placed = viewport.WrappedVisualRowLayout(visual_row);
  EditorTextRow row{
      .line = placed.line_index,
      .top = top,
      .line_height = metrics.line_height,
      .text_x = metrics.text_x,
      .char_width = std::max(1.0f, text_renderer.CharWidth()),
      .first_column = viewport.horizontal_scroll(),
      .visible_columns = metrics.visible_columns,
      .hints = {},
  };
  if (viewport.soft_wrap()) {
    row.text_x += static_cast<float>(placed.indent) * row.char_width;
    row.first_column = placed.visual_start;
    row.visible_columns = placed.visual_end - placed.visual_start;
  } else if (decorations != nullptr) {
    editor::BuildInlayRowSpans(decorations->InlineTextsForLine(static_cast<std::uint32_t>(row.line)),
                               &viewport.VisibleLineLayoutRef(row.line), nullptr, row.first_column, placed.visual_end,
                               text_renderer, row.char_width, row.hints, nullptr);
  }
  return row;
}

std::optional<EditorTextRow> EditorTextRowAtY(const render::TextRenderer& text_renderer,
                                              const editor::TextViewport& viewport,
                                              const editor::EditorViewMetrics& metrics,
                                              const ProjectWorkspaceState& state,
                                              const SettingValueGetter& get_setting_value, float y) {
  std::vector<float> tops;
  VisibleRowTops(state, viewport, metrics, get_setting_value, tops);
  const auto below = std::ranges::upper_bound(tops, y);
  if (below == tops.begin()) {
    return std::nullopt;
  }
  const auto row = std::prev(below);
  const std::size_t visual_row = viewport.scroll_line() + static_cast<std::size_t>(row - tops.begin());
  if (y >= *row + metrics.line_height || visual_row >= viewport.visual_line_count()) {
    return std::nullopt;
  }
  return PlaceEditorTextRow(text_renderer, viewport, metrics, DrawnEditorDecorations(state, viewport), visual_row,
                            *row);
}

std::optional<HoverRow> CompareHoverRowAt(const render::TextRenderer& text_renderer,
                                                           const workspace::CompareSurfaceLayout& surface,
                                                           const CompareTabState& compare_tab, float x, float y) {
  const TextGridInteractionLayout grid = ComputeTextGridInteractionLayout(
      MakeRect(surface.right_x, surface.rows_y, surface.gutter_width + surface.right_width,
               static_cast<float>(surface.visible_rows) * surface.line_height),
      surface.right_x + surface.gutter_width, surface.rows_y, surface.line_height,
      text_renderer.CharWidth(), static_cast<std::size_t>(std::max(0, compare_tab.scroll_row)),
      CompareTabVisualRowCount(compare_tab), compare_tab.horizontal_scroll,
      static_cast<std::size_t>(surface.visible_rows), surface.right_visible_columns);
  if (!Contains(grid.rect, x, y)) {
    return std::nullopt;
  }
  const std::optional<std::size_t> visual_row = VisibleTextGridLineAtY(grid, y);
  if (!visual_row.has_value()) {
    return std::nullopt;
  }
  const DiffWrapRow wrap_row = compare_tab.wrap_layout.RowAt(*visual_row);
  if (!wrap_row.right_present) {
    return std::nullopt;
  }
  const compare::ComparePresentationRow* presentation_row =
      CompareTabPresentationRowAt(compare_tab, wrap_row.unit);
  const std::size_t model_row =
      presentation_row != nullptr &&
              presentation_row->kind == compare::ComparePresentationRowKind::Model
          ? presentation_row->model_row_index
          : (compare_tab.presentation.rows.empty() ? wrap_row.unit
                                                   : compare_tab.model.rows.size());
  if (model_row >= compare_tab.model.rows.size()) {
    return std::nullopt;
  }
  const compare::CompareRow& row = compare_tab.model.rows[model_row];
  if (row.right_line <= 0 ||
      static_cast<std::size_t>(row.right_line) > compare_tab.right_viewport.lines().size()) {
    return std::nullopt;
  }
  HoverRow hover{
      .viewport = &compare_tab.right_viewport,
      .text = row.right_text,
      .row = EditorTextRow{.line = static_cast<std::size_t>(row.right_line - 1),
                           .top = TextGridLineY(grid, *visual_row),
                           .line_height = surface.line_height,
                           .text_x = grid.text_x,
                           .char_width = std::max(1.0f, grid.char_width),
                           .first_column = grid.horizontal_scroll,
                           .visible_columns = surface.right_visible_columns,
                           .hints = {}},
      .surface = TabEntry::Kind::Compare,
  };
  if (compare_tab.wrap_layout.active()) {
    hover.row.text_x += static_cast<float>(wrap_row.right_indent) * hover.row.char_width;
    hover.row.first_column = wrap_row.right_start;
    hover.row.visible_columns =
        wrap_row.right_end > wrap_row.right_start ? wrap_row.right_end - wrap_row.right_start : 0;
  }
  return hover;
}

}
