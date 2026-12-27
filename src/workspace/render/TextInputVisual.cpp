#include "workspace/render/TextInputVisual.h"

#include "editor/EditorViewRenderer.h"
#include "editor/InlayHintColumns.h"
#include "editor/TextViewport.h"
#include "render/TextRenderer.h"
#include "workspace/coordinators/EditorPointerHit.h"
#include "workspace/render/EditorTextRow.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

void PlaceGridOnRow(TextGridInteractionLayout& grid, const editor::TextViewport& viewport, std::size_t visual_row) {
  if (!viewport.soft_wrap()) {
    return;
  }
  const auto row = viewport.WrappedVisualRowLayout(visual_row);
  grid.text_x += static_cast<float>(row.indent) * grid.char_width;
  grid.horizontal_scroll = row.visual_start;
}

namespace {

TextInputVisual CellVisualInPane(const render::TextRenderer& editor_text, const ProjectWorkspaceState& state,
                                 const SettingValueGetter& get_setting_value, const editor::TextViewport& viewport,
                                 const SDL_FRect& pane, bool line_numbers, std::size_t caret_row,
                                 std::size_t caret_column, SDL_Color foreground, SDL_Color background) {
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
  PlaceGridOnRow(grid, viewport, caret_row);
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

}

TextInputVisual EditorCaretVisual(const render::TextRenderer& editor_text, const ProjectWorkspaceState& state,
                                  const SettingValueGetter& get_setting_value,
                                  const editor::TextViewport& viewport, const SDL_FRect& pane, bool line_numbers,
                                  SDL_Color foreground, SDL_Color background) {
  return CellVisualInPane(editor_text, state, get_setting_value, viewport, pane, line_numbers,
                          viewport.cursor_visual_row(), viewport.cursor_visual_column(), foreground, background);
}

std::optional<SDL_FRect> EditorDropMark(const render::TextRenderer& editor_text, const ProjectWorkspaceState& state,
                                        const SettingValueGetter& get_setting_value,
                                        const editor::TextViewport& viewport, const SDL_FRect& pane, bool line_numbers,
                                        const editor::TextPosition& at) {
  const std::size_t row = viewport.CursorVisualRowForCaret(at);
  const std::size_t column = viewport.VisualColumnAt(at.line, at.column);
  if (row < viewport.scroll_line() || row >= viewport.scroll_line() + viewport.visible_lines() ||
      (!viewport.soft_wrap() && column < viewport.horizontal_scroll())) {
    return std::nullopt;
  }
  const TextInputVisual cell =
      CellVisualInPane(editor_text, state, get_setting_value, viewport, pane, line_numbers, row, column, {}, {});
  if (cell.area.x >= pane.x + pane.w) {
    return std::nullopt;
  }
  return MakeRect(cell.area.x, cell.text_y, 2.0f, cell.area.h);
}

SDL_FRect CaretRectAt(SDL_FRect caret, const ProjectWorkspaceState& state, const editor::TextViewport& viewport,
                      const editor::TextPosition& at, const render::TextRenderer& editor_text) {
  if (at.line != viewport.cursor_line()) {
    return caret;
  }
  const std::size_t caret_row = viewport.cursor_visual_row();
  const std::size_t row = viewport.CursorVisualRowForCaret(at);
  const float char_width = editor_text.CharWidth();
  const editor::FileDecorations* decorations =
      state.focused_group().has_active_tab() && state.focused_group().active_tab().kind == TabEntry::Kind::Editor
          ? DrawnEditorDecorations(state, viewport)
          : nullptr;
  std::vector<editor::InlayCellSpan> hints;
  const auto column_shown = [&](std::size_t visual_row, std::size_t visual_column) {
    const auto placed = viewport.WrappedVisualRowLayout(visual_row);
    const std::size_t row_start = viewport.soft_wrap() ? placed.visual_start : viewport.horizontal_scroll();
    std::size_t hint_cells = 0;
    if (decorations != nullptr && visual_column >= row_start) {
      editor::BuildShownRowInlaySpans(viewport, visual_row,
                                      decorations->InlineTextsForLine(static_cast<std::uint32_t>(at.line)),
                                      editor_text, char_width, hints);
      hint_cells = editor::InlayRowDisplacement(hints).CellsInsertedBefore(visual_column - row_start);
    }
    return static_cast<double>(visual_column + placed.indent + hint_cells) - static_cast<double>(placed.visual_start);
  };
  caret.x += static_cast<float>(column_shown(row, viewport.VisualColumnAt(at.line, at.column)) -
                                column_shown(caret_row, viewport.cursor_visual_column())) *
             char_width;
  caret.y += static_cast<float>(static_cast<double>(row) - static_cast<double>(caret_row)) * caret.h;
  return caret;
}

}
