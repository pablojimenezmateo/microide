#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>

#include "workspace/coordinators/EditorPointerHit.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/state/WorkspaceTextInputState.h"

namespace microide::render {
class TextRenderer;
}

namespace microide::editor {
class TextViewport;
struct TextPosition;
}

namespace microide::workspace {

struct TextInputVisual {
  TextInputSurface surface = TextInputSurface::None;
  SDL_FRect area{};
  float text_x = 0.0f;
  float text_y = 0.0f;
  float cursor_x = 0.0f;
  SDL_Color foreground{};
  SDL_Color background{};
  std::string displayed_text;
  std::optional<std::pair<std::size_t, std::size_t>> selection_bytes;
};

inline TextInputVisual CaretTextInputVisual(const TextGridInteractionLayout& grid, std::size_t visual_column,
                                            std::size_t visual_row, SDL_Color foreground, SDL_Color background) {
  const float right = grid.text_x + static_cast<float>(grid.visible_columns) * grid.char_width;
  const float last_row = grid.first_line_y +
                         static_cast<float>(std::max<std::size_t>(grid.visible_rows, 1) - 1) * grid.line_height;
  const float x = std::clamp(TextGridCursorX(grid, visual_column), grid.text_x, std::max(grid.text_x, right));
  const float y = std::clamp(TextGridLineY(grid, visual_row), grid.first_line_y, last_row);
  return TextInputVisual{
      .surface = TextInputSurface::Editor,
      .area = MakeRect(x, y - 1.0f, grid.char_width, grid.line_height),
      .text_x = x,
      .text_y = y,
      .cursor_x = x,
      .foreground = foreground,
      .background = background,
  };
}

void PlaceGridOnRow(TextGridInteractionLayout& grid, const editor::TextViewport& viewport, std::size_t visual_row);
TextInputVisual EditorCaretVisual(const render::TextRenderer& editor_text, const ProjectWorkspaceState& state,
                                  const SettingValueGetter& get_setting_value,
                                  const editor::TextViewport& viewport, const SDL_FRect& pane, bool line_numbers,
                                  SDL_Color foreground, SDL_Color background);
std::optional<SDL_FRect> EditorDropMark(const render::TextRenderer& editor_text, const ProjectWorkspaceState& state,
                                        const SettingValueGetter& get_setting_value,
                                        const editor::TextViewport& viewport, const SDL_FRect& pane, bool line_numbers,
                                        const editor::TextPosition& at);
SDL_FRect CaretRectAt(SDL_FRect caret, const ProjectWorkspaceState& state, const editor::TextViewport& viewport,
                      const editor::TextPosition& at, const render::TextRenderer& editor_text);

}
