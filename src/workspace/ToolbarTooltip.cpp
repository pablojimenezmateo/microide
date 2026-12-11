#include "workspace/ToolbarTooltip.h"

#include "workspace/WorkspaceUiText.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"

namespace microide::workspace {

namespace {

const ResolvedKeybinding* BindingFor(ActionId action,
                                     std::string_view only_arg,
                                     std::span<const ResolvedKeybinding> bindings) {
  for (const ResolvedKeybinding& binding : bindings) {
    if (binding.action != action || !binding.command_name.empty()) {
      continue;
    }
    const bool args_match = only_arg.empty() ? binding.args.empty()
                                             : binding.args.size() == 1 && binding.args.front() == only_arg;
    if (args_match) {
      return &binding;
    }
  }
  return nullptr;
}

std::string LabelWithChord(std::string_view label, const ResolvedKeybinding* binding) {
  const std::string chord = binding != nullptr ? FormatBindingKeys(*binding) : std::string{};
  return JoinHintSegments({label, chord});
}

}

std::string ActionChord(ActionId action, std::span<const ResolvedKeybinding> bindings) {
  const ResolvedKeybinding* binding = BindingFor(action, {}, bindings);
  return binding != nullptr ? FormatBindingKeys(*binding) : std::string{};
}

std::string ToolbarTooltipText(ActionId action, std::span<const ResolvedKeybinding> bindings) {
  const ActionSpec* spec = FindWorkspaceActionSpec(action);
  return LabelWithChord(spec != nullptr ? spec->label : std::string_view{}, BindingFor(action, {}, bindings));
}

std::string SidebarViewTooltipText(std::string_view label,
                                   std::string_view view_id,
                                   std::span<const ResolvedKeybinding> bindings) {
  const SidebarViewSpec* spec = FindBuiltinSidebarView(view_id);
  const ActionId action = spec != nullptr ? spec->opened_by : ActionId::SidebarShow;
  return LabelWithChord(label, BindingFor(action, action == ActionId::SidebarShow ? view_id : std::string_view{},
                                          bindings));
}

}
