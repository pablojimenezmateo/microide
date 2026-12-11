#include "workspace/render/TextInputVisual.h"

#include "editor/EditorViewRenderer.h"
#include "editor/TextViewport.h"
#include "render/TextRenderer.h"

namespace microide::workspace {

TextInputVisual EditorCaretVisual(const render::TextRenderer& editor_text, const editor::TextViewport& viewport,
                                  const SDL_FRect& pane, bool line_numbers, SDL_Color foreground,
                                  SDL_Color background) {
  const editor::EditorViewMetrics metrics = editor::EditorViewRenderer::ComputeMetrics(
      editor_text, viewport, pane, viewport.sticky_band_rows(), line_numbers);
  const TextGridInteractionLayout grid{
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
  return CaretTextInputVisual(grid, viewport.cursor_visual_column(), viewport.cursor_visual_row(), foreground,
                              background);
}

}
