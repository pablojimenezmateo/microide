#include "project/GitStatusService.h"

#include <filesystem>
#include <optional>
#include <span>
#include <utility>

#include "project/GitMetadataSource.h"
#include "project/GitPorcelainParser.h"
#include "project/GitRepository.h"
#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"
#include "util/StartupTrace.h"

namespace microide::project {

std::optional<std::vector<GitWorkingTreeEntry>> CollectGitWorkingTreeEntries(
    const std::filesystem::path& root, const platform::ProcessLauncher& launcher) {
  util::PerformanceTrace::Scope perf_scope("git::CollectGitWorkingTreeEntries");
  util::AddPerformanceCounter(util::PerfCounterId::GitStatusRefreshCalls);
  const GitRepository repo(root, launcher);
  if (!repo.IsValid()) {
    return std::nullopt;
  }
  std::optional<std::vector<GitWorkingTreeEntry>> entries = repo.GetWorkingTreeEntries();
  if (entries.has_value()) {
    util::AddPerformanceCounter(util::PerfCounterId::GitStatusEntriesParsed, entries->size());
  }
  return entries;
}

namespace {

std::optional<GitChange> RefusedUnlessRepository(const GitRepository& repo) {
  switch (GitMetadataFor(repo.launcher()).Availability(repo.root())) {
    case GitAvailability::Repository:
      return std::nullopt;
    case GitAvailability::NotARepository:
      return GitChange{.ok = false, .reason = "the project is not a git repository"};
    case GitAvailability::Unknown:
      break;
  }
  return GitChange{.ok = false, .reason = "the host has not said yet whether the project is a git repository"};
}

template <typename Change>
GitChange ChangePath(const std::filesystem::path& root, const platform::ProcessLauncher& launcher,
                     const std::filesystem::path& absolute_path, const Change& change) {
  const GitRepository repo(root, launcher);
  if (std::optional<GitChange> refused = RefusedUnlessRepository(repo)) {
    return *std::move(refused);
  }
  const std::optional<std::filesystem::path> relative_path =
      absolute_path.empty() ? std::nullopt : repo.ToRelative(absolute_path);
  if (!relative_path.has_value()) {
    return GitChange{.ok = false, .reason = "it is outside the repository"};
  }
  return change(repo, *relative_path);
}

}

GitChange GitStageAll(const std::filesystem::path& root, const platform::ProcessLauncher& launcher) {
  const GitRepository repo(root, launcher);
  if (std::optional<GitChange> refused = RefusedUnlessRepository(repo)) {
    return *std::move(refused);
  }
  return repo.StageAll();
}

GitChange GitStagePath(const std::filesystem::path& root, const platform::ProcessLauncher& launcher,
                       const std::filesystem::path& absolute_path) {
  return ChangePath(root, launcher, absolute_path,
                    [](const GitRepository& repo, const std::filesystem::path& relative) { return repo.Stage(relative); });
}

GitChange GitUnstagePath(const std::filesystem::path& root, const platform::ProcessLauncher& launcher,
                         const std::filesystem::path& absolute_path, bool may_be_staged_rename) {
  return ChangePath(root, launcher, absolute_path,
                    [&](const GitRepository& repo, const std::filesystem::path& relative) {
                      return repo.Unstage(relative, may_be_staged_rename);
                    });
}

GitChange GitDiscardPath(const std::filesystem::path& root, const platform::ProcessLauncher& launcher,
                         const std::filesystem::path& absolute_path, bool may_be_staged_rename) {
  return ChangePath(root, launcher, absolute_path,
                    [&](const GitRepository& repo, const std::filesystem::path& relative) {
                      return repo.Discard(relative, may_be_staged_rename);
                    });
}

GitChange GitDiscardUnstagedPath(const std::filesystem::path& root, const platform::ProcessLauncher& launcher,
                                 const std::filesystem::path& absolute_path) {
  return ChangePath(root, launcher, absolute_path,
                    [](const GitRepository& repo, const std::filesystem::path& relative) {
                      return repo.DiscardUnstaged(relative);
                    });
}

GitChange GitDiscardAll(const std::filesystem::path& root, const platform::ProcessLauncher& launcher,
                        bool remove_untracked) {
  const GitRepository repo(root, launcher);
  if (std::optional<GitChange> refused = RefusedUnlessRepository(repo)) {
    return *std::move(refused);
  }
  return repo.DiscardAll(remove_untracked);
}

}
