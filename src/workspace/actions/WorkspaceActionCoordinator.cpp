#include "workspace/actions/WorkspaceActionCoordinator.h"

#include "util/PerformanceTrace.h"
#include "workspace/actions/ActionHandler.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace microide::workspace {

ActionCoordinator::ActionCoordinator(WorkspaceActionContext& context) : context_(context) {}

bool ActionCoordinator::Execute(ActionId id,
                                const std::vector<std::string>& args,
                                ActionSource source) {
  const bool input = id == ActionId::PressKey || id == ActionId::Pointer || id == ActionId::Compose;
  if (!input) {
    context_.PrepareForAction(source);
    context_.NoteActionDispatched(id, source);
  }
  static const bool qa_dry_run = util::PerformanceTrace::FlagEnabled("MICROIDE_QA_ACTION_DRY_RUN");
  if (qa_dry_run && source != ActionSource::Command) {
    return true;
  }
  if (!input) {
    context_.NoteActionRan(id);
  }
  if (args.empty() && (source == ActionSource::Menu || source == ActionSource::Shortcut)) {
    if (const ActionSpec* spec = FindWorkspaceActionSpec(id);
        spec != nullptr && !spec->command_name.empty() &&
        CommandUsageRequiresArgument(spec->command_usage)) {
      if (!context_.OpenArgumentPicker(id)) {
        context_.OpenCommandArgumentsPrompt(spec->command_name);
      }
      return true;
    }
    if (context_.OpenOptionalArgumentPicker(id)) {
      return true;
    }
  }

  for (const auto find_handler : {CompareActionHandler, GitActionHandler, NotesActionHandler, SidebarActionHandler,
                                  TabActionHandler}) {
    if (const ActionHandler handler = find_handler(id); handler != nullptr) {
      ActionOutcome outcome = handler(ActionCall{
          .id = id, .args = args, .source = source, .context = context_, .coordinator = *this});
      return outcome.handled() || Reject(source, outcome.TakeRejection());
    }
  }

  std::string rejection_feedback;
  const auto dispatch_result = [&](DispatchResult result) -> std::optional<bool> {
    switch (result) {
      case DispatchResult::Unhandled:
        return std::nullopt;
      case DispatchResult::Handled:
        return true;
      case DispatchResult::Rejected:
        return Reject(source, std::move(rejection_feedback));
    }
    return std::nullopt;
  };

  if (const auto handled =
          dispatch_result(ExecuteProject(id, args, source, &rejection_feedback));
      handled.has_value()) {
    return *handled;
  }
  if (const auto handled =
          dispatch_result(ExecuteSearch(id, args, source, &rejection_feedback));
      handled.has_value()) {
    return *handled;
  }
  if (const auto handled =
          dispatch_result(ExecuteEdit(id, args, source, &rejection_feedback));
      handled.has_value()) {
    return *handled;
  }
  if (const auto handled = dispatch_result(ExecuteRemote(id, args, source, &rejection_feedback)); handled.has_value()) {
    return *handled;
  }
  if (const auto handled = dispatch_result(ExecuteDebug(id, args, source, &rejection_feedback)); handled.has_value()) {
    return *handled;
  }
  if (const auto handled =
          dispatch_result(ExecuteGlobal(id, args, source, &rejection_feedback));
      handled.has_value()) {
    return *handled;
  }

  return true;
}

bool ActionCoordinator::Reject(ActionSource source, std::string feedback) {
  context_.NoteActionRejected();
  return context_.RejectAction(source, std::move(feedback));
}

ActionOutcome ActionCall::Run(ActionId other, const std::vector<std::string>& other_args) const {
  return ActionOutcome::HandledIf(coordinator.Execute(other, other_args, source), "");
}

}
