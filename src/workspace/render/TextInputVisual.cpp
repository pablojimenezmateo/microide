#include "workspace/render/TextInputVisual.h"

#include "editor/EditorViewRenderer.h"
#include "editor/TextViewport.h"
#include "render/TextRenderer.h"
#include "workspace/render/EditorTextRow.h"

namespace microide::workspace {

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
  const std::size_t caret_row = viewport.cursor_visual_row();
  const std::size_t caret_column = viewport.cursor_visual_column();
  std::vector<float> tops;
  VisibleRowTops(state, viewport, metrics, get_setting_value, tops);
  if (caret_row >= grid.scroll_line && caret_row - grid.scroll_line < tops.size()) {
    const std::size_t shown_row = caret_row - grid.scroll_line;
    grid.first_line_y = tops[shown_row] - static_cast<float>(shown_row) * grid.line_height;
    const EditorTextRow row = PlaceEditorTextRow(editor_text, viewport, metrics,
                                                 DrawnEditorDecorations(state, viewport), caret_row, tops[shown_row]);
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
  const double columns = static_cast<double>(viewport.VisualColumnAt(at.line, at.column)) -
                         static_cast<double>(viewport.cursor_visual_column());
  caret.x += static_cast<float>(columns) * char_width;
  return caret;
}

}
