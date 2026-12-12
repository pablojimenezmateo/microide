#pragma once

#include <SDL3/SDL.h>

#include <optional>
#include <span>

#include "workspace/ToolbarLayout.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

struct PanelHeader {
  SDL_FRect row{};
  SDL_FRect title{};
  SDL_FRect back{};
  std::span<const ToolbarItem> items;
  ToolbarLayout toolbar;

  std::optional<ActionId> HitTest(float x, float y) const;
  std::optional<SDL_FRect> ControlAt(float x, float y) const;
};

PanelHeader LayOutPanelHeader(SidebarMode mode, const SDL_FRect& sidebar, bool can_collapse_tree, bool detail,
                              bool repository);

}
