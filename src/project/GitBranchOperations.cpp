#include "project/GitBranchOperations.h"

#include <utility>

#include "project/GitCommandUtil.h"
#include "project/GitRepository.h"
#include "util/StringUtil.h"

namespace microide::project {

namespace {

bool Contains(std::string_view haystack, std::string_view needle) {
  return haystack.find(needle) != std::string_view::npos;
}

std::string DefaultDetail(const GitOperationOutcome outcome, const std::string_view verb) {
  switch (outcome) {
    case GitOperationOutcome::Success:
      return {};
    case GitOperationOutcome::NothingToDo:
      return "Already up to date";
    case GitOperationOutcome::AuthFailed:
      return "Git credentials are required and could not be supplied";
    case GitOperationOutcome::NoUpstream:
      return "The current branch has no upstream branch";
    case GitOperationOutcome::NoRemote:
      return "No git remote is configured";
    case GitOperationOutcome::NonFastForward:
      return "Push rejected: the remote has commits you do not have";
    case GitOperationOutcome::DirtyWorktree:
      return "Local changes would be overwritten";
    case GitOperationOutcome::Conflict:
      return "Conflicts must be resolved first";
    case GitOperationOutcome::BadRef:
      return "No such branch or reference";
    case GitOperationOutcome::RepoLocked:
      return "Git repository is locked";
    case GitOperationOutcome::NetworkFailed:
      return "Could not reach the git remote";
    case GitOperationOutcome::TimedOut:
      return std::string("Git ").append(verb).append(" timed out and was aborted");
    case GitOperationOutcome::NotARepo:
      return "Not a git repository";
    case GitOperationOutcome::GitNotFound:
      return "git could not be run: install it, or put it on the PATH microide starts with";
    case GitOperationOutcome::UnknownError:
    default:
      return std::string("Git ").append(verb).append(" failed");
  }
}

GitOperationReport MakeReport(const GitOperationOutcome outcome,
                              const std::string_view verb,
                              std::string output) {
  GitOperationReport report;
  report.outcome = outcome;
  report.output = std::move(output);
  util::TrimTrailingLineEndings(&report.output);
  report.detail = DefaultDetail(outcome, verb);
  if (outcome == GitOperationOutcome::UnknownError && !report.output.empty()) {
    report.detail = report.output;
  }
  return report;
}

bool SaysItExists(const GitOperationReport& report) {
  return !report.success() && Contains(util::ToLowerAscii(report.output), "already exists");
}

GitOperationReport RunOperation(const std::filesystem::path& repository_root,
                                const platform::ProcessLauncher& launcher,
                                std::vector<std::string> arguments,
                                const std::string_view verb) {
  if (repository_root.empty()) {
    return MakeReport(GitOperationOutcome::NotARepo, verb, {});
  }
  GitRepository repo(repository_root, launcher);
  if (!repo.IsValid()) {
    return MakeReport(GitOperationOutcome::NotARepo, verb, {});
  }
  const GitRepository::CommandResult result =
      repo.Execute(arguments, false, internal::kGitWriteTimeoutMs);
  if (result.timed_out) {
    return MakeReport(GitOperationOutcome::TimedOut, verb, result.output);
  }
  return MakeReport(ClassifyGitOperationFailure(result.exit_code, result.output), verb,
                    result.output);
}

}

bool GitOperationSucceeded(const GitOperationOutcome outcome) {
  return outcome == GitOperationOutcome::Success || outcome == GitOperationOutcome::NothingToDo;
}

GitOperationOutcome ClassifyGitOperationFailure(const int exit_code,
                                                const std::string_view output) {
  const std::string lowered = util::ToLowerAscii(std::string(output));

  if (exit_code == 0) {
    if (Contains(lowered, "already up to date") || Contains(lowered, "everything up-to-date") ||
        (Contains(lowered, "current branch ") && Contains(lowered, " is up to date"))) {
      return GitOperationOutcome::NothingToDo;
    }
    return GitOperationOutcome::Success;
  }

  if (exit_code == 127 && (util::TrimAsciiWhitespaceView(lowered).empty() || Contains(lowered, "execvp"))) {
    return GitOperationOutcome::GitNotFound;
  }
  if (Contains(lowered, "authentication failed") || Contains(lowered, "could not read username") ||
      Contains(lowered, "could not read password") || Contains(lowered, "permission denied") ||
      Contains(lowered, "terminal prompts disabled") ||
      Contains(lowered, "access denied") || Contains(lowered, "invalid credentials")) {
    return GitOperationOutcome::AuthFailed;
  }
  if (Contains(lowered, "no upstream branch") || Contains(lowered, "no upstream configured") ||
      Contains(lowered, "set-upstream") || Contains(lowered, "no tracking information")) {
    return GitOperationOutcome::NoUpstream;
  }
  if (Contains(lowered, "does not appear to be a git repository") ||
      Contains(lowered, "no such remote") || Contains(lowered, "no configured push destination") ||
      Contains(lowered, "'origin' does not appear")) {
    return GitOperationOutcome::NoRemote;
  }
  if (Contains(lowered, "non-fast-forward") || Contains(lowered, "fetch first") ||
      Contains(lowered, "updates were rejected")) {
    return GitOperationOutcome::NonFastForward;
  }
  if (Contains(lowered, "index.lock") || Contains(lowered, "cannot lock ref") ||
      Contains(lowered, "unable to create") ||
      Contains(lowered, "another git process seems to be running")) {
    return GitOperationOutcome::RepoLocked;
  }
  if (Contains(lowered, "conflict")) {
    return GitOperationOutcome::Conflict;
  }
  if (Contains(lowered, "would be overwritten") ||
      Contains(lowered, "your local changes to the following files") ||
      Contains(lowered, "cannot pull with rebase") ||
      Contains(lowered, "please commit your changes or stash them")) {
    return GitOperationOutcome::DirtyWorktree;
  }
  if (Contains(lowered, "already exists") || Contains(lowered, "did not match any file") ||
      Contains(lowered, "invalid reference") || Contains(lowered, "unknown revision") ||
      Contains(lowered, "is not a commit") || Contains(lowered, "pathspec")) {
    return GitOperationOutcome::BadRef;
  }
  if (Contains(lowered, "could not resolve host") || Contains(lowered, "connection timed out") ||
      Contains(lowered, "connection refused") || Contains(lowered, "network is unreachable") ||
      Contains(lowered, "unable to access")) {
    return GitOperationOutcome::NetworkFailed;
  }
  return GitOperationOutcome::UnknownError;
}

GitOperationReport SwitchGitBranch(const std::filesystem::path& repository_root,
                                   const platform::ProcessLauncher& launcher,
                                   const std::string_view branch) {
  if (branch.empty()) {
    return MakeReport(GitOperationOutcome::BadRef, "switch", {});
  }
  const GitRepository repo(repository_root, launcher);
  const auto exists = [&repo](std::string_view kind, std::string_view name) {
    return repo.RefExists("refs/" + std::string(kind) + "/" + std::string(name));
  };
  std::vector<std::string> arguments{"switch"};
  std::string_view local = branch;
  if (const std::size_t slash = branch.find('/');
      slash != std::string_view::npos && !exists("heads", branch) && exists("remotes", branch)) {
    local = branch.substr(slash + 1);
    if (!exists("heads", local)) {
      arguments.emplace_back("--track");
      local = branch;
    }
  }
  arguments.emplace_back("--end-of-options");
  arguments.emplace_back(local);
  return RunOperation(repository_root, launcher, std::move(arguments), "switch");
}

GitOperationReport CreateGitBranch(const std::filesystem::path& repository_root,
                                   const platform::ProcessLauncher& launcher,
                                   const std::string_view branch,
                                   const std::string_view start_point) {
  if (branch.empty()) {
    return MakeReport(GitOperationOutcome::BadRef, "branch create", {});
  }
  std::vector<std::string> arguments{"switch", "-c", std::string(branch)};
  if (!start_point.empty()) {
    arguments.emplace_back(start_point);
  }
  GitOperationReport report = RunOperation(repository_root, launcher, std::move(arguments), "branch create");
  if (SaysItExists(report)) {
    report.detail = "Branch " + std::string(branch) + " already exists";
  }
  return report;
}

GitOperationReport RunGitRemoteOperation(const std::filesystem::path& repository_root,
                                         const platform::ProcessLauncher& launcher,
                                         const GitRemoteOperationKind kind,
                                         const std::string_view branch,
                                         const bool set_upstream) {
  switch (kind) {
    case GitRemoteOperationKind::Fetch:
      return RunOperation(repository_root, launcher, {"fetch", "--prune"}, "fetch");
    case GitRemoteOperationKind::Pull:
      return RunOperation(repository_root, launcher, {"pull"}, "pull");
    case GitRemoteOperationKind::Push:
    default: {
      std::vector<std::string> arguments{"push"};
      if (set_upstream) {
        if (branch.empty()) {
          return MakeReport(GitOperationOutcome::NoUpstream, "push", {});
        }
        arguments.emplace_back("--set-upstream");
        arguments.emplace_back(kDefaultGitRemoteName);
        arguments.emplace_back(branch);
      }
      return RunOperation(repository_root, launcher, std::move(arguments), "push");
    }
  }
}

GitOperationReport AddGitRemote(const std::filesystem::path& repository_root,
                                const platform::ProcessLauncher& launcher,
                                const std::string_view name,
                                const std::string_view url) {
  constexpr std::string_view kVerb = "remote add";
  if (name.empty() || url.empty()) {
    return MakeReport(GitOperationOutcome::NoRemote, kVerb, {});
  }
  GitOperationReport report =
      RunOperation(repository_root, launcher, {"remote", "add", "--", std::string(name), std::string(url)}, kVerb);
  if (SaysItExists(report)) {
    report.outcome = GitOperationOutcome::NothingToDo;
    report.detail = "Remote " + std::string(name) + " already exists";
  }
  return report;
}

GitOperationReport StashGitChanges(const std::filesystem::path& repository_root,
                                   const platform::ProcessLauncher& launcher,
                                   const std::string_view message,
                                   const bool include_untracked) {
  std::vector<std::string> arguments{"stash", "push"};
  if (include_untracked) {
    arguments.emplace_back("--include-untracked");
  }
  if (!message.empty()) {
    arguments.emplace_back("-m");
    arguments.emplace_back(message);
  }
  GitOperationReport report = RunOperation(repository_root, launcher, std::move(arguments), "stash");
  if (report.outcome == GitOperationOutcome::Success &&
      util::ToLowerAscii(report.output).find("no local changes") != std::string::npos) {
    report.outcome = GitOperationOutcome::NothingToDo;
    report.detail = "No local changes to stash";
  }
  return report;
}

GitOperationReport PopGitStash(const std::filesystem::path& repository_root,
                               const platform::ProcessLauncher& launcher) {
  GitOperationReport report = RunOperation(repository_root, launcher, {"stash", "pop"}, "stash pop");
  if (!report.success() &&
      util::ToLowerAscii(report.output).find("no stash entries") != std::string::npos) {
    report.outcome = GitOperationOutcome::NothingToDo;
    report.detail = "No stash entries to pop";
  }
  return report;
}

GitOperationReport InitGitRepository(const std::filesystem::path& folder, const platform::ProcessLauncher& launcher) {
  constexpr std::string_view kVerb = "init";
  if (folder.empty()) {
    return MakeReport(GitOperationOutcome::NotARepo, kVerb, {});
  }
  if (GitRepository(folder, launcher).IsValid()) {
    GitOperationReport report = MakeReport(GitOperationOutcome::NothingToDo, kVerb, {});
    report.detail = "Already a git repository";
    return report;
  }
  const GitRepository::CommandResult result =
      internal::ReadGitCommandOutput(launcher, folder, {"init"}, false, internal::kGitWriteTimeoutMs);
  if (result.timed_out) {
    return MakeReport(GitOperationOutcome::TimedOut, kVerb, result.output);
  }
  return MakeReport(ClassifyGitOperationFailure(result.exit_code, result.output), kVerb, result.output);
}

GitOperationReport ResolveGitConflictWithSide(const std::filesystem::path& repository_root,
                                              const platform::ProcessLauncher& launcher,
                                              const std::string_view relative_path,
                                              const GitConflictSide side) {
  constexpr std::string_view kVerb = "conflict resolution";
  if (repository_root.empty() || relative_path.empty()) {
    return MakeReport(GitOperationOutcome::NotARepo, kVerb, {});
  }
  GitRepository repo(repository_root, launcher);
  if (!repo.IsValid()) {
    return MakeReport(GitOperationOutcome::NotARepo, kVerb, {});
  }
  const GitRepository::CommandResult stages =
      repo.Execute({"ls-files", "-u", "-z", "--", relative_path});
  if (!stages.success()) {
    return MakeReport(stages.timed_out ? GitOperationOutcome::TimedOut
                                       : GitOperationOutcome::UnknownError,
                      kVerb, stages.output);
  }
  bool any_stage = false;
  bool wanted_stage = false;
  const char wanted = side == GitConflictSide::Current ? '2' : '3';
  const std::string& records = stages.output;
  for (std::size_t start = 0; start < records.size();) {
    std::size_t end = records.find('\0', start);
    if (end == std::string::npos) {
      end = records.size();
    }
    const std::size_t tab = records.find('\t', start);
    if (tab != std::string::npos && tab < end && tab > start) {
      any_stage = true;
      wanted_stage = wanted_stage || records[tab - 1] == wanted;
    }
    start = end + 1;
  }
  if (!any_stage) {
    GitOperationReport report = MakeReport(GitOperationOutcome::NothingToDo, kVerb, {});
    report.detail = "The file is not conflicted";
    return report;
  }
  const std::string path(relative_path);
  if (!wanted_stage) {
    return RunOperation(repository_root, launcher, {"rm", "--quiet", "-f", "--", path}, kVerb);
  }
  GitOperationReport report = RunOperation(
      repository_root, launcher,
      {"checkout", side == GitConflictSide::Current ? "--ours" : "--theirs", "--", path}, kVerb);
  if (!report.success()) {
    return report;
  }
  return RunOperation(repository_root, launcher, {"add", "--", path}, kVerb);
}

}
