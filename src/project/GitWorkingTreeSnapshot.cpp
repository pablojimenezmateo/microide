#include "project/GitWorkingTreeSnapshot.h"

#include <string_view>
#include <utility>
#include <vector>

#include "platform/Subprocess.h"
#include "project/GitCommandUtil.h"
#include "project/GitPorcelainParser.h"
#include "project/GitRepository.h"
#include "util/DurableFile.h"
#include "util/StringUtil.h"

namespace microide::project {
namespace {

std::string FirstLine(const std::string& output) {
  return std::string(util::TrimAsciiWhitespace(std::string_view(output).substr(0, output.find('\n'))));
}

GitSnapshotResult Failed(std::string why) {
  return GitSnapshotResult{.commit = {}, .error = std::move(why)};
}

[[nodiscard]] bool AddTrackedIgnoredFiles(const GitRepository& repo,
                                          const std::vector<platform::SubprocessEnvironmentOverride>& snapshot_index) {
  const auto tracked = repo.Execute({"ls-files", "-z", "--cached", "--ignored", "--exclude-standard"});
  if (!tracked.success()) {
    return false;
  }
  std::vector<std::string> add = {"update-index", "--add", "--remove", "--"};
  const std::size_t first_path = add.size();
  for (const std::string_view path : util::SplitNulDelimited(tracked.output, kMaxGitStatusEntries)) {
    if (!path.empty()) {
      add.emplace_back(path);
    }
  }
  return add.size() == first_path ||
         repo.ExecuteWithEnvironment(add, snapshot_index, internal::kGitWriteTimeoutMs).success();
}

[[nodiscard]] bool DropSaveTemporaries(const GitRepository& repo,
                                       const std::vector<platform::SubprocessEnvironmentOverride>& snapshot_index,
                                       bool has_head) {
  const auto added =
      has_head ? repo.ExecuteWithEnvironment({"diff", "--cached", "--name-only", "-z", "--no-renames",
                                              "--diff-filter=A", "HEAD", "--"},
                                             snapshot_index, internal::kGitWriteTimeoutMs)
               : repo.ExecuteWithEnvironment({"ls-files", "-z", "--cached"}, snapshot_index,
                                             internal::kGitWriteTimeoutMs);
  if (!added.success()) {
    return false;
  }
  std::vector<std::string> remove = {"rm", "--cached", "--quiet", "--ignore-unmatch", "--"};
  const std::size_t first_path = remove.size();
  std::string_view rest(added.output);
  while (!rest.empty()) {
    const std::size_t end = rest.find('\0');
    const std::string_view path = rest.substr(0, end);
    const std::size_t slash = path.rfind('/');
    if (util::IsTemporaryStagingFilename(slash == std::string_view::npos ? path : path.substr(slash + 1))) {
      remove.emplace_back(path);
    }
    rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
  }
  return remove.size() == first_path ||
         repo.ExecuteWithEnvironment(remove, snapshot_index, internal::kGitWriteTimeoutMs).success();
}

}

GitSnapshotResult SnapshotGitWorkingTree(const std::filesystem::path& repository_root,
                                         const platform::ProcessLauncher& launcher) {
  const GitRepository repo(repository_root, launcher);
  if (!repo.IsValid()) {
    return Failed("Not a git repository");
  }
  const auto git_dir = repo.Execute({"rev-parse", "--absolute-git-dir"});
  const std::string git_dir_path = git_dir.success() ? FirstLine(git_dir.output) : std::string();
  if (git_dir_path.empty()) {
    return Failed("Git could not name the repository's git directory");
  }
  const std::string index = git_dir_path + "/microide-snapshot-index";
  (void)launcher.Run({"cp", "-n", "--", git_dir_path + "/index", index},
                     platform::SubprocessOptions{.cwd = repository_root.lexically_normal(),
                                                 .stdin_text = {},
                                                 .environment_overrides = {},
                                                 .capture_stdout = false,
                                                 .capture_stderr = false,
                                                 .silence_stderr = true,
                                                 .timeout_ms = internal::kGitReadTimeoutMs});
  const std::vector<platform::SubprocessEnvironmentOverride> snapshot_index = {{"GIT_INDEX_FILE", index}};
  const auto added = repo.ExecuteWithEnvironment({"add", "--all", "--ignore-errors"}, snapshot_index,
                                                 internal::kGitWriteTimeoutMs);
  if (!added.success() && (added.exit_code != 1 || added.timed_out)) {
    return Failed("Git could not read the working tree");
  }
  if (!AddTrackedIgnoredFiles(repo, snapshot_index)) {
    return Failed("Git could not add the tracked files its ignore rules name");
  }
  const bool has_head = repo.ExecuteSucceeds({"rev-parse", "--verify", "--quiet", "HEAD^{commit}"});
  if (!DropSaveTemporaries(repo, snapshot_index, has_head)) {
    return Failed("Git could not leave the app's save temporaries out of the snapshot");
  }
  const auto tree = repo.ExecuteWithEnvironment({"write-tree"}, snapshot_index, internal::kGitWriteTimeoutMs);
  const std::string tree_id = tree.success() ? FirstLine(tree.output) : std::string();
  if (tree_id.empty()) {
    return Failed("Git could not write the working tree's snapshot");
  }
  std::vector<std::string> commit = {"-c", "user.name=microide", "-c", "user.email=microide@localhost",
                                     "commit-tree", tree_id, "-m", "microide working tree snapshot"};
  if (has_head) {
    commit.insert(commit.end(), {"-p", "HEAD"});
  }
  const auto committed = repo.Execute(commit);
  const std::string commit_id = committed.success() ? FirstLine(committed.output) : std::string();
  if (commit_id.empty()) {
    return Failed("Git could not record the working tree's snapshot");
  }
  return GitSnapshotResult{.commit = commit_id, .error = {}};
}

GitSnapshotResult MarkGitReviewCheckpoint(const std::filesystem::path& repository_root,
                                          const platform::ProcessLauncher& launcher) {
  GitSnapshotResult snapshot = SnapshotGitWorkingTree(repository_root, launcher);
  if (!snapshot.ok()) {
    return snapshot;
  }
  const GitRepository repo(repository_root, launcher);
  if (!repo.ExecuteSucceeds({"update-ref", "-m", "microide: review checkpoint", std::string(kGitReviewCheckpointRef),
                             snapshot.commit})) {
    return Failed("Git could not record the checkpoint");
  }
  return snapshot;
}

std::optional<std::string> ResolveGitReviewCheckpoint(const std::filesystem::path& repository_root,
                                                      const platform::ProcessLauncher& launcher) {
  const GitRepository repo(repository_root, launcher);
  if (!repo.IsValid()) {
    return std::nullopt;
  }
  const auto resolved =
      repo.Execute({"rev-parse", "--verify", "--quiet", std::string(kGitReviewCheckpointRef) + "^{commit}"});
  const std::string commit = resolved.success() ? FirstLine(resolved.output) : std::string();
  return commit.empty() ? std::nullopt : std::optional<std::string>(commit);
}

std::optional<std::vector<GitBranchFileEntry>> CollectGitTreeDiffFiles(
    const std::filesystem::path& repository_root, const platform::ProcessLauncher& launcher, std::string_view from,
    std::string_view to) {
  const GitRepository repo(repository_root, launcher);
  if (from.empty() || to.empty() || !repo.IsValid()) {
    return std::nullopt;
  }
  const auto result = repo.Execute({"diff", "--name-status", "-z", "--find-renames", "--end-of-options",
                                    std::string(from), std::string(to)});
  if (!result.success()) {
    return std::nullopt;
  }
  return ParseGitBranchDiffNameStatusZ(result.output);
}

}
