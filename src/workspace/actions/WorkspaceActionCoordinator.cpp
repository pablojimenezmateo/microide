#include "workspace/actions/WorkspaceActionCoordinator.h"

#include "util/PerformanceTrace.h"
#include "workspace/actions/ActionHandler.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"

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

  ActionOutcome outcome = FindActionHandler(id)(
      ActionCall{.id = id, .args = args, .source = source, .context = context_, .coordinator = *this});
  if (outcome.handled()) {
    return true;
  }
  context_.NoteActionRejected();
  return context_.RejectAction(source, outcome.TakeRejection());
}

}
