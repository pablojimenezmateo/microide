#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <SDL3/SDL.h>

#include "editor/EditorViewRenderer.h"
#include "editor/EolDecorationLayout.h"
#include "editor/InlayHintColumns.h"
#include "editor/PluginDecorationStore.h"
#include "editor/TextViewport.h"
#include "render/TextRenderer.h"
#include "workspace/render/EditorTextRow.h"

namespace microide::workspace {

template <typename Emit>
void ForEachLineCodeLens(const render::TextRenderer& text_renderer,
                         const editor::TextViewport& viewport,
                         const SDL_FRect& pane,
                         const editor::FileDecorations& decorations,
                         const EditorTextRow& row,
                         std::vector<editor::EolDecorationSegment>& segments_scratch,
                         Emit&& emit) {
  const auto line = static_cast<std::uint32_t>(row.line);
  const std::span<const editor::CodeLensDecoration> code_lenses = decorations.CodeLensesForLine(line);
  if (code_lenses.empty() || !viewport.RowShowsTheEndOfItsLine(row.line, row.first_column + row.visible_columns)) {
    return;
  }
  const std::span<const editor::InlineTextDecoration> inline_texts = decorations.InlineTextsForLine(line);
  const std::size_t line_cells =
      viewport.soft_wrap() ? viewport.LogicalLineVisualWidth(row.line)
                           : viewport.VisibleLineLayoutRef(row.line).visual_columns +
                                 editor::InlayRowDisplacement(row.hints).TotalInsertedCells();
  segments_scratch.clear();
  editor::BuildEolDecorationSegments(text_renderer, inline_texts, code_lenses,
                                     editor::EolDecorationRow{.text_x = row.text_x,
                                                              .line_cells = line_cells,
                                                              .first_visible_cell = row.first_column,
                                                              .y = row.top,
                                                              .line_height = row.line_height,
                                                              .right_limit = pane.x + pane.w - editor::kEditorInlineTextRightInset},
                                     segments_scratch);
  for (const editor::EolDecorationSegment& segment : segments_scratch) {
    if (segment.kind != editor::EolDecorationSegment::Kind::CodeLens ||
        !code_lenses[segment.index].activatable()) {
      continue;
    }
    SDL_FRect shown{};
    if (SDL_GetRectIntersectionFloat(&segment.rect, &pane, &shown) && shown.w > 0.0f && shown.h > 0.0f) {
      emit(code_lenses[segment.index], shown);
    }
  }
}

}
