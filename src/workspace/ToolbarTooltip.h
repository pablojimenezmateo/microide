#pragma once

#include <span>
#include <string>
#include <string_view>

#include "workspace/actions/WorkspaceActionTypes.h"
#include "workspace/registries/WorkspaceKeybindingRegistry.h"

namespace microide::workspace {

std::string ToolbarTooltipText(ActionId action, std::span<const ResolvedKeybinding> bindings);
std::string ActionChord(ActionId action, std::span<const ResolvedKeybinding> bindings);

std::string SidebarViewTooltipText(std::string_view label,
                                   std::string_view view_id,
                                   std::span<const ResolvedKeybinding> bindings);

}
