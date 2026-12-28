#include "workspace/state/LaunchConfigChoice.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

void ChooseLaunchConfig(ProjectWorkspaceState& state, std::size_t index) {
  state.selected_launch_config_index = index;
  state.launch_config_not_offered.reset();
}

void OfferLaunchConfigs(ProjectWorkspaceState& state, std::vector<LaunchConfig> offered) {
  std::optional<LaunchConfig> choice = std::move(state.launch_config_not_offered);
  if (!choice.has_value() && state.selected_launch_config_index < state.launch_configs.size()) {
    choice = std::move(state.launch_configs[state.selected_launch_config_index]);
  }
  state.launch_configs = std::move(offered);
  ChooseLaunchConfig(state, 0);
  if (!choice.has_value()) {
    return;
  }
  const auto found = std::ranges::find_if(state.launch_configs, [&](const LaunchConfig& config) {
    return config.name == choice->name && config.type == choice->type;
  });
  if (found != state.launch_configs.end()) {
    ChooseLaunchConfig(state, static_cast<std::size_t>(found - state.launch_configs.begin()));
  } else {
    state.launch_config_not_offered = std::move(choice);
  }
}

}
