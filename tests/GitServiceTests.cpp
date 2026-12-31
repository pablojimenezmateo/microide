#include "TestSupport.h"
#include "parity/LoopbackLocality.h"
#include "support/LocalLauncherWrapper.h"

#include "platform/ProcessLauncher.h"

#include "CompareSummary.h"

#include "compare/CompareModel.h"
#include "project/GitCompareService.h"
#include "project/GitPorcelainParser.h"
#include "project/GitRepository.h"
#include "project/GitStatusService.h"
#include "workspace/git/WorkspaceGitOutgoingBase.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

#include <unistd.h>

namespace microide::tests {
namespace {

using microide::compare::BuildCompareModel;
using microide::compare::CompareModel;
using microide::compare::CompareRowKind;
using microide::project::CollectGitBranches;
using microide::project::CollectGitBranchOutgoingFiles;
using microide::project::CollectGitFileHistory;
using microide::project::CollectGitRecentCommits;
using microide::project::CollectGitWorkingTreeEntries;

namespace {
std::vector<microide::project::GitWorkingTreeEntry> RequireWorkingTreeEntries(
    const std::filesystem::path& root) {
  std::optional<std::vector<microide::project::GitWorkingTreeEntry>> entries =
      CollectGitWorkingTreeEntries(root, microide::platform::LocalProcessLauncher());
  Expect(entries.has_value(), "git must have answered the working-tree query");
  return std::move(*entries);
}
}
using microide::project::GitDiscardAll;
using microide::project::GitDiscardPath;
using microide::project::GitFileStatus;
using microide::project::GitPorcelainParser;
using microide::project::GitRepository;
using microide::project::GitStageAll;
using microide::project::GitStagePath;
using microide::project::GitUnstagePath;
using microide::project::ReadGitFileAtCommit;
using microide::project::ResolveGitBaseReference;
using microide::workspace::OutgoingBaseChoice;
using microide::workspace::ResolveGitOutgoingBase;

void TestGitCompareFixture() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  const auto base_dir = FixturePath("diff/git/base");
  const auto head_dir = FixturePath("diff/git/head");
  CopyTree(base_dir, repo_path);

  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base fixture", "base fixture");

  const auto tracked_file = repo_path / "src/session.cpp";
  const auto new_file = repo_path / "src/new_panel.cpp";
  WriteFile(tracked_file, ReadFile(head_dir / "src/session.cpp"));
  WriteFile(new_file, ReadFile(head_dir / "src/new_panel.cpp"));
  CommitAll(repo_path, "head fixture", "head fixture");

  const auto history = CollectGitFileHistory(repo_path, platform::LocalProcessLauncher(),
                                             tracked_file).commits;
  Expect(history.size() == 2, "tracked file should have two commits in history");
  Expect(history[0].subject == "head fixture", "newest history entry subject mismatch");
  Expect(history[1].subject == "base fixture", "oldest history entry subject mismatch");

  const auto latest = ReadGitFileAtCommit(repo_path, platform::LocalProcessLauncher(), tracked_file,
                                          history[0].hash);
  const auto original = ReadGitFileAtCommit(repo_path, platform::LocalProcessLauncher(),
                                            tracked_file, history[1].hash);
  Expect(latest.has_value(), "latest commit read should succeed");
  Expect(original.has_value(), "base commit read should succeed");
  Expect(latest->exists, "latest tracked file should exist");
  Expect(original->exists, "base tracked file should exist");
  Expect(latest->content == ReadFile(head_dir / "src/session.cpp"), "latest content mismatch");
  Expect(original->content == ReadFile(base_dir / "src/session.cpp"), "base content mismatch");

  const auto missing_in_base = ReadGitFileAtCommit(repo_path, platform::LocalProcessLauncher(),
                                                   new_file, history[1].hash);
  Expect(missing_in_base.has_value(), "missing file at base commit should produce result");
  Expect(!missing_in_base->exists, "new file should not exist in base commit");
  Expect(missing_in_base->content.empty(), "missing file should have empty content");

  const auto compare_model =
      BuildCompareModel(ReadFile(base_dir / "src/session.cpp"), ReadFile(head_dir / "src/session.cpp"));
  const auto compare_summary = Summarize(compare_model);
  Expect(compare_model.hunks.size() == 3, "git session fixture should produce 3 hunks");
  Expect(compare_model.rows.size() == 27,
         "git session fixture should preserve the terminal empty row");
  Expect(compare_summary.unchanged == 19,
         "git session fixture should keep unchanged rows plus the terminal empty row");
  Expect(compare_summary.modified == 2, "git session fixture should produce 2 modified rows");
  Expect(compare_summary.added == 6, "git session fixture should produce 6 added rows");
  Expect(compare_summary.deleted == 0, "git session fixture should produce no deleted row");
}

void TestGitWorkingTreeStatusAndActions() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  const auto base_dir = FixturePath("diff/git/base");
  CopyTree(base_dir, repo_path);

  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base fixture", "base fixture");

  const auto modified_file = repo_path / "README.md";
  const auto deleted_file = repo_path / "src/session.cpp";
  const auto untracked_file = repo_path / "scratch.txt";
  WriteFile(modified_file, ReadFile(modified_file) + "\nworking tree change\n");
  std::filesystem::remove(deleted_file);
  WriteFile(untracked_file, "untracked content\n");

  auto entries = RequireWorkingTreeEntries(repo_path);
  Expect(entries.size() == 3, "working tree fixture should report three changed files");

  bool saw_deleted = false;
  bool saw_modified = false;
  bool saw_untracked = false;
  for (const auto& entry : entries) {
    if (entry.relative_path == std::filesystem::path("README.md")) {
      saw_modified = true;
      Expect(entry.status == GitFileStatus::Modified,
             "modified file should be reported as modified");
      Expect(!entry.staged, "modified file should start unstaged");
    }
    if (entry.relative_path == std::filesystem::path("src/session.cpp")) {
      saw_deleted = true;
      Expect(entry.status == GitFileStatus::Deleted,
             "deleted file should be reported as deleted");
    }
    if (entry.relative_path == std::filesystem::path("scratch.txt")) {
      saw_untracked = true;
      Expect(entry.status == GitFileStatus::Untracked,
             "untracked file should be reported as untracked");
    }
  }
  Expect(saw_modified && saw_deleted && saw_untracked,
         "working tree fixture should include modified, deleted, and untracked files");

  Expect(GitStagePath(repo_path, microide::platform::LocalProcessLauncher(), modified_file).ok,
         "git stage should succeed for modified file");
  entries = RequireWorkingTreeEntries(repo_path);
  const auto staged_it = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) {
    return entry.relative_path == std::filesystem::path("README.md");
  });
  Expect(staged_it != entries.end(),
         "staged modified file should still appear in working tree view");
  Expect(staged_it->staged, "modified file should report staged after git add");

  Expect(GitUnstagePath(repo_path, microide::platform::LocalProcessLauncher(), modified_file).ok,
         "git unstage should succeed for modified file");
  entries = RequireWorkingTreeEntries(repo_path);
  const auto unstaged_it = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) {
    return entry.relative_path == std::filesystem::path("README.md");
  });
  Expect(unstaged_it != entries.end(),
         "unstaged modified file should still appear in working tree view");
  Expect(!unstaged_it->staged, "modified file should report unstaged after git unstage");

  Expect(GitDiscardPath(repo_path, microide::platform::LocalProcessLauncher(), untracked_file).ok,
         "discard should remove untracked file");
  Expect(!std::filesystem::exists(untracked_file), "discard should delete untracked file");

  Expect(GitDiscardPath(repo_path, microide::platform::LocalProcessLauncher(), deleted_file).ok,
         "discard should restore deleted tracked file");
  Expect(std::filesystem::exists(deleted_file),
         "discard should restore deleted tracked file on disk");

  Expect(GitDiscardPath(repo_path, microide::platform::LocalProcessLauncher(), modified_file).ok,
         "discard should restore modified tracked file");
  Expect(ReadFile(modified_file) == ReadFile(base_dir / "README.md"),
         "discard should restore tracked file to HEAD content");

  const auto untracked_dir = repo_path / "untracked_pkg";
  std::filesystem::create_directories(untracked_dir);
  WriteFile(untracked_dir / "keep.txt", "precious\n");
  Expect(!GitDiscardPath(repo_path, microide::platform::LocalProcessLauncher(), untracked_dir).ok,
         "discarding an untracked directory row is refused, not a recursive clean");
  Expect(std::filesystem::exists(untracked_dir / "keep.txt"),
         "the untracked directory and its files survive a refused discard");
}

void TestGitOutgoingBranchFiles() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  const auto base_dir = FixturePath("diff/git/base");
  const auto head_dir = FixturePath("diff/git/head");
  CopyTree(base_dir, repo_path);

  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base fixture", "base fixture");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "feature/git-view"},
                           "git checkout feature branch");

  WriteFile(repo_path / "src/session.cpp", ReadFile(head_dir / "src/session.cpp"));
  WriteFile(repo_path / "src/new_panel.cpp", ReadFile(head_dir / "src/new_panel.cpp"));
  CommitAll(repo_path, "feature fixture", "feature fixture");

  const auto base_ref = ResolveGitBaseReference(repo_path, platform::LocalProcessLauncher());
  Expect(base_ref.has_value(), "git base reference should resolve in a main-based repo");
  Expect(base_ref->ref == "refs/heads/main",
         "local repo without remotes should resolve the full refs/heads/main as the base ref");
  Expect(base_ref->label == "main", "the base label stays the short branch name");

  const auto outgoing = CollectGitBranchOutgoingFiles(repo_path, platform::LocalProcessLauncher(),
                                                      base_ref->ref).value();
  Expect(outgoing.size() == 2, "feature branch should report two outgoing files");

  bool saw_modified = false;
  bool saw_added = false;
  for (const auto& entry : outgoing) {
    if (entry.relative_path == std::filesystem::path("src/session.cpp")) {
      saw_modified = true;
      Expect(entry.status == GitFileStatus::Modified,
             "tracked changed file should be outgoing modified");
    }
    if (entry.relative_path == std::filesystem::path("src/new_panel.cpp")) {
      saw_added = true;
      Expect(entry.status == GitFileStatus::Added, "new file should be outgoing added");
    }
  }
  Expect(saw_modified && saw_added,
         "outgoing branch list should include both changed files");
}

void TestGitOutgoingBaseChoiceResolution() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "src" / "alpha.cpp", "int alpha() {\n  return 1;\n}\n");
  WriteFile(repo_path / "src" / "beta.cpp", "int beta() {\n  return 2;\n}\n");

  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base fixture", "base fixture");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "feature/outgoing-base"},
                           "git checkout feature branch");

  WriteFile(repo_path / "src" / "alpha.cpp", "int alpha() {\n  return 10;\n}\n");
  CommitAll(repo_path, "feature alpha", "feature alpha");
  WriteFile(repo_path / "src" / "beta.cpp", "int beta() {\n  return 20;\n}\n");
  CommitAll(repo_path, "feature beta", "feature beta");

  const auto auto_base = ResolveGitOutgoingBase(
      repo_path, platform::LocalProcessLauncher(),
          OutgoingBaseChoice{.kind = OutgoingBaseChoice::Kind::Auto, .custom_ref = {}}, true);
  Expect(auto_base.repo_available && auto_base.base_ref == "refs/heads/main" &&
             auto_base.base_label == "main",
         "auto outgoing base should resolve the full base ref with the short label");
  const auto auto_outgoing = CollectGitBranchOutgoingFiles(repo_path,
                                                           platform::LocalProcessLauncher(),
                                                               auto_base.base_ref).value();
  Expect(auto_outgoing.size() == 2,
         "auto outgoing base should include both commits ahead of the base branch");

  const auto previous_commit = ResolveGitOutgoingBase(
      repo_path, platform::LocalProcessLauncher(),
      OutgoingBaseChoice{.kind = OutgoingBaseChoice::Kind::PreviousCommit, .custom_ref = {}}, true);
  Expect(previous_commit.repo_available && previous_commit.base_ref == "HEAD~1" &&
             previous_commit.base_label == "HEAD~1",
         "previous-commit outgoing base should map to HEAD~1");
  const auto previous_outgoing =
      CollectGitBranchOutgoingFiles(repo_path, platform::LocalProcessLauncher(),
                                    previous_commit.base_ref).value();
  Expect(previous_outgoing.size() == 1 &&
             previous_outgoing.front().relative_path == std::filesystem::path("src/beta.cpp"),
         "previous-commit outgoing base should limit results to the latest commit delta");

  const auto specific_ref = ResolveGitOutgoingBase(
      repo_path, platform::LocalProcessLauncher(),
      OutgoingBaseChoice{.kind = OutgoingBaseChoice::Kind::SpecificRef, .custom_ref = "HEAD~2"},
      true);
  Expect(specific_ref.repo_available && specific_ref.base_ref == "HEAD~2" &&
             specific_ref.base_label == "HEAD~2",
         "specific-ref outgoing base should preserve the exact ref string");
  const auto specific_outgoing = CollectGitBranchOutgoingFiles(repo_path,
                                                               platform::LocalProcessLauncher(),
                                                                   specific_ref.base_ref).value();
  Expect(specific_outgoing.size() == 2,
         "specific-ref outgoing base should pass the custom ref through unchanged");
}

void TestGitBranchAndRecentCommitCollection() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "README.md", "hello\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "first commit", "first commit");
  WriteFile(repo_path / "README.md", "hello world\n");
  CommitAll(repo_path, "second commit", "second commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "feature/topic"},
                           "git checkout feature branch");

  const auto branches = CollectGitBranches(repo_path, platform::LocalProcessLauncher());
  bool saw_main = false;
  bool saw_feature = false;
  for (const auto& branch : branches) {
    Expect(branch.label.find("/HEAD") == std::string::npos,
           "branch collection should skip symbolic HEAD refs");
    if (branch.label == "main") {
      saw_main = true;
      Expect(branch.ref == "refs/heads/main",
             "a local branch's ref is the full refs/heads/ ref, not the short label");
    }
    if (branch.label == "feature/topic") {
      saw_feature = true;
      Expect(branch.ref == "refs/heads/feature/topic",
             "feature branch ref is the full refname");
    }
  }
  Expect(saw_main && saw_feature,
         "branch collection should list both local branches by short label");

  const auto recent = CollectGitRecentCommits(repo_path, platform::LocalProcessLauncher(), 10);
  Expect(recent.size() == 2, "recent commit collection should return both commits on HEAD");
  Expect(recent[0].subject == "second commit",
         "recent commit collection should list newest commit first");
  Expect(!recent[0].short_hash.empty() && !recent[0].relative_date.empty(),
         "recent commit collection should populate short hash and relative date");

  const auto capped = CollectGitRecentCommits(repo_path, platform::LocalProcessLauncher(), 1);
  Expect(capped.size() == 1, "recent commit collection should honor the limit");

  static constexpr std::size_t kRecentCommitHelperCap = 1000;
  const auto over_cap = CollectGitRecentCommits(repo_path, platform::LocalProcessLauncher(),
                                                1'000'000);
  Expect(over_cap.size() <= kRecentCommitHelperCap,
         "over-cap recent-commit request must be clamped to the helper cap");
  Expect(over_cap.size() == 2,
         "over-cap request should still return every available commit on HEAD");
}

void TestRecentCommitsOnUnbornBranchIsEmpty() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);

  const auto recent = CollectGitRecentCommits(repo_path, platform::LocalProcessLauncher(), 10);
  Expect(recent.empty(), "recent-commit collection on an unborn branch must be empty");
}

void TestGitBaseReferenceRulesInTwoProcesses() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base");

  {
    const tests::parity::RecordingLocalLauncher launcher;
    const auto base_ref = ResolveGitBaseReference(repo_path, launcher);
    Expect(base_ref.has_value() && base_ref->ref == "refs/heads/main",
           "with no remote, the local main is the base");
    Expect(launcher.spawns().size() == 2,
           "one for-each-ref and one config probe; got " +
               std::to_string(launcher.spawns().size()));
  }

  RequireGitCommandSuccess(repo_path, {"update-ref", "refs/remotes/origin/develop", "HEAD"},
                           "fake a remote branch");
  RequireGitCommandSuccess(repo_path,
                           {"symbolic-ref", "refs/remotes/origin/HEAD", "refs/remotes/origin/develop"},
                           "point origin/HEAD at it");
  {
    const auto base_ref = ResolveGitBaseReference(repo_path, platform::LocalProcessLauncher());
    Expect(base_ref.has_value() && base_ref->ref == "refs/remotes/origin/develop" &&
               base_ref->label == "origin/develop",
           "origin/HEAD outranks the local main");
  }

  RequireGitCommandSuccess(repo_path, {"symbolic-ref", "--delete", "refs/remotes/origin/HEAD"},
                           "drop origin/HEAD");
  RequireGitCommandSuccess(repo_path, {"branch", "-m", "main", "trunk"}, "no main/master");
  RequireGitCommandSuccess(repo_path, {"update-ref", "refs/remotes/up/trunk", "HEAD"},
                           "an upstream ref");
  RequireGitCommandSuccess(repo_path, {"config", "branch.trunk.remote", "up"}, "upstream remote");
  RequireGitCommandSuccess(repo_path, {"config", "branch.trunk.merge", "refs/heads/trunk"},
                           "upstream merge");
  RequireGitCommandSuccess(repo_path, {"config", "remote.up.fetch", "+refs/heads/*:refs/remotes/up/*"},
                           "upstream fetch spec");
  {
    const auto base_ref = ResolveGitBaseReference(repo_path, platform::LocalProcessLauncher());
    Expect(base_ref.has_value() && base_ref->ref == "up/trunk",
           "with no origin/HEAD and no main/master, the upstream is the base; got " +
               (base_ref.has_value() ? base_ref->ref : std::string("none")));
  }
}

void TestGitResolvePrBaseReferenceFromGhMergeBase() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  const auto base_dir = FixturePath("diff/git/base");
  CopyTree(base_dir, repo_path);

  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base fixture", "base fixture");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "release/2.0"},
                           "git checkout release branch");
  WriteFile(repo_path / "README.md", ReadFile(repo_path / "README.md") + "\nrelease-only\n");
  CommitAll(repo_path, "release fixture", "release fixture");

  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "feature/pr-base"},
                           "git checkout feature branch");
  WriteFile(repo_path / "src/pr_only.cpp", "int main() { return 0; }\n");
  CommitAll(repo_path, "feature fixture", "feature fixture");
  RequireGitCommandSuccess(repo_path,
                           {"config", "branch.feature/pr-base.gh-merge-base", "release/2.0"},
                           "git config gh merge base");

  const auto base_ref = ResolveGitBaseReference(repo_path, platform::LocalProcessLauncher());
  Expect(base_ref.has_value(), "git base reference should resolve from gh-merge-base");
  Expect(base_ref->ref == "refs/heads/release/2.0",
         "gh-merge-base should override the default branch when resolving the PR base");

  const auto outgoing = CollectGitBranchOutgoingFiles(repo_path, platform::LocalProcessLauncher(),
                                                      base_ref->ref).value();
  Expect(outgoing.size() == 1,
         "outgoing files should only include commits ahead of the configured PR base");
  Expect(outgoing[0].relative_path == std::filesystem::path("src/pr_only.cpp"),
         "outgoing files should exclude changes that already exist on the PR base branch");
  Expect(outgoing[0].status == GitFileStatus::Added,
         "PR-only file should be reported with the correct outgoing status");
}

void TestGitBulkStageAndDiscard() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  const auto base_dir = FixturePath("diff/git/base");
  CopyTree(base_dir, repo_path);

  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base fixture", "base fixture");

  const auto modified_file = repo_path / "README.md";
  const auto deleted_file = repo_path / "src/session.cpp";
  const auto staged_added_file = repo_path / "src/staged_new.cpp";
  const auto untracked_file = repo_path / "notes.txt";
  WriteFile(modified_file, ReadFile(modified_file) + "\nrestage me\n");
  std::filesystem::remove(deleted_file);
  WriteFile(staged_added_file, "int staged = 1;\n");
  WriteFile(untracked_file, "temporary notes\n");

  Expect(GitStageAll(repo_path, microide::platform::LocalProcessLauncher()).ok,
         "git stage all should succeed");
  auto entries = RequireWorkingTreeEntries(repo_path);
  Expect(entries.size() == 4, "bulk stage fixture should still report four changes");
  for (const auto& entry : entries) {
    Expect(entry.staged, "git stage all should stage every working-tree entry");
  }

  Expect(GitDiscardAll(repo_path, microide::platform::LocalProcessLauncher()).ok,
         "git discard all should succeed");
  entries = RequireWorkingTreeEntries(repo_path);
  Expect(entries.empty(), "git discard all should leave a clean working tree");
  Expect(ReadFile(modified_file) == ReadFile(base_dir / "README.md"),
         "git discard all should restore tracked modifications");
  Expect(std::filesystem::exists(deleted_file),
         "git discard all should restore tracked deletions");
  Expect(!std::filesystem::exists(staged_added_file),
         "git discard all should remove staged added files");
  Expect(!std::filesystem::exists(untracked_file),
         "git discard all should remove untracked files");
}

void TestGitStageHonorsLiteralPathspecs() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  std::filesystem::create_directories(repo_path);
  InitializeGitRepo(repo_path);
  WriteFile(repo_path / "seed.txt", "seed\n");
  CommitAll(repo_path, "base", "base");

  const std::filesystem::path magic_rel(":(glob)weird.txt");
  WriteFile(repo_path / magic_rel, "content\n");
  Expect(GitStagePath(repo_path, microide::platform::LocalProcessLauncher(), repo_path / magic_rel).ok,
         "staging a pathspec-magic-named file should succeed");

  const auto entries = RequireWorkingTreeEntries(repo_path);
  bool found_staged = false;
  for (const auto& entry : entries) {
    if (entry.relative_path == magic_rel && entry.staged) {
      found_staged = true;
    }
  }
  Expect(found_staged, "the literal magic-named file must be staged, not interpreted as magic");
}

void TestGitDiscardStagedRenameRestoresSource() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);
  const auto old_file = repo_path / "old.txt";
  WriteFile(old_file, "original content\nline2\n");
  CommitAll(repo_path, "base", "base");

  Expect(RunGitCommand(repo_path, {"mv", "old.txt", "new.txt"}) == 0,
         "git mv should stage a rename");

  GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
  Expect(repo.Discard("new.txt").ok, "discarding a staged rename should succeed");

  Expect(std::filesystem::exists(old_file),
         "discarding a staged rename must restore the source file");
  Expect(ReadFile(old_file) == "original content\nline2\n",
         "the restored source must retain its original content");
  Expect(!std::filesystem::exists(repo_path / "new.txt"),
         "discarding a staged rename must remove the destination");
  Expect(RequireWorkingTreeEntries(repo_path).empty(),
         "discarding a staged rename must leave a clean working tree");
}

void TestGitDiscardStagedNewFileDeletedOnDisk() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);
  WriteFile(repo_path / "base.txt", "base\n");
  CommitAll(repo_path, "base", "base");
  WriteFile(repo_path / "added.txt", "added\n");
  Expect(RunGitCommand(repo_path, {"add", "added.txt"}) == 0, "git add should stage the file");
  std::filesystem::remove(repo_path / "added.txt");

  GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
  Expect(repo.Discard("added.txt").ok, "discarding a staged new file gone from disk should succeed");
  Expect(RequireWorkingTreeEntries(repo_path).empty(),
         "the discard leaves nothing staged and a clean tree");
}

void TestGitUnstageStagedRenameResetsBothSides() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);
  WriteFile(repo_path / "old.txt", "original content\n");
  CommitAll(repo_path, "base", "base");
  Expect(RunGitCommand(repo_path, {"mv", "old.txt", "new.txt"}) == 0, "git mv should stage a rename");

  GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
  Expect(repo.Unstage("new.txt").ok, "unstaging a staged rename should succeed");

  for (const auto& entry : RequireWorkingTreeEntries(repo_path)) {
    Expect(!entry.staged, "unstaging a rename must leave nothing staged");
  }
  Expect(std::filesystem::exists(repo_path / "new.txt"),
         "unstage keeps the renamed file in the working tree");
}

void TestUnstagingASubmoduleLeavesItInTheIndex() {
  TemporaryDirectory temp_dir;
  const auto library = temp_dir.path() / "library";
  InitializeGitRepo(library);
  WriteFile(library / "a.txt", "one\n");
  CommitAll(library, "one", "library commit");
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);
  RequireGitCommandSuccess(repo_path, {"-c", "protocol.file.allow=always", "submodule", "add", library.string(), "sub"},
                           "add the submodule");
  CommitAll(repo_path, "base", "base");
  WriteFile(repo_path / "sub/a.txt", "two\n");
  NameGitCommitter(repo_path / "sub");
  CommitAll(repo_path / "sub", "two", "commit in the submodule");
  RequireGitCommandSuccess(repo_path, {"add", "sub"}, "stage the bump");

  GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
  Expect(repo.Unstage("sub").ok, "the bump is unstaged");
  const auto entries = RequireWorkingTreeEntries(repo_path);
  Expect(entries.size() == 1 && !entries.front().staged, "the submodule is changed, and nothing is staged");
}

void TestDiscardingEverythingAfterAnEmptyFirstCommit() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);
  RequireGitCommandSuccess(repo_path, {"commit", "--allow-empty", "-m", "start"}, "an empty first commit");
  WriteFile(repo_path / "a.txt", "one\n");
  RequireGitCommandSuccess(repo_path, {"add", "a.txt"}, "stage a file");
  GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
  const auto done = repo.DiscardAll(true);
  Expect(done.ok, "everything is discarded: " + done.reason);
  Expect(RequireWorkingTreeEntries(repo_path).empty(), "nothing is left");
}

void TestGitDiscardRefusesAnUnstattableTarget() {
  if (::geteuid() == 0) {
    std::fprintf(stderr,
                 "[git] SKIP: running as root, so an unsearchable directory still stats and "
                 "the unstattable-target case cannot be induced\n");
    return;
  }
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);
  WriteFile(repo_path / "keep.txt", "base\n");
  CommitAll(repo_path, "base", "base");

  const auto locked_dir = repo_path / "locked";
  std::filesystem::create_directories(locked_dir);
  WriteFile(locked_dir / "untracked.txt", "untracked\n");

  std::error_code permission_error;
  std::filesystem::permissions(locked_dir, std::filesystem::perms::none,
                               std::filesystem::perm_options::replace, permission_error);
  Expect(!permission_error, "the discard fixture should be able to lock its directory");

  std::error_code probe_error;
  (void)std::filesystem::symlink_status(locked_dir / "untracked.txt", probe_error);
  const bool induced = static_cast<bool>(probe_error);

  bool discarded = true;
  if (induced) {
    GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
    discarded = repo.Discard("locked/untracked.txt").ok;
  }

  std::error_code restore_error;
  std::filesystem::permissions(locked_dir, std::filesystem::perms::owner_all,
                               std::filesystem::perm_options::replace, restore_error);

  Expect(induced,
         "the fixture should have made the target unstattable; without that this test "
         "asserts nothing");
  Expect(!discarded, "a target whose node cannot be classified must be refused, not discarded");
  Expect(std::filesystem::exists(locked_dir / "untracked.txt"),
         "the refused discard must leave the file alone");
}

void TestGitRepositoryDirectApi() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  const auto base_dir = FixturePath("diff/git/base");
  CopyTree(base_dir, repo_path);

  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base fixture", "base fixture");

  GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
  Expect(repo.IsValid(), "git repository wrapper should detect a valid repository");
  Expect(repo.ToRelative(repo_path / "README.md") == std::filesystem::path("README.md"),
         "git repository wrapper should convert absolute paths to repo-relative paths");

  const auto history_result = repo.GetFileHistory("README.md");
  const auto& history = history_result.commits;
  Expect(history.size() == 1, "git repository wrapper should return commit history");
  Expect(!history_result.truncated,
         "a short history must not be flagged as truncated");
  Expect(history[0].subject == "base fixture",
         "git repository wrapper should preserve commit subjects");

  const auto head_content = repo.ReadBlobAtRevision("README.md");
  Expect(head_content.has_value(), "git repository wrapper should read HEAD file contents");
  Expect(head_content->content == ReadFile(base_dir / "README.md"),
         "git repository wrapper should read the committed file contents");

  WriteFile(repo_path / "README.md", ReadFile(base_dir / "README.md") + "\nwrapper change\n");
  WriteFile(repo_path / "notes.txt", "wrapper note\n");
  std::unordered_map<std::string, GitFileStatus> statuses;
  const auto repo_entries = repo.GetWorkingTreeEntries();
  Expect(repo_entries.has_value(), "git must have answered the working-tree query");
  for (const auto& entry : *repo_entries) {
    statuses[entry.relative_path.generic_string()] = entry.status;
  }
  Expect(statuses.at("README.md") == GitFileStatus::Modified,
         "git repository wrapper should report modified files");
  Expect(statuses.at("notes.txt") == GitFileStatus::Untracked,
         "git repository wrapper should report untracked files");
}

void TestGitRepositoryHandlesQuotedAndSpacedPaths() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);

  const auto weird_file = repo_path / "dir with spaces" / "quote's file.cpp";
  WriteFile(weird_file, "int value = 1;\n");
  CommitAll(repo_path, "Add weird path", "weird path");

  GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
  const auto relative = repo.ToRelative(weird_file);
  Expect(relative.has_value(), "git repository wrapper should relativize quoted paths");
  Expect(*relative == std::filesystem::path("dir with spaces") / "quote's file.cpp",
         "git repository wrapper should preserve the exact relative path");

  const auto history = repo.GetFileHistory(*relative).commits;
  Expect(history.size() == 1, "quoted path history should be readable through git repository");
  Expect(history[0].subject == "Add weird path",
         "quoted path history should preserve commit metadata");

  const auto head_content = repo.ReadBlobAtRevision(*relative);
  Expect(head_content.has_value(), "quoted path content should be readable at HEAD");
  Expect(head_content->content == "int value = 1;\n",
         "quoted path content should round-trip through git show");
}

void TestGitPorcelainParserStatusV1() {
  std::string output;
  output += "R  src/renamed.cpp";
  output.push_back('\0');
  output += "old/name.cpp";
  output.push_back('\0');
  output += " M src/nested/file.cpp";
  output.push_back('\0');
  output += "A  include/new_header.h";
  output.push_back('\0');
  output += "UU src/conflict.cpp";
  output.push_back('\0');
  output += "?? scratch.txt";
  output.push_back('\0');

  std::unordered_map<std::string, GitFileStatus> statuses;
  for (const auto& entry : GitPorcelainParser::ParseWorkingTreeEntries(output)) {
    GitPorcelainParser::RecordGitStatus(
        statuses, entry.relative_path,
        entry.conflicted ? GitFileStatus::Conflicted : entry.status);
  }
  Expect(!statuses.contains("old/name.cpp"),
         "status parser should report rename targets instead of source paths");
  Expect(statuses.at("src/renamed.cpp") == GitFileStatus::Modified,
         "status parser should classify renamed files as modified");
  Expect(statuses.at("src/nested/file.cpp") == GitFileStatus::Modified,
         "status parser should classify unstaged edits as modified");
  Expect(statuses.at("include/new_header.h") == GitFileStatus::Added,
         "status parser should classify added files");
  Expect(statuses.at("scratch.txt") == GitFileStatus::Untracked,
         "status parser should classify untracked files");
  Expect(statuses.at("src/conflict.cpp") == GitFileStatus::Conflicted,
         "status parser should classify conflicted files");
  Expect(statuses.at("src") == GitFileStatus::Conflicted,
         "directory statuses should preserve the strongest child status");
  Expect(statuses.at("src/nested") == GitFileStatus::Modified,
         "directory statuses should include nested parents");
}

void TestGitPorcelainParserWorkingTreeEntries() {
  std::string output;
  output += "?? z-last.txt";
  output.push_back('\0');
  output += "M  src/staged.cpp";
  output.push_back('\0');
  output += "UU src/conflict.cpp";
  output.push_back('\0');
  output += "R  src/renamed.cpp";
  output.push_back('\0');
  output += "old/path.cpp";
  output.push_back('\0');

  const auto entries = GitPorcelainParser::ParseWorkingTreeEntries(output);
  Expect(entries.size() == 4, "working-tree parser should return every parsed entry");
  Expect(entries[0].relative_path == std::filesystem::path("src/renamed.cpp"),
         "staged rename should sort first by target path");
  Expect(entries[0].staged, "staged rename should remain staged");
  Expect(!entries[0].conflicted, "staged rename should not be conflicted");

  Expect(entries[1].relative_path == std::filesystem::path("src/staged.cpp"),
         "staged paths should sort ahead of unstaged ones");
  Expect(entries[1].staged, "staged modification should report staged");

  Expect(entries[2].relative_path == std::filesystem::path("src/conflict.cpp"),
         "unstaged conflicted entries should sort by path after staged items");
  Expect(entries[2].conflicted, "conflicted entry should report conflicted");
  Expect(!entries[2].staged, "conflicted entry should not report staged");

  Expect(entries[3].relative_path == std::filesystem::path("z-last.txt"),
         "untracked entries should remain in alphabetical order");
  Expect(entries[3].status == GitFileStatus::Untracked,
         "untracked entry should keep its status");
}

void TestGitPorcelainParserLog() {
  const std::string output =
      "0123456789abcdef\x1f" "0123456\x1f" "Ada\x1f" "2 days ago\x1f" "first subject\n"
      "malformed line\n"
      "\n"
      "fedcba9876543210\x1f" "fedcba9\x1f" "Grace\x1f" "3 weeks ago\x1f" "second\tsubject\n";

  const auto commits = GitPorcelainParser::ParseLog(output);
  Expect(commits.size() == 2, "log parser should skip malformed lines");
  Expect(commits[0].hash == "0123456789abcdef", "first parsed commit hash mismatch");
  Expect(commits[0].short_hash == "0123456", "first parsed short hash mismatch");
  Expect(commits[0].author == "Ada", "first parsed author mismatch");
  Expect(commits[0].relative_date == "2 days ago", "first parsed relative date mismatch");
  Expect(commits[0].subject == "first subject", "first parsed subject mismatch");
  Expect(commits[1].hash == "fedcba9876543210", "second parsed commit hash mismatch");
  Expect(commits[1].subject == "second\tsubject",
         "second parsed subject should preserve embedded tabs");

  const std::string tab_author =
      "aaaabbbbccccdddd\x1f" "aaaabbb\x1f" "Jane\tQ\x1f" "5 minutes ago\x1f" "tabbed author\n";
  const auto tab_commits = GitPorcelainParser::ParseLog(tab_author);
  Expect(tab_commits.size() == 1, "tab-in-author line should parse as one commit");
  Expect(tab_commits[0].author == "Jane\tQ",
         "author with an embedded tab should be preserved intact");
  Expect(tab_commits[0].relative_date == "5 minutes ago",
         "relative date must not absorb the author's tail");
  Expect(tab_commits[0].subject == "tabbed author", "subject must stay intact");

  std::string many;
  for (int i = 0; i < 50; ++i) {
    many += "aaaabbbbccccdddd\x1f" "aaaabbb\x1f" "Ada\x1f" "now\x1f" "s\n";
  }
  const auto capped = GitPorcelainParser::ParseLog(many, 10);
  Expect(capped.size() == 10, "ParseLog must stop at the requested cap");
  const auto uncapped = GitPorcelainParser::ParseLog(many);
  Expect(uncapped.size() == 50, "the default cap is generous enough for a normal log");
}

void TestGitBranchDiffNameStatusZParser() {
  using microide::project::ParseGitBranchDiffNameStatusZ;
  std::string output;
  const auto add_token = [&](std::string_view token) {
    output.append(token.data(), token.size());
    output.push_back('\0');
  };
  add_token("M");
  add_token("src/file one.txt");
  add_token("R100");
  add_token("old name.txt");
  add_token("new name.txt");
  add_token("A");
  add_token("added.txt");
  const auto entries = ParseGitBranchDiffNameStatusZ(output);
  Expect(entries.size() == 3, "parser should yield three entries");
  Expect(entries[0].relative_path.generic_string() == "added.txt", "added path");
  Expect(entries[0].status == GitFileStatus::Added, "added status");
  Expect(entries[1].relative_path.generic_string() == "new name.txt",
         "rename reports new path with space preserved");
  Expect(entries[1].status == GitFileStatus::Modified, "rename status is modified");
  Expect(entries[2].relative_path.generic_string() == "src/file one.txt",
         "modified path with space preserved");
  Expect(entries[2].status == GitFileStatus::Modified, "modified status");
}

void TestBuildGitStatusMapFolderPriorityIsSingleSourced() {
  using microide::project::GitWorkingTreeEntry;

  const auto BuildGitStatusMap = [](const std::vector<GitWorkingTreeEntry>& entries) {
    std::unordered_map<std::string, GitFileStatus> statuses;
    for (const GitWorkingTreeEntry& entry : entries) {
      GitPorcelainParser::RecordGitStatus(
          statuses, entry.relative_path,
          entry.conflicted ? GitFileStatus::Conflicted : entry.status);
    }
    return statuses;
  };

  const std::vector<GitWorkingTreeEntry> untracked_first{
      {.relative_path = "pkg/new.txt", .status = GitFileStatus::Untracked},
      {.relative_path = "pkg/staged.txt", .status = GitFileStatus::Added, .staged = true},
  };
  const std::vector<GitWorkingTreeEntry> added_first{
      {.relative_path = "pkg/staged.txt", .status = GitFileStatus::Added, .staged = true},
      {.relative_path = "pkg/new.txt", .status = GitFileStatus::Untracked},
  };

  const auto a = BuildGitStatusMap(untracked_first);
  const auto b = BuildGitStatusMap(added_first);
  Expect(a.at("pkg") == GitFileStatus::Added,
         "folder with Added + Untracked should aggregate to Added (Added outranks Untracked)");
  Expect(a.at("pkg") == b.at("pkg"),
         "folder aggregation must not depend on working-tree entry order");
}

void TestGitStatusCodePrecedenceIsUnified() {
  Expect(GitPorcelainParser::StatusFromChangeCodeChars("D ") == GitFileStatus::Deleted,
         "D maps to Deleted");
  Expect(GitPorcelainParser::StatusFromChangeCodeChars(" D") == GitFileStatus::Deleted,
         "trailing D maps to Deleted");
  Expect(GitPorcelainParser::StatusFromChangeCodeChars("A ") == GitFileStatus::Added,
         "A maps to Added");
  Expect(GitPorcelainParser::StatusFromChangeCodeChars("C ") == GitFileStatus::Added,
         "status C (copy) maps to Added");
  Expect(GitPorcelainParser::StatusFromChangeCodeChars("M ") == GitFileStatus::Modified,
         "M maps to Modified");
  Expect(GitPorcelainParser::StatusFromChangeCodeChars("R ") == GitFileStatus::Modified,
         "R maps to Modified");
  Expect(GitPorcelainParser::StatusFromChangeCodeChars("T ") == GitFileStatus::Modified,
         "T maps to Modified");
  Expect(GitPorcelainParser::StatusFromChangeCodeChars("AD") == GitFileStatus::Deleted,
         "Deleted takes precedence over Added");
  Expect(GitPorcelainParser::StatusFromChangeCodeChars("  ") == GitFileStatus::Clean,
         "no change code maps to Clean");
  Expect(GitPorcelainParser::StatusFromPorcelainCode("??") == GitFileStatus::Untracked,
         "?? maps to Untracked");
  Expect(GitPorcelainParser::StatusFromPorcelainCode("UU") == GitFileStatus::Conflicted,
         "UU maps to Conflicted");
  Expect(GitPorcelainParser::StatusFromDiffCode('C') == GitFileStatus::Modified,
         "diff-code C maps to Modified, distinct from status C");
}

void TestGitPorcelainParserBoundsHostileStatus() {
  {
    std::string output;
    for (int i = 0; i < 60000; ++i) {
      output += "?? f";
      output += std::to_string(i);
      output += ".txt";
      output.push_back('\0');
    }
    const auto entries = GitPorcelainParser::ParseWorkingTreeEntries(output);
    Expect(entries.size() <= 50000,
           "status parser must cap the number of entries from a hostile repo");
  }
  {
    std::unordered_map<std::string, GitFileStatus> statuses;
    std::string deep;
    for (int i = 0; i < 5000; ++i) {
      deep += "d/";
    }
    deep += "leaf.txt";
    GitPorcelainParser::RecordGitStatus(statuses, std::filesystem::path(deep),
                                        GitFileStatus::Modified);
    Expect(statuses.size() <= 66,
           "ancestor-badge propagation must be depth-capped for a deep path");
  }
}

void TestGitPorcelainParserNormalizedRecordMatchesPathWalk() {
  const auto reference_walk = [](const std::string& raw) {
    std::unordered_map<std::string, GitFileStatus> statuses;
    const std::filesystem::path normalized = std::filesystem::path(raw).lexically_normal();
    const std::string leaf = normalized.generic_string();
    if (!leaf.empty() && leaf != ".") {
      statuses[leaf] = GitFileStatus::Modified;
    }
    std::filesystem::path dir = normalized.parent_path();
    for (int depth = 0; depth < 64 && !dir.empty() && dir != "."; ++depth) {
      statuses[dir.generic_string()] = GitFileStatus::Modified;
      const auto next = dir.parent_path();
      if (next == dir) {
        break;
      }
      dir = next;
    }
    return statuses;
  };

  const std::vector<std::string> paths = {
      "src/util/Parse.cpp", "top.txt",       "target/",
      "./a/./b/c.txt",      "a/b/../c.txt",  "/abs/dir/file.txt",
      "a/b/",               ".",             "deep/1/2/3/4/5/6/x.h",
  };
  for (const std::string& raw : paths) {
    std::unordered_map<std::string, GitFileStatus> expected = reference_walk(raw);
    expected.erase("/");

    std::unordered_map<std::string, GitFileStatus> actual;
    GitPorcelainParser::RecordGitStatus(actual, std::filesystem::path(raw),
                                        GitFileStatus::Modified);
    Expect(actual == expected,
           "the normalized folder-badge walk must record the same keys as the path walk: " +
               raw);

    std::unordered_map<std::string, GitFileStatus> via_normalized;
    std::string scratch;
    GitPorcelainParser::RecordNormalizedGitStatus(
        via_normalized, std::filesystem::path(raw).lexically_normal().generic_string(),
        GitFileStatus::Modified, scratch);
    Expect(via_normalized == expected,
           "RecordNormalizedGitStatus must match the path walk for: " + raw);
  }

  std::unordered_map<std::string, GitFileStatus> statuses;
  std::string walk_scratch = "stale contents from a previous entry";
  GitPorcelainParser::RecordNormalizedGitStatus(statuses, "a/b/c/d.txt",
                                                GitFileStatus::Modified, walk_scratch);
  Expect(statuses.size() == 4, "leaf plus three ancestors should be badged");
  Expect(statuses.count("a") == 1 && statuses.count("a/b") == 1 &&
             statuses.count("a/b/c") == 1 && statuses.count("a/b/c/d.txt") == 1,
         "every ancestor level should carry the aggregated badge");
}

void TestGitCommandTimeoutReportsTimedOut() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "first commit", "seed repo for timeout test");

  const auto hook = repo_path / ".git" / "hooks" / "pre-commit";
  WriteFile(hook, "#!/bin/sh\nsleep 30\n");
  std::filesystem::permissions(hook, std::filesystem::perms::owner_all,
                               std::filesystem::perm_options::add);

  WriteFile(repo_path / "a.txt", "a2\n");
  RunGitCommand(repo_path, {"add", "-A"});

  const auto result = microide::project::internal::ReadGitCommandOutput(
      microide::platform::LocalProcessLauncher(),
      repo_path, {"commit", "-m", "blocked"}, false, 300);
  Expect(result.timed_out, "a git commit blocked by a slow hook must report timed_out");
  Expect(!result.success(), "a timed-out git command must not report success");
}

void TestGitCommandNeverReachesAnEnclosingRepository() {
  TemporaryDirectory temp_dir;
  const auto outer = temp_dir.path() / "outer";
  WriteFile(outer / "tracked.txt", "outer\n");
  InitializeGitRepo(outer);
  CommitAll(outer, "outer commit", "the enclosing repository");

  const auto inner = outer / "project";
  WriteFile(inner / "work.txt", "inner\n");
  std::filesystem::create_directories(inner / ".git" / "qa-deleted");
  Expect(microide::project::internal::HasGitMarker(inner),
         "precondition: the app reads the inner folder as a repository");

  const microide::platform::ProcessLauncher& launcher = microide::platform::LocalProcessLauncher();
  const auto toplevel = microide::project::internal::ReadGitCommandOutput(
      launcher, inner, {"rev-parse", "--show-toplevel"});
  Expect(!toplevel.success(),
         "git for a root whose .git is broken must fail, not resolve to the enclosing "
         "repository (got: " + toplevel.output + ")");

  const auto commit = microide::project::internal::ReadGitCommandOutput(
      launcher, inner, {"commit", "--allow-empty", "-m", "escaped"});
  Expect(!commit.success(), "a commit for the inner root must not succeed anywhere");
  const auto outer_log = microide::project::internal::ReadGitCommandOutput(
      launcher, outer, {"log", "--format=%s"});
  Expect(outer_log.success() && outer_log.output.find("escaped") == std::string::npos,
         "the enclosing repository must not gain the inner root's commit");
}

}

void TestGitReadFileAtRevisionSurfacesTruncation() {
  using CommandResult = GitRepository::CommandResult;

  const auto clean = GitRepository::InterpretBlobResult(
      CommandResult{.exit_code = 0, .output = "full file contents\n", .truncated = false});
  Expect(clean.has_value(), "a successful git show should yield a blob");
  Expect(clean->content == "full file contents\n" && !clean->truncated,
         "a clean read is the whole file and is not flagged truncated");

  const auto truncated = GitRepository::InterpretBlobResult(
      CommandResult{.exit_code = 137, .output = "partial prefix", .truncated = true});
  Expect(truncated.has_value(),
         "a truncated blob is still surfaced (partial content is available)");
  Expect(truncated->truncated,
         "a capture-ceiling kill must be flagged truncated, not treated as a full read");
  Expect(truncated->content == "partial prefix",
         "the partial prefix is preserved for a 'content truncated' state");

  const auto failure = GitRepository::InterpretBlobResult(
      CommandResult{.exit_code = 128, .output = "", .truncated = false});
  Expect(!failure.has_value(),
         "a real non-zero-exit failure stays nullopt, not a bogus empty blob");
}

void TestGitExplicitRevisionArgsUseEndOfOptions() {
  using microide::project::CollectGitCommitChangedFiles;

  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);
  WriteFile(repo_path / "kept.txt", "one\n");
  CommitAll(repo_path, "base", "base");
  WriteFile(repo_path / "added.txt", "two\n");
  CommitAll(repo_path, "add file", "second");

  const auto recent = CollectGitRecentCommits(repo_path, platform::LocalProcessLauncher(), 10);
  Expect(recent.size() == 2, "fixture should have two commits");
  const std::string& head_hash = recent[0].hash;
  Expect(!head_hash.empty(), "HEAD commit hash should be resolvable");

  const auto changed = CollectGitCommitChangedFiles(repo_path, platform::LocalProcessLauncher(),
                                                    head_hash).value();
  Expect(std::find(changed.begin(), changed.end(), std::filesystem::path("added.txt")) !=
             changed.end(),
         "commit changed-files should list the added path with an explicit revision");

  GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
  Expect(repo.FileExistsAtRevision("added.txt", head_hash),
         "an existing file must be detected at an explicit revision");
  Expect(!repo.FileExistsAtRevision("added.txt", recent[1].hash),
         "a file absent from the base commit must not be detected there");
  const auto content = repo.ReadBlobAtRevision("added.txt", head_hash);
  Expect(content.has_value() && content->content == "two\n",
         "file content must round-trip through show at an explicit revision");
}

void TestGitCommitChangedFilesCoversRootAndMergeCommits() {
  using microide::project::CollectGitCommitChangedFiles;

  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);
  WriteFile(repo_path / "root_a.txt", "one\n");
  WriteFile(repo_path / "root_b.txt", "two\n");
  CommitAll(repo_path, "root", "root commit");

  const auto root_changed = CollectGitCommitChangedFiles(repo_path,
                                                         platform::LocalProcessLauncher(), "HEAD").value();
  Expect(std::find(root_changed.begin(), root_changed.end(),
                   std::filesystem::path("root_a.txt")) != root_changed.end() &&
             std::find(root_changed.begin(), root_changed.end(),
                       std::filesystem::path("root_b.txt")) != root_changed.end(),
         "the repository's first commit must list the files it introduced");

  RequireGitCommandSuccess(repo_path, {"checkout", "-q", "-b", "feature"},
                           "create the feature branch");
  WriteFile(repo_path / "feature.txt", "feature\n");
  CommitAll(repo_path, "feature", "feature commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "-q", "-"},
                           "return to the mainline branch");
  WriteFile(repo_path / "root_a.txt", "one changed\n");
  CommitAll(repo_path, "mainline", "mainline commit");
  RequireGitCommandSuccess(repo_path, {"merge", "--no-ff", "-m", "merge feature", "feature"},
                           "merge the feature branch");

  const auto merge_changed = CollectGitCommitChangedFiles(repo_path,
                                                          platform::LocalProcessLauncher(), "HEAD").value();
  Expect(std::find(merge_changed.begin(), merge_changed.end(),
                   std::filesystem::path("feature.txt")) != merge_changed.end(),
         "a merge commit must list the files it brought in from the merged side");

  const auto feature_changed = CollectGitCommitChangedFiles(repo_path,
                                                            platform::LocalProcessLauncher(),
                                                                "feature").value();
  Expect(feature_changed.size() == 1 && feature_changed.front() ==
                                            std::filesystem::path("feature.txt"),
         "an ordinary commit still lists exactly the paths it touched");
}

void TestGitBatchBlobResultFraming() {
  using GitRepository = microide::project::GitRepository;
  using CommandResult = GitRepository::CommandResult;

  const auto ok = GitRepository::InterpretBatchBlobResult(
      CommandResult{.exit_code = 0,
                    .output = "0123456789abcdef0123456789abcdef01234567 blob 6\nab\ncd\n"});
  Expect(ok.has_value() && ok->exists && !ok->truncated,
         "a blob header must resolve to an existing, untruncated blob");
  Expect(ok->content == "ab\ncd\n",
         "the payload is exactly the header's byte count, embedded newlines included");

  const auto empty = GitRepository::InterpretBatchBlobResult(
      CommandResult{.exit_code = 0,
                    .output = "0123456789abcdef0123456789abcdef01234567 blob 0\n\n"});
  Expect(empty.has_value() && empty->exists && empty->content.empty(),
         "an empty blob exists and has empty content");

  for (const std::string_view verdict : {"missing", "ambiguous"}) {
    const auto declined = GitRepository::InterpretBatchBlobResult(
        CommandResult{.exit_code = 0, .output = std::string("HEAD:nope.txt ") +
                                                std::string(verdict) + "\n"});
    Expect(declined.has_value() && !declined->exists,
           "a declined object name is an absent file, not a git failure");
  }

  const auto tree = GitRepository::InterpretBatchBlobResult(
      CommandResult{.exit_code = 0,
                    .output = "0123456789abcdef0123456789abcdef01234567 tree 42\n"});
  Expect(tree.has_value() && !tree->exists, "a tree object is not a readable file");

  const auto failure = GitRepository::InterpretBatchBlobResult(
      CommandResult{.exit_code = 128, .output = ""});
  Expect(!failure.has_value(), "a non-zero exit that was not a truncation is a failure");

  const auto clipped = GitRepository::InterpretBatchBlobResult(
      CommandResult{.exit_code = 137,
                    .output = "0123456789abcdef0123456789abcdef01234567 blob 100\npartial",
                    .truncated = true});
  Expect(clipped.has_value() && clipped->exists && clipped->truncated,
         "a clipped blob is surfaced with the truncation flag, not as a failure");
  Expect(clipped->content == "partial", "the partial prefix is preserved");
}

void TestGitBlobLookupMatchesExistenceAndContent() {
  using microide::project::GitRepository;

  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);
  WriteFile(repo_path / "present.txt", "one\ntwo\n");
  WriteFile(repo_path / "empty.txt", "");
  WriteFile(repo_path / "spaced name.txt", "spaced\n");
  std::filesystem::create_directories(repo_path / "dir");
  WriteFile(repo_path / "dir" / "nested.txt", "nested\n");
  CommitAll(repo_path, "base", "base");

  const GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
  const auto check = [&](const std::filesystem::path& relative, bool expect_exists) {
    const auto lookup = repo.LookupBlobAtRevision(relative, "HEAD");
    Expect(lookup.has_value(), "the batch lookup must reach git for a valid repository");
    Expect(lookup->exists == expect_exists,
           "the batch lookup must agree with cat-file -e on existence");
    Expect(lookup->exists == repo.FileExistsAtRevision(relative, "HEAD"),
           "existence must match the probe the lookup replaced");
    if (!expect_exists) {
      return;
    }
    const auto blob = repo.ReadBlobAtRevision(relative, "HEAD");
    Expect(blob.has_value() && blob->content == lookup->content,
           "the batch payload must be byte-identical to the show output");
  };

  check("present.txt", true);
  check("empty.txt", true);
  check("spaced name.txt", true);
  check("dir/nested.txt", true);
  check("absent.txt", false);

  const auto tree_lookup = repo.LookupBlobAtRevision("dir", "HEAD");
  Expect(tree_lookup.has_value() && !tree_lookup->exists,
         "a directory at a revision must read as absent, not as a listing");
  Expect(repo.FileExistsAtRevision("dir", "HEAD"),
         "the old existence probe did accept a tree — this is the intended divergence");
}

void TestGitBatchBlobStreamFraming() {
  using GitRepository = microide::project::GitRepository;

  const std::string stream =
      "1111111111111111111111111111111111111111 blob 3\nabc\n"
      "HEAD:gone.txt missing\n"
      "2222222222222222222222222222222222222222 blob 0\n\n"
      "3333333333333333333333333333333333333333 blob 5\nx\ny\nz\n";
  std::size_t offset = 0;
  GitRepository::BlobLookup lookup;

  Expect(GitRepository::ReadNextBatchBlob(stream, offset, lookup) && lookup.exists &&
             lookup.content == "abc",
         "the first reply is read whole");
  Expect(GitRepository::ReadNextBatchBlob(stream, offset, lookup) && !lookup.exists,
         "a declined name in mid-stream must not desynchronize the reader");
  Expect(GitRepository::ReadNextBatchBlob(stream, offset, lookup) && lookup.exists &&
             lookup.content.empty(),
         "an empty blob mid-stream is read as present and empty");
  Expect(GitRepository::ReadNextBatchBlob(stream, offset, lookup) && lookup.exists &&
             lookup.content == "x\ny\nz",
         "a payload containing newlines is framed by its byte count, not by lines");
  Expect(!GitRepository::ReadNextBatchBlob(stream, offset, lookup),
         "the reader reports the end of the stream");

  const std::string clipped =
      "1111111111111111111111111111111111111111 blob 3\nabc\n"
      "2222222222222222222222222222222222222222 blob 100\nshort";
  offset = 0;
  Expect(GitRepository::ReadNextBatchBlob(clipped, offset, lookup) && lookup.exists,
         "the complete reply before a clip is still usable");
  Expect(GitRepository::ReadNextBatchBlob(clipped, offset, lookup) && lookup.truncated,
         "a clipped payload is flagged truncated");
  Expect(!GitRepository::ReadNextBatchBlob(clipped, offset, lookup),
         "nothing is read past a clipped payload");
}

void TestGitBulkBlobLookupMatchesSingleReads() {
  using microide::project::GitRepository;
  using microide::project::GitRevisionBlobCache;
  using microide::project::ReadGitFileAtCommit;

  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  InitializeGitRepo(repo_path);
  WriteFile(repo_path / "a.txt", "first\n");
  WriteFile(repo_path / "b.txt", "second\n");
  WriteFile(repo_path / "spaced name.txt", "spaced\n");
  CommitAll(repo_path, "base", "base");
  WriteFile(repo_path / "a.txt", "first changed\n");
  WriteFile(repo_path / "c.txt", "third\n");
  CommitAll(repo_path, "second", "second");

  const GitRepository repo(repo_path, microide::platform::LocalProcessLauncher());
  const std::vector<std::string> revisions = {"HEAD", "HEAD~1"};
  const std::vector<std::filesystem::path> relatives = {"a.txt", "b.txt", "c.txt",
                                                        "spaced name.txt", "absent.txt"};

  std::vector<GitRepository::BlobRequest> requests;
  for (const std::string& revision : revisions) {
    for (const std::filesystem::path& relative : relatives) {
      requests.push_back(GitRepository::BlobRequest{.revision = revision,
                                                    .relative_path = relative});
    }
  }
  const auto bulk = repo.LookupBlobsAtRevisions(requests);
  Expect(bulk.size() == requests.size(), "the bulk answer is index-aligned with its requests");
  for (std::size_t i = 0; i < requests.size(); ++i) {
    const auto single = repo.LookupBlobAtRevision(requests[i].relative_path,
                                                  requests[i].revision);
    Expect(bulk[i].has_value() && single.has_value(),
           "every request in a healthy repository must be answered both ways");
    Expect(bulk[i]->exists == single->exists && bulk[i]->content == single->content,
           "a bulk answer must be identical to the single read for the same name");
  }
  Expect(bulk[2]->exists && !bulk[4]->exists && !bulk[7]->exists,
         "each answer belongs to its own request");

  std::vector<std::filesystem::path> absolute;
  for (const std::filesystem::path& relative : relatives) {
    absolute.push_back(repo_path / relative);
  }
  GitRevisionBlobCache cache;
  cache.Prefetch(repo_path, platform::LocalProcessLauncher(), revisions, absolute);
  for (const std::string& revision : revisions) {
    for (const std::filesystem::path& path : absolute) {
      const auto* const prefetched = cache.Find(repo_path, revision, path);
      const auto direct = ReadGitFileAtCommit(repo_path, platform::LocalProcessLauncher(), path, revision);
      Expect((prefetched != nullptr) == direct.has_value(),
             "the prefetched read must agree with the direct read on reachability");
      Expect(prefetched == nullptr ||
                 (prefetched->exists == direct->exists &&
                  prefetched->content == direct->content &&
                  prefetched->truncated == direct->truncated),
             "the prefetched read must agree with the direct read byte for byte");
    }
  }

  const std::filesystem::path two_lines = repo_path / "two\nlines.txt";
  WriteFile(two_lines, "a name the batch cannot ask for\n");
  CommitAll(repo_path, "third", "third");
  GitRevisionBlobCache named_over_two_lines;
  named_over_two_lines.Prefetch(repo_path, platform::LocalProcessLauncher(), {"HEAD"}, {two_lines});
  const auto* const held = named_over_two_lines.Find(repo_path, "HEAD", two_lines);
  Expect(held != nullptr && held->content == "a name the batch cannot ask for\n",
         "what the batch cannot answer is read one by one, before anyone asks the cache");

  Expect(cache.Find(repo_path, "HEAD~2", repo_path / "a.txt") == nullptr, "what was not asked for is a miss");
  Expect(cache.Find(repo_path / "elsewhere", "HEAD", repo_path / "a.txt") == nullptr,
         "a cache built for another root reads as a miss");
}

class LetsGoOfTheLockAfterARefusal final : public LocalLauncherWrapper {
 public:
  explicit LetsGoOfTheLockAfterARefusal(std::filesystem::path lock) : lock_(std::move(lock)) {}

  platform::SubprocessResult Run(std::vector<std::string> argv, platform::SubprocessOptions options) const override {
    platform::SubprocessResult result = local().Run(std::move(argv), std::move(options));
    if ((result.stdout_text + result.stderr_text).find("index.lock") != std::string::npos &&
        std::filesystem::remove(lock_)) {
      ++refusals_;
    }
    return result;
  }
  int refusals() const { return refusals_; }

 private:
  std::filesystem::path lock_;
  mutable int refusals_ = 0;
};

void TestAStageThatMeetsAHeldIndexLockSaysWhatGitSaid() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base");
  WriteFile(repo_path / "a.txt", "a changed\n");
  const std::filesystem::path lock = repo_path / ".git" / "index.lock";
  WriteFile(lock, "");
  const microide::platform::ProcessLauncher& launcher = microide::platform::LocalProcessLauncher();
  const auto held = GitStagePath(repo_path, launcher, repo_path / "a.txt");
  Expect(!held.ok && held.reason.find("index.lock") != std::string::npos &&
             held.reason.find("File exists") != std::string::npos && !held.reason.starts_with("fatal:"),
         "a stage the lock refuses says git's own words: '" + held.reason + "'");

  const LetsGoOfTheLockAfterARefusal briefly_locked(lock);
  const auto retried = GitStagePath(repo_path, briefly_locked, repo_path / "a.txt");
  Expect(briefly_locked.refusals() == 1, "the lock refused the first stage");
  Expect(retried.ok, "a lock another git process lets go of within the wait is retried once: '" + retried.reason + "'");
  const auto entries = RequireWorkingTreeEntries(repo_path);
  Expect(entries.size() == 1 && entries[0].staged, "and the file is staged");
}

void TestAMutationOutsideARepositorySaysWhy() {
  TemporaryDirectory temp_dir;
  const auto plain = temp_dir.path() / "plain";
  WriteFile(plain / "a.txt", "a\n");
  const microide::platform::ProcessLauncher& launcher = microide::platform::LocalProcessLauncher();
  const auto not_a_repo = GitStagePath(plain, launcher, plain / "a.txt");
  Expect(!not_a_repo.ok && not_a_repo.reason == "the project is not a git repository",
         "a project that is not a repository says so: '" + not_a_repo.reason + "'");
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a\n");
  InitializeGitRepo(repo_path);
  const auto outside = GitDiscardPath(repo_path, launcher, plain / "a.txt");
  Expect(!outside.ok && outside.reason == "it is outside the repository",
         "a path outside the repository says so: '" + outside.reason + "'");
}

void RegisterGitServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "Git/AStageThatMeetsAHeldIndexLockSaysWhatGitSaid", TestAStageThatMeetsAHeldIndexLockSaysWhatGitSaid);
  AddTest(tests, "Git/AMutationOutsideARepositorySaysWhy", TestAMutationOutsideARepositorySaysWhy);
  AddTest(tests, "Git/BaseReferenceRulesInTwoProcesses", TestGitBaseReferenceRulesInTwoProcesses);
  AddTest(tests, "Git/ReadFileAtRevisionSurfacesTruncation",
          TestGitReadFileAtRevisionSurfacesTruncation);
  AddTest(tests, "Git/ExplicitRevisionArgsUseEndOfOptions",
          TestGitExplicitRevisionArgsUseEndOfOptions);
  AddTest(tests, "Git/CommitChangedFilesCoversRootAndMergeCommits",
          TestGitCommitChangedFilesCoversRootAndMergeCommits);
  AddTest(tests, "Git/BatchBlobResultFraming", TestGitBatchBlobResultFraming);
  AddTest(tests, "Git/BlobLookupMatchesExistenceAndContent",
          TestGitBlobLookupMatchesExistenceAndContent);
  AddTest(tests, "Git/BatchBlobStreamFraming", TestGitBatchBlobStreamFraming);
  AddTest(tests, "Git/BulkBlobLookupMatchesSingleReads",
          TestGitBulkBlobLookupMatchesSingleReads);
  AddTest(tests, "Git/PorcelainParserBoundsHostileStatus",
          TestGitPorcelainParserBoundsHostileStatus);
  AddTest(tests, "Git/PorcelainParserNormalizedRecordMatchesPathWalk",
          TestGitPorcelainParserNormalizedRecordMatchesPathWalk);
  AddTest(tests, "Git/BuildStatusMapFolderPriorityIsSingleSourced",
          TestBuildGitStatusMapFolderPriorityIsSingleSourced);
  AddTest(tests, "Git/BranchDiffNameStatusZParser", TestGitBranchDiffNameStatusZParser);
  AddTest(tests, "Git/CompareFixture", TestGitCompareFixture);
  AddTest(tests, "Git/WorkingTreeStatusAndActions", TestGitWorkingTreeStatusAndActions);
  AddTest(tests, "Git/OutgoingBranchFiles", TestGitOutgoingBranchFiles);
  AddTest(tests, "Git/OutgoingBaseChoiceResolution", TestGitOutgoingBaseChoiceResolution);
  AddTest(tests, "Git/BranchAndRecentCommitCollection", TestGitBranchAndRecentCommitCollection);
  AddTest(tests, "Git/RecentCommitsOnUnbornBranchIsEmpty", TestRecentCommitsOnUnbornBranchIsEmpty);
  AddTest(tests, "Git/ResolvePrBaseReferenceFromGhMergeBase",
          TestGitResolvePrBaseReferenceFromGhMergeBase);
  AddTest(tests, "Git/BulkStageAndDiscard", TestGitBulkStageAndDiscard);
  AddTest(tests, "Git/StageHonorsLiteralPathspecs", TestGitStageHonorsLiteralPathspecs);
  AddTest(tests, "Git/DiscardStagedRenameRestoresSource", TestGitDiscardStagedRenameRestoresSource);
  AddTest(tests, "Git/DiscardStagedNewFileDeletedOnDisk", TestGitDiscardStagedNewFileDeletedOnDisk);
  AddTest(tests, "Git/UnstagingASubmoduleLeavesItInTheIndex", TestUnstagingASubmoduleLeavesItInTheIndex);
  AddTest(tests, "Git/DiscardingEverythingAfterAnEmptyFirstCommit", TestDiscardingEverythingAfterAnEmptyFirstCommit);
  AddTest(tests, "Git/UnstageStagedRenameResetsBothSides", TestGitUnstageStagedRenameResetsBothSides);
  AddTest(tests, "Git/DiscardRefusesAnUnstattableTarget",
          TestGitDiscardRefusesAnUnstattableTarget);
  AddTest(tests, "Git/RepositoryDirectApi", TestGitRepositoryDirectApi);
  AddTest(tests, "Git/RepositoryHandlesQuotedAndSpacedPaths",
          TestGitRepositoryHandlesQuotedAndSpacedPaths);
  AddTest(tests, "Git/PorcelainParserStatusV1", TestGitPorcelainParserStatusV1);
  AddTest(tests, "Git/PorcelainParserWorkingTreeEntries", TestGitPorcelainParserWorkingTreeEntries);
  AddTest(tests, "Git/PorcelainParserLog", TestGitPorcelainParserLog);
  AddTest(tests, "Git/StatusCodePrecedenceUnified", TestGitStatusCodePrecedenceIsUnified);
  AddTest(tests, "Git/CommandTimeoutReportsTimedOut", TestGitCommandTimeoutReportsTimedOut);
  AddTest(tests, "Git/CommandNeverReachesAnEnclosingRepository",
          TestGitCommandNeverReachesAnEnclosingRepository);
}

}
