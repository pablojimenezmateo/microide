#include "TestSupport.h"
#include "support/CurrentGitBranch.h"

#include "project/GitBranchOperations.h"
#include "project/GitCommandUtil.h"
#include "project/GitCompareService.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::project::ClassifyGitOperationFailure;
using microide::project::CreateGitBranch;
using microide::project::GitOperationOutcome;
using microide::project::GitRemoteOperationKind;
using microide::project::CollectGitBranches;
using microide::project::GitConflictSide;
using microide::project::PopGitStash;
using microide::project::ResolveGitConflictWithSide;
using microide::project::RunGitRemoteOperation;
using microide::project::StashGitChanges;
using microide::project::SwitchGitBranch;

const platform::ProcessLauncher& Local() { return platform::LocalProcessLauncher(); }

bool ListContains(const std::vector<microide::project::GitBranchReference>& branches,
                  std::string_view label) {
  return std::any_of(branches.begin(), branches.end(),
                     [label](const auto& branch) { return branch.label == label; });
}

std::string CurrentBranchLabel(const std::vector<microide::project::GitBranchReference>& branches) {
  for (const auto& branch : branches) {
    if (branch.is_head) {
      return branch.label;
    }
  }
  return {};
}

void TestGitOperationFailureClassification() {
  Expect(ClassifyGitOperationFailure(127, "") == GitOperationOutcome::GitNotFound,
         "a silent 127 is git missing from PATH");
  Expect(ClassifyGitOperationFailure(127, "hook: exec failed\n") != GitOperationOutcome::GitNotFound,
         "a 127 that said something is not");
  Expect(ClassifyGitOperationFailure(0, "") == GitOperationOutcome::Success,
         "a clean exit should classify as success");
  Expect(ClassifyGitOperationFailure(0, "Already up to date.\n") ==
             GitOperationOutcome::NothingToDo,
         "pull's no-op message should classify as nothing-to-do");
  Expect(ClassifyGitOperationFailure(0, "Everything up-to-date\n") ==
             GitOperationOutcome::NothingToDo,
         "push's no-op message should classify as nothing-to-do");
  Expect(ClassifyGitOperationFailure(0, "Current branch main is up to date.\n") ==
             GitOperationOutcome::NothingToDo,
         "a rebasing pull's no-op message should classify as nothing-to-do");
  Expect(ClassifyGitOperationFailure(
             0, "Switched to branch 'main'\nYour branch is up to date with 'origin/main'.\n") ==
             GitOperationOutcome::Success,
         "a switch that also says how the branch stands against its upstream did something");

  Expect(ClassifyGitOperationFailure(128, "fatal: Authentication failed for 'https://x/'") ==
             GitOperationOutcome::AuthFailed,
         "an authentication failure should classify as auth");
  Expect(ClassifyGitOperationFailure(
             128, "fatal: could not read Username for 'https://x': terminal prompts disabled") ==
             GitOperationOutcome::AuthFailed,
         "a suppressed credential prompt should classify as auth, not unknown");

  Expect(ClassifyGitOperationFailure(
             128, "fatal: The current branch topic has no upstream branch.") ==
             GitOperationOutcome::NoUpstream,
         "a missing upstream should classify as no-upstream");
  Expect(ClassifyGitOperationFailure(
             1, "fatal: 'origin' does not appear to be a git repository") ==
             GitOperationOutcome::NoRemote,
         "a missing remote should classify as no-remote");
  Expect(ClassifyGitOperationFailure(
             1, "! [rejected] main -> main (non-fast-forward)\nhint: Updates were rejected") ==
             GitOperationOutcome::NonFastForward,
         "a rejected push should classify as non-fast-forward");
  Expect(ClassifyGitOperationFailure(
             1, "error: Your local changes to the following files would be overwritten") ==
             GitOperationOutcome::DirtyWorktree,
         "a blocked checkout should classify as dirty-worktree");
  Expect(ClassifyGitOperationFailure(1, "CONFLICT (content): Merge conflict in a.txt") ==
             GitOperationOutcome::Conflict,
         "a merge conflict should classify as conflict");
  Expect(ClassifyGitOperationFailure(
             128, "fatal: Unable to create '/r/.git/index.lock': File exists.") ==
             GitOperationOutcome::RepoLocked,
         "a held index lock should classify as repo-locked");
  Expect(ClassifyGitOperationFailure(128, "fatal: A branch named 'topic' already exists.") ==
             GitOperationOutcome::BadRef,
         "an existing branch name should classify as bad-ref");
  Expect(ClassifyGitOperationFailure(128, "fatal: could not resolve host: github.com") ==
             GitOperationOutcome::NetworkFailed,
         "an unresolvable host should classify as network");
  Expect(ClassifyGitOperationFailure(1, "something entirely unexpected") ==
             GitOperationOutcome::UnknownError,
         "an unrecognized failure should stay unknown rather than be mislabeled");
}

void TestGitSpeaksTheLanguageItsAnswersAreReadIn() {
  TemporaryDirectory temp_dir;
  InitializeGitRepo(temp_dir.path());
  const ScopedEnvVar user_language("LANGUAGE", "de");
  const auto answer = project::internal::ReadGitCommandOutput(
      Local(), temp_dir.path(), {"-c", "alias.language=!printf %s \"$LANGUAGE\"", "language"});
  Expect(answer.output == "C", "git answers untranslated on a translated desktop: " + answer.output);
}

void TestGitBranchListingAndSwitch() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "branch ops fixture");

  const auto initial = CollectGitBranches(root, Local());
  Expect(!initial.empty(), "listing branches in a real repo should return the branch");
  const std::string base_branch = CurrentBranchLabel(initial);
  Expect(!base_branch.empty(), "a repo on a branch should mark one entry as HEAD");
  Expect(ListContains(initial, base_branch),
         "the current branch should appear in the listing");
  const auto created = CreateGitBranch(root, Local(), "feature/topic");
  Expect(created.success(), "creating a branch should succeed");

  const auto after_create = CollectGitBranches(root, Local());
  Expect(CurrentBranchLabel(after_create) == "feature/topic",
         "creating a branch with switch -c should check it out");
  Expect(ListContains(after_create, "feature/topic"),
         "the new branch should appear in the listing");
  Expect(std::none_of(after_create.begin(), after_create.end(),
                      [](const auto& branch) { return branch.is_remote; }),
         "a repo with no remotes should list no remote branches");
  Expect(std::count_if(after_create.begin(), after_create.end(),
                       [](const auto& branch) { return branch.is_head; }) == 1,
         "exactly one entry should be marked as HEAD");

  const auto recreated = CreateGitBranch(root, Local(), "feature/topic");
  Expect(recreated.outcome == GitOperationOutcome::BadRef,
         "recreating an existing branch should report bad-ref, not a generic failure");
  Expect(recreated.detail == "Branch feature/topic already exists",
         "and say that the branch exists: " + recreated.detail);

  const auto switched = SwitchGitBranch(root, Local(), base_branch);
  Expect(switched.success(), "switching back to the base branch should succeed");
  Expect(CurrentBranchLabel(CollectGitBranches(root,
                                               Local())) == base_branch,
         "the switch should take effect");

  Expect(SwitchGitBranch(root, Local(), "does-not-exist").outcome == GitOperationOutcome::BadRef,
         "switching to a missing branch should report bad-ref");
  Expect(SwitchGitBranch(root, Local(), "").outcome == GitOperationOutcome::BadRef,
         "an empty branch name should be rejected without spawning git");
}

void TestGitSwitchRefusesToOverwriteLocalChanges() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "switch guard fixture");

  const std::string base_branch = CurrentBranchLabel(CollectGitBranches(root,
                                                                        Local()));
  Expect(CreateGitBranch(root, Local(), "other").success(),
         "creating the second branch should succeed");
  WriteFile(root / "a.txt", "two\n");
  CommitAll(root, "diverge on other", "switch guard fixture");

  Expect(SwitchGitBranch(root, Local(), base_branch).success(),
         "returning to the base branch should work");
  WriteFile(root / "a.txt", "local edit\n");

  const auto blocked = SwitchGitBranch(root, Local(), "other");
  Expect(!blocked.success(), "a switch that would clobber local edits must fail");
  Expect(blocked.outcome == GitOperationOutcome::DirtyWorktree,
         "the blocked switch should be reported as a dirty worktree, not an unknown error");
  Expect(ReadFile(root / "a.txt") == "local edit\n", "the local edit must survive the refusal");
}

void TestGitStashRoundTrip() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "stash fixture");

  Expect(PopGitStash(root, Local()).outcome == GitOperationOutcome::NothingToDo,
         "popping an empty stash should report nothing-to-do, not a failure");

  const auto clean_stash = StashGitChanges(root, Local(), "", false);
  Expect(clean_stash.outcome == GitOperationOutcome::NothingToDo,
         "stashing a clean tree should report nothing-to-do");

  WriteFile(root / "a.txt", "stashed edit\n");
  const auto stashed = StashGitChanges(root, Local(), "microide test stash", false);
  Expect(stashed.success(), "stashing a dirty tree should succeed");
  Expect(ReadFile(root / "a.txt") == "one\n", "stashing should restore the committed content");

  const auto popped = PopGitStash(root, Local());
  Expect(popped.success(), "popping the stash should succeed");
  Expect(ReadFile(root / "a.txt") == "stashed edit\n", "popping should restore the edit");
}

void TestSwitchingToARemoteBranchTracksIt() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path origin = temp_dir.path() / "origin";
  WriteFile(origin / "a.txt", "one\n");
  InitializeGitRepo(origin);
  CommitAll(origin, "initial", "remote fixture");
  const std::string first = CurrentGitBranch(origin);
  RequireGitCommandSuccess(origin, {"branch", "team/topic"}, "a branch on the remote");
  const std::filesystem::path root = temp_dir.path() / "clone";
  RequireGitCommandSuccess(temp_dir.path(), {"clone", "-q", origin.string(), root.string()}, "clone it");

  const auto switched = SwitchGitBranch(root, Local(), "origin/team/topic");
  Expect(switched.success(), "a branch only the remote has can be picked: " + switched.output);
  Expect(CurrentGitBranch(root) == "team/topic", "its local branch is made and checked out");
  Expect(SwitchGitBranch(root, Local(), "origin/" + first).success(), "so can one that is here already");
  Expect(CurrentGitBranch(root) == first, "which is the local branch");
}

void TestAStashedUntrackedFileComesBack() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "stash fixture");
  WriteFile(root / "a.txt", "edited\n");
  WriteFile(root / "new.txt", "new\n");

  Expect(StashGitChanges(root, Local(), "", true).success(), "both are stashed");
  Expect(ReadFile(root / "a.txt") == "one\n" && !std::filesystem::exists(root / "new.txt"),
         "and neither is left in the folder");
  const auto popped = PopGitStash(root, Local());
  Expect(popped.success(), "the stash is popped: " + popped.output);
  Expect(ReadFile(root / "a.txt") == "edited\n" && ReadFile(root / "new.txt") == "new\n", "both are back");
}

void TestGitRemoteOperationsWithoutRemoteAreClassified() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "remote fixture");

  const auto push = RunGitRemoteOperation(root, Local(), GitRemoteOperationKind::Push);
  Expect(!push.success(), "pushing with no remote should fail");
  Expect(push.outcome == GitOperationOutcome::NoRemote ||
             push.outcome == GitOperationOutcome::NoUpstream,
         "pushing with no remote should be reported as a missing remote/upstream");

  const auto pull = RunGitRemoteOperation(root, Local(), GitRemoteOperationKind::Pull);
  Expect(!pull.success(), "pulling with no remote should fail");
  Expect(pull.outcome == GitOperationOutcome::NoRemote ||
             pull.outcome == GitOperationOutcome::NoUpstream,
         "pulling with no remote should be reported as a missing remote/upstream");
}

void TestGitOperationsOutsideRepositoryAreRejected() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "plain";
  WriteFile(root / "a.txt", "one\n");

  Expect(CollectGitBranches(root, Local()).empty(),
         "a non-repository should not produce a branch listing");
  Expect(SwitchGitBranch(root, Local(), "main").outcome == GitOperationOutcome::NotARepo,
         "switching outside a repository should report not-a-repo");
  Expect(StashGitChanges(root, Local(), "", false).outcome == GitOperationOutcome::NotARepo,
         "stashing outside a repository should report not-a-repo");
  Expect(SwitchGitBranch({}, Local(), "main").outcome == GitOperationOutcome::NotARepo,
         "an empty root should report not-a-repo");
}

void TestGitResolveConflictWithSide() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "base\n");
  WriteFile(root / "img.bin", std::string("\0base\1", 6));
  WriteFile(root / "gone.txt", "base\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "conflict fixture");
  const std::string base_branch = CurrentBranchLabel(CollectGitBranches(root, Local()));
  Expect(CreateGitBranch(root, Local(), "incoming").success(), "branch");
  WriteFile(root / "a.txt", "incoming\n");
  WriteFile(root / "img.bin", std::string("\0theirs\1", 8));
  WriteFile(root / "gone.txt", "incoming edit\n");
  CommitAll(root, "incoming side", "conflict fixture");
  Expect(SwitchGitBranch(root, Local(), base_branch).success(), "back to base");
  WriteFile(root / "a.txt", "current\n");
  WriteFile(root / "img.bin", std::string("\0ours\1", 6));
  std::filesystem::remove(root / "gone.txt");
  CommitAll(root, "current side", "conflict fixture");
  (void)RunGitCommand(root, {"merge", "incoming"});

  Expect(ResolveGitConflictWithSide(root, Local(), "a.txt", GitConflictSide::Incoming).success(),
         "accepting incoming resolves a text conflict");
  Expect(ReadFile(root / "a.txt") == "incoming\n", "with the incoming bytes");
  Expect(ResolveGitConflictWithSide(root, Local(), "img.bin", GitConflictSide::Current).success(),
         "accepting current resolves a binary conflict");
  Expect(ReadFile(root / "img.bin") == std::string("\0ours\1", 6), "with the current bytes");
  Expect(ResolveGitConflictWithSide(root, Local(), "gone.txt", GitConflictSide::Current).success(),
         "accepting the side that deleted the file resolves a modify/delete conflict");
  Expect(!std::filesystem::exists(root / "gone.txt"), "by deleting it");
  Expect(RunCommand("test -z \"$(git -C " + EscapedRepoPath(root) + " ls-files -u)\"") == 0,
         "nothing is left unmerged: every choice was staged");
  Expect(ResolveGitConflictWithSide(root, Local(), "a.txt", GitConflictSide::Current).outcome ==
             GitOperationOutcome::NothingToDo,
         "a file that is not conflicted is nothing to do");
}

}

void RegisterGitBranchOperationsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "GitBranchOperations/FailureClassification",
          TestGitOperationFailureClassification);
  AddTest(tests, "GitBranchOperations/GitSpeaksTheLanguageItsAnswersAreReadIn",
          TestGitSpeaksTheLanguageItsAnswersAreReadIn);
  AddTest(tests, "GitBranchOperations/BranchListingAndSwitch", TestGitBranchListingAndSwitch);
  AddTest(tests, "GitBranchOperations/SwitchRefusesToOverwriteLocalChanges",
          TestGitSwitchRefusesToOverwriteLocalChanges);
  AddTest(tests, "GitBranchOperations/SwitchingToARemoteBranchTracksIt", TestSwitchingToARemoteBranchTracksIt);
  AddTest(tests, "GitBranchOperations/AStashedUntrackedFileComesBack", TestAStashedUntrackedFileComesBack);
  AddTest(tests, "GitBranchOperations/StashRoundTrip", TestGitStashRoundTrip);
  AddTest(tests, "GitBranchOperations/ResolveConflictWithSide", TestGitResolveConflictWithSide);
  AddTest(tests, "GitBranchOperations/RemoteOperationsWithoutRemote",
          TestGitRemoteOperationsWithoutRemoteAreClassified);
  AddTest(tests, "GitBranchOperations/OutsideRepositoryRejected",
          TestGitOperationsOutsideRepositoryAreRejected);
}

}
