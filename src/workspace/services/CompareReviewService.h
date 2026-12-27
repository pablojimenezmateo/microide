#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <string>

#include "compare/CompareReviewTypes.h"
#include "util/TaskExecutor.h"
#include "workspace/render/CompareReviewControls.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/state/WorkspacePromptState.h"
#include "workspace/state/WorkspaceProjectState.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {

class CompareReviewService {
 public:
  struct Operations {
    std::function<CompareTabState*()> active_compare_tab;
    std::function<void()> persist;
    std::function<void()> request_frame;
    std::function<void(PromptSurfaceService::ReviewCommentPrompt)> open_comment_prompt;
    std::function<void(std::string_view)> post_status_message;
  };

  CompareReviewService(ProjectWorkspaceState& state, const PromptState& prompts, Operations operations);

  void SetSelectedHunkReviewed(bool reviewed);
  void SetActiveFileReviewed(bool reviewed);
  void EditSelectedNote(const std::string& note_text);
  [[nodiscard]] bool ClearReview();

  void SetHunkReviewed(CompareTabState& compare_tab, int hunk, bool reviewed);
  void SetFileReviewed(CompareTabState& compare_tab, bool reviewed);
  void OpenCommentPrompt(CompareTabState& compare_tab, int note);
  void OpenLineCommentPrompt();
  void CommitCommentPrompt();
  void DeleteComment(CompareTabState& compare_tab, int note);
  bool RunControl(CompareTabState& compare_tab, const CompareControlHit& hit);

  std::optional<compare::BranchReviewTargetIdentity> ExportTarget() const;
  void ChooseSidebarMarksTarget();
  std::size_t CommentCount(const std::filesystem::path& scope = {}) const;

  struct SendOperations {
    std::function<void(std::function<void(const util::CancellationToken&)> gather, std::function<void()> apply,
                       std::source_location begun_at)>
        run_off_shell_thread;
    std::function<std::shared_ptr<const compare::DiffSyntax>(const std::filesystem::path&)> diff_syntax_of_path;
    std::function<std::string(std::string text)> deliver;
    std::function<void(std::string refusal)> report;
  };
  [[nodiscard]] std::string SendComments(const std::filesystem::path& scope, SendOperations send);

 private:
  struct CommentPlacement;

  void MarksChanged();
  std::shared_ptr<CommentPlacement> PlacementOwedBeforeSending(const compare::BranchReviewTargetIdentity& target,
                                                               const std::filesystem::path& scope,
                                                               const SendOperations& send);
  std::string PlaceLoadedComments(const CommentPlacement& placement);
  std::string DeliverComments(const compare::BranchReviewTargetIdentity& target, const std::filesystem::path& scope,
                              const SendOperations& send);

  CompareTabState* ActiveTab() const;
  CompareTabState* ActiveReviewTab() const;

  ProjectWorkspaceState& state_;
  const PromptState& prompts_;
  Operations operations_;
  std::weak_ptr<CommentPlacement> placement_in_flight_;
};

std::optional<compare::BranchReviewTargetIdentity> ReviewExportTarget(const ProjectWorkspaceState& state,
                                                                      const CompareTabState* active_compare_tab);
std::size_t ReviewCommentCount(const ProjectWorkspaceState& state,
                               const CompareTabState* active_compare_tab,
                               const std::filesystem::path& scope);

}
