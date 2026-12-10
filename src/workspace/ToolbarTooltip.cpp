#include "workspace/ToolbarTooltip.h"

#include <string_view>

#include "workspace/WorkspaceUiText.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"

namespace microide::workspace {

namespace {

const ResolvedKeybinding* PlainBindingFor(ActionId action, std::span<const ResolvedKeybinding> bindings) {
  for (const ResolvedKeybinding& binding : bindings) {
    if (binding.action == action && binding.args.empty() && binding.command_name.empty()) {
      return &binding;
    }
  }
  return nullptr;
}

}

std::string ToolbarTooltipText(ActionId action, std::span<const ResolvedKeybinding> bindings) {
  const ActionSpec* spec = FindWorkspaceActionSpec(action);
  const std::string_view label = spec != nullptr ? spec->label : std::string_view{};
  const ResolvedKeybinding* binding = PlainBindingFor(action, bindings);
  const std::string chord = binding != nullptr ? FormatBindingKeys(*binding) : std::string{};
  return JoinHintSegments({label, chord});
}

}
