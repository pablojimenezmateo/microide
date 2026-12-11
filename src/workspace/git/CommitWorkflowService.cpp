#include "workspace/git/CommitWorkflowService.h"

#include <utility>

#include "project/CommitWorkflowChecks.h"
#include "project/GitCommitExecutor.h"
#include "workspace/git/GitRepositoryService.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {
namespace {

constexpr std::string_view kHookOutputChannelId = "git.commit";

void SetBodyText(editor::TextViewport& viewport, std::string_view text) {
  viewport.LoadContent(text);
}

std::string ResultFeedback(const project::CommitOperationResult& result) {
  if (!result.detail.empty()) {
    return result.detail;
  }
  switch (result.category) {
    case project::CommitOperationResultCategory::Success:
      return "Commit created";
    case project::CommitOperationResultCategory::HookFailed:
      return "Commit hook failed";
    case project::CommitOperationResultCategory::AuthFailed:
      return "Commit author or signing is not configured";
    case project::CommitOperationResultCategory::RepoLocked:
      return "Git repository is locked";
    case project::CommitOperationResultCategory::Conflict:
      return "Commit failed due to conflicts";
    case project::CommitOperationResultCategory::DirtyWorktree:
      return "Nothing to commit";
    case project::CommitOperationResultCategory::RefreshFailedAfterSuccess:
      return "Commit succeeded, but repository refresh failed";
    default:
      return "Commit failed";
  }
}

NotificationService::Tone ResultTone(project::CommitOperationResultCategory category) {
  switch (category) {
    case project::CommitOperationResultCategory::Success:
      return NotificationService::Tone::Info;
    case project::CommitOperationResultCategory::HookFailed:
    case project::CommitOperationResultCategory::DirtyWorktree:
    case project::CommitOperationResultCategory::RefreshFailedAfterSuccess:
      return NotificationService::Tone::Warning;
    case project::CommitOperationResultCategory::AuthFailed:
    case project::CommitOperationResultCategory::RepoLocked:
    case project::CommitOperationResultCategory::Conflict:
      return NotificationService::Tone::Error;
    default:
      return NotificationService::Tone::Error;
  }
}

}

CommitWorkflowService::CommitWorkflowService(
    project::ProjectBackgroundExecutor& background_executor,
    GitRepositoryService& git_repository_service)
    : background_executor_(background_executor),
      git_repository_service_(git_repository_service) {}

void CommitWorkflowService::SetCallbacks(Callbacks callbacks) {
  std::lock_guard lock(mutex_);
  callbacks_ = std::move(callbacks);
}

project::CommitDraftContext CommitWorkflowService::CurrentDraftContext() const {
  const project::GitRepositoryState repository_state = git_repository_service_.CurrentState();
  return project::CommitDraftContext{
      .head_oid = repository_state.branch.head_oid,
      .branch_name = repository_state.branch.branch_name,
  };
}

void CommitWorkflowService::RestorePersistedDraft(
    CommitWorkflowState& state,
    const PersistedCommitDraftState& persisted) {
  const project::CommitDraftContext context = CurrentDraftContext();
  if (persisted.head_oid != context.head_oid || persisted.branch_name != context.branch_name) {
    return;
  }
  state.subject.SetText(persisted.subject);
  SetBodyText(state.body, persisted.body);
  state.draft_context = context;
  state.draft_restored = true;
}

const platform::ProcessLauncher& CommitWorkflowService::ProjectLauncher() const {
  return platform::LauncherOrLocal(callbacks_.project_launcher ? callbacks_.project_launcher()
                                                                 : nullptr);
}

void CommitWorkflowService::RefreshDerivedState(CommitWorkflowState& state,
                                                const bool run_blocking_conflict_scan) {
  const project::GitRepositoryState repository_state = git_repository_service_.CurrentState();
  if (state.staged_summary_generation != repository_state.generation) {
    state.staged_summary = project::BuildCommitStagedSummary(repository_state, ProjectLauncher());
    state.staged_summary_generation = repository_state.generation;
    if (state.staged_summary.file_count == 0) {
      state.staged_summary_line = "Nothing staged";
    } else {
      state.staged_summary_line =
          std::to_string(state.staged_summary.file_count) + " staged file(s), +" +
          std::to_string(state.staged_summary.added_lines) + "/-" +
          std::to_string(state.staged_summary.deleted_lines);
    }
  }
  state.checks = project::RunCommitPreChecks(
      repository_state, ProjectLauncher(), state.subject.text(), state.BodyText(),
      state.acknowledged_warning_ids, &state.staged_summary, run_blocking_conflict_scan);
  if (callbacks_.request_frame != nullptr) {
    callbacks_.request_frame();
  }
}

void CommitWorkflowService::Open(CommitWorkflowState& state) {
  state.open = true;
  state.pending_confirmation = CommitWorkflowPendingConfirmation::None;
  state.operation_in_flight = false;
  state.acknowledged_warning_ids.clear();
  state.status_message.clear();
  state.last_hook_output.clear();
  state.focus_field = CommitWorkflowFocusField::Subject;
  state.body.SetPlaceholderText("Commit body (optional)");

  if (state.loaded_persisted_draft.has_value()) {
    RestorePersistedDraft(state, *state.loaded_persisted_draft);
    state.loaded_persisted_draft.reset();
  } else if (callbacks_.load_persisted_commit_draft != nullptr) {
    if (const auto persisted = callbacks_.load_persisted_commit_draft()) {
      RestorePersistedDraft(state, *persisted);
    }
  }

  state.draft_context = CurrentDraftContext();
  RefreshDerivedState(state);
  if (callbacks_.request_frame != nullptr) {
    callbacks_.request_frame();
  }
}

void CommitWorkflowService::Close(CommitWorkflowState& state) {
  if (state.open && callbacks_.persist_commit_draft != nullptr &&
      (!state.subject.text().empty() || !state.BodyText().empty())) {
    callbacks_.persist_commit_draft();
  }
  state.open = false;
  state.pending_confirmation = CommitWorkflowPendingConfirmation::None;
  state.operation_in_flight = false;
  if (callbacks_.request_frame != nullptr) {
    callbacks_.request_frame();
  }
}

void CommitWorkflowService::OnDraftEdited(CommitWorkflowState& state) {
  state.draft_restored = false;
  state.draft_context = CurrentDraftContext();
  RefreshDerivedState(state);
  if (callbacks_.persist_commit_draft != nullptr) {
    callbacks_.persist_commit_draft();
  }
}

bool CommitWorkflowService::CanExecuteCommit(const CommitWorkflowState& state) const {
  return state.open && !state.operation_in_flight && state.staged_summary.file_count > 0 &&
         project::CommitPreChecksAllowExecution(state.checks, state.acknowledged_warning_ids);
}

void CommitWorkflowService::ReportRefusal(std::string message) const {
  if (message.empty()) {
    return;
  }
  if (callbacks_.set_command_feedback != nullptr) {
    callbacks_.set_command_feedback(message);
  }
  if (callbacks_.notify != nullptr) {
    callbacks_.notify({.tone = NotificationService::Tone::Warning, .message = std::move(message)});
  }
}

bool CommitWorkflowService::RequestCommit(CommitWorkflowState& state,
                                          const project::CommitOperationKind operation) {
  return RequestCommitImpl(state, operation, true);
}

bool CommitWorkflowService::RequestCommitImpl(CommitWorkflowState& state,
                                              const project::CommitOperationKind operation,
                                              const bool may_wait_for_refresh) {
  if (!state.open || state.operation_in_flight) {
    return false;
  }
  if (may_wait_for_refresh && callbacks_.request_git_refresh != nullptr &&
      (git_repository_service_.CurrentSummary().stale || git_repository_service_.IsRefreshing())) {
    {
      std::lock_guard lock(mutex_);
      pre_commit_refresh_watch_ = git_repository_service_.CurrentRefreshGeneration() + 1;
      commit_waiting_for_refresh_ = operation;
    }
    callbacks_.request_git_refresh();
    return true;
  }
  RefreshDerivedState(state, true);
  for (const project::CommitPreCheck& check : state.checks) {
    if (check.severity == project::CommitPreCheckSeverity::Blocking) {
      ReportRefusal(check.message);
      return false;
    }
  }
  if (!state.open || state.operation_in_flight || state.staged_summary.file_count == 0) {
    if (state.staged_summary.file_count == 0) {
      ReportRefusal("Nothing staged");
    }
    return false;
  }
  if (!CanExecuteCommit(state)) {
    std::string summary;
    for (const project::CommitPreCheck& check : state.checks) {
      if (check.severity != project::CommitPreCheckSeverity::Warning ||
          state.acknowledged_warning_ids.count(check.id) != 0) {
        continue;
      }
      if (!summary.empty()) {
        summary += "\n";
      }
      summary += check.message;
    }
    if (summary.empty()) {
      ReportRefusal("Commit is not available right now");
      return false;
    }
    state.pending_operation = operation;
    state.pending_confirmation = CommitWorkflowPendingConfirmation::Warnings;
    if (callbacks_.open_commit_warning_confirmation != nullptr) {
      callbacks_.open_commit_warning_confirmation(std::move(summary));
    }
    return true;
  }

  if (operation == project::CommitOperationKind::Amend ||
      operation == project::CommitOperationKind::NoVerify) {
    state.pending_confirmation = operation == project::CommitOperationKind::Amend
                                   ? CommitWorkflowPendingConfirmation::Amend
                                   : CommitWorkflowPendingConfirmation::NoVerify;
    if (callbacks_.open_commit_confirmation != nullptr) {
      callbacks_.open_commit_confirmation(operation);
    }
    return true;
  }

  DispatchCommit(state, operation);
  return true;
}

bool CommitWorkflowService::ConfirmPendingOperation(CommitWorkflowState& state) {
  if (state.pending_confirmation == CommitWorkflowPendingConfirmation::None) {
    return false;
  }
  if (state.pending_confirmation == CommitWorkflowPendingConfirmation::Warnings) {
    const project::CommitOperationKind operation = state.pending_operation;
    state.pending_confirmation = CommitWorkflowPendingConfirmation::None;
    for (const project::CommitPreCheck& check : state.checks) {
      if (check.severity == project::CommitPreCheckSeverity::Warning) {
        state.acknowledged_warning_ids.insert(check.id);
      }
    }
    return RequestCommit(state, operation);
  }
  const project::CommitOperationKind operation =
      state.pending_confirmation == CommitWorkflowPendingConfirmation::Amend
          ? project::CommitOperationKind::Amend
          : project::CommitOperationKind::NoVerify;
  state.pending_confirmation = CommitWorkflowPendingConfirmation::None;
  DispatchCommit(state, operation);
  return true;
}

void CommitWorkflowService::CancelPendingConfirmation(CommitWorkflowState& state) {
  state.pending_confirmation = CommitWorkflowPendingConfirmation::None;
}

void CommitWorkflowService::DispatchCommit(CommitWorkflowState& state,
                                           const project::CommitOperationKind operation) {
  const project::GitRepositoryState repository_state = git_repository_service_.CurrentState();
  if (repository_state.repository_root.empty() || !repository_state.repo_available) {
    return;
  }

  const std::string subject = state.subject.text();
  const std::string body = state.BodyText();
  const std::uint64_t repository_generation = repository_state.generation;
  state.operation_in_flight = true;
  state.status_message = "Committing\xE2\x80\xA6";

  std::uint64_t captured_generation = 0;
  {
    std::lock_guard lock(mutex_);
    captured_generation = ++operation_generation_;
    post_commit_refresh_watch_ = 0;
  }
  state.in_flight_claim_ = CommitOperationClaim(this, captured_generation);
  std::filesystem::path project_root =
      callbacks_.front_project_root ? callbacks_.front_project_root() : std::filesystem::path();
  background_executor_.PostDurable([this, &state, operation, subject, body, repository_generation,
                             captured_generation, project_root = std::move(project_root),
                             repository_root = repository_state.repository_root,
                             launcher = &ProjectLauncher()]() {
    project::CommitOperationResult result =
        project::ExecuteGitCommit(repository_root, *launcher, subject, body, operation);
    completion_mailbox_.Post([this, &state, operation, repository_generation, captured_generation,
                              project_root, result = std::move(result)]() mutable {
      std::lock_guard completion_lock(mutex_);
      if (captured_generation != operation_generation_) {
        return;
      }
      CommitWorkflowState* target =
          callbacks_.state_for_project ? callbacks_.state_for_project(project_root) : &state;
      if (target == nullptr || !target->in_flight_claim_.Holds(this, captured_generation)) {
        return;
      }
      target->in_flight_claim_.Release();
      PublishResult(*target, project_root, std::move(result), operation, repository_generation);
    });
  });
}

void CommitWorkflowService::AbandonOperation(const std::uint64_t generation) {
  std::lock_guard lock(mutex_);
  if (generation != 0 && generation == operation_generation_) {
    ++operation_generation_;
  }
}

void CommitWorkflowService::SetCompletionWakeEvent(std::uint32_t event_type) {
  completion_mailbox_.SetWakeChannel(event_type);
}

void CommitWorkflowService::DrainCompletions() { completion_mailbox_.Drain(); }

void CommitWorkflowService::PublishResult(CommitWorkflowState& state,
                                          const std::filesystem::path& project_root,
                                          project::CommitOperationResult result,
                                          const project::CommitOperationKind operation,
                                          const std::uint64_t repository_generation) {
  (void)operation;
  const bool in_front = !callbacks_.is_in_front || callbacks_.is_in_front(project_root);
  state.operation_in_flight = false;
  state.last_result_category = result.category;
  state.last_hook_output = result.hook_output;
  state.status_message = ResultFeedback(result);

  const bool wrote_hook_output = !result.hook_output.empty() && callbacks_.append_output != nullptr;
  if (wrote_hook_output) {
    callbacks_.append_output(kHookOutputChannelId, "Git Commit", result.hook_output);
  }

  if (result.category == project::CommitOperationResultCategory::Success) {
    if (callbacks_.clear_persisted_commit_draft != nullptr) {
      callbacks_.clear_persisted_commit_draft(state);
    }
    state.subject.SetText({});
    SetBodyText(state.body, {});
    state.acknowledged_warning_ids.clear();
    state.draft_restored = false;
    git_repository_service_.MarkStale();
    if (!in_front) {
      util::InvokeIfSet(callbacks_.defer_to_project, project_root);
    } else if (callbacks_.request_git_refresh != nullptr) {
      post_commit_refresh_watch_ = git_repository_service_.CurrentRefreshGeneration() + 1;
      callbacks_.request_git_refresh();
    }
    (void)repository_generation;
    Close(state);
  }

  RefreshDerivedState(state);
  if (in_front && callbacks_.set_command_feedback != nullptr) {
    callbacks_.set_command_feedback(state.status_message);
  }
  if (callbacks_.notify != nullptr) {
    NotificationService::Request request{
        .tone = ResultTone(result.category),
        .message = in_front || !callbacks_.project_label
                       ? state.status_message
                       : state.status_message + " in " + callbacks_.project_label(project_root)};
    if (wrote_hook_output) {
      request.actions.push_back(DetailsAction(kHookOutputChannelId));
    }
    callbacks_.notify(std::move(request));
  }
}

void CommitWorkflowService::NoteGitRefreshOutcome(CommitWorkflowState& state,
                                                  const std::uint64_t snapshot_generation,
                                                  const std::string_view refresh_error) {
  std::optional<project::CommitOperationKind> waiting;
  {
    std::lock_guard lock(mutex_);
    if (pre_commit_refresh_watch_ != 0 && snapshot_generation >= pre_commit_refresh_watch_) {
      pre_commit_refresh_watch_ = 0;
      waiting = commit_waiting_for_refresh_;
    }
  }
  if (waiting.has_value()) {
    (void)RequestCommitImpl(state, *waiting, false);
  }
  std::lock_guard lock(mutex_);
  if (post_commit_refresh_watch_ == 0 || snapshot_generation < post_commit_refresh_watch_) {
    return;
  }
  post_commit_refresh_watch_ = 0;
  if (refresh_error.empty()) {
    return;
  }

  project::CommitOperationResult result;
  result.category = project::CommitOperationResultCategory::RefreshFailedAfterSuccess;
  std::string message = ResultFeedback(result);
  message += ": ";
  message += refresh_error;

  if (callbacks_.set_command_feedback != nullptr) {
    callbacks_.set_command_feedback(message);
  }
  if (callbacks_.notify != nullptr) {
    callbacks_.notify({.tone = ResultTone(result.category), .message = std::move(message)});
  }
}

}
