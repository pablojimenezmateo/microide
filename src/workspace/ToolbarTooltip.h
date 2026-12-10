#pragma once

#include <span>
#include <string>

#include "workspace/actions/WorkspaceActionTypes.h"
#include "workspace/registries/WorkspaceKeybindingRegistry.h"

namespace microide::workspace {

std::string ToolbarTooltipText(ActionId action, std::span<const ResolvedKeybinding> bindings);

}
