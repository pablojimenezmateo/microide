#include "workspace/shell/WorkspaceShell.h"
#include "workspace/TextFieldMetrics.h"

#include <algorithm>

#include "workspace/git/CommitWorkflowLayout.h"
#include "workspace/git/CommitWorkflowService.h"
#include "workspace/git/GitSidebarHeaderLayout.h"
#include "workspace/services/CompareMergeService.h"
#include "workspace/services/EditorTabService.h"
#include "workspace/git/GitOperationService.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/shell/ProjectInFront.h"
#include "util/PathMatch.h"

namespace microide::workspace {


void WorkspaceShell::InitializeCommitWorkflowService() {
  commit_workflow_service_.SetCallbacks(CommitWorkflowService::Callbacks{
      .project_launcher = [this]() { return context_.current_project_state.shared_launcher(); },
      .request_git_refresh = [this]() { RequestAutomaticGitSidebarRefresh(); },
      .append_output =
          [this](const std::string_view channel_id, const std::string_view label,
                 const std::string line) {
            output_channels_.AppendLine(channel_id, label, line);
          },
      .set_command_feedback =
          [this](const std::string_view feedback) {
            context_.current_project_state.panel.feedback.text = std::string(feedback);
          },
      .notify = [this](NotificationService::Request request) { Notify(std::move(request)); },
      .persist_commit_draft = [this]() { MakePersistenceCoordinator().SaveConfigState(); },
      .clear_persisted_commit_draft =
          [this](CommitWorkflowState& draft) {
            draft.subject.SetText({});
            draft.body.LoadContent({});
            draft.loaded_persisted_draft.reset();
            if (&draft == &context_.current_project_state.sidebar.git.commit_workflow) {
              MakePersistenceCoordinator().SaveConfigState();
            }
          },
      .open_staged_diff =
          [this](const std::filesystem::path& path, const std::string_view left_ref,
                 const std::string_view left_label) {
            OpenWorkingTreeComparison(path, std::string(left_ref), std::string(left_label));
          },
      .open_commit_confirmation =
          [this](const project::CommitOperationKind operation) {
            const bool amend = operation == project::CommitOperationKind::Amend;
            OpenPromptSurface(
                amend ? PromptSurfaceState::Action::ConfirmCommitAmend
                      : PromptSurfaceState::Action::ConfirmCommitNoVerify,
                PromptSurfaceState::Kind::Confirm, {}, {});
            const bool staged =
                context_.current_project_state.sidebar.git.commit_workflow.staged_summary.file_count > 0;
            context_.prompts.surface.detail =
                amend ? (staged ? "Rewrite the previous commit with the staged changes and new message?"
                                : "Rewrite the previous commit with the new message? Nothing is staged.")
                      : "Bypass Git hooks for this commit? Only continue if you trust the staged changes.";
          },
      .open_commit_warning_confirmation =
          [this](std::string warnings) {
            OpenPromptSurface(PromptSurfaceState::Action::ConfirmCommitWarnings,
                              PromptSurfaceState::Kind::Confirm, {}, {});
            context_.prompts.surface.detail = std::move(warnings);
          },
      .request_frame = [this]() { RequestPreparedFrame(); },
      .is_in_front = ProjectInFront{context_},
      .project_label = ProjectLabelOf{context_},
      .defer_to_project = CatchUpOnActivate{context_},
      .front_project_root = [this]() { return context_.current_project_state.root; },
      .state_for_project =
          [this](const std::filesystem::path& root) -> CommitWorkflowState* {
            ProjectWorkspaceState* state = context_.ProjectStateForRoot(root);
            return state != nullptr ? &state->sidebar.git.commit_workflow : nullptr;
          },
  });
}

bool WorkspaceShell::OpenCommitWorkflow() {
  if (!context_.current_project_state.sidebar.visible ||
      ActiveSidebarMode() != SidebarMode::Git) {
    ShowGitSidebar();
  }
  InitializeCommitWorkflowService();
  commit_workflow_service_.Open(context_.current_project_state.sidebar.git.commit_workflow);
  context_.current_project_state.surface.focus = FocusTarget::Sidebar;
  RequestPreparedFrame();
  return true;
}

void WorkspaceShell::CloseCommitWorkflow() {
  if (!context_.current_project_state.sidebar.git.commit_workflow.open) {
    return;
  }
  commit_workflow_service_.Close(context_.current_project_state.sidebar.git.commit_workflow);
  RequestPreparedFrame();
}

float WorkspaceShell::CommitWorkflowTop(const SDL_FRect& sidebar_rect) const {
  return GitChangesHeader(sidebar_rect).bottom + GitSidebarSummaryHeight();
}

float WorkspaceShell::GitSidebarCommitWorkflowHeight(const SDL_FRect& sidebar_rect) const {
  const auto& workflow = context_.current_project_state.sidebar.git.commit_workflow;
  if (!workflow.open) {
    return 0.0f;
  }
  const float line_height = text_renderer_.LineHeight();
  const bool has_status = !workflow.status_message.empty();
  const int rows = FitCommitWorkflowBodyRows(CommitWorkflowTop(sidebar_rect),
                                             sidebar_rect.y + sidebar_rect.h, line_height,
                                             workflow.checks.size(), has_status);
  return ComputeCommitWorkflowLayout(0.0f, 0.0f, 0.0f, line_height, rows, workflow.checks.size(),
                                     has_status)
      .total_height;
}

void WorkspaceShell::PrepareCommitBodyViewportForFrame(const SDL_FRect& sidebar_rect) {
  auto& workflow = context_.current_project_state.sidebar.git.commit_workflow;
  if (!workflow.open) {
    return;
  }
  const float field_w = std::max(0.0f, sidebar_rect.w - kCommitWorkflowFieldInset * 2.0f);
  const float avail_w = TextFieldTextWidth(field_w);
  const float char_width = std::max(1.0f, text_renderer_.CharWidth());
  const std::size_t rows = static_cast<std::size_t>(FitCommitWorkflowBodyRows(
      CommitWorkflowTop(sidebar_rect), sidebar_rect.y + sidebar_rect.h,
      text_renderer_.LineHeight(), workflow.checks.size(), !workflow.status_message.empty()));
  workflow.body.SetSoftWrap(true);
  workflow.body.SetViewportSize(rows,
                                static_cast<std::size_t>(std::max(1.0f, avail_w / char_width)));
  std::size_t scroll = workflow.body.scroll_line();
  const std::size_t caret_row = workflow.body.cursor_visual_row();
  if (caret_row < scroll) {
    scroll = caret_row;
  } else if (caret_row >= scroll + rows) {
    scroll = caret_row - rows + 1;
  }
  workflow.body.SetScrollLine(scroll);
}

std::string WorkspaceShell::RequestCommitThatAsksFirst(project::CommitOperationKind operation) {
  const CommitWorkflowState& workflow = context_.current_project_state.sidebar.git.commit_workflow;
  if (workflow.operation_in_flight) {
    return "A commit is already running";
  }
  if (!workflow.open) {
    if (operation != project::CommitOperationKind::Amend && !GitCommitButtonEnabled()) {
      return std::string(kCommitNeedsStagedChanges);
    }
    OpenCommitWorkflow();
  }
  (void)RequestCommitWorkflowCommit(operation);
  return {};
}

bool WorkspaceShell::RequestCommitWorkflowCommit(project::CommitOperationKind operation) {
  InitializeCommitWorkflowService();
  return commit_workflow_service_.RequestCommit(context_.current_project_state.sidebar.git.commit_workflow, operation);
}

void WorkspaceShell::InitializeGitOperationService() {
  git_operation_service_.SetCallbacks(GitOperationService::Callbacks{
      .project_launcher = [this]() { return context_.current_project_state.shared_launcher(); },
      .request_git_refresh = [this]() { RequestAutomaticGitSidebarRefresh(); },
      .reload_open_buffers =
          [this]() {
            RefreshProjectFiles();
            ReloadCleanOpenBuffersFromDisk();
          },
      .append_output =
          [this](const std::string_view channel_id, const std::string_view label,
                 const std::string line) {
            output_channels_.AppendLine(channel_id, label, line);
          },
      .notify = [this](NotificationService::Request request) { Notify(std::move(request)); },
      .request_frame = [this]() { RequestPreparedFrame(); },
      .is_in_front = ProjectInFront{context_},
      .project_label = ProjectLabelOf{context_},
      .defer_to_project = CatchUpOnActivate{context_},
  });
}

std::string WorkspaceShell::DispatchGitOperationAction(const ActionId id,
                                                       const std::vector<std::string>& args) {
  const std::filesystem::path& root = context_.current_project_state.root;
  if (root.empty()) {
    return "No active project";
  }
  if (git_operation_service_.busy()) {
    return "A git operation is already running";
  }

  bool dispatched = false;
  switch (id) {
    case ActionId::GitSwitchBranch:
      if (args.empty() || args[0].empty()) {
        MakeCompareMergeService().interactions().OpenBranchSwitchPicker();
        return {};
      }
      dispatched = git_operation_service_.SwitchBranch(root, args[0]);
      break;
    case ActionId::GitCreateBranch:
      if (args.empty() || args[0].empty()) {
        return "Usage: git-create-branch <name> [start-point]";
      }
      dispatched = git_operation_service_.CreateBranch(root, args[0],
                                                       args.size() > 1 ? args[1] : std::string{});
      break;
    case ActionId::GitFetch:
      dispatched = git_operation_service_.Fetch(root);
      break;
    case ActionId::GitPull:
      dispatched = git_operation_service_.Pull(root);
      break;
    case ActionId::GitPush:
      dispatched = git_operation_service_.Push(root, {}, false);
      break;
    case ActionId::GitPublishBranch: {
      const project::GitRepositoryBranchInfo branch = git_repository_service_.CurrentState().branch;
      if (branch.head_kind != project::GitHeadKind::Normal || branch.branch_name.empty()) {
        return "No branch to publish (detached or unborn HEAD)";
      }
      dispatched = git_operation_service_.Push(root, branch.branch_name, true);
      break;
    }
    case ActionId::GitAddRemote:
      if (args.empty() || args[0].empty()) {
        return "Usage: git-add-remote <url> [name]";
      }
      dispatched = git_operation_service_.AddRemote(root, args[0], args.size() > 1 ? args[1] : std::string{});
      break;
    case ActionId::GitSync:
      dispatched = git_operation_service_.Sync(root);
      break;
    case ActionId::GitStash:
      dispatched = git_operation_service_.Stash(root, args.empty() ? std::string{} : args[0], true);
      break;
    case ActionId::GitStashPop:
      dispatched = git_operation_service_.StashPop(root);
      break;
    case ActionId::GitInit:
      dispatched = git_operation_service_.Init(root);
      break;
    case ActionId::GitAcceptCurrent:
    case ActionId::GitAcceptIncoming: {
      std::filesystem::path target;
      if (!args.empty() && !args[0].empty()) {
        target = std::filesystem::path(args[0]);
        if (target.is_relative()) {
          target = root / target;
        }
      } else if (const MergeTabState* merge = ActiveMergeTab(); merge != nullptr) {
        target = merge->output_path;
      }
      target = target.lexically_normal();
      if (target.empty()) {
        return "No conflicted file to resolve: select one, or name it";
      }
      std::filesystem::path repository_root = root;
      std::string relative = target.lexically_relative(root).generic_string();
      const std::string target_text = target.generic_string();
      for (const GitSidebarEntry& entry : context_.current_project_state.sidebar.git.entries) {
        if (entry.conflicted && entry.path == target_text &&
            entry.path.size() > entry.relative_path.size() + 1) {
          repository_root = entry.path.substr(0, entry.path.size() - entry.relative_path.size() - 1);
          relative = entry.relative_path;
          break;
        }
      }
      if (relative.empty() || util::RelativeTextClimbsOut(relative)) {
        return "The file is outside the project";
      }
      dispatched = git_operation_service_.ResolveConflict(
          repository_root, std::move(relative),
          id == ActionId::GitAcceptCurrent ? project::GitConflictSide::Current
                                           : project::GitConflictSide::Incoming,
          [this, target]() {
            bool closed = true;
            for (std::size_t guard = 0; closed && guard < 64; ++guard) {
              closed = false;
              const auto& groups = context_.current_project_state.editor_groups;
              for (std::size_t g = 0; g < groups.size() && !closed; ++g) {
                for (std::size_t t = 0; t < groups[g].open_tabs.size(); ++t) {
                  const TabEntry& tab = groups[g].open_tabs[t];
                  if (tab.merge.has_value() && tab.merge->output_path.lexically_normal() == target) {
                    MakeEditorTabService().CloseGroupTab(g, t);
                    closed = true;
                    break;
                  }
                }
              }
            }
          });
      break;
    }
    default:
      return "Unsupported git operation";
  }

  return dispatched ? std::string{} : std::string("Git operation could not be started");
}

}
