#include "workspace/services/CompareReviewService.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "compare/BranchReviewStateTypes.h"
#include "util/StringUtil.h"
#include "workspace/git/BranchReviewStateBridge.h"
#include "workspace/git/CompareTabLoad.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/shell/ShellGlueCache.h"
#include "workspace/shell/WorkspaceShell.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {

namespace {

bool IsBlank(std::string_view text) {
  return text.find_first_not_of(" \t\r\n") == std::string_view::npos;
}

std::string DescribeCommentPlace(const std::filesystem::path& repository_root, const std::filesystem::path& path,
                                 const std::optional<compare::BranchReviewHunkIdentity>& hunk) {
  std::string place = compare::NormalizeReviewPath(repository_root, path).generic_string();
  if (!hunk.has_value()) {
    return place;
  }
  const bool removal_only = hunk->new_count == 0 && !hunk->ChangeIsGone();
  const int start = removal_only ? hunk->old_start : hunk->new_start;
  const int count = removal_only ? hunk->old_count : hunk->new_count;
  place += removal_only ? ", removed line" : ", line";
  if (count > 1) {
    place += "s ";
    util::AppendUnsigned(place, static_cast<std::size_t>(std::max(0, start)));
    place += '-';
    util::AppendUnsigned(place, static_cast<std::size_t>(std::max(0, start + count - 1)));
  } else {
    place += ' ';
    util::AppendUnsigned(place, static_cast<std::size_t>(std::max(0, start)));
  }
  return place;
}

struct NotePlace {
  std::optional<compare::BranchReviewHunkIdentity> identity;
  std::optional<compare::BranchReviewHunkIdentity> replaced;
  std::string text;
  std::optional<compare::BranchReviewLineSpan> lines;
};

std::optional<NotePlace> ResolveNotePlace(const compare::BranchReviewStateService& review,
                                          const CompareTabState& compare_tab, int note) {
  if (note == compare::kCompareFileNoteHunk) {
    return NotePlace{.identity = std::nullopt, .replaced = std::nullopt, .text = compare_tab.review_file_note};
  }
  if (compare::IsCompareLineNoteHunk(note)) {
    const std::size_t index = compare::CompareLineNoteIndex(note);
    if (index >= compare_tab.review_line_notes.size()) {
      return std::nullopt;
    }
    const compare::BranchReviewLineNotePlacement& placed = compare_tab.review_line_notes[index];
    return NotePlace{
        .identity = placed.stored_hunk, .replaced = std::nullopt, .text = placed.text, .lines = placed.stored_span};
  }
  if (compare::IsCompareDetachedNoteHunk(note)) {
    const std::size_t index = compare::CompareDetachedNoteIndex(note);
    if (index >= compare_tab.review_detached_notes.size()) {
      return std::nullopt;
    }
    const compare::BranchReviewNote& detached = compare_tab.review_detached_notes[index];
    return NotePlace{
        .identity = detached.hunk_identity, .replaced = std::nullopt, .text = detached.text, .lines = detached.lines};
  }
  if (static_cast<std::size_t>(note) >= compare_tab.model.hunks.size()) {
    return std::nullopt;
  }
  NotePlace place{.identity = compare::ComputeBranchReviewHunkIdentity(compare_tab.model, note, compare_tab.path),
                  .replaced = std::nullopt,
                  .text = {}};
  if (const compare::BranchReviewNote* shown = review.NoteOnHunk(
          {.target = compare_tab.branch_target, .path = compare_tab.path, .model = &compare_tab.model,
           .selected_hunk_index = note});
      shown != nullptr && shown->hunk_identity.has_value()) {
    place.text = shown->text;
    const compare::BranchReviewHunkIdentity& stored = *shown->hunk_identity;
    if (stored.old_start != place.identity->old_start || stored.new_start != place.identity->new_start ||
        stored.old_count != place.identity->old_count || stored.new_count != place.identity->new_count ||
        stored.content_hash != place.identity->content_hash) {
      place.replaced = stored;
    }
  }
  return place;
}

std::string LineSpanText(int first, int count) {
  return (count > 1 ? "lines " : "line ") + compare::BranchReviewLineRangeText(first, count);
}

std::string LineCommentTitle(const NotePlace& place) {
  if (!place.identity.has_value() || !place.lines.has_value()) {
    return {};
  }
  if (place.identity->ChangeIsGone()) {
    return "Comment on " + LineSpanText(place.identity->new_start, 1);
  }
  const bool old_side = place.lines->side == compare::BranchReviewLineSide::Old;
  const int start = (old_side ? place.identity->old_start : place.identity->new_start) + place.lines->first_offset;
  return std::string(old_side ? "Comment on removed " : "Comment on ") + LineSpanText(start, place.lines->line_count);
}

void WriteNote(compare::BranchReviewStateService& review, const compare::BranchReviewTargetIdentity& target,
               const std::filesystem::path& path, const std::optional<compare::BranchReviewHunkIdentity>& hunk,
               const std::optional<compare::BranchReviewHunkIdentity>& replaced, std::string_view text,
               const std::optional<compare::BranchReviewLineSpan>& lines) {
  if (lines.has_value() && hunk.has_value()) {
    if (IsBlank(text)) {
      review.DeleteLineNote(target, path, *hunk, *lines);
    } else {
      review.SetLineNote(target, path, *hunk, *lines, text);
    }
    return;
  }
  const compare::BranchReviewNoteScope scope =
      hunk.has_value() ? compare::BranchReviewNoteScope::Hunk : compare::BranchReviewNoteScope::File;
  if (replaced.has_value()) {
    review.DeleteNote(target, compare::BranchReviewNoteScope::Hunk, path, replaced);
  }
  if (IsBlank(text)) {
    review.DeleteNote(target, scope, path, hunk);
  } else {
    review.SetNote(target, scope, path, hunk, text);
  }
}

}

CompareReviewService::CompareReviewService(ProjectWorkspaceState& state, const PromptState& prompts,
                                           Operations operations)
    : state_(state), prompts_(prompts), operations_(std::move(operations)) {}

CompareTabState* CompareReviewService::ActiveTab() const {
  return operations_.active_compare_tab ? operations_.active_compare_tab() : nullptr;
}

CompareTabState* CompareReviewService::ActiveReviewTab() const {
  CompareTabState* compare_tab = ActiveTab();
  return compare_tab != nullptr && CompareTabTakesReviewMarks(*compare_tab) ? compare_tab : nullptr;
}

void CompareReviewService::MarksChanged() {
  ApplyBranchReviewMarkersToEveryTab(state_.editor_groups, state_.branch_review);
  util::InvokeIfSet(operations_.persist);
  util::InvokeIfSet(operations_.request_frame);
}

void CompareReviewService::SetHunkReviewed(CompareTabState& compare_tab, int hunk, bool reviewed) {
  if (!CompareTabTakesReviewMarks(compare_tab) || hunk < 0 ||
      static_cast<std::size_t>(hunk) >= compare_tab.model.hunks.size()) {
    return;
  }
  state_.branch_review.SetHunkReviewed(compare_tab.branch_target, compare_tab.path, compare_tab.model, hunk,
                                       reviewed);
  MarksChanged();
}

void CompareReviewService::SetFileReviewed(CompareTabState& compare_tab, bool reviewed) {
  if (!CompareTabTakesReviewMarks(compare_tab)) {
    return;
  }
  state_.branch_review.SetFileReviewed(compare_tab.branch_target, compare_tab.path, compare_tab.model, reviewed);
  MarksChanged();
}

namespace {

std::optional<PromptModelRows> CommentedRows(const compare::CompareModel& model, int hunk_index,
                                             const std::optional<compare::BranchReviewLineSpan>& lines) {
  if (hunk_index < 0 || static_cast<std::size_t>(hunk_index) >= model.hunks.size()) {
    return std::nullopt;
  }
  const compare::CompareHunk& hunk = model.hunks[static_cast<std::size_t>(hunk_index)];
  const PromptModelRows whole{.first = static_cast<std::size_t>(hunk.start_row),
                              .last = static_cast<std::size_t>(hunk.end_row)};
  if (!lines.has_value()) {
    return whole;
  }
  const std::optional<std::size_t> first =
      compare::BranchReviewHunkSideRow(model, hunk, lines->side, lines->first_offset);
  const std::optional<std::size_t> last =
      compare::BranchReviewHunkSideRow(model, hunk, lines->side, lines->first_offset + lines->line_count - 1);
  return first.has_value() && last.has_value() ? PromptModelRows{.first = *first, .last = *last} : whole;
}

std::optional<PromptModelRows> CommentedRowsOfNote(const CompareTabState& compare_tab, int note) {
  if (compare::IsCompareLineNoteHunk(note)) {
    const std::size_t index = compare::CompareLineNoteIndex(note);
    if (index >= compare_tab.review_line_notes.size()) {
      return std::nullopt;
    }
    const compare::BranchReviewLineNotePlacement& placed = compare_tab.review_line_notes[index];
    return CommentedRows(compare_tab.model, static_cast<int>(placed.hunk), placed.span);
  }
  return CommentedRows(compare_tab.model, note, std::nullopt);
}

}

void CompareReviewService::OpenCommentPrompt(CompareTabState& compare_tab, int note) {
  if (!CompareTabTakesReviewMarks(compare_tab) || !operations_.open_comment_prompt) {
    return;
  }
  std::optional<NotePlace> place = ResolveNotePlace(state_.branch_review, compare_tab, note);
  if (!place.has_value()) {
    return;
  }
  const bool editing = !place->text.empty();
  std::string detail = (editing ? "Edit the comment on " : "Comment on ") +
                       DescribeCommentPlace(state_.root, compare_tab.path, place->identity) +
                       (editing ? ". Empty deletes it." : ".");
  operations_.open_comment_prompt({
      .path = compare_tab.path,
      .text = std::move(place->text),
      .target = compare_tab.branch_target,
      .hunk = std::move(place->identity),
      .replaced_hunk = std::move(place->replaced),
      .lines = place->lines,
      .rows = CommentedRowsOfNote(compare_tab, note),
      .title = place->lines.has_value() ? LineCommentTitle(*place) : std::string(),
      .detail = std::move(detail),
  });
}

void CompareReviewService::OpenLineCommentPrompt() {
  const auto say = [this](std::string_view text) {
    if (operations_.post_status_message) {
      operations_.post_status_message(text);
    }
  };
  CompareTabState* compare_tab = ActiveReviewTab();
  if (compare_tab == nullptr || !operations_.open_comment_prompt) {
    say("Open a review diff");
    return;
  }
  if (compare_tab->load_pending) {
    say("The diff is still loading");
    return;
  }
  const compare::CompareModel& model = compare_tab->model;
  const std::size_t model_row = CompareTabSelectedModelRow(*compare_tab);
  const int hunk_position = model_row < model.rows.size() ? model.rows[model_row].hunk : -1;
  if (hunk_position < 0 || static_cast<std::size_t>(hunk_position) >= model.hunks.size()) {
    say("Review comments go on changed lines");
    return;
  }
  const compare::CompareHunk& hunk = model.hunks[static_cast<std::size_t>(hunk_position)];
  const compare::BranchReviewHunkIdentity identity =
      compare::ComputeBranchReviewHunkIdentity(model, hunk_position, compare_tab->path);
  compare::BranchReviewLineSpan span;
  int first = 0;
  if (identity.new_count == 0) {
    span.side = compare::BranchReviewLineSide::Old;
    span.line_count = compare::BranchReviewHunkSideLineCount(model, hunk, span.side);
    first = identity.old_start;
  } else {
    const std::optional<std::size_t> first_row =
        compare::BranchReviewHunkSideRow(model, hunk, compare::BranchReviewLineSide::New, 0);
    const int hunk_first = first_row.has_value() ? model.rows[*first_row].right_line : identity.new_start;
    const int hunk_last = hunk_first + compare::BranchReviewHunkSideLineCount(model, hunk, span.side) - 1;
    const int caret = std::clamp(model.rows[model_row].right_line > 0 ? model.rows[model_row].right_line : hunk_first,
                                 hunk_first, hunk_last);
    int last = caret;
    first = caret;
    const editor::TextViewport& viewport = compare_tab->right_viewport;
    const int viewport_caret = static_cast<int>(viewport.cursor_line()) + 1;
    if (const auto selection = viewport.selection_range();
        selection.has_value() && viewport_caret >= hunk_first && viewport_caret <= hunk_last) {
      const int selection_first = static_cast<int>(selection->start.line) + 1;
      const bool ends_at_line_start = selection->end.column == 0 && selection->end.line > selection->start.line;
      const int selection_last = static_cast<int>(selection->end.line) + (ends_at_line_start ? 0 : 1);
      first = std::clamp(selection_first, hunk_first, hunk_last);
      last = std::clamp(selection_last, hunk_first, hunk_last);
    }
    span.first_offset = first - hunk_first;
    span.line_count = last - first + 1;
  }
  span.lines_hash = compare::HashBranchReviewHunkLines(model, hunk, span.side, span.first_offset, span.line_count);
  NotePlace place{.identity = identity, .replaced = std::nullopt, .text = {}, .lines = span};
  for (const compare::BranchReviewLineNotePlacement& placed : compare_tab->review_line_notes) {
    if (placed.hunk == static_cast<std::size_t>(hunk_position) && placed.span.SamePlace(span)) {
      place = NotePlace{.identity = placed.stored_hunk, .replaced = std::nullopt, .text = placed.text,
                        .lines = placed.stored_span};
      break;
    }
  }
  const bool editing = !place.text.empty();
  const bool removed = span.side == compare::BranchReviewLineSide::Old;
  std::string where = std::string(removed ? "removed " : "") + LineSpanText(first, span.line_count);
  std::string title = "Comment on " + where;
  operations_.open_comment_prompt({
      .path = compare_tab->path,
      .text = std::move(place.text),
      .target = compare_tab->branch_target,
      .hunk = std::move(place.identity),
      .replaced_hunk = std::nullopt,
      .lines = place.lines,
      .rows = CommentedRows(model, hunk_position, span),
      .title = std::move(title),
      .detail = std::string(editing ? "Edit the comment on " : "Comment on ") +
                compare::NormalizeReviewPath(state_.root, compare_tab->path).generic_string() + ", " + where +
                (editing ? ". Empty deletes it." : "."),
  });
}

void CompareReviewService::CommitCommentPrompt() {
  const PromptSurfaceState& prompt = prompts_.surface;
  if (prompt.action != PromptSurfaceState::Action::ReviewComment) {
    return;
  }
  WriteNote(state_.branch_review, prompt.review_target, prompt.path, prompt.review_hunk, prompt.review_replaced_hunk,
            prompt.input.text(), prompt.review_lines);
  MarksChanged();
}

void CompareReviewService::DeleteComment(CompareTabState& compare_tab, int note) {
  if (!CompareTabTakesReviewMarks(compare_tab)) {
    return;
  }
  const std::optional<NotePlace> place = ResolveNotePlace(state_.branch_review, compare_tab, note);
  if (!place.has_value()) {
    return;
  }
  WriteNote(state_.branch_review, compare_tab.branch_target, compare_tab.path, place->identity, place->replaced, {},
            place->lines);
  MarksChanged();
}

bool CompareReviewService::RunControl(CompareTabState& compare_tab, const CompareControlHit& hit) {
  switch (hit.kind) {
    case CompareHoverKind::HunkToggleReviewed:
      SetHunkReviewed(compare_tab, hit.hunk,
                      CompareHunkReviewStatus(compare_tab, hit.hunk) != compare::BranchReviewMarkerStatus::Reviewed);
      return true;
    case CompareHoverKind::HunkComment:
    case CompareHoverKind::NoteEdit:
      OpenCommentPrompt(compare_tab, hit.hunk);
      return true;
    case CompareHoverKind::NoteDelete:
      DeleteComment(compare_tab, hit.hunk);
      return true;
    case CompareHoverKind::CollapsedContextPreviousAction:
    case CompareHoverKind::CollapsedContextAllAction:
    case CompareHoverKind::CollapsedContextNextAction:
      return false;
  }
  return false;
}

void CompareReviewService::SetSelectedHunkReviewed(bool reviewed) {
  if (CompareTabState* compare_tab = ActiveTab()) {
    SetHunkReviewed(*compare_tab, CompareTabSelectedHunkIndex(*compare_tab), reviewed);
  }
}

void CompareReviewService::SetActiveFileReviewed(bool reviewed) {
  if (CompareTabState* compare_tab = ActiveTab()) {
    SetFileReviewed(*compare_tab, reviewed);
  }
}

void CompareReviewService::EditSelectedNote(const std::string& note_text) {
  CompareTabState* compare_tab = ActiveReviewTab();
  if (compare_tab == nullptr) {
    return;
  }
  const std::optional<NotePlace> place =
      ResolveNotePlace(state_.branch_review, *compare_tab,
                       std::max(compare::kCompareFileNoteHunk, CompareTabSelectedHunkIndex(*compare_tab)));
  if (!place.has_value()) {
    return;
  }
  WriteNote(state_.branch_review, compare_tab->branch_target, compare_tab->path, place->identity, place->replaced,
            note_text, place->lines);
  MarksChanged();
}

bool CompareReviewService::ClearReview() {
  if (const CompareTabState* compare_tab = ActiveTab(); compare_tab != nullptr && compare_tab->load_pending) {
    return false;
  }
  if (const CompareTabState* compare_tab = ActiveReviewTab()) {
    state_.branch_review.ClearTarget(compare_tab->branch_target);
  } else if (const std::optional<compare::BranchReviewTargetIdentity> target =
                 OutgoingBranchReviewTarget(state_.sidebar.git, state_.root);
             target.has_value()) {
    state_.branch_review.ClearTarget(*target);
  }
  MarksChanged();
  return true;
}

namespace {

const compare::BranchReviewTargetIdentity* ReviewExportTargetView(const ProjectWorkspaceState& state,
                                                                  const CompareTabState* active_compare_tab) {
  if (active_compare_tab != nullptr && CompareTabTakesReviewMarks(*active_compare_tab)) {
    return &active_compare_tab->branch_target;
  }
  if (state.root.empty()) {
    return nullptr;
  }
  const compare::BranchReviewTargetState* recent = state.branch_review.MostRecentTarget(state.root);
  return recent != nullptr ? &recent->target : nullptr;
}

}

std::optional<compare::BranchReviewTargetIdentity> ReviewExportTarget(const ProjectWorkspaceState& state,
                                                                      const CompareTabState* active_compare_tab) {
  const compare::BranchReviewTargetIdentity* target = ReviewExportTargetView(state, active_compare_tab);
  return target != nullptr ? std::optional(*target) : std::nullopt;
}

std::size_t ReviewCommentCount(const ProjectWorkspaceState& state, const CompareTabState* active_compare_tab,
                               const std::filesystem::path& scope) {
  const std::optional<compare::BranchReviewTargetIdentity> target = ReviewExportTarget(state, active_compare_tab);
  return target.has_value() ? state.branch_review.NoteCount(*target, scope) : 0;
}

std::optional<compare::BranchReviewTargetIdentity> CompareReviewService::ExportTarget() const {
  return ReviewExportTarget(state_, ActiveTab());
}

void CompareReviewService::ChooseSidebarMarksTarget() {
  const compare::BranchReviewTargetIdentity* target = ReviewExportTargetView(state_, ActiveTab());
  std::optional<compare::BranchReviewTargetIdentity>& shown = state_.sidebar.git.review_marks_target;
  const bool unchanged = target == nullptr ? !shown.has_value() : shown.has_value() && *shown == *target;
  if (!unchanged) {
    shown = target != nullptr ? std::optional(*target) : std::nullopt;
  }
}

std::size_t CompareReviewService::CommentCount(const std::filesystem::path& scope) const {
  return ReviewCommentCount(state_, ActiveTab(), scope);
}

struct CompareReviewService::CommentPlacement {
  compare::BranchReviewTargetIdentity target;
  std::shared_ptr<const platform::ProcessLauncher> launcher;
  std::vector<CompareTabLoadRequest> requests;
  std::vector<CompareTabLoadResult> loaded;
};

namespace {

std::string NoUnsentComments(const std::filesystem::path& scope) {
  return "No unsent review comments" + (scope.empty() ? std::string() : " under " + scope.filename().string());
}

const CompareTabState* LoadedReviewTabOf(const ProjectWorkspaceState& state,
                                         const compare::BranchReviewTargetIdentity& target,
                                         const std::filesystem::path& normalized_path) {
  for (const EditorGroup& group : state.editor_groups) {
    for (const TabEntry& tab : group.open_tabs) {
      if (tab.compare.has_value() && !tab.compare->load_pending && CompareTabTakesReviewMarks(*tab.compare) &&
          tab.compare->branch_target == target &&
          compare::NormalizeReviewPath(target.repository_root, tab.compare->path) == normalized_path) {
        return &*tab.compare;
      }
    }
  }
  return nullptr;
}

}

std::shared_ptr<CompareReviewService::CommentPlacement> CompareReviewService::PlacementOwedBeforeSending(
    const compare::BranchReviewTargetIdentity& target, const std::filesystem::path& scope,
    const SendOperations& send) {
  auto placement = std::make_shared<CommentPlacement>();
  placement->target = target;
  placement->launcher = state_.shared_launcher();
  for (const std::filesystem::path& path : state_.branch_review.PathsOfNotesToPlace(target, scope)) {
    if (const CompareTabState* shown = LoadedReviewTabOf(state_, target, path)) {
      state_.branch_review.PlaceNotes({.target = target, .path = shown->path, .model = &shown->model});
      continue;
    }
    const std::filesystem::path absolute = (target.repository_root / path).lexically_normal();
    placement->requests.push_back(CompareTabLoadRequest{
        .path = absolute,
        .root = state_.root,
        .launcher = placement->launcher.get(),
        .left_ref = target.base_commit,
        .right_ref = target.head_commit,
        .build_options = {.syntax = send.diff_syntax_of_path ? send.diff_syntax_of_path(absolute) : nullptr},
    });
  }
  return placement->requests.empty() || placement->launcher == nullptr ? nullptr : placement;
}

std::string CompareReviewService::PlaceLoadedComments(const CommentPlacement& placement) {
  for (std::size_t file = 0; file < placement.requests.size(); ++file) {
    if (file >= placement.loaded.size() || !placement.loaded[file].model_built) {
      return "Review comments not sent: the diff of " + placement.requests[file].path.filename().string() +
             " could not be read";
    }
  }
  for (std::size_t file = 0; file < placement.requests.size(); ++file) {
    state_.branch_review.PlaceNotes(
        {.target = placement.target, .path = placement.requests[file].path, .model = &placement.loaded[file].model});
  }
  return {};
}

std::string CompareReviewService::DeliverComments(const compare::BranchReviewTargetIdentity& target,
                                                  const std::filesystem::path& scope, const SendOperations& send) {
  std::string notes = state_.branch_review.NotesAsReferences(target, scope);
  if (notes.empty()) {
    return NoUnsentComments(scope);
  }
  std::string refusal = send.deliver(std::move(notes));
  if (refusal.empty()) {
    (void)state_.branch_review.MarkNotesSent(target, scope);
  }
  MarksChanged();
  return refusal;
}

std::string CompareReviewService::SendComments(const std::filesystem::path& scope, SendOperations send) {
  const std::optional<compare::BranchReviewTargetIdentity> target = ExportTarget();
  if (!target.has_value() || state_.branch_review.NoteCount(*target, scope) == 0) {
    return NoUnsentComments(scope);
  }
  if (!placement_in_flight_.expired()) {
    return "Review comments are already being sent";
  }
  std::shared_ptr<CommentPlacement> placement =
      send.run_off_shell_thread ? PlacementOwedBeforeSending(*target, scope, send) : nullptr;
  if (placement == nullptr) {
    return DeliverComments(*target, scope, send);
  }
  placement_in_flight_ = placement;
  const auto run_off_shell_thread = send.run_off_shell_thread;
  run_off_shell_thread(
      [placement](const util::CancellationToken& cancel) {
        for (const CompareTabLoadRequest& request : placement->requests) {
          if (cancel.IsCancellationRequested()) {
            return;
          }
          RunCompareTabLoad(request, placement->loaded.emplace_back());
        }
      },
      [this, placement, scope, send = std::move(send)]() {
        placement_in_flight_.reset();
        std::string refusal = PlaceLoadedComments(*placement);
        if (refusal.empty()) {
          refusal = DeliverComments(placement->target, scope, send);
        }
        if (!refusal.empty()) {
          util::InvokeIfSet(send.report, std::move(refusal));
        }
      },
      std::source_location::current());
  return {};
}

CompareReviewService& WorkspaceShell::MakeCompareReviewService() {
  if (glue_->compare_review_service != nullptr) {
    return *glue_->compare_review_service;
  }
  glue_->compare_review_service = std::make_unique<CompareReviewService>(
      context_.current_project_state, context_.prompts,
      CompareReviewService::Operations{
          .active_compare_tab = [this]() { return ActiveCompareTab(); },
          .persist =
              [this]() {
                MakePersistenceCoordinator().SaveConfigState();
                if (context_.current_project_state.id.IsRemote()) {
                  MakeRemoteHostService().ReviewChanged(context_.current_project_state.root);
                }
              },
          .request_frame = [this]() { RequestPreparedFrame(); },
          .open_comment_prompt =
              [this](PromptSurfaceService::ReviewCommentPrompt prompt) {
                MakePromptSurfaceService().OpenReviewCommentPrompt(std::move(prompt));
              },
          .post_status_message =
              [this](std::string_view text) {
                status_bar_model_service_.PostMessage(text, StatusTone::Default, SDL_GetTicks());
                RequestPreparedFrame();
              },
      });
  return *glue_->compare_review_service;
}

}
