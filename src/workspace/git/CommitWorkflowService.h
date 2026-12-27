#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

#include "platform/ProcessLauncher.h"
#include "project/CommitWorkflowTypes.h"
#include "project/ProjectBackgroundExecutor.h"
#include "project/ProjectLocality.h"
#include "util/MainThreadMailbox.h"
#include "workspace/git/CommitWorkflowPersistence.h"
#include "workspace/git/CommitWorkflowState.h"
#include "workspace/services/NotificationService.h"

namespace microide::workspace {

class GitRepositoryService;

class CommitWorkflowService {
 public:
  struct Callbacks {
    std::function<std::shared_ptr<const platform::ProcessLauncher>()> project_launcher;
    std::function<void()> request_git_refresh;
    std::function<void(std::string_view channel_id, std::string_view label, std::string line)>
        append_output;
    std::function<void(std::string_view)> set_command_feedback;
    std::function<void(NotificationService::Request)> notify;
    std::function<void()> persist_commit_draft;
    std::function<void(CommitWorkflowState& state)> clear_persisted_commit_draft;
    std::function<void(const std::filesystem::path& path, std::string_view left_ref,
                       std::string_view left_label)>
        open_staged_diff;
    std::function<void(project::CommitOperationKind)> open_commit_confirmation;
    std::function<void(std::string)> open_commit_warning_confirmation;
    std::function<void()> request_frame;
    std::function<bool(const std::filesystem::path& project_root)> is_in_front;
    std::function<std::string(const std::filesystem::path& project_root)> project_label;
    std::function<void(const std::filesystem::path& project_root)> defer_to_project;
    std::function<std::filesystem::path()> front_project_root;
    std::function<CommitWorkflowState*(const std::filesystem::path& project_root)> state_for_project;
  };

  explicit CommitWorkflowService(project::ProjectBackgroundExecutor& background_executor,
                                 GitRepositoryService& git_repository_service);

  void SetCallbacks(Callbacks callbacks);

  void SetCompletionWakeEvent(std::uint32_t event_type);
  void DrainCompletions();

  int PendingCompletionCount() const { return completion_mailbox_.PendingCount(); }

  void Open(CommitWorkflowState& state);
  void Close(CommitWorkflowState& state);
  void RefreshDerivedState(CommitWorkflowState& state, bool run_blocking_conflict_scan = false,
                           project::CommitOperationKind operation = project::CommitOperationKind::Create);

  std::shared_ptr<const platform::ProcessLauncher> ProjectLauncher() const;
  void OnDraftEdited(CommitWorkflowState& state);
  bool RequestCommit(CommitWorkflowState& state, project::CommitOperationKind operation);
  bool ConfirmPendingOperation(CommitWorkflowState& state);
  void CancelPendingConfirmation(CommitWorkflowState& state);
  bool CanExecuteCommit(const CommitWorkflowState& state,
                        project::CommitOperationKind operation = project::CommitOperationKind::Create) const;
  void RestorePersistedDraft(CommitWorkflowState& state,
                             const PersistedCommitDraftState& persisted);

  void AbandonOperation(std::uint64_t generation);

  void NoteGitRefreshOutcome(CommitWorkflowState& state, std::uint64_t snapshot_generation,
                             std::string_view refresh_error);

 private:
  bool RequestCommitImpl(CommitWorkflowState& state, project::CommitOperationKind operation,
                         bool may_wait_for_refresh);
  void ReportRefusal(std::string message) const;
  void DispatchCommit(CommitWorkflowState& state, project::CommitOperationKind operation);
  struct CommittedText {
    std::string subject;
    std::string body;
  };
  void PublishResult(CommitWorkflowState& state, const std::filesystem::path& project_root,
                     const CommittedText& committed, const project::CommitOperationResult& result);
  bool TakeRunningOperation(std::uint64_t generation);
  void FinishCommittedDraft(CommitWorkflowState& state, const CommittedText& committed);
  project::CommitDraftContext CurrentDraftContext() const;

  project::ProjectBackgroundExecutor& background_executor_;
  GitRepositoryService& git_repository_service_;
  Callbacks callbacks_;
  mutable std::mutex mutex_;
  std::uint64_t operation_generation_ = 0;
  std::unordered_set<std::uint64_t> running_operations_;
  util::MainThreadMailbox completion_mailbox_;
};

}
