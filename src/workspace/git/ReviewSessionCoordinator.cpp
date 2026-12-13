#include "workspace/git/ReviewSessionCoordinator.h"

#include "project/GitWorkingTreeSnapshot.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "project/GitCompareService.h"
#include "project/GitStatusService.h"
#include "util/PathMatch.h"
#include "workspace/git/ReviewTabPlan.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {

namespace {

std::string DisplayPath(const std::filesystem::path& path, const std::filesystem::path& root) {
  if (std::optional<std::string> relative = util::RelativePathWithin(path, root)) {
    return std::move(*relative);
  }
  return path.generic_string();
}

std::string BuildReviewSummary(std::string_view verb,
                               const ReviewTabPlan& plan,
                               const std::vector<std::filesystem::path>& opened,
                               std::size_t not_opened,
                               std::string_view empty_message,
                               const std::filesystem::path& root) {
  std::string message(verb);
  if (opened.empty() && plan.reused.empty()) {
    message += ": ";
    message.append(empty_message);
    return message;
  }
  message += ": opened " + std::to_string(opened.size());
  message += ", reused " + std::to_string(plan.reused.size());
  message += ", closed " + std::to_string(plan.to_close.size());
  if (!plan.kept_dirty.empty()) {
    message += ", kept " + std::to_string(plan.kept_dirty.size()) + " dirty";
  }
  if (not_opened > 0) {
    message += ", " + std::to_string(not_opened) + " more not opened (review cap reached)";
  }

  bool first = true;
  const auto append_file = [&](const std::filesystem::path& path) {
    message += first ? " — " : ", ";
    first = false;
    message += DisplayPath(path, root);
  };
  for (const std::filesystem::path& path : opened) {
    append_file(path);
  }
  for (const std::filesystem::path& path : plan.reused) {
    append_file(path);
  }
  return message;
}

}

ReviewSessionCoordinator::ReviewSessionCoordinator(ProjectWorkspaceState& state,
                                                   CompareMergeService compare_merge,
                                                   Operations operations)
    : state_(state), compare_merge_(std::move(compare_merge)), operations_(std::move(operations)) {}

ReviewOpenOutcome ReviewSessionCoordinator::RunReviewSession(
    std::string_view verb,
    const std::vector<std::filesystem::path>& targets,
    const std::function<std::optional<std::filesystem::path>(const TabEntry&)>& scoped_path_of,
    const std::function<bool(const std::filesystem::path&)>& open_one,
    std::string_view empty_message) {
  util::InvokeIfSet(operations_.show_git_sidebar);

  const std::vector<TabEntry>& tabs = state_.focused_group().open_tabs;
  std::vector<ReviewTabRef> existing;
  existing.reserve(tabs.size());
  for (std::size_t i = 0; i < tabs.size(); ++i) {
    std::optional<std::filesystem::path> scoped = scoped_path_of(tabs[i]);
    if (!scoped.has_value()) {
      continue;
    }
    const bool dirty = operations_.tab_is_dirty && operations_.tab_is_dirty(i);
    existing.push_back(ReviewTabRef{std::move(*scoped), i, dirty});
  }

  const ReviewTabPlan plan = ComputeReviewTabPlan(existing, targets);

  if (!plan.to_close.empty() && operations_.request_close_tabs) {
    operations_.request_close_tabs(plan.to_close);
  }

  std::vector<std::filesystem::path> opened;
  const std::size_t open_budget =
      std::min(plan.to_open.size(), kMaxReviewSessionOpenTabs);
  opened.reserve(open_budget);

  std::size_t attempted = 0;
  for (const std::filesystem::path& path : plan.to_open) {
    if (attempted >= kMaxReviewSessionOpenTabs) {
      break;
    }
    ++attempted;
    if (open_one(path)) {
      opened.push_back(path);
    }
  }
  const std::size_t not_opened = plan.to_open.size() - attempted;

  if (!targets.empty() && operations_.activate_tab) {
    const std::filesystem::path first = targets.front().lexically_normal();
    const std::filesystem::path first_of_opened = opened.empty() ? std::filesystem::path{} : opened.front().lexically_normal();
    const std::vector<TabEntry>& now_open = state_.focused_group().open_tabs;
    std::optional<std::size_t> first_opened;
    std::optional<std::size_t> first_target;
    for (std::size_t i = 0; i < now_open.size() && !first_target.has_value(); ++i) {
      const std::optional<std::filesystem::path> scoped = scoped_path_of(now_open[i]);
      if (!scoped.has_value()) {
        continue;
      }
      const std::filesystem::path normal = scoped->lexically_normal();
      if (normal == first) {
        first_target = i;
      } else if (!first_opened.has_value() && !first_of_opened.empty() && normal == first_of_opened) {
        first_opened = i;
      }
    }
    if (const std::optional<std::size_t> shown = first_target.has_value() ? first_target : first_opened;
        shown.has_value()) {
      operations_.activate_tab(*shown);
    }
  }

  ReviewOpenOutcome outcome;
  outcome.ok = true;
  outcome.message =
      BuildReviewSummary(verb, plan, opened, not_opened, empty_message, state_.root);
  return outcome;
}

ReviewOpenOutcome ReviewSessionCoordinator::Dispatch(
    std::function<void()> gather,
    std::function<ReviewOpenOutcome(ReviewSessionCoordinator&)> apply) {
  if (!operations_.run_off_shell_thread) {
    gather();
    return apply(*this);
  }
  operations_.run_off_shell_thread(
      std::move(gather),
      [state = &state_, compare_merge = compare_merge_, operations = operations_,
       apply = std::move(apply)]() {
        ReviewSessionCoordinator coordinator(*state, compare_merge, operations);
        ReviewOpenOutcome outcome = apply(coordinator);
        util::InvokeIfSet(operations.report_outcome, std::move(outcome));
      });
  return ReviewOpenOutcome{.ok = true, .message = {}, .pending = true};
}

namespace {

std::vector<std::filesystem::path> PrefetchSet(const std::vector<std::filesystem::path>& targets) {
  const std::size_t count =
      std::min(targets.size(), ReviewSessionCoordinator::kMaxReviewSessionOpenTabs * 2);
  return {targets.begin(), targets.begin() + static_cast<std::ptrdiff_t>(count)};
}

struct Gathered {
  std::optional<std::vector<std::filesystem::path>> targets;
  project::GitRevisionBlobCache prefetched;
  std::string ref;
  std::string label;
  std::string error;
  ReviewFileList review_files;
};

}

ReviewOpenOutcome ReviewSessionCoordinator::OpenConflictReview() {
  const std::filesystem::path root = state_.root;
  const platform::ProcessLauncher* launcher = &state_.launcher();
  auto gathered = std::make_shared<Gathered>();
  return Dispatch(
      [root, launcher, gathered] {
        const std::optional<std::vector<project::GitWorkingTreeEntry>> entries =
            project::CollectGitWorkingTreeEntries(root, *launcher);
        if (!entries.has_value()) {
          return;
        }
        std::vector<std::filesystem::path> targets;
        for (const project::GitWorkingTreeEntry& entry : *entries) {
          if (entry.conflicted) {
            targets.push_back((root / entry.relative_path).lexically_normal());
          }
        }
        gathered->prefetched.Prefetch(root, *launcher, {":1", ":2", ":3"}, PrefetchSet(targets));
        gathered->targets = std::move(targets);
      },
      [gathered](ReviewSessionCoordinator& self) -> ReviewOpenOutcome {
        if (!gathered->targets.has_value()) {
          return ReviewOpenOutcome{.ok = false,
                                   .message = "Could not read the working tree from git"};
        }
        return self.RunReviewSession(
            "review-conflicts", *gathered->targets,
            [](const TabEntry& tab) -> std::optional<std::filesystem::path> {
              if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value() &&
                  tab.merge->incoming_path == tab.merge->output_path &&
                  tab.merge->current_path == tab.merge->output_path) {
                return tab.merge->output_path;
              }
              return std::nullopt;
            },
            [&self, gathered](const std::filesystem::path& path) {
              return self.compare_merge_.diff_tabs().OpenGitConflictMerge(path, &gathered->prefetched);
            },
            "no merge conflicts");
      });
}

ReviewOpenOutcome ReviewSessionCoordinator::OpenBranchReview(const std::string& ref_arg) {
  const std::filesystem::path root = state_.root;
  const platform::ProcessLauncher* launcher = &state_.launcher();
  auto gathered = std::make_shared<Gathered>();
  return Dispatch(
      [root, launcher, gathered, ref_arg] {
        gathered->ref = ref_arg;
        gathered->label = ref_arg;
        if (ref_arg.empty() || ref_arg == "origin") {
          const std::optional<project::GitBranchReference> base =
              project::ResolveGitBaseReference(root, *launcher);
          if (!base.has_value()) {
            gathered->error = "review-branch: no base branch found (pass an explicit ref)";
            return;
          }
          gathered->ref = base->ref;
          gathered->label = base->label;
        }
        std::vector<std::filesystem::path> targets;
        for (const project::GitBranchFileEntry& entry :
             project::CollectGitWorkingTreeDiffFiles(root, *launcher, gathered->ref)) {
          targets.push_back((root / entry.relative_path).lexically_normal());
        }
        gathered->targets = std::move(targets);
      },
      [gathered](ReviewSessionCoordinator& self) -> ReviewOpenOutcome {
        if (!gathered->error.empty()) {
          return ReviewOpenOutcome{.ok = false, .message = gathered->error};
        }
        const std::string ref = gathered->ref;
        const std::string label = gathered->label;
        return self.RunReviewSession(
            "review-branch " + label, gathered->targets.value_or(std::vector<std::filesystem::path>{}),
            [ref](const TabEntry& tab) -> std::optional<std::filesystem::path> {
              if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
                  tab.compare->commit_hash == ref && tab.compare->right_ref == "WORKTREE") {
                return tab.compare->path;
              }
              return std::nullopt;
            },
            [&self, gathered, ref, label](const std::filesystem::path& path) {
              return self.compare_merge_.diff_tabs().OpenWorkingTreeComparison(
                  path, ref, label, DiffTabCoordinator::TabOpening::Background);
            },
            "no differences");
      });
}

ReviewOpenOutcome ReviewSessionCoordinator::OpenCommitReview(const std::string& ref_arg) {
  const std::filesystem::path root = state_.root;
  const platform::ProcessLauncher* launcher = &state_.launcher();
  const std::string ref = ref_arg.empty() ? std::string("HEAD") : ref_arg;
  const std::string left_ref = ref + "~1";
  const std::string right_ref = ref;
  auto gathered = std::make_shared<Gathered>();
  return Dispatch(
      [root, launcher, gathered, ref, left_ref, right_ref] {
        std::vector<std::filesystem::path> changed = project::CollectGitCommitChangedFiles(root, *launcher, ref);
        std::vector<std::filesystem::path> targets;
        targets.reserve(changed.size());
        for (const std::filesystem::path& relative : changed) {
          targets.push_back((root / relative).lexically_normal());
        }
        gathered->targets = std::move(targets);
        gathered->review_files = ReviewFileList(std::move(changed));
      },
      [gathered, ref, left_ref, right_ref](ReviewSessionCoordinator& self) -> ReviewOpenOutcome {
        return self.RunReviewSession(
            "review-commit " + ref, gathered->targets.value_or(std::vector<std::filesystem::path>{}),
            [left_ref, right_ref](const TabEntry& tab) -> std::optional<std::filesystem::path> {
              if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
                  tab.compare->commit_hash == left_ref && tab.compare->right_ref == right_ref) {
                return tab.compare->path;
              }
              return std::nullopt;
            },
            [&self, gathered, left_ref, right_ref](const std::filesystem::path& path) {
              return self.compare_merge_.diff_tabs().OpenBranchHeadComparison(
                  path, left_ref, left_ref, right_ref, right_ref, &gathered->review_files,
                  DiffTabCoordinator::TabOpening::Background);
            },
            "no changes in commit");
      });
}

ReviewOpenOutcome ReviewSessionCoordinator::OpenCheckpointReview() {
  const std::filesystem::path root = state_.root;
  const platform::ProcessLauncher* launcher = &state_.launcher();
  auto gathered = std::make_shared<Gathered>();
  return Dispatch(
      [root, launcher, gathered] {
        const std::optional<std::string> checkpoint = project::ResolveGitReviewCheckpoint(root, *launcher);
        if (!checkpoint.has_value()) {
          gathered->error = "review-checkpoint: no checkpoint marked yet (review-checkpoint-mark marks one)";
          return;
        }
        const project::GitSnapshotResult now = project::SnapshotGitWorkingTree(root, *launcher);
        if (!now.ok()) {
          gathered->error = "review-checkpoint: " + now.error;
          return;
        }
        gathered->ref = *checkpoint;
        std::vector<std::filesystem::path> targets;
        for (const project::GitBranchFileEntry& entry :
             project::CollectGitTreeDiffFiles(root, *launcher, *checkpoint, now.commit)) {
          targets.push_back((root / entry.relative_path).lexically_normal());
        }
        gathered->targets = std::move(targets);
      },
      [gathered](ReviewSessionCoordinator& self) -> ReviewOpenOutcome {
        if (!gathered->error.empty()) {
          return ReviewOpenOutcome{.ok = false, .message = gathered->error};
        }
        const std::string ref = gathered->ref;
        return self.RunReviewSession(
            "review-checkpoint", gathered->targets.value_or(std::vector<std::filesystem::path>{}),
            [ref](const TabEntry& tab) -> std::optional<std::filesystem::path> {
              if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
                  tab.compare->commit_hash == ref && tab.compare->right_ref == "WORKTREE") {
                return tab.compare->path;
              }
              return std::nullopt;
            },
            [&self, gathered, ref](const std::filesystem::path& path) {
              return self.compare_merge_.diff_tabs().OpenWorkingTreeComparison(
                  path, ref, "checkpoint", DiffTabCoordinator::TabOpening::Background);
            },
            "no changes since the checkpoint");
      });
}

ReviewOpenOutcome ReviewSessionCoordinator::MarkCheckpoint() {
  const std::filesystem::path root = state_.root;
  const platform::ProcessLauncher* launcher = &state_.launcher();
  auto marked = std::make_shared<project::GitSnapshotResult>();
  return Dispatch(
      [root, launcher, marked] { *marked = project::MarkGitReviewCheckpoint(root, *launcher); },
      [marked](ReviewSessionCoordinator&) -> ReviewOpenOutcome {
        if (!marked->ok()) {
          return ReviewOpenOutcome{.ok = false, .message = "review-checkpoint-mark: " + marked->error};
        }
        return ReviewOpenOutcome{
            .ok = true,
            .message = "Review checkpoint marked: review-checkpoint shows what changes from here"};
      });
}

}
