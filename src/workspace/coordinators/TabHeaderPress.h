#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "workspace/TabHeader.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"

namespace microide::workspace {

using ExecuteAction = std::function<bool(ActionId, const std::vector<std::string>&, ActionSource)>;

template <std::size_t N>
void PressTabHeader(const TabHeader<N>& header, const SDL_MouseButtonEvent& press, MenuCoordinator& menus,
                    const ExecuteAction& execute_action) {
  if (press.button != SDL_BUTTON_LEFT) {
    return;
  }
  if (header.toolbar.OverflowButtonContains(press.x, press.y)) {
    menus.OpenAnchoredMenu(MenuId::TabHeaderOverflow, header.toolbar.overflow_button);
    return;
  }
  if (const std::optional<ActionId> action = header.HitTest(press.x, press.y); action.has_value()) {
    execute_action(*action, {}, ActionSource::Menu);
  }
}

}
