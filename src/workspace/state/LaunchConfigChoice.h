#pragma once

#include <cstddef>
#include <vector>

#include "workspace/debug/LaunchConfig.h"

namespace microide::workspace {

struct ProjectWorkspaceState;

void ChooseLaunchConfig(ProjectWorkspaceState& state, std::size_t index);
void OfferLaunchConfigs(ProjectWorkspaceState& state, std::vector<LaunchConfig> offered);

}
