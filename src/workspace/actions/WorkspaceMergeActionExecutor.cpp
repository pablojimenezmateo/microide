#include "workspace/actions/ActionHandler.h"

#include <optional>
#include <string>
#include <string_view>

#include "workspace/actions/ActionTable.h"
#include "workspace/git/MergeResolverContext.h"
#include "workspace/services/CompareMergeService.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;
using Interactions = CompareInteractionCoordinator;

template <Outcome (*handler)(const ActionCall&, const MergeTabState&)>
Outcome InMerge(const ActionCall& call) {
  const MergeTabState* merge = call.context.ActiveMergeTab();
  return merge != nullptr ? handler(call, *merge)
                          : Outcome::Rejected("Not a merge: open one from the git view's conflicts");
}

template <void (Interactions::*step)()>
Outcome DoInMerge(const ActionCall& call, const MergeTabState&) {
  (call.context.compare_merge().interactions().*step)();
  return Outcome::Handled();
}

Outcome StepConflict(const ActionCall& call, const MergeTabState&) {
  call.context.compare_merge().interactions().MoveMergeSelection(call.id == Id::MergeNextConflict ? 1 : -1);
  return Outcome::Handled();
}

Outcome CopySide(const ActionCall& call, const MergeTabState& merge) {
  if (merge.conflicts.empty()) {
    return Outcome::Rejected("No conflict to copy");
  }
  call.context.compare_merge().interactions().CopyMergeSideSnippet(call.id == Id::MergeCopyIncoming);
  return Outcome::Handled();
}

Outcome ResetConflict(const ActionCall& call, const MergeTabState& merge) {
  if (merge.conflicts.empty()) {
    return Outcome::Rejected("No conflict to reset");
  }
  call.context.compare_merge().interactions().ResetMergeHunk();
  return Outcome::Handled();
}

bool NoLongerInConflict(const ActionCall& call, const MergeTabState& merge) {
  if (!merge.follows_index) {
    return false;
  }
  const std::optional<MergeIndexConflict> current =
      IndexConflictOf(call.context.GitState(), call.context.ProjectRoot(), merge.output_path);
  return current.has_value() && !current->conflicted;
}

Outcome Reload(const ActionCall& call, const MergeTabState& merge) {
  if (!merge.index_stale && !merge.external_result_stale) {
    return Outcome::Rejected("The merge is up to date");
  }
  if (NoLongerInConflict(call, merge)) {
    return Outcome::Rejected(merge.output_path.filename().string() + " is no longer in conflict; close this merge");
  }
  if (!call.context.compare_merge().diff_tabs().ReloadActiveMerge()) {
    return Outcome::Rejected("Could not reload the merge");
  }
  call.context.RequestFrame();
  return Outcome::Handled();
}

Outcome KeepMyEdits(const ActionCall& call, const MergeTabState& merge) {
  if (!merge.external_result_stale) {
    return Outcome::Rejected("The merge result has not changed on disk");
  }
  call.context.compare_merge().diff_tabs().KeepActiveMergeEdits();
  call.context.RequestFrame();
  return Outcome::Handled();
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  ActionTable<ActionHandler> table;
  table.Assign(InMerge<StepConflict>, {Id::MergePreviousConflict, Id::MergeNextConflict});
  table.Assign(InMerge<DoInMerge<&Interactions::JumpNextUnresolvedMergeConflict>>, {Id::MergeNextUnresolved});
  table.Assign(InMerge<DoInMerge<&Interactions::ToggleMergeBasePane>>, {Id::MergeToggleBase});
  table.Assign(InMerge<DoInMerge<&Interactions::MarkMergeResolved>>, {Id::MergeMarkResolved});
  table.Assign(InMerge<DoInMerge<&Interactions::OpenMergeResultFile>>, {Id::MergeOpenResult});
  table.Assign(InMerge<CopySide>, {Id::MergeCopyIncoming, Id::MergeCopyCurrent});
  table.Assign(InMerge<ResetConflict>, {Id::MergeResetConflict});
  table.Assign(InMerge<Reload>, {Id::MergeReload});
  table.Assign(InMerge<KeepMyEdits>, {Id::MergeKeepMyEdits});
  return table;
}();

}

ActionHandler MergeActionHandler(ActionId id) { return kHandlers[id]; }

}
