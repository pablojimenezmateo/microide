#include "project/GitCompareService.h"

#include "util/PerformanceTrace.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "project/GitCommandUtil.h"
#include "project/GitPorcelainParser.h"
#include "project/GitRepository.h"
#include "util/PerformanceCounters.h"
#include "util/StringUtil.h"

namespace microide::project {

namespace {

constexpr std::size_t kMaxGitCollectionEntries = 50000;

constexpr std::size_t kMaxRecentCommits = 1000;

std::string ShortRefLabel(std::string_view ref) {
  if (ref.empty()) {
    return {};
  }
  constexpr std::array<std::string_view, 2> prefixes = {
      "refs/remotes/",
      internal::kBranchRefPrefix,
  };
  for (std::string_view prefix : prefixes) {
    if (ref.rfind(prefix, 0) == 0) {
      return std::string(ref.substr(prefix.size()));
    }
  }
  return std::string(ref);
}

std::optional<std::string> ReadTrimmedGitValue(const GitRepository& repo,
                                               std::initializer_list<std::string_view> arguments) {
  const auto result = repo.Execute(arguments);
  std::string value = util::TrimAsciiWhitespace(result.output);
  if (!result.success() || value.empty()) {
    return std::nullopt;
  }
  return value;
}

std::optional<GitBranchReference> ResolveNamedBranchReference(const GitRepository& repo,
                                                              std::string_view branch_name,
                                                              std::string_view remote_name) {
  if (branch_name.empty()) {
    return std::nullopt;
  }

  if (!remote_name.empty()) {
    const std::string remote_ref =
        "refs/remotes/" + std::string(remote_name) + "/" + std::string(branch_name);
    if (repo.RefExists(remote_ref)) {
      return GitBranchReference{
          .ref = remote_ref,
          .label = ShortRefLabel(remote_ref),
      };
    }
  }

  const std::string origin_ref = "refs/remotes/origin/" + std::string(branch_name);
  if (repo.RefExists(origin_ref)) {
    return GitBranchReference{
        .ref = origin_ref,
        .label = ShortRefLabel(origin_ref),
    };
  }

  const std::string local_ref = std::string(internal::kBranchRefPrefix) + std::string(branch_name);
  if (repo.RefExists(local_ref)) {
    return GitBranchReference{
        .ref = local_ref,
        .label = std::string(branch_name),
    };
  }

  if (repo.RefExists(branch_name)) {
    return GitBranchReference{
        .ref = std::string(branch_name),
        .label = ShortRefLabel(branch_name),
    };
  }

  return std::nullopt;
}

}

GitFileHistoryResult CollectGitFileHistory(const std::filesystem::path& root,
                                           const platform::ProcessLauncher& launcher,
                                           const std::filesystem::path& absolute_path) {
  const GitRepository repo(root, launcher);
  if (absolute_path.empty() || !repo.IsValid()) {
    return {};
  }

  const auto relative = repo.ToRelative(absolute_path);
  if (!relative.has_value()) {
    return {};
  }
  return repo.GetFileHistory(*relative);
}

std::vector<GitCommitEntry> CollectGitRecentCommits(const std::filesystem::path& root,
                                                    const platform::ProcessLauncher& launcher,
                                                    std::size_t limit) {
  const GitRepository repo(root, launcher);
  if (limit == 0 || !repo.IsValid()) {
    return {};
  }
  const std::size_t effective_limit = std::min(limit, kMaxRecentCommits);
  const auto result = repo.Execute(std::vector<std::string>{
      "log", "--no-color", "-n", std::to_string(effective_limit),
      "--pretty=format:%H%x1f%h%x1f%an%x1f%ar%x1f%s", "HEAD"});
  if (!result.success()) {
    return {};
  }
  return GitPorcelainParser::ParseLog(result.output);
}

std::vector<GitBranchReference> CollectGitBranches(const std::filesystem::path& root,
                                                   const platform::ProcessLauncher& launcher) {
  const GitRepository repo(root, launcher);
  if (!repo.IsValid()) {
    return {};
  }
  const auto result = repo.Execute(std::vector<std::string>{
      "for-each-ref", "--format=%(refname)%09%(HEAD)", "--sort=-committerdate", "refs/heads",
      "refs/remotes"});
  if (!result.success()) {
    return {};
  }

  std::vector<GitBranchReference> branches;
  for (const std::string_view line :
       util::SplitLineViews(result.output, kMaxGitCollectionEntries + 8)) {
    if (branches.size() >= kMaxGitCollectionEntries) {
      break;
    }
    if (line.empty()) {
      continue;
    }
    const std::size_t tab = line.find('\t');
    const std::string_view ref = tab == std::string_view::npos ? line : line.substr(0, tab);
    const bool is_head = tab != std::string_view::npos && line.substr(tab + 1) == "*";
    if (ref.empty()) {
      continue;
    }
    std::string label = ShortRefLabel(ref);
    const bool is_symbolic_head =
        label.size() >= 5 && label.compare(label.size() - 5, 5, "/HEAD") == 0;
    if (label.empty() || label == "origin/HEAD" || is_symbolic_head) {
      continue;
    }
    branches.push_back(GitBranchReference{.ref = std::string(ref),
                                          .label = std::move(label),
                                          .is_head = is_head,
                                          .is_remote = ref.starts_with("refs/remotes/")});
  }
  return branches;
}

namespace {

std::string BlobCacheKey(const std::string& revision, const std::filesystem::path& absolute_path) {
  std::string key = revision;
  key.push_back('\0');
  key += absolute_path.generic_string();
  return key;
}

void CountDiffLoad(const std::string& content) {
  util::AddPerformanceCounter(util::PerfCounterId::GitDiffLoads);
  util::AddPerformanceCounter(util::PerfCounterId::GitDiffBytesRead, content.size());
}

}

void GitRevisionBlobCache::Prefetch(const std::filesystem::path& root,
                                    const platform::ProcessLauncher& launcher,
                                    const std::vector<std::string>& revisions,
                                    const std::vector<std::filesystem::path>& absolute_paths) {
  util::PerformanceTrace::Scope perf_scope("git::PrefetchRevisionBlobs");
  root_ = root;
  if (root.empty() || revisions.empty() || absolute_paths.empty()) {
    return;
  }
  const GitRepository repo(root, launcher);
  if (!repo.IsValid()) {
    return;
  }

  std::vector<GitRepository::BlobRequest> requests;
  std::vector<const std::filesystem::path*> request_paths;
  std::vector<const std::string*> request_revisions;
  requests.reserve(revisions.size() * absolute_paths.size());
  request_paths.reserve(requests.capacity());
  request_revisions.reserve(requests.capacity());
  for (const std::string& revision : revisions) {
    if (revision.empty()) {
      continue;
    }
    for (const std::filesystem::path& absolute_path : absolute_paths) {
      const auto relative = repo.ToRelative(absolute_path);
      if (!relative.has_value()) {
        continue;
      }
      requests.push_back(GitRepository::BlobRequest{.revision = revision,
                                                    .relative_path = *relative});
      request_paths.push_back(&absolute_path);
      request_revisions.push_back(&revision);
    }
  }

  std::vector<std::optional<GitRepository::BlobLookup>> answers =
      repo.LookupBlobsAtRevisions(requests);
  entries_.reserve(answers.size());
  for (std::size_t i = 0; i < answers.size(); ++i) {
    std::optional<GitRepository::BlobLookup>& answer = answers[i];
    if (!answer.has_value()) {
      answer = ReadGitFileAtCommit(root, launcher, *request_paths[i], *request_revisions[i]);
    } else if (answer->exists) {
      CountDiffLoad(answer->content);
    }
    if (answer.has_value()) {
      entries_.emplace(BlobCacheKey(*request_revisions[i], *request_paths[i]), std::move(*answer));
    }
  }
}

const GitFileContentAtCommit* GitRevisionBlobCache::Find(
    const std::filesystem::path& root,
    const std::string& revision,
    const std::filesystem::path& absolute_path) const {
  if (entries_.empty() || root != root_) {
    return nullptr;
  }
  const auto found = entries_.find(BlobCacheKey(revision, absolute_path));
  return found == entries_.end() ? nullptr : &found->second;
}

bool IsFullGitObjectId(std::string_view ref) {
  return (ref.size() == 40 || ref.size() == 64) &&
         std::all_of(ref.begin(), ref.end(), [](char c) {
           return util::IsAsciiHexDigit(static_cast<unsigned char>(c));
         });
}

std::optional<GitFileContentAtCommit> ReadGitFileAtCommit(const std::filesystem::path& root,
                                                          const platform::ProcessLauncher& launcher,
                                                          const std::filesystem::path& absolute_path,
                                                          const std::string& hash) {
  if (root.empty() || absolute_path.empty() || hash.empty()) {
    return std::nullopt;
  }

  const GitRepository repo(root, launcher);
  const auto relative = repo.ToRelative(absolute_path);
  if (!relative.has_value()) {
    return std::nullopt;
  }

  std::optional<GitRepository::BlobAtRevision> blob;
  if (auto lookup = repo.LookupBlobAtRevision(*relative, hash); lookup.has_value()) {
    if (!lookup->exists) {
      return GitFileContentAtCommit{.exists = false, .content = ""};
    }
    blob = GitRepository::BlobAtRevision{.content = std::move(lookup->content),
                                        .truncated = lookup->truncated};
  } else {
    if (!repo.FileExistsAtRevision(*relative, hash)) {
      return GitFileContentAtCommit{.exists = false, .content = ""};
    }
    blob = repo.ReadBlobAtRevision(*relative, hash);
  }
  if (!blob.has_value()) {
    return std::nullopt;
  }
  CountDiffLoad(blob->content);
  return GitFileContentAtCommit{
      .exists = true, .content = std::move(blob->content), .truncated = blob->truncated};
}

std::optional<GitBranchReference> ResolveGitBaseReference(
    const std::filesystem::path& root, const platform::ProcessLauncher& launcher) {
  util::PerformanceTrace::Scope perf_scope("git::ResolveBaseReference");
  const GitRepository repo(root, launcher);
  if (!repo.IsValid()) {
    return std::nullopt;
  }

  const auto refs = repo.Execute({"for-each-ref",
                                  "--format=%(HEAD)%09%(refname)%09%(symref)%09%(upstream:short)",
                                  "refs/heads", "refs/remotes/origin/HEAD"});
  if (!refs.success()) {
    return std::nullopt;
  }
  std::string current_branch;
  std::string current_upstream;
  std::string origin_head;
  bool has_main = false;
  bool has_master = false;
  std::string_view output = refs.output;
  while (!output.empty()) {
    const std::size_t newline = output.find('\n');
    const std::string_view line = output.substr(0, newline);
    output = newline == std::string_view::npos ? std::string_view{} : output.substr(newline + 1);
    std::array<std::string_view, 4> fields{};
    std::string_view rest = line;
    for (std::size_t i = 0; i < fields.size(); ++i) {
      const std::size_t tab = rest.find('\t');
      fields[i] = rest.substr(0, tab);
      rest = tab == std::string_view::npos ? std::string_view{} : rest.substr(tab + 1);
    }
    const std::string_view head_mark = fields[0];
    const std::string_view refname = fields[1];
    if (refname == "refs/remotes/origin/HEAD") {
      origin_head = std::string(fields[2]);
      continue;
    }
    if (!refname.starts_with(internal::kBranchRefPrefix)) {
      continue;
    }
    const std::string_view branch = refname.substr(internal::kBranchRefPrefix.size());
    has_main = has_main || branch == "main";
    has_master = has_master || branch == "master";
    if (head_mark == "*") {
      current_branch = std::string(branch);
      current_upstream = std::string(fields[3]);
    }
  }

  if (!current_branch.empty()) {
    const std::optional<std::string> pr_base = ReadTrimmedGitValue(
        repo, {"config", "--get", "branch." + current_branch + ".gh-merge-base"});
    if (pr_base.has_value()) {
      const std::optional<std::string> branch_remote = ReadTrimmedGitValue(
          repo, {"config", "--get", "branch." + current_branch + ".remote"});
      if (const auto pr_base_ref = ResolveNamedBranchReference(
              repo, *pr_base, branch_remote.value_or(std::string{}));
          pr_base_ref.has_value()) {
        return pr_base_ref;
      }
    }
  }

  if (!origin_head.empty()) {
    return GitBranchReference{
        .ref = origin_head,
        .label = ShortRefLabel(origin_head),
    };
  }

  if (has_main) {
    return GitBranchReference{.ref = "refs/heads/main", .label = "main"};
  }
  if (has_master) {
    return GitBranchReference{.ref = "refs/heads/master", .label = "master"};
  }

  if (!current_upstream.empty()) {
    return GitBranchReference{
        .ref = current_upstream,
        .label = ShortRefLabel(current_upstream),
    };
  }

  return std::nullopt;
}

std::string GitMergeBase(const std::filesystem::path& root, const platform::ProcessLauncher& launcher,
                         std::string_view first, std::string_view second) {
  GitRepository::CommandResult result =
      GitRepository(root, launcher).Execute({"merge-base", "--end-of-options", first, second});
  util::TrimTrailingLineEndings(&result.output);
  return result.success() ? std::move(result.output) : std::string();
}

std::vector<GitBranchFileEntry> ParseGitBranchDiffNameStatusZ(std::string_view output) {
  std::vector<GitBranchFileEntry> entries;
  const std::vector<std::string_view> tokens =
      util::SplitNulDelimited(output, kMaxGitCollectionEntries * 3 + 2);
  for (std::size_t i = 0; i < tokens.size() && entries.size() < kMaxGitCollectionEntries;) {
    const std::string_view status_token = tokens[i++];
    if (status_token.empty()) {
      continue;
    }
    if (i >= tokens.size()) {
      break;
    }
    const char code = status_token.front();
    std::string_view path_token = tokens[i++];
    std::string_view old_path;
    if ((code == 'R' || code == 'C') && i < tokens.size()) {
      if (!tokens[i].empty()) {
        old_path = path_token;
        path_token = tokens[i];
      }
      ++i;
    }
    if (path_token.empty()) {
      continue;
    }
    entries.push_back(GitBranchFileEntry{
        .relative_path = std::filesystem::path(std::string(path_token)).lexically_normal(),
        .old_path = std::filesystem::path(std::string(old_path)).lexically_normal(),
        .status = GitPorcelainParser::StatusFromDiffCode(code),
    });
  }

  std::sort(entries.begin(), entries.end(), [](const GitBranchFileEntry& lhs,
                                               const GitBranchFileEntry& rhs) {
    return lhs.relative_path.native() < rhs.relative_path.native();
  });
  return entries;
}

std::optional<std::filesystem::path> GitRenameSource(const std::filesystem::path& root,
                                                     const platform::ProcessLauncher& launcher,
                                                     const std::filesystem::path& absolute_path,
                                                     const std::string& from_ref,
                                                     const std::optional<std::string>& to_ref) {
  const GitRepository repo(root, launcher);
  const auto relative = repo.ToRelative(absolute_path);
  if (!relative.has_value()) {
    return std::nullopt;
  }
  std::vector<std::string> arguments{"diff", "--name-status", "-z", "--find-renames", "--diff-filter=R",
                                     "--end-of-options", from_ref};
  if (to_ref.has_value()) {
    arguments.push_back(*to_ref);
  }
  const auto result = repo.Execute(arguments);
  if (!result.success()) {
    return std::nullopt;
  }
  const std::vector<GitBranchFileEntry> renamed = ParseGitBranchDiffNameStatusZ(result.output);
  const auto found = std::ranges::find(renamed, relative->lexically_normal(), &GitBranchFileEntry::relative_path);
  return found == renamed.end() ? std::nullopt : std::optional(repo.root() / found->old_path);
}

std::optional<std::vector<GitBranchFileEntry>> CollectGitBranchOutgoingFiles(
    const std::filesystem::path& root, const platform::ProcessLauncher& launcher,
    std::string_view base_ref) {
  const GitRepository repo(root, launcher);
  if (base_ref.empty() || !repo.IsValid()) {
    return std::nullopt;
  }

  const auto result = repo.Execute({"diff", "--name-status", "-z", "--find-renames",
                                    "--end-of-options", std::string(base_ref) + "...HEAD"});
  if (!result.success()) {
    return std::nullopt;
  }

  return ParseGitBranchDiffNameStatusZ(result.output);
}

std::optional<std::vector<GitBranchFileEntry>> CollectGitWorkingTreeDiffFiles(
    const std::filesystem::path& root, const platform::ProcessLauncher& launcher,
    std::string_view ref) {
  const GitRepository repo(root, launcher);
  if (ref.empty() || !repo.IsValid()) {
    return std::nullopt;
  }

  const auto result = repo.Execute({"diff", "--name-status", "-z", "--find-renames",
                                    "--end-of-options", std::string(ref)});
  if (!result.success()) {
    return std::nullopt;
  }

  return ParseGitBranchDiffNameStatusZ(result.output);
}

std::optional<std::vector<std::filesystem::path>> CollectGitCommitChangedFiles(
    const std::filesystem::path& root, const platform::ProcessLauncher& launcher,
    std::string_view commit_hash) {
  const GitRepository repo(root, launcher);
  if (commit_hash.empty() || !repo.IsValid()) {
    return std::nullopt;
  }

  const auto result = repo.Execute({"diff-tree", "--no-commit-id", "--name-only", "-r", "-z",
                                    "--root", "-m", "--first-parent", "--end-of-options",
                                    std::string(commit_hash)});
  if (!result.success()) {
    return std::nullopt;
  }

  std::vector<std::filesystem::path> paths;
  for (const std::string_view record :
       util::SplitNulDelimited(result.output, kMaxGitCollectionEntries + 8)) {
    if (paths.size() >= kMaxGitCollectionEntries) {
      break;
    }
    if (record.empty()) {
      continue;
    }
    paths.push_back(std::filesystem::path(record).lexically_normal());
  }
  std::sort(paths.begin(), paths.end());
  paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
  return paths;
}

}
