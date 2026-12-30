#include "workspace/git/GitOperationService.h"

#include <algorithm>
#include <utility>

#include "project/GitStatusService.h"
#include "util/InvokeIfSet.h"
#include "util/PathMatch.h"

namespace microide::workspace {

namespace {

constexpr std::string_view kOutputChannelId = "git.operation";
constexpr std::string_view kOutputChannelLabel = "Git";

NotificationService::Tone ToneFor(const project::GitOperationOutcome outcome) {
  switch (outcome) {
    case project::GitOperationOutcome::Success:
    case project::GitOperationOutcome::NothingToDo:
      return NotificationService::Tone::Info;
    case project::GitOperationOutcome::NoUpstream:
    case project::GitOperationOutcome::NoRemote:
    case project::GitOperationOutcome::NonFastForward:
    case project::GitOperationOutcome::DirtyWorktree:
      return NotificationService::Tone::Warning;
    default:
      return NotificationService::Tone::Error;
  }
}

bool TouchesWorkingTree(const project::GitOperationOutcome outcome) {
  return outcome == project::GitOperationOutcome::Success ||
         outcome == project::GitOperationOutcome::Conflict;
}

std::optional<project::GitChange> RefusedAsChangedSince(const std::vector<GitOperationService::ConfirmedFile>& confirmed) {
  for (const GitOperationService::ConfirmedFile& file : confirmed) {
    const util::FileSignature now = util::StatFileSignature(file.path);
    if (now.exists != file.seen.exists || (now.exists && !now.SameStatAs(file.seen))) {
      return project::GitChange{.ok = false,
                                .reason = file.path.filename().string() + " changed after you confirmed; nothing was discarded"};
    }
  }
  return std::nullopt;
}

void PruneEmptyDirectoriesBelow(project::FileWriteGate& gate,
                                const std::filesystem::path& root,
                                std::filesystem::path directory) {
  const std::filesystem::path normalized_root = root.lexically_normal();
  std::error_code error;
  while (!directory.empty() && directory != normalized_root &&
         util::NormalizedPathEqualsOrWithin(directory, normalized_root)) {
    if (!std::filesystem::is_directory(directory, error) || error) {
      return;
    }
    if (!gate.ApplyTreeOp({.kind = project::FileWriteGate::TreeOp::Kind::Delete,
                           .path = directory,
                           .recursive = false})
             .ok) {
      return;
    }
    directory = directory.parent_path();
  }
}

}

GitOperationService::GitOperationService(project::ProjectBackgroundExecutor& background_executor)
    : background_executor_(background_executor) {}

void GitOperationService::SetCallbacks(Callbacks callbacks) {
  callbacks_ = std::move(callbacks);
}

void GitOperationService::SetCompletionWakeEvent(const std::uint32_t event_type) {
  completion_mailbox_.SetWakeChannel(event_type);
}

void GitOperationService::DrainCompletions() { completion_mailbox_.Drain(); }

void GitOperationService::QueueEntryChange(EntryChange change, EntryWork work) {
  background_executor_.Post(
      [this, launcher = ProjectLauncher(), change = std::move(change), work = std::move(work)]() mutable {
        std::optional<project::GitChange> refused = RefusedAsChangedSince(change.confirmed);
        project::GitChange result = refused.has_value() ? std::move(*refused) : work(change.repository_root, *launcher);
        completion_mailbox_.Post([this, change = std::move(change), result = std::move(result)] {
          PublishEntryChange(change, result);
        });
      });
}

void GitOperationService::PublishEntryChange(const EntryChange& change, const project::GitChange& result) {
  const bool in_front = !callbacks_.is_in_front || callbacks_.is_in_front(change.repository_root);
  if (!result.ok || !result.reason.empty()) {
    if (in_front) {
      change.report(result.ok ? result.reason : change.failure + ": " + result.reason);
    } else if (callbacks_.notify) {
      const std::string project =
          callbacks_.project_label ? " in " + callbacks_.project_label(change.repository_root) : std::string();
      callbacks_.notify({.tone = NotificationService::Tone::Error,
                         .message = result.ok ? result.reason + project : change.failure + project + ": " + result.reason});
    }
  }
  if (!result.ok) {
    return;
  }
  if (in_front) {
    change.changed();
  } else {
    util::InvokeIfSet(callbacks_.defer_to_project, change.repository_root);
  }
}

void GitOperationService::StageAll(EntryChange change) {
  QueueEntryChange(std::move(change), project::GitStageAll);
}

void GitOperationService::StagePath(EntryChange change, std::filesystem::path path) {
  QueueEntryChange(std::move(change), [path = std::move(path)](const auto& root, const auto& launcher) {
    return project::GitStagePath(root, launcher, path);
  });
}

void GitOperationService::UnstagePath(EntryChange change, std::filesystem::path path, const bool staged_rename) {
  QueueEntryChange(std::move(change), [path = std::move(path), staged_rename](const auto& root, const auto& launcher) {
    return project::GitUnstagePath(root, launcher, path, staged_rename);
  });
}

void GitOperationService::DiscardPath(EntryChange change, project::FileWriteGate& gate, DiscardedEntry entry) {
  QueueEntryChange(std::move(change), [&gate, entry = std::move(entry)](const auto& root, const auto& launcher) {
    if (!entry.trash.has_value()) {
      return entry.keeps_index ? project::GitDiscardUnstagedPath(root, launcher, entry.path)
                               : project::GitDiscardPath(root, launcher, entry.path, entry.staged_rename);
    }
    if (entry.unstage_first) {
      if (project::GitChange unstaged = project::GitUnstagePath(root, launcher, entry.path, false); !unstaged.ok) {
        return unstaged;
      }
    }
    project::FileWriteGate::TreeResult trashed = gate.ApplyTreeOp(*entry.trash);
    if (trashed.ok) {
      return project::GitChange{.ok = true, .reason = {}};
    }
    return project::GitChange{.ok = false,
                              .reason = trashed.error_message.empty() ? "it could not be moved to the trash"
                                                                      : std::move(trashed.error_message)};
  });
}

void GitOperationService::DiscardAll(EntryChange change, project::FileWriteGate& gate,
                                     std::vector<project::FileWriteGate::TreeOp> trash) {
  QueueEntryChange(std::move(change), [&gate, trash = std::move(trash)](const auto& root, const auto& launcher) {
    const auto failures = std::count_if(trash.begin(), trash.end(), [&gate](const auto& op) { return !gate.ApplyTreeOp(op).ok; });
    project::GitChange discarded = project::GitDiscardAll(root, launcher, false);
    if (!discarded.ok) {
      return discarded;
    }
    for (const project::FileWriteGate::TreeOp& op : trash) {
      PruneEmptyDirectoriesBelow(gate, root, op.path.parent_path());
    }
    if (failures > 0) {
      discarded.reason = "Discarded tracked changes; " + std::to_string(failures) +
                         (failures == 1 ? " untracked file could not be moved to the trash"
                                        : " untracked files could not be moved to the trash");
    }
    return discarded;
  });
}

bool GitOperationService::Dispatch(const std::filesystem::path& repository_root,
                                   std::string label,
                                   std::string success_message,
                                   std::function<project::GitOperationReport()> work,
                                   std::function<void()> on_success) {
  if (repository_root.empty()) {
    return false;
  }
  bool expected = false;
  if (!in_flight_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
    return false;
  }

  status_message_ = std::move(label);
  std::uint64_t generation = 0;
  {
    std::lock_guard lock(mutex_);
    generation = ++operation_generation_;
  }
  if (callbacks_.request_frame != nullptr) {
    callbacks_.request_frame();
  }

  background_executor_.Post([this, generation, repository_root, work = std::move(work),
                             success_message = std::move(success_message),
                             on_success = std::move(on_success)]() mutable {
    project::GitOperationReport report = work();
    completion_mailbox_.Post([this, generation, repository_root = std::move(repository_root),
                              success_message = std::move(success_message), report = std::move(report),
                              on_success = std::move(on_success)]() mutable {
      Publish(generation, repository_root, std::move(success_message), std::move(report), on_success);
    });
  });
  return true;
}

void GitOperationService::Publish(const std::uint64_t generation,
                                  const std::filesystem::path& repository_root,
                                  std::string success_message,
                                  project::GitOperationReport report,
                                  const std::function<void()>& on_success) {
  {
    std::lock_guard lock(mutex_);
    if (generation != operation_generation_) {
      return;
    }
  }
  status_message_.clear();
  in_flight_.store(false, std::memory_order_release);
  const bool in_front = !callbacks_.is_in_front || callbacks_.is_in_front(repository_root);

  const bool wrote_output = !report.output.empty() && callbacks_.append_output != nullptr;
  if (wrote_output) {
    callbacks_.append_output(kOutputChannelId, kOutputChannelLabel, report.output);
  }

  if (callbacks_.notify != nullptr) {
    std::string message = report.detail.empty() ? std::move(success_message)
                                                : std::move(report.detail);
    if (message.empty()) {
      message = "Git operation finished";
    }
    if (!in_front && callbacks_.project_label) {
      message += " in " + callbacks_.project_label(repository_root);
    }
    NotificationService::Request request{.tone = ToneFor(report.outcome),
                                         .message = std::move(message)};
    if (report.outcome == project::GitOperationOutcome::NoRemote) {
      request.actions.push_back(NotificationService::Action{.label = "Add Remote…", .id = ActionId::GitAddRemote});
    }
    if (wrote_output && !report.success()) {
      request.actions.push_back(DetailsAction(kOutputChannelId));
    }
    callbacks_.notify(std::move(request));
  }

  if (!in_front) {
    if ((report.success() || TouchesWorkingTree(report.outcome)) && callbacks_.defer_to_project) {
      callbacks_.defer_to_project(repository_root);
    }
    if (callbacks_.request_frame != nullptr) {
      callbacks_.request_frame();
    }
    return;
  }
  if (report.outcome == project::GitOperationOutcome::Success && on_success) {
    on_success();
  }
  if (report.success() || TouchesWorkingTree(report.outcome)) {
    if (callbacks_.request_git_refresh != nullptr) {
      callbacks_.request_git_refresh();
    }
    if (callbacks_.reload_open_buffers != nullptr) {
      callbacks_.reload_open_buffers();
    }
  }
  if (callbacks_.request_frame != nullptr) {
    callbacks_.request_frame();
  }
}

std::shared_ptr<const platform::ProcessLauncher> GitOperationService::ProjectLauncher() const {
  return project::SharedLauncherOrLocal(callbacks_.project_launcher);
}

bool GitOperationService::SwitchBranch(const std::filesystem::path& repository_root,
                                       std::string branch) {
  if (branch.empty()) {
    return false;
  }
  std::string success = "Switched to " + branch;
  return Dispatch(repository_root, "Switching branch…", std::move(success),
                  [repository_root, launcher = ProjectLauncher(),
                   branch = std::move(branch)]() {
                    return project::SwitchGitBranch(repository_root, *launcher, branch);
                  });
}

bool GitOperationService::CreateBranch(const std::filesystem::path& repository_root,
                                       std::string branch,
                                       std::string start_point) {
  if (branch.empty()) {
    return false;
  }
  std::string success = "Created and switched to " + branch;
  return Dispatch(repository_root, "Creating branch…", std::move(success),
                  [repository_root, launcher = ProjectLauncher(), branch = std::move(branch),
                   start_point = std::move(start_point)]() {
                    return project::CreateGitBranch(repository_root, *launcher, branch,
                                                    start_point);
                  });
}

bool GitOperationService::Fetch(const std::filesystem::path& repository_root) {
  return Dispatch(repository_root, "Fetching…", "Fetched from remote",
                  [repository_root, launcher = ProjectLauncher()]() {
                    return project::RunGitRemoteOperation(
                        repository_root, *launcher, project::GitRemoteOperationKind::Fetch);
                  });
}

bool GitOperationService::Pull(const std::filesystem::path& repository_root) {
  return Dispatch(repository_root, "Pulling…", "Pulled from remote",
                  [repository_root, launcher = ProjectLauncher()]() {
                    return project::RunGitRemoteOperation(
                        repository_root, *launcher, project::GitRemoteOperationKind::Pull);
                  });
}

bool GitOperationService::Push(const std::filesystem::path& repository_root,
                               std::string branch,
                               const bool set_upstream) {
  if (set_upstream && branch.empty()) {
    return false;
  }
  const std::string success = set_upstream ? "Published " + branch : "Pushed to remote";
  return Dispatch(repository_root, set_upstream ? "Publishing branch…" : "Pushing…", success,
                  [repository_root, launcher = ProjectLauncher(), branch = std::move(branch),
                   set_upstream]() {
                    return project::RunGitRemoteOperation(
                        repository_root, *launcher, project::GitRemoteOperationKind::Push, branch,
                        set_upstream);
                  });
}

bool GitOperationService::Sync(const std::filesystem::path& repository_root) {
  return Dispatch(repository_root, "Syncing…", "Synced with remote",
                  [repository_root, launcher = ProjectLauncher()]() {
    project::GitOperationReport pull = project::RunGitRemoteOperation(
        repository_root, *launcher, project::GitRemoteOperationKind::Pull);
    if (!pull.success()) {
      return pull;
    }
    project::GitOperationReport push = project::RunGitRemoteOperation(
        repository_root, *launcher, project::GitRemoteOperationKind::Push);
    if (!pull.output.empty()) {
      if (!push.output.empty()) {
        push.output.insert(0, pull.output + "\n");
      } else {
        push.output = pull.output;
      }
    }
    return push;
  });
}

bool GitOperationService::AddRemote(const std::filesystem::path& repository_root, std::string url,
                                    std::string name) {
  if (url.empty()) {
    return false;
  }
  if (name.empty()) {
    name = project::kDefaultGitRemoteName;
  }
  std::string success = "Added remote " + name;
  return Dispatch(repository_root, "Adding remote…", std::move(success),
                  [repository_root, launcher = ProjectLauncher(), url = std::move(url), name = std::move(name)]() {
                    return project::AddGitRemote(repository_root, *launcher, name, url);
                  });
}

bool GitOperationService::Stash(const std::filesystem::path& repository_root,
                                std::string message,
                                const bool include_untracked) {
  return Dispatch(repository_root, "Stashing…", "Stashed local changes",
                  [repository_root, launcher = ProjectLauncher(),
                   message = std::move(message), include_untracked]() {
                    return project::StashGitChanges(repository_root, *launcher, message,
                                                    include_untracked);
                  });
}

bool GitOperationService::StashPop(const std::filesystem::path& repository_root) {
  return Dispatch(repository_root, "Popping stash…", "Restored stashed changes",
                  [repository_root, launcher = ProjectLauncher()]() {
                    return project::PopGitStash(repository_root, *launcher);
                  });
}

bool GitOperationService::Init(const std::filesystem::path& folder) {
  return Dispatch(folder, "Initializing repository…", "Initialized a git repository",
                  [folder, launcher = ProjectLauncher()]() { return project::InitGitRepository(folder, *launcher); });
}

bool GitOperationService::ResolveConflict(const std::filesystem::path& repository_root,
                                          std::string relative_path,
                                          const project::GitConflictSide side,
                                          std::function<void()> resolved) {
  const bool current = side == project::GitConflictSide::Current;
  std::string success = (current ? "Kept the local version of " : "Took the remote version of ") +
                        relative_path;
  return Dispatch(repository_root, "Resolving conflict…", std::move(success),
                  [repository_root, launcher = ProjectLauncher(),
                   relative_path = std::move(relative_path), side]() {
                    return project::ResolveGitConflictWithSide(repository_root, *launcher,
                                                               relative_path, side);
                  },
                  std::move(resolved));
}

}
