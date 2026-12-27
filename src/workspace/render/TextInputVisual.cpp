#include "workspace/render/TextInputVisual.h"

#include "editor/EditorViewRenderer.h"
#include "editor/TextViewport.h"
#include "render/TextRenderer.h"
#include "workspace/render/EditorTextRow.h"

namespace microide::workspace {

void PlaceGridOnCaretRow(TextGridInteractionLayout& grid, const editor::TextViewport& viewport) {
  if (!viewport.soft_wrap()) {
    return;
  }
  const auto row = viewport.WrappedVisualRowLayout(viewport.cursor_visual_row());
  grid.text_x += static_cast<float>(row.indent) * grid.char_width;
  grid.horizontal_scroll = row.visual_start;
}

TextInputVisual EditorCaretVisual(const render::TextRenderer& editor_text, const ProjectWorkspaceState& state,
                                  const SettingValueGetter& get_setting_value,
                                  const editor::TextViewport& viewport, const SDL_FRect& pane, bool line_numbers,
                                  SDL_Color foreground, SDL_Color background) {
  const editor::EditorViewMetrics metrics = editor::EditorViewRenderer::ComputeMetrics(
      editor_text, viewport, pane, viewport.sticky_band_rows(), line_numbers);
  TextGridInteractionLayout grid{
      .rect = pane,
      .text_x = metrics.text_x,
      .first_line_y = metrics.first_line_y,
      .line_height = metrics.line_height,
      .char_width = std::max(1.0f, editor_text.CharWidth()),
      .scroll_line = viewport.scroll_line(),
      .horizontal_scroll = viewport.horizontal_scroll(),
      .visible_rows = metrics.visible_rows,
      .visible_columns = metrics.visible_columns,
  };
  PlaceGridOnCaretRow(grid, viewport);
  const std::size_t caret_row = viewport.cursor_visual_row();
  const std::size_t caret_column = viewport.cursor_visual_column();
  if (caret_row >= grid.scroll_line && caret_row - grid.scroll_line < metrics.visible_rows) {
    const std::size_t shown_row = caret_row - grid.scroll_line;
    const float top = ShownRowTop(state, viewport, metrics, get_setting_value, shown_row);
    grid.first_line_y = top - static_cast<float>(shown_row) * grid.line_height;
    const EditorTextRow row = PlaceEditorTextRow(editor_text, viewport, metrics,
                                                 DrawnEditorDecorations(state, viewport), caret_row, top);
    if (caret_column >= grid.horizontal_scroll) {
      grid.text_x += static_cast<float>(editor::InlayRowDisplacement(row.hints).CellsInsertedBefore(
                         caret_column - grid.horizontal_scroll)) *
                     grid.char_width;
    }
  }
  return CaretTextInputVisual(grid, caret_column, caret_row, foreground, background);
}

SDL_FRect CaretRectAt(SDL_FRect caret, const editor::TextViewport& viewport, const editor::TextPosition& at,
                      float char_width) {
  if (at.line != viewport.cursor_line()) {
    return caret;
  }
  const std::size_t caret_row = viewport.cursor_visual_row();
  const std::size_t row = viewport.CursorVisualRowForCaret(at);
  const auto column_shown = [&viewport](std::size_t visual_row, std::size_t visual_column) {
    const auto placed = viewport.WrappedVisualRowLayout(visual_row);
    return static_cast<double>(visual_column + placed.indent) - static_cast<double>(placed.visual_start);
  };
  caret.x += static_cast<float>(column_shown(row, viewport.VisualColumnAt(at.line, at.column)) -
                                column_shown(caret_row, viewport.cursor_visual_column())) *
             char_width;
  caret.y += static_cast<float>(static_cast<double>(row) - static_cast<double>(caret_row)) * caret.h;
  return caret;
}

}
