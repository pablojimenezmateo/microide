#include "project/GitRepository.h"

#include "project/GitMetadataSource.h"

#include "project/GitCommandUtil.h"
#include "project/GitPorcelainParser.h"
#include "util/Parse.h"
#include "util/StringUtil.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace microide::project {

namespace gitutil = microide::project::internal;

namespace {

constexpr auto kIndexLockRetryDelay = std::chrono::milliseconds(150);
constexpr std::size_t kMaxReasonBytes = 240;

bool IndexLockIsHeld(const internal::CommandResult& result) {
  return !result.success() && result.output.find("index.lock") != std::string::npos &&
         result.output.find("File exists") != std::string::npos;
}

std::string WhatGitSaid(const internal::CommandResult& result) {
  if (result.timed_out) {
    return "git did not finish in time";
  }
  std::string_view said;
  std::string_view first;
  for (std::string_view rest = result.output; !rest.empty() && said.empty();) {
    const std::size_t end = rest.find('\n');
    const std::string_view line = util::TrimAsciiWhitespaceView(rest.substr(0, end));
    rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
    for (const std::string_view prefix : {std::string_view("fatal: "), std::string_view("error: ")}) {
      if (line.starts_with(prefix)) {
        said = line.substr(prefix.size());
      }
    }
    if (first.empty()) {
      first = line;
    }
  }
  std::string reason(said.empty() ? first : said);
  if (reason.empty()) {
    return "git exited with status " + std::to_string(result.exit_code);
  }
  if (util::TruncateUtf8ToByteBudget(reason, kMaxReasonBytes)) {
    reason += "\xe2\x80\xa6";
  }
  return reason;
}

std::vector<std::string> OwnArguments(std::initializer_list<std::string_view> arguments) {
  std::vector<std::string> owned;
  owned.reserve(arguments.size());
  for (std::string_view argument : arguments) {
    owned.emplace_back(argument);
  }
  return owned;
}

}

GitRepository::GitRepository(std::filesystem::path root, const platform::ProcessLauncher& launcher)
    : root_(std::move(root)), launcher_(&launcher) {
  if (!root_.empty()) {
    root_ = root_.lexically_normal();
  }
}

bool GitRepository::IsValid() const {
  return GitMetadataFor(*launcher_).IsRepository(root_);
}

std::optional<std::filesystem::path> GitRepository::ToRelative(
    const std::filesystem::path& absolute_path) const {
  return gitutil::AbsoluteToRelativePath(root_, absolute_path);
}

std::filesystem::path GitRepository::ToAbsolute(
    const std::filesystem::path& relative_path) const {
  return (root_ / relative_path).lexically_normal();
}

GitRepository::CommandResult GitRepository::Execute(
    std::initializer_list<std::string_view> arguments,
    bool silence_stderr,
    int timeout_ms) const {
  return Execute(OwnArguments(arguments), silence_stderr, timeout_ms);
}

GitRepository::CommandResult GitRepository::Execute(
    const std::vector<std::string>& arguments,
    bool silence_stderr,
    int timeout_ms) const {
  return gitutil::ReadGitCommandOutput(*launcher_, root_, std::vector<std::string>(arguments),
                                      silence_stderr, timeout_ms);
}

GitRepository::CommandResult GitRepository::ExecuteWithStdin(
    const std::vector<std::string>& arguments,
    std::string stdin_text,
    bool silence_stderr,
    int timeout_ms) const {
  return gitutil::ReadGitCommandOutputWithStdin(*launcher_, root_,
                                               std::vector<std::string>(arguments),
                                               std::move(stdin_text), silence_stderr, timeout_ms);
}

GitRepository::CommandResult GitRepository::ExecuteWithEnvironment(
    const std::vector<std::string>& arguments,
    std::vector<platform::SubprocessEnvironmentOverride> environment,
    int timeout_ms) const {
  return gitutil::ReadGitCommandOutputWithStdin(*launcher_, root_, std::vector<std::string>(arguments), {},
                                               true, timeout_ms, std::move(environment));
}

bool GitRepository::ExecuteSucceeds(std::initializer_list<std::string_view> arguments,
                                    bool silence_stderr) const {
  return Execute(arguments, silence_stderr).success();
}

bool GitRepository::ExecuteSucceeds(const std::vector<std::string>& arguments,
                                    bool silence_stderr) const {
  return Execute(arguments, silence_stderr).success();
}

std::optional<std::vector<GitWorkingTreeEntry>> GitRepository::GetWorkingTreeEntries() const {
  const auto result = Execute({"status", "--porcelain=v1", "-z", "--untracked-files=all"});
  if (!result.success() || result.truncated) {
    return std::nullopt;
  }
  if (result.output.empty()) {
    return std::vector<GitWorkingTreeEntry>{};
  }
  return GitPorcelainParser::ParseWorkingTreeEntries(result.output);
}

GitFileHistoryResult GitRepository::GetFileHistory(
    const std::filesystem::path& relative_path) const {
  constexpr std::size_t kMaxFileHistoryCommits = 5000;
  const auto result = Execute({"log", "--follow", "--no-color", "-n", "5001",
                               "--pretty=format:%H%x1f%h%x1f%an%x1f%ar%x1f%s", "--",
                               relative_path.generic_string()});
  if (!result.success()) {
    return {};
  }
  GitFileHistoryResult history;
  history.commits = GitPorcelainParser::ParseLog(result.output);
  if (history.commits.size() > kMaxFileHistoryCommits) {
    history.commits.resize(kMaxFileHistoryCommits);
    history.truncated = true;
  }
  return history;
}

bool GitRepository::FileExistsAtRevision(const std::filesystem::path& relative_path,
                                         std::string_view revision) const {
  return ExecuteSucceeds({"cat-file", "-e", "--end-of-options",
                          std::string(revision) + ":" + relative_path.generic_string()});
}

std::optional<GitRepository::BlobAtRevision> GitRepository::InterpretBlobResult(
    const CommandResult& result) {
  if (!result.success() && !result.truncated) {
    return std::nullopt;
  }
  return BlobAtRevision{.content = result.output, .truncated = result.truncated};
}

bool GitRepository::ReadNextBatchBlob(std::string_view output,
                                     std::size_t& offset,
                                     BlobLookup& out) {
  if (offset >= output.size()) {
    return false;
  }
  const std::size_t header_end = output.find('\n', offset);
  if (header_end == std::string_view::npos) {
    return false;
  }
  const std::string_view header = output.substr(offset, header_end - offset);

  const std::size_t size_space = header.rfind(' ');
  const std::size_t type_space =
      size_space == std::string_view::npos ? std::string_view::npos
                                           : header.rfind(' ', size_space - 1);
  std::optional<std::size_t> size;
  if (type_space != std::string_view::npos) {
    const std::string_view type = header.substr(type_space + 1, size_space - type_space - 1);
    if (type == "blob") {
      size = util::ParseSize(header.substr(size_space + 1));
    }
  }
  if (!size.has_value()) {
    offset = header_end + 1;
    out = BlobLookup{};
    return true;
  }

  const std::size_t payload_start = header_end + 1;
  const std::size_t available = output.size() - payload_start;
  const std::size_t taken = std::min(*size, available);
  out = BlobLookup{
      .exists = true,
      .content = std::string(output.substr(payload_start, taken)),
      .truncated = taken < *size,
  };
  offset = std::min(payload_start + taken + 1, output.size());
  return true;
}

std::optional<GitRepository::BlobLookup> GitRepository::InterpretBatchBlobResult(
    const CommandResult& result) {
  if (!result.success() && !result.truncated) {
    return std::nullopt;
  }
  std::size_t offset = 0;
  BlobLookup lookup;
  if (!ReadNextBatchBlob(result.output, offset, lookup)) {
    return std::nullopt;
  }
  lookup.truncated = lookup.truncated || (result.truncated && lookup.exists);
  return lookup;
}

std::vector<std::optional<GitRepository::BlobLookup>> GitRepository::LookupBlobsAtRevisions(
    const std::vector<BlobRequest>& requests) const {
  std::vector<std::optional<BlobLookup>> answers(requests.size());
  if (requests.empty()) {
    return answers;
  }

  constexpr std::size_t kBlobsPerSpawn = 128;

  std::vector<std::size_t> chunk_indices;
  chunk_indices.reserve(std::min(requests.size(), kBlobsPerSpawn));
  std::string stdin_text;

  const auto flush = [&]() {
    if (chunk_indices.empty()) {
      return;
    }
    const CommandResult result =
        ExecuteWithStdin({"cat-file", "--batch"}, std::move(stdin_text));
    stdin_text.clear();
    if (result.success() || result.truncated) {
      std::size_t offset = 0;
      for (const std::size_t index : chunk_indices) {
        BlobLookup lookup;
        if (!ReadNextBatchBlob(result.output, offset, lookup)) {
          break;
        }
        answers[index] = std::move(lookup);
      }
    }
    chunk_indices.clear();
  };

  for (std::size_t index = 0; index < requests.size(); ++index) {
    const BlobRequest& request = requests[index];
    std::string spec = request.revision + ":" + request.relative_path.generic_string();
    if (spec.find('\n') != std::string::npos) {
      continue;
    }
    stdin_text += spec;
    stdin_text.push_back('\n');
    chunk_indices.push_back(index);
    if (chunk_indices.size() >= kBlobsPerSpawn) {
      flush();
    }
  }
  flush();
  return answers;
}

std::optional<GitRepository::BlobLookup> GitRepository::LookupBlobAtRevision(
    const std::filesystem::path& relative_path,
    std::string_view revision) const {
  std::string spec;
  spec.reserve(revision.size() + 1 + relative_path.native().size() + 1);
  spec.append(revision);
  spec.push_back(':');
  spec.append(relative_path.generic_string());
  if (spec.find('\n') != std::string::npos) {
    return std::nullopt;
  }
  spec.push_back('\n');
  return InterpretBatchBlobResult(
      ExecuteWithStdin({"cat-file", "--batch"}, std::move(spec)));
}

std::optional<GitRepository::BlobAtRevision> GitRepository::ReadBlobAtRevision(
    const std::filesystem::path& relative_path,
    std::string_view revision) const {
  const auto result = Execute(
      {"show", "--end-of-options", std::string(revision) + ":" + relative_path.generic_string()});
  return InterpretBlobResult(result);
}

std::optional<std::string> GitRepository::ReadFileAtRevision(
    const std::filesystem::path& relative_path,
    std::string_view revision) const {
  auto blob = ReadBlobAtRevision(relative_path, revision);
  if (!blob.has_value()) {
    return std::nullopt;
  }
  return std::move(blob->content);
}

bool GitRepository::HasHeadCommit() const {
  return ExecuteSucceeds({"rev-parse", "--verify", "HEAD"});
}

bool GitRepository::FileIsTracked(const std::filesystem::path& relative_path) const {
  return ExecuteSucceeds({"ls-files", "--error-unmatch", "--", relative_path.generic_string()});
}

bool GitRepository::FileIsWorkingTreeClean(const std::filesystem::path& relative_path) const {
  const auto result = Execute(
      {"status", "--porcelain=v1", "-z", "--untracked-files=all", "--",
       relative_path.generic_string()});
  return result.success() && result.output.empty();
}

GitChange GitRepository::Stage(const std::filesystem::path& relative_path) const {
  return Mutate({"add", "--", relative_path.generic_string()});
}

GitChange GitRepository::Mutate(const std::vector<std::string>& arguments) const {
  CommandResult result = Execute(arguments, false);
  if (IndexLockIsHeld(result)) {
    std::this_thread::sleep_for(kIndexLockRetryDelay);
    result = Execute(arguments, false);
  }
  if (result.success()) {
    return GitChange{.ok = true};
  }
  return GitChange{.ok = false, .reason = WhatGitSaid(result)};
}

std::optional<std::filesystem::path> GitRepository::StagedRenameSource(
    const std::filesystem::path& dest_relative) const {
  const std::string dest = dest_relative.generic_string();
  const auto result = Execute({"diff", "--cached", "--name-status", "-M", "-z"});
  if (!result.success()) {
    return std::nullopt;
  }
  constexpr std::size_t kMaxStagedRenameRecords = 50000 * 3 + 2;
  const std::vector<std::string_view> records =
      util::SplitNulDelimited(result.output, kMaxStagedRenameRecords);
  for (std::size_t i = 0; i + 1 < records.size();) {
    const std::string_view status = records[i];
    if (status.empty()) {
      ++i;
      continue;
    }
    if ((status[0] == 'R' || status[0] == 'C') && i + 2 < records.size()) {
      if (records[i + 2] == dest) {
        return std::filesystem::path(records[i + 1]);
      }
      i += 3;
    } else {
      i += 2;
    }
  }
  return std::nullopt;
}

GitChange GitRepository::Unstage(const std::filesystem::path& relative_path,
                                 bool may_be_staged_rename) const {
  if (may_be_staged_rename) {
    if (const auto rename_source = StagedRenameSource(relative_path); rename_source.has_value()) {
      return Mutate({"restore", "--staged", "--", rename_source->generic_string(), relative_path.generic_string()});
    }
  }
  if (FileExistsAtRevision(relative_path)) {
    return Mutate({"restore", "--staged", "--", relative_path.generic_string()});
  }
  return Mutate({"rm", "--cached", "--", relative_path.generic_string()});
}

GitChange GitRepository::Discard(const std::filesystem::path& relative_path,
                                 bool may_be_staged_rename) const {
  if (may_be_staged_rename) {
    if (const auto rename_source = StagedRenameSource(relative_path); rename_source.has_value()) {
      return Mutate({"restore", "--source=HEAD", "--staged", "--worktree", "--", rename_source->generic_string(),
                     relative_path.generic_string()});
    }
  }
  if (FileExistsAtRevision(relative_path)) {
    return Mutate({"restore", "--source=HEAD", "--staged", "--worktree", "--", relative_path.generic_string()});
  }

  std::error_code dir_error;
  const std::filesystem::file_status node_status =
      std::filesystem::symlink_status(root_ / relative_path, dir_error);
  if (node_status.type() == std::filesystem::file_type::none) {
    return GitChange{.ok = false, .reason = "it is not on disk"};
  }
  if (std::filesystem::is_directory(node_status)) {
    return GitChange{.ok = false, .reason = "it is a directory"};
  }
  GitChange removed = Mutate({"rm", "-f", "--cached", "--ignore-unmatch", "--", relative_path.generic_string()});
  if (!removed.ok) {
    return removed;
  }
  return Mutate({"clean", "-f", "--", relative_path.generic_string()});
}

GitChange GitRepository::StageAll() const {
  return Mutate({"add", "-A", "--", "."});
}

GitChange GitRepository::DiscardAll(bool remove_untracked) const {
  const std::vector<std::vector<std::string>> steps =
      HasHeadCommit()
          ? std::vector<std::vector<std::string>>{{"reset", "--quiet", "HEAD", "--", "."},
                                                  {"restore", "--source=HEAD", "--worktree", "--", "."}}
          : std::vector<std::vector<std::string>>{{"rm", "-r", "-f", "--cached", "--ignore-unmatch", "--", "."}};
  for (const std::vector<std::string>& step : steps) {
    if (GitChange done = Mutate(step); !done.ok) {
      return done;
    }
  }
  return remove_untracked ? Mutate({"clean", "-fd", "--", "."}) : GitChange{.ok = true};
}

}
