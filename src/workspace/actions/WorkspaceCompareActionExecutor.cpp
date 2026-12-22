#include "workspace/actions/ActionHandler.h"

#include <filesystem>
#include <optional>
#include <string>
#include <utility>

#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/actions/WorkspaceActionRequests.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/services/CompareMergeService.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;
using Interactions = CompareInteractionCoordinator;

template <ActionHandler handler>
Outcome InReview(const ActionCall& call) {
  return call.context.ActiveTabIsBranchReview()
             ? handler(call)
             : Outcome::Rejected("Not a review: open a file from the git view's Outgoing list, or review-branch <ref>");
}

template <GitRangeVerb verb>
Outcome ApplyToSelectedRanges(const ActionCall& call) {
  return Outcome::HandledIf(call.context.ApplyGitSelectedRanges(verb),
                            "Open a diff (from the git view) to stage, unstage or revert its changes");
}

Outcome ClearReviewState(const ActionCall& call) {
  return Outcome::HandledIf(call.context.ClearBranchReviewState(),
                            "The diff in front is still loading; clear its review once it shows");
}

template <Outcome (*handler)(const ActionCall&, const CompareTabState&)>
Outcome InDiff(const ActionCall& call) {
  const CompareTabState* diff = call.context.ActiveCompareTab();
  return diff != nullptr ? handler(call, *diff)
                         : Outcome::Rejected("Not a diff: open one from the git view, a commit or Compare");
}

template <void (Interactions::*step)()>
Outcome DoInDiff(const ActionCall& call, const CompareTabState&) {
  (call.context.compare_merge().interactions().*step)();
  return Outcome::Handled();
}

Outcome CopyChange(const ActionCall& call, const CompareTabState& diff) {
  return CompareTabSelectedHunkIndex(diff) >= 0 ? DoInDiff<&Interactions::CopyCompareHunkPatch>(call, diff)
                                                : Outcome::Rejected("No change at the selection to copy");
}

Outcome CopyFilePatch(const ActionCall& call, const CompareTabState& diff) {
  return !diff.model.rows.empty() ? DoInDiff<&Interactions::CopyCompareFilePatch>(call, diff)
                                  : Outcome::Rejected("The diff is empty");
}

Outcome StepReviewFile(const ActionCall& call, const CompareTabState& diff) {
  if (diff.review_files.size() < 2) {
    return Outcome::Rejected("This diff is not part of a review of several files");
  }
  call.context.compare_merge().interactions().JumpCompareReviewFile(call.id == Id::CompareNextReviewFile ? 1 : -1);
  return Outcome::Handled();
}

Outcome StepChange(const ActionCall& call, const CompareTabState&) {
  call.context.compare_merge().interactions().JumpCompareHunk(call.id == Id::CompareNextChange ? 1 : -1);
  return Outcome::Handled();
}

Outcome SendReviewComments(const ActionCall& call) {
  const std::filesystem::path scope =
      call.args.empty() ? call.context.ReviewCommentMenuScope() : std::filesystem::path(call.args.front());
  std::string notes = call.context.ReviewComments(scope);
  if (notes.empty()) {
    return Outcome::Rejected("No unsent review comments" +
                             (scope.empty() ? std::string() : " under " + scope.filename().string()));
  }
  if (call.id == Id::CopyBranchReviewNotes) {
    if (!call.context.WriteClipboardText(notes)) {
      return Outcome::Rejected("Could not copy the review comments");
    }
  } else if (!call.context.TypeIntoActiveTerminal(std::move(notes))) {
    return Outcome::Rejected("No terminal is running to take the notes");
  }
  call.context.MarkReviewCommentsSent(scope);
  return Outcome::Handled();
}

Outcome EditReviewNote(const ActionCall& call) {
  call.context.EditBranchReviewNote(JoinCommandArguments(call.args, 0));
  return Outcome::Handled();
}

Outcome PickRevision(const ActionCall& call) {
  const CompareRequest request = BuildCompareRequest(call.args, call.context.ProjectRoot());
  const std::filesystem::path path = call.context.ResolveComparePath(request.path, call.source);
  if (path.empty()) {
    return Outcome::Rejected("No file selected for compare");
  }
  if (!PathExists(path)) {
    return Outcome::Rejected("Compare path does not exist: " + path.string());
  }
  call.context.OpenComparePickerForPath(path, request.commit_spec);
  return Outcome::Handled();
}

Outcome CompareWithHead(const ActionCall& call) {
  const std::filesystem::path path = call.context.ResolveTreeActionPath(call.source);
  if (path.empty()) {
    return Outcome::Rejected("No file selected for compare-head");
  }
  if (!PathExists(path)) {
    return Outcome::Rejected("Compare path does not exist: " + path.string());
  }
  call.context.OpenHeadComparison(path);
  return Outcome::Handled();
}

Outcome CompareTwoFiles(const ActionCall& call) {
  const std::optional<CompareFilesRequest> request = BuildCompareFilesRequest(
      call.args, call.context.HasProjectRoot() ? call.context.ProjectRoot() : std::filesystem::path{});
  return request.has_value()
             ? Outcome::HandledUnless(call.context.CompareFiles(request->left_path, request->right_path))
             : Outcome::Rejected("compare-files requires exactly two paths: <left> <right>");
}

template <std::string (WorkspaceActionContext::*compare)(ActionSource)>
Outcome CompareSelection(const ActionCall& call) {
  return Outcome::HandledUnless((call.context.*compare)(call.source));
}

Outcome OpenMerge(const ActionCall& call) {
  const std::optional<MergeRequest> request = BuildMergeRequest(call.args, call.context.ProjectRoot());
  if (!request.has_value()) {
    return Outcome::Rejected("merge requires base, incoming, current, and optional output paths");
  }
  if (!PathExists(request->base_path) || !PathExists(request->incoming_path) || !PathExists(request->current_path)) {
    return Outcome::Rejected("merge requires existing base, incoming, and current files");
  }
  call.context.OpenMergeEditor(request->base_path, request->incoming_path, request->current_path,
                               request->output_path);
  return Outcome::Handled();
}

Outcome Opened(const ReviewOpenOutcome& outcome) { return Outcome::HandledIf(outcome.ok, outcome.message); }

template <ReviewOpenOutcome (WorkspaceActionContext::*open)()>
Outcome OpenReview(const ActionCall& call) {
  return Opened((call.context.*open)());
}

template <auto open>
Outcome OpenReviewOf(const ActionCall& call) {
  return Opened((call.context.*open)(call.args.empty() ? std::string{} : call.args.front()));
}

consteval void AddOpeners(ActionTable<ActionHandler>& table) {
  using Context = WorkspaceActionContext;
  table.Assign(InProject<PickRevision>, {Id::Compare});
  table.Assign(InProject<CompareWithHead>, {Id::CompareHead});
  table.Assign(CompareTwoFiles, {Id::CompareFiles});
  table.Assign(CompareSelection<&Context::SelectForCompare>, {Id::SelectForCompare});
  table.Assign(CompareSelection<&Context::CompareWithSelected>, {Id::CompareWithSelected});
  table.Assign(CompareSelection<&Context::CompareWithClipboard>, {Id::CompareWithClipboard});
  table.Assign(InProject<OpenMerge>, {Id::Merge});
  table.Assign(InProject<OpenReview<&Context::ReviewConflicts>>, {Id::ReviewConflicts});
  table.Assign(InProject<OpenReviewOf<&Context::ReviewBranch>>, {Id::ReviewBranch});
  table.Assign(InProject<OpenReviewOf<&Context::ReviewCommit>>, {Id::ReviewCommit});
  table.Assign(InProject<OpenReview<&Context::ReviewCheckpoint>>, {Id::ReviewCheckpoint});
  table.Assign(InProject<OpenReview<&Context::MarkReviewCheckpoint>>, {Id::ReviewCheckpointMark});
}

consteval void AddDiffActions(ActionTable<ActionHandler>& table) {
  table.Assign(InDiff<DoInDiff<&Interactions::ToggleCompareIgnoreWhitespace>>, {Id::CompareToggleIgnoreWhitespace});
  table.Assign(InDiff<DoInDiff<&Interactions::ToggleCompareShowWhitespace>>, {Id::CompareToggleShowWhitespace});
  table.Assign(InDiff<DoInDiff<&Interactions::CopyComparePath>>, {Id::CompareCopyPath});
  table.Assign(InDiff<CopyChange>, {Id::CompareCopyHunkPatch});
  table.Assign(InDiff<CopyFilePatch>, {Id::CompareCopyFilePatch});
  table.Assign(InDiff<StepReviewFile>, {Id::CompareNextReviewFile, Id::ComparePreviousReviewFile});
  table.Assign(InDiff<StepChange>, {Id::CompareNextChange, Id::ComparePreviousChange});
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  using Context = WorkspaceActionContext;
  ActionTable<ActionHandler> table;
  AddOpeners(table);
  table.Assign(ApplyToSelectedRanges<GitRangeVerb::Stage>, {Id::GitStageSelectedRanges});
  table.Assign(ApplyToSelectedRanges<GitRangeVerb::Unstage>, {Id::GitUnstageSelectedRanges});
  table.Assign(ApplyToSelectedRanges<GitRangeVerb::Revert>, {Id::GitRevertSelectedRanges});
  table.Assign(InReview<Do<&Context::MarkBranchFileReviewed>>, {Id::MarkBranchFileReviewed});
  table.Assign(InReview<Do<&Context::UnmarkBranchFileReviewed>>, {Id::UnmarkBranchFileReviewed});
  table.Assign(InReview<Do<&Context::MarkBranchHunkReviewed>>, {Id::MarkBranchHunkReviewed});
  table.Assign(InReview<Do<&Context::UnmarkBranchHunkReviewed>>, {Id::UnmarkBranchHunkReviewed});
  table.Assign(InReview<Do<&Context::AddReviewComment>>, {Id::AddReviewComment});
  table.Assign(InReview<EditReviewNote>, {Id::EditBranchReviewNote});
  table.Assign(ClearReviewState, {Id::ClearBranchReviewState});
  table.Assign(SendReviewComments, {Id::CopyBranchReviewNotes, Id::TerminalInsertBranchReviewNotes});
  AddDiffActions(table);
  return table;
}();

}

ActionHandler CompareActionHandler(ActionId id) { return kHandlers[id]; }

}
