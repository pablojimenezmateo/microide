#include "workspace/actions/ActionHandler.h"

#include <string>
#include <utility>
#include <vector>

#include "project/CommitWorkflowTypes.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

template <bool (WorkspaceActionContext::*open)()>
Outcome OpenPick(const ActionCall& call) {
  return Outcome::HandledIf((call.context.*open)(), "No active project");
}

Outcome Commit(const ActionCall& call) {
  return Outcome::HandledUnless(call.context.OpenGitCommitWorkflow());
}

template <project::CommitOperationKind operation>
Outcome CommitThatAsksFirst(const ActionCall& call) {
  return Outcome::HandledUnless(call.context.RequestGitCommit(operation));
}

Outcome StageAll(const ActionCall& call) {
  return Outcome::HandledIf(call.context.StageAllGitChanges(), "No changes to stage");
}

Outcome DiscardAll(const ActionCall& call) {
  return Outcome::HandledIf(call.context.DiscardAllGitChanges(), "No changes to discard");
}

Outcome RunOperation(const ActionCall& call) {
  return Outcome::HandledUnless(call.context.DispatchGitOperation(call.id, call.args));
}

Outcome AddRemote(const ActionCall& call) {
  if (!call.args.empty()) {
    return RunOperation(call);
  }
  call.context.OpenCommandArgumentsPrompt(FindWorkspaceActionSpec(call.id)->command_name);
  return Outcome::Handled();
}

Outcome AcceptConflictSide(const ActionCall& call) {
  if (!call.args.empty() || call.source != ActionSource::ContextMenu) {
    return RunOperation(call);
  }
  std::string selected = call.context.SelectedConflictedGitEntryPath();
  if (selected.empty()) {
    return Outcome::Rejected("The selected entry is not conflicted");
  }
  return Outcome::HandledUnless(call.context.DispatchGitOperation(call.id, {std::move(selected)}));
}

template <ActionHandler handler>
Outcome FromTheRowMenu(const ActionCall& call) {
  return call.source == ActionSource::ContextMenu ? handler(call) : Outcome::Handled();
}

template <GitSidebarActionId row_action>
Outcome RunOnTheRow(const ActionCall& call) {
  return Outcome::HandledIf(call.context.DispatchSelectedGitSidebarAction(row_action),
                            "Git action is unavailable for this entry");
}

Outcome ToggleStageOfTheRow(const ActionCall& call) {
  const bool selected = call.context.HasSelectedGitEntry();
  return Outcome::HandledIf(call.context.ToggleStageSelectedGitEntry(),
                            selected ? "" : "Git action is unavailable for this entry");
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  using Context = WorkspaceActionContext;
  ActionTable<ActionHandler> table;
  table.Assign(InProject<Commit>, {Id::GitCommit});
  table.Assign(InProject<CommitThatAsksFirst<project::CommitOperationKind::Amend>>, {Id::GitCommitAmend});
  table.Assign(InProject<CommitThatAsksFirst<project::CommitOperationKind::NoVerify>>, {Id::GitCommitWithoutHooks});
  table.Assign(StageAll, {Id::GitStageAll});
  table.Assign(DiscardAll, {Id::GitDiscardAll});
  table.Assign(OpenPick<&Context::OpenWorktreePick>, {Id::GitWorktrees});
  table.Assign(OpenPick<&Context::OpenCommitPick>, {Id::GitCommits});
  table.Assign(InProject<RunOperation>,
               {Id::GitSwitchBranch, Id::GitCreateBranch, Id::GitFetch, Id::GitPull, Id::GitPush, Id::GitPublishBranch,
                Id::GitSync, Id::GitStash, Id::GitStashPop, Id::GitInit});
  table.Assign(InProject<AddRemote>, {Id::GitAddRemote});
  table.Assign(InProject<AcceptConflictSide>, {Id::GitAcceptCurrent, Id::GitAcceptIncoming});
  table.Assign(FromTheRowMenu<RunOnTheRow<GitSidebarActionId::DefaultView>>, {Id::GitOpenChanges});
  table.Assign(FromTheRowMenu<RunOnTheRow<GitSidebarActionId::OpenFile>>, {Id::GitOpenFileEntry});
  table.Assign(FromTheRowMenu<RunOnTheRow<GitSidebarActionId::Discard>>, {Id::GitDiscardEntry});
  table.Assign(FromTheRowMenu<ToggleStageOfTheRow>, {Id::GitStageToggleEntry});
  return table;
}();

}

ActionHandler GitActionHandler(ActionId id) { return kHandlers[id]; }

}
