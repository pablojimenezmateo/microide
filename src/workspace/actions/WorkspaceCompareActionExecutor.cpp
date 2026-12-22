#include "workspace/actions/ActionHandler.h"

#include <filesystem>
#include <string>
#include <utility>

#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/actions/ActionTable.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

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

Outcome RunCompareCommand(const ActionCall& call) {
  std::string error;
  const bool ran = call.context.RunCompareCommand(call.id, &error);
  return Outcome::HandledIf(ran, error);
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

constexpr ActionTable<ActionHandler> kHandlers = [] {
  using Context = WorkspaceActionContext;
  ActionTable<ActionHandler> table;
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
  table.Assign(RunCompareCommand,
               {Id::CompareToggleIgnoreWhitespace, Id::CompareToggleShowWhitespace, Id::CompareCopyHunkPatch,
                Id::CompareCopyFilePatch, Id::CompareCopyPath, Id::CompareNextReviewFile,
                Id::ComparePreviousReviewFile, Id::CompareNextChange, Id::ComparePreviousChange,
                Id::MergeCopyIncoming, Id::MergeCopyCurrent, Id::MergeResetConflict, Id::MergeReload,
                Id::MergeKeepMyEdits, Id::MergePreviousConflict, Id::MergeNextConflict, Id::MergeNextUnresolved,
                Id::MergeToggleBase, Id::MergeMarkResolved, Id::MergeOpenResult});
  return table;
}();

}

ActionHandler CompareActionHandler(ActionId id) { return kHandlers[id]; }

}
