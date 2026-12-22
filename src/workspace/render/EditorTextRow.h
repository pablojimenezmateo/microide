#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "editor/InlayHintColumns.h"
#include "workspace/DiffSurfaceLayout.h"
#include "workspace/coordinators/EditorPointerHit.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {

struct EditorTextRow {
  std::size_t line = 0;
  float top = 0.0f;
  float line_height = 0.0f;
  float text_x = 0.0f;
  float char_width = 1.0f;
  std::size_t first_column = 0;
  std::size_t visible_columns = 0;
  std::vector<editor::InlayCellSpan> hints;

  std::optional<std::size_t> ColumnAtX(float x) const;
  SDL_FRect RectOfColumns(std::size_t start, std::size_t end) const;
};

EditorTextRow PlaceEditorTextRow(const render::TextRenderer& text_renderer, const editor::TextViewport& viewport,
                                 const editor::EditorViewMetrics& metrics,
                                 const editor::FileDecorations* decorations, std::size_t visual_row, float top);

std::optional<EditorTextRow> EditorTextRowAtY(const render::TextRenderer& text_renderer,
                                              const editor::TextViewport& viewport,
                                              const editor::EditorViewMetrics& metrics,
                                              const ProjectWorkspaceState& state,
                                              const SettingValueGetter& get_setting_value, float y);

struct HoverRow {
  const editor::TextViewport* viewport = nullptr;
  std::string_view text;
  EditorTextRow row;
  TabEntry::Kind surface = TabEntry::Kind::Editor;
  SDL_FRect pane{};
  const editor::FileDecorations* decorations = nullptr;
};

std::optional<HoverRow> CompareHoverRowAt(const render::TextRenderer& text_renderer,
                                          const CompareSurfaceLayout& surface, const CompareTabState& compare_tab,
                                          float x, float y);

}
