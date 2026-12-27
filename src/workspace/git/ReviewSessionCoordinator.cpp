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
#include "workspace/git/CompareTabLoad.h"
#include "workspace/git/CompareTabReview.h"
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

std::string BuildReviewSummary(const ReviewWording& wording,
                               const ReviewTabPlan& plan,
                               const ReviewFileList& targets,
                               const std::vector<std::filesystem::path>& opened,
                               std::size_t not_opened,
                               const std::filesystem::path& root) {
  const std::size_t reviewing = opened.size() + plan.reused.size();
  if (reviewing == 0) {
    return wording.none;
  }
  std::string message = "Reviewing ";
  if (reviewing == 1) {
    message += opened.empty() ? targets[plan.reused.front()].generic_string() : DisplayPath(opened.front(), root);
    message += wording.one;
  } else {
    message += std::to_string(reviewing) + " " + wording.many;
  }
  if (!plan.to_close.empty()) {
    message += "; closed " + std::to_string(plan.to_close.size()) + " from the last review";
  }
  if (!plan.kept_dirty.empty()) {
    message += "; kept " + std::to_string(plan.kept_dirty.size()) + " with unsaved changes";
  }
  if (not_opened > 0) {
    message += "; " + std::to_string(not_opened) + " more not opened, the review opens at most " +
               std::to_string(ReviewSessionCoordinator::kMaxReviewSessionOpenTabs);
  }
  return message;
}

}

ReviewSessionCoordinator::ReviewSessionCoordinator(ProjectWorkspaceState& state,
                                                   CompareMergeService compare_merge,
                                                   Operations operations)
    : state_(state), compare_merge_(std::move(compare_merge)), operations_(std::move(operations)) {}

namespace {

std::optional<std::filesystem::path> RelativeWithin(const std::optional<std::filesystem::path>& path,
                                                    const std::filesystem::path& root) {
  if (!path.has_value()) {
    return std::nullopt;
  }
  const std::optional<std::string> relative = util::RelativePathWithin(*path, root);
  return relative.has_value() ? std::optional(std::filesystem::path(*relative).lexically_normal()) : std::nullopt;
}

}

void ReviewSessionCoordinator::StampReviewTabs(
    const ReviewStamp& stamp,
    const std::function<std::optional<std::filesystem::path>(const TabEntry&)>& scoped_path_of) {
  if (stamp.kind == compare::ReviewKind::None) {
    return;
  }
  for (TabEntry& tab : state_.focused_group().open_tabs) {
    if (!tab.compare.has_value()) {
      continue;
    }
    const std::optional<std::filesystem::path> relative = RelativeWithin(scoped_path_of(tab), state_.root);
    const std::optional<std::size_t> index = relative.has_value() ? stamp.files.IndexOf(*relative) : std::nullopt;
    if (!index.has_value()) {
      continue;
    }
    tab.compare->review_kind = stamp.kind;
    tab.compare->review_files = stamp.files;
    tab.compare->review_file_index = *index;
    RefreshCompareReviewHeader(*tab.compare);
  }
}

ReviewOpenOutcome ReviewSessionCoordinator::RunReviewSession(
    const ReviewWording& wording,
    const ReviewStamp& stamp,
    const ReviewFileList& targets,
    const std::function<std::optional<std::filesystem::path>(const TabEntry&)>& scoped_path_of,
    const std::function<bool(const std::filesystem::path&)>& open_one) {
  util::InvokeIfSet(operations_.show_git_sidebar);

  const std::filesystem::path& root = state_.root;
  const auto absolute = [&root](const std::filesystem::path& relative) { return (root / relative).lexically_normal(); };

  const std::vector<TabEntry>& tabs = state_.focused_group().open_tabs;
  std::vector<ReviewTabRef> existing;
  existing.reserve(tabs.size());
  for (std::size_t i = 0; i < tabs.size(); ++i) {
    const std::optional<std::filesystem::path> scoped = scoped_path_of(tabs[i]);
    const bool of_another_review = !scoped.has_value() && tabs[i].compare.has_value() &&
                                   tabs[i].compare->review_kind != compare::ReviewKind::None;
    if (!scoped.has_value() && !of_another_review) {
      continue;
    }
    const std::filesystem::path& path = scoped.has_value() ? *scoped : tabs[i].compare->path;
    std::optional<std::filesystem::path> relative = RelativeWithin(path, root);
    const bool dirty = operations_.tab_is_dirty && operations_.tab_is_dirty(i);
    existing.push_back(ReviewTabRef{.path = relative.has_value() ? std::move(*relative) : path,
                                    .index = i,
                                    .dirty = dirty,
                                    .reusable = scoped.has_value() && relative.has_value()});
  }

  const ReviewTabPlan plan = ComputeReviewTabPlan(existing, targets);

  if (!plan.to_close.empty() && operations_.request_close_tabs) {
    operations_.request_close_tabs(plan.to_close);
  }

  std::vector<std::filesystem::path> opened;
  const std::size_t open_budget = std::min(plan.to_open.size(), kMaxReviewSessionOpenTabs);
  opened.reserve(open_budget);
  for (std::size_t attempt = 0; attempt < open_budget; ++attempt) {
    std::filesystem::path path = absolute(targets[plan.to_open[attempt]]);
    if (open_one(path)) {
      opened.push_back(std::move(path));
    }
  }
  const std::size_t not_opened = plan.to_open.size() - open_budget;
  if (stamp.kind != compare::ReviewKind::None) {
    for (const std::size_t target : plan.reused) {
      (void)open_one(absolute(targets[target]));
    }
  }
  StampReviewTabs(stamp, scoped_path_of);

  if (!targets.empty() && operations_.activate_tab) {
    const std::filesystem::path first = absolute(targets[0]);
    const std::filesystem::path first_of_opened = opened.empty() ? std::filesystem::path{} : opened.front();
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
  outcome.message = BuildReviewSummary(wording, plan, targets, opened, not_opened, root);
  return outcome;
}

ReviewOpenOutcome ReviewSessionCoordinator::Dispatch(
    std::function<void(const util::CancellationToken&)> gather,
    std::function<ReviewOpenOutcome(ReviewSessionCoordinator&)> apply, std::source_location begun_at) {
  if (!operations_.run_off_shell_thread) {
    gather(util::CancellationToken{});
    return apply(*this);
  }
  operations_.run_off_shell_thread(
      std::move(gather),
      [state = &state_, compare_merge = compare_merge_, operations = operations_,
       apply = std::move(apply)]() {
        ReviewSessionCoordinator coordinator(*state, compare_merge, operations);
        ReviewOpenOutcome outcome = apply(coordinator);
        util::InvokeIfSet(operations.report_outcome, std::move(outcome));
      },
      begun_at);
  return ReviewOpenOutcome{.ok = true, .message = {}, .pending = true};
}

namespace {

std::vector<std::filesystem::path> PrefetchSet(const std::filesystem::path& root, const ReviewFileList& targets) {
  const std::size_t count = std::min(targets.size(), ReviewSessionCoordinator::kMaxReviewSessionOpenTabs * 2);
  std::vector<std::filesystem::path> prefetch;
  prefetch.reserve(count);
  for (std::size_t target = 0; target < count; ++target) {
    prefetch.push_back((root / targets[target]).lexically_normal());
  }
  return prefetch;
}

struct Gathered {
  std::optional<ReviewFileList> targets;
  std::vector<std::filesystem::path> prefetched_paths;
  project::GitRevisionBlobCache prefetched;
  std::string ref;
  std::string label;
  std::string error;
  ReviewFileList review_files;

  void TakeReviewFiles(ReviewFilesCollection collected) {
    error = std::move(collected.error);
    review_files = ReviewFileList(std::move(collected.files));
  }
};

}

ReviewOpenOutcome ReviewSessionCoordinator::OpenConflictReview() {
  const std::filesystem::path root = state_.root;
  const std::shared_ptr<const platform::ProcessLauncher> launcher = state_.shared_launcher();
  auto gathered = std::make_shared<Gathered>();
  return Dispatch(
      [root, launcher, gathered](const util::CancellationToken& cancel) {
        const std::optional<std::vector<project::GitWorkingTreeEntry>> entries =
            project::CollectGitWorkingTreeEntries(root, *launcher);
        if (!entries.has_value() || cancel.IsCancellationRequested()) {
          return;
        }
        std::vector<std::filesystem::path> conflicted;
        for (const project::GitWorkingTreeEntry& entry : *entries) {
          if (entry.conflicted) {
            conflicted.push_back(std::filesystem::path(entry.relative_path).lexically_normal());
          }
        }
        ReviewFileList targets(std::move(conflicted));
        gathered->prefetched_paths = PrefetchSet(root, targets);
        gathered->prefetched.Prefetch(root, *launcher, {":1", ":2", ":3"}, gathered->prefetched_paths);
        gathered->targets = std::move(targets);
      },
      [gathered](ReviewSessionCoordinator& self) -> ReviewOpenOutcome {
        if (!gathered->targets.has_value()) {
          return ReviewOpenOutcome{.ok = false,
                                   .message = "Could not read the working tree from git"};
        }
        return self.RunReviewSession(
            ReviewWording{.many = "conflicted files", .one = ", in conflict", .none = "No merge conflicts"},
            ReviewStamp{},
            *gathered->targets,
            [](const TabEntry& tab) -> std::optional<std::filesystem::path> {
              if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value() &&
                  tab.merge->incoming_path == tab.merge->output_path &&
                  tab.merge->current_path == tab.merge->output_path) {
                return tab.merge->output_path;
              }
              return std::nullopt;
            },
            [&self, gathered](const std::filesystem::path& path) {
              DiffTabCoordinator& diff_tabs = self.compare_merge_.diff_tabs();
              return std::ranges::find(gathered->prefetched_paths, path) != gathered->prefetched_paths.end()
                         ? diff_tabs.OpenGitConflictMerge(path, gathered->prefetched)
                         : diff_tabs.RequestGitConflictMerge(path);
            });
      });
}

ReviewOpenOutcome ReviewSessionCoordinator::OpenBranchReview(const std::string& ref_arg) {
  const std::filesystem::path root = state_.root;
  const std::shared_ptr<const platform::ProcessLauncher> launcher = state_.shared_launcher();
  auto gathered = std::make_shared<Gathered>();
  return Dispatch(
      [root, launcher, gathered, ref_arg](const util::CancellationToken& cancel) {
        gathered->ref = ref_arg;
        gathered->label = ref_arg;
        if (ref_arg.empty() || ref_arg == "origin") {
          const std::optional<project::GitBranchReference> base =
              project::ResolveGitBaseReference(root, *launcher);
          if (!base.has_value()) {
            gathered->error = "No base branch found (pass an explicit ref)";
            return;
          }
          gathered->ref = base->ref;
          gathered->label = base->label;
        }
        if (cancel.IsCancellationRequested()) {
          return;
        }
        gathered->TakeReviewFiles(CollectReviewFiles(root, *launcher, compare::ReviewKind::Branch, gathered->ref));
      },
      [gathered](ReviewSessionCoordinator& self) -> ReviewOpenOutcome {
        if (!gathered->error.empty()) {
          return ReviewOpenOutcome{.ok = false, .message = gathered->error};
        }
        const std::string ref = gathered->ref;
        const std::string label = gathered->label;
        return self.RunReviewSession(
            ReviewWording{.many = "files changed from " + label,
                          .one = ", changed from " + label,
                          .none = "No differences from " + label},
            ReviewStamp{.kind = compare::ReviewKind::Branch, .files = gathered->review_files},
            gathered->review_files,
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
            });
      });
}

ReviewOpenOutcome ReviewSessionCoordinator::OpenCommitReview(const std::string& ref_arg) {
  const std::filesystem::path root = state_.root;
  const std::shared_ptr<const platform::ProcessLauncher> launcher = state_.shared_launcher();
  const std::string ref = ref_arg.empty() ? std::string("HEAD") : ref_arg;
  const std::string left_ref = ref + "~1";
  const std::string right_ref = ref;
  auto gathered = std::make_shared<Gathered>();
  return Dispatch(
      [root, launcher, gathered, ref, left_ref, right_ref](const util::CancellationToken&) {
        gathered->TakeReviewFiles(CollectReviewFiles(root, *launcher, compare::ReviewKind::Commit, ref));
      },
      [gathered, ref, left_ref, right_ref](ReviewSessionCoordinator& self) -> ReviewOpenOutcome {
        if (!gathered->error.empty()) {
          return ReviewOpenOutcome{.ok = false, .message = gathered->error};
        }
        return self.RunReviewSession(
            ReviewWording{.many = "files changed in " + ref, .one = ", changed in " + ref, .none = "No changes in " + ref},
            ReviewStamp{.kind = compare::ReviewKind::Commit, .files = gathered->review_files},
            gathered->review_files,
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
            });
      });
}

ReviewOpenOutcome ReviewSessionCoordinator::OpenCheckpointReview() {
  const std::filesystem::path root = state_.root;
  const std::shared_ptr<const platform::ProcessLauncher> launcher = state_.shared_launcher();
  auto gathered = std::make_shared<Gathered>();
  return Dispatch(
      [root, launcher, gathered](const util::CancellationToken& cancel) {
        const std::optional<std::string> checkpoint = project::ResolveGitReviewCheckpoint(root, *launcher);
        if (!checkpoint.has_value()) {
          gathered->error = "No checkpoint marked yet (Mark Review Checkpoint marks one)";
          return;
        }
        if (cancel.IsCancellationRequested()) {
          return;
        }
        gathered->ref = *checkpoint;
        gathered->TakeReviewFiles(CollectReviewFiles(root, *launcher, compare::ReviewKind::Checkpoint, *checkpoint));
      },
      [gathered](ReviewSessionCoordinator& self) -> ReviewOpenOutcome {
        if (!gathered->error.empty()) {
          return ReviewOpenOutcome{.ok = false, .message = gathered->error};
        }
        const std::string ref = gathered->ref;
        return self.RunReviewSession(
            ReviewWording{.many = "files changed since the checkpoint",
                          .one = ", changed since the checkpoint",
                          .none = "No changes since the checkpoint"},
            ReviewStamp{.kind = compare::ReviewKind::Checkpoint, .files = gathered->review_files},
            gathered->review_files,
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
            });
      });
}

ReviewOpenOutcome ReviewSessionCoordinator::MarkCheckpoint() {
  const std::filesystem::path root = state_.root;
  const std::shared_ptr<const platform::ProcessLauncher> launcher = state_.shared_launcher();
  auto marked = std::make_shared<project::GitSnapshotResult>();
  return Dispatch(
      [root, launcher, marked](const util::CancellationToken&) { *marked = project::MarkGitReviewCheckpoint(root, *launcher); },
      [marked](ReviewSessionCoordinator&) -> ReviewOpenOutcome {
        if (!marked->ok()) {
          return ReviewOpenOutcome{.ok = false, .message = marked->error};
        }
        return ReviewOpenOutcome{
            .ok = true,
            .message = "Review checkpoint marked: Review Changes Since Checkpoint shows what changes from here"};
      });
}

}
