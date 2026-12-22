#include "workspace/actions/WorkspaceActionAvailability.h"

#include <utility>

#include "workspace/actions/ActionAvailabilityFacts.h"
#include "workspace/actions/ActionAvailabilityRules.h"
#include "workspace/debug/DebugService.h"
#include "workspace/services/RemoteHostService.h"

namespace microide::workspace {

ActionAvailability::ActionAvailability(const WorkspaceContext& context,
                                       const DebugService& debug, Operations operations)
    : context_(context), debug_(debug), operations_(std::move(operations)) {}

bool ActionAvailability::IsEnabled(ActionId id) const { return DisabledReason(id).empty(); }

std::string_view ActionAvailability::DisabledReason(ActionId id) const {
  return ActionAvailabilityRuleFor(id)(ActionAvailabilityFacts(id, context_, debug_, operations_));
}

MenuContext ActionAvailability::CurrentMenuContext() const {
  const ActionAvailabilityFacts facts(ActionId::OpenSettings, context_, debug_, operations_);
  MenuContext menu{
      .remote_project = context_.current_project_state.id.IsRemote(),
      .debugger_enabled = facts.debugger_on(),
      .debug_session = debug_.IsSessionActive(),
      .compare_selection = context_.current_project_state.compare_selection.has_value(),
      .tabs_to_the_left = context_.current_project_state.focused_group().active_tab_index > 0,
      .tabs_to_the_right = context_.current_project_state.focused_group().active_tab_index + 1 <
                           context_.current_project_state.focused_group().open_tabs.size(),
      .git = operations_.git_availability ? operations_.git_availability() : project::GitAvailability::Unknown,
  };
  if (const RemoteHostService* hosts = operations_.remote_hosts ? operations_.remote_hosts() : nullptr;
      menu.remote_project && hosts != nullptr) {
    const auto snapshot = hosts->SnapshotOf(context_.current_project_state.root);
    menu.host_connected =
        snapshot.has_value() && snapshot->state == project::remote::RemoteHostSession::State::Ready;
  }
  return menu;
}

}
