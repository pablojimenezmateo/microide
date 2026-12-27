#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "editor/EditorViewRenderer.h"
#include "render/TextRenderer.h"
#include "workspace/EditorHoverTypes.h"

namespace microide::workspace {

struct HoverCardSpace {
  const render::TextRenderer& ui;
  const render::TextRenderer& code;
  SDL_FRect editor_surface{};
};

std::vector<std::string> WrapEditorHoverPopupText(const render::TextRenderer& text_renderer, std::string_view text,
                                                  float max_width, std::size_t max_lines);

EditorHoverPopupLayout LayOutBlameHoverPopup(const HoverCardSpace& space, const editor::EditorBlameLine& blame_line);
std::optional<EditorHoverPopupLayout> LayOutPluginHoverPopup(const HoverCardSpace& space,
                                                             const EditorHoverTarget& target);
std::optional<EditorHoverPopupLayout> LayOutDebugValueHoverPopup(const HoverCardSpace& space,
                                                                 const EditorHoverTarget& target);
std::optional<EditorHoverPopupLayout> LayOutDiagnosticHoverPopup(const HoverCardSpace& space,
                                                                 const EditorHoverTarget& target);

}
