#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "workspace/actions/WorkspaceActionServices.h"
#include "workspace/actions/WorkspaceActionTypes.h"

namespace microide::workspace {

class ActionCoordinator;

class ActionOutcome {
 public:
  static ActionOutcome Handled() { return ActionOutcome(std::nullopt); }
  static ActionOutcome Rejected(std::string why) { return ActionOutcome(std::move(why)); }
  static ActionOutcome HandledUnless(std::string refusal) {
    return refusal.empty() ? Handled() : Rejected(std::move(refusal));
  }
  static ActionOutcome HandledIf(bool ran, std::string_view why) {
    return ran ? Handled() : Rejected(std::string(why));
  }
  static ActionOutcome HandledIf(bool ran, std::string error, std::string_view when_unexplained) {
    return ran ? Handled() : Rejected(error.empty() ? std::string(when_unexplained) : std::move(error));
  }

  bool handled() const { return !rejection_.has_value(); }
  std::string TakeRejection() { return std::move(rejection_).value_or(std::string()); }

 private:
  explicit ActionOutcome(std::optional<std::string> rejection) : rejection_(std::move(rejection)) {}

  std::optional<std::string> rejection_;
};

struct ActionCall {
  ActionId id;
  const std::vector<std::string>& args;
  ActionSource source;
  WorkspaceActionContext& context;
  ActionCoordinator& coordinator;

  ActionOutcome Run(ActionId other, const std::vector<std::string>& other_args) const;
  ActionOutcome RevealAt(const std::filesystem::path& path, std::size_t line, std::size_t column) const;
};

using ActionHandler = ActionOutcome (*)(const ActionCall&);
using ActionHandlerLookup = ActionHandler (*)(ActionId);

template <ActionHandler handler>
ActionOutcome InProject(const ActionCall& call) {
  return call.context.HasProjectRoot() ? handler(call) : ActionOutcome::Rejected("No active project");
}

template <typename Step>
ActionOutcome Try(Step step, std::string_view when_unexplained = {}) {
  std::string error;
  const bool ran = step(&error);
  return ActionOutcome::HandledIf(ran, std::move(error), when_unexplained);
}

bool PathExists(const std::filesystem::path& path);

template <auto step>
ActionOutcome Do(const ActionCall& call) {
  (void)(call.context.*step)();
  return ActionOutcome::Handled();
}

ActionHandler CompareActionHandler(ActionId id);
ActionHandler DebugActionHandler(ActionId id);
ActionHandler EditActionHandler(ActionId id);
ActionHandler GitActionHandler(ActionId id);
ActionHandler GlobalActionHandler(ActionId id);
ActionHandler InputActionHandler(ActionId id);
ActionHandler LanguageActionHandler(ActionId id);
ActionHandler MergeActionHandler(ActionId id);
ActionHandler NotesActionHandler(ActionId id);
ActionHandler ProjectActionHandler(ActionId id);
ActionHandler RemoteActionHandler(ActionId id);
ActionHandler SearchActionHandler(ActionId id);
ActionHandler SidebarActionHandler(ActionId id);
ActionHandler TabActionHandler(ActionId id);
ActionHandler TerminalActionHandler(ActionId id);

std::span<const ActionHandlerLookup> ActionHandlerFamilies();
ActionHandler FindActionHandler(ActionId id);

}
