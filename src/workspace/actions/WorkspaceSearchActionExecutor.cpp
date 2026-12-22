#include "workspace/actions/ActionHandler.h"

#include <string>
#include <utility>

#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

template <ActionHandler handler>
Outcome InTheBuffer(const ActionCall& call) {
  if (call.context.ActiveTabIsCompare() || call.context.ActiveTabIsMerge()) {
    return Outcome::Rejected(std::string(FindWorkspaceActionSpec(call.id)->command_name) +
                             " is unavailable in compare and merge tabs");
  }
  return handler(call);
}

Outcome FindFile(const ActionCall& call) {
  const bool shortcut = call.source == ActionSource::Shortcut;
  if (shortcut && call.context.OverlayVisible()) {
    call.context.DismissOverlay();
    return Outcome::Handled();
  }
  if (!shortcut && !call.context.HasProjectRoot()) {
    return Outcome::Rejected("No active project");
  }
  std::string query = JoinCommandArguments(call.args, 0);
  if (query.empty()) {
    call.context.ShowFileFinder();
  } else {
    call.context.ShowFileFinderWithQuery(std::move(query));
  }
  return Outcome::Handled();
}

std::string QueryOrSelection(const ActionCall& call) {
  std::string query = JoinCommandArguments(call.args, 0);
  return query.empty() ? call.context.SingleLineSelectionText() : query;
}

Outcome SearchProject(const ActionCall& call) {
  const bool named = !JoinCommandArguments(call.args, 0).empty();
  call.context.ShowProjectSearchSidebar(QueryOrSelection(call));
  if (!named) {
    call.context.BeginProjectSearchEdit(ProjectSearchEditField::Query);
  }
  return Outcome::Handled();
}

Outcome ReplaceInProject(const ActionCall& call) {
  call.context.ShowProjectReplace(QueryOrSelection(call));
  return Outcome::Handled();
}

Outcome ChangeSearchView(const ActionCall& call) {
  call.context.ApplyProjectSearchViewCommand(call.id);
  return Outcome::Handled();
}

Outcome SearchBuffer(const ActionCall& call) {
  call.context.OpenBufferSearch(JoinCommandArguments(call.args, 0));
  return Outcome::Handled();
}

Outcome StepMatch(const ActionCall& call) {
  call.context.StepBufferSearch(call.id == Id::FindNext ? 1 : -1);
  return Outcome::Handled();
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  ActionTable<ActionHandler> table;
  table.Assign(FindFile, {Id::Files});
  table.Assign(InProject<SearchProject>, {Id::ProjectSearch});
  table.Assign(InProject<ReplaceInProject>, {Id::ProjectReplace});
  table.Assign(InProject<ChangeSearchView>,
               {Id::ProjectSearchRefresh, Id::ProjectSearchToggleCountAll, Id::ProjectSearchToggleDetails});
  table.Assign(InProject<InTheBuffer<SearchBuffer>>, {Id::Search});
  table.Assign(InTheBuffer<StepMatch>, {Id::FindNext, Id::FindPrevious});
  table.Assign(Do<&WorkspaceActionContext::OpenBufferReplace>, {Id::ReplaceInBuffer});
  return table;
}();

}

ActionHandler SearchActionHandler(ActionId id) { return kHandlers[id]; }

}
