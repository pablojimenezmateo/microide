#include "TestSupport.h"
#include "TestSupportSdl.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/GitSidebarWait.h"
#include "support/LocalLauncherWrapper.h"
#include "support/RetainedRedraw.h"
#include "support/SoftwareCanvas.h"

#include "platform/ProcessLauncher.h"
#include "project/GitRepository.h"
#include "project/GitWorkingTreeSnapshot.h"
#include "project/ProjectLocality.h"
#include "util/JsonValue.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/git/WorkspaceGitSidebarPresentation.h"
#include "workspace/git/ReviewSessionCoordinator.h"
#include "workspace/render/CompareReviewControls.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::TabEntry;
using microide::workspace::WorkspaceShell;
using TestAccess = microide::workspace::WorkspaceShell::TestAccess;

std::size_t CountTabsOfKind(const WorkspaceShell& shell, TabEntry::Kind kind) {
  std::size_t count = 0;
  for (const TabEntry& tab : TestAccess::OpenTabs(shell)) {
    if (tab.kind == kind) {
      ++count;
    }
  }
  return count;
}

bool HasMergeTabFor(const WorkspaceShell& shell, const std::filesystem::path& absolute) {
  const std::filesystem::path normalized = absolute.lexically_normal();
  for (const TabEntry& tab : TestAccess::OpenTabs(shell)) {
    if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value() &&
        tab.merge->output_path == normalized) {
      return true;
    }
  }
  return false;
}

bool HasCompareTabFor(const WorkspaceShell& shell, const std::filesystem::path& absolute) {
  const std::filesystem::path normalized = absolute.lexically_normal();
  for (const TabEntry& tab : TestAccess::OpenTabs(shell)) {
    if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
        tab.compare->path == normalized) {
      return true;
    }
  }
  return false;
}

void TestReviewCommitOpensCompareTabsPerChangedFile() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a1\n");
  WriteFile(repo_path / "b.txt", "b1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "first", "first commit");

  WriteFile(repo_path / "a.txt", "a2\n");
  WriteFile(repo_path / "c.txt", "c1\n");
  CommitAll(repo_path, "second", "second commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);

  Expect(TestAccess::ExecuteCommandLine(shell, "review-commit"), "review-commit should succeed");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 2,
         "review-commit opens a compare tab for each file in the last commit");
  Expect(HasCompareTabFor(shell, repo_path / "a.txt"), "modified file gets a compare tab");
  Expect(HasCompareTabFor(shell, repo_path / "c.txt"), "added file gets a compare tab");

  Expect(TestAccess::ExecuteCommandLine(shell, "review-commit"), "review-commit rerun should succeed");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 2,
         "rerunning review-commit reuses the existing compare tabs (no duplicates)");
}

void TestReviewCommitOpensOnItsFirstFile() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a1\n");
  WriteFile(repo_path / "b.txt", "b1\n");
  WriteFile(repo_path / "c.txt", "c1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "first", "first commit");
  WriteFile(repo_path / "a.txt", "a2\n");
  WriteFile(repo_path / "b.txt", "b2\n");
  WriteFile(repo_path / "c.txt", "c2\n");
  CommitAll(repo_path, "second", "second commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-commit"), "review-commit should succeed");
  TestAccess::FlushPendingFileReads(shell);
  const auto* active = TestAccess::ActiveCompareOrNull(shell);
  Expect(active != nullptr && active->path == (repo_path / "a.txt").lexically_normal(),
         "the review opens on its first file");
  Expect(active != nullptr && active->review_file_index == 0, "and that is file 1 of the review");
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), "diff-next-file should run");
  active = TestAccess::ActiveCompareOrNull(shell);
  Expect(active != nullptr && active->path == (repo_path / "b.txt").lexically_normal(),
         "Next File goes to the second");
}

void TestAReviewOpensItsTabsWithoutReadingThem() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  constexpr int kFiles = 12;
  for (int i = 0; i < kFiles; ++i) {
    WriteFile(repo_path / ("f" + std::to_string(i) + ".txt"), "one\n");
  }
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "first", "first commit");
  for (int i = 0; i < kFiles; ++i) {
    WriteFile(repo_path / ("f" + std::to_string(i) + ".txt"), "two\n");
  }

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-branch HEAD"), "review-branch runs");
  TestAccess::FlushPendingFileReads(shell);
  std::size_t waiting = 0;
  for (const TabEntry& tab : TestAccess::OpenTabs(shell)) {
    waiting += tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() && tab.compare->load_pending ? 1 : 0;
  }
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == kFiles && waiting == kFiles,
         "a review opens one tab per file and reads none of them on the shell thread: " + std::to_string(waiting) +
             " of " + std::to_string(CountTabsOfKind(shell, TabEntry::Kind::Compare)) + " wait for their load");

  TestAccess::SettleCompareLoads(shell);
  waiting = 0;
  for (const TabEntry& tab : TestAccess::OpenTabs(shell)) {
    waiting += tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() && tab.compare->load_pending ? 1 : 0;
  }
  const auto* active = TestAccess::ActiveCompareOrNull(shell);
  Expect(waiting == kFiles - 1 && active != nullptr && !active->load_pending && !active->model.hunks.empty(),
         "only the tab in front loads, off the shell thread; the others wait until they are shown: " +
             std::to_string(waiting) + " still wait");
}

void TestReviewBranchOpensAndCleansCompareTabs() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a1\n");
  WriteFile(repo_path / "b.txt", "b1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");

  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "feature"}, "create feature branch");
  WriteFile(repo_path / "a.txt", "a2\n");
  WriteFile(repo_path / "b.txt", "b2\n");
  CommitAll(repo_path, "feature edits", "feature commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "main"}, "back to main");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);

  Expect(TestAccess::ExecuteCommandLine(shell, "review-branch feature"),
         "review-branch should succeed");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 2,
         "review-branch opens a compare tab per differing file");
  Expect(HasCompareTabFor(shell, repo_path / "a.txt"), "a.txt differs from feature");
  Expect(HasCompareTabFor(shell, repo_path / "b.txt"), "b.txt differs from feature");
  Expect(TestAccess::CommandFeedbackText(shell) == "Reviewing 2 files changed from feature",
         "the toast counts the files under review in a sentence: " + TestAccess::CommandFeedbackText(shell));

  WriteFile(repo_path / "b.txt", "b2\n");
  Expect(TestAccess::ExecuteCommandLine(shell, "review-branch feature"),
         "review-branch rerun should succeed");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 1,
         "the no-longer-differing file's stale compare tab is closed on rerun");
  Expect(HasCompareTabFor(shell, repo_path / "a.txt"), "still-differing file's tab is kept");
  Expect(!HasCompareTabFor(shell, repo_path / "b.txt"), "stale compare tab was cleaned up");
  Expect(TestAccess::CommandFeedbackText(shell) == "Reviewing a.txt, changed from feature; closed 1 from the last review",
         "one file is named, and what the rerun closed is said: " + TestAccess::CommandFeedbackText(shell));

  const auto refuses = [&](const std::string& command, std::string_view because) {
    (void)TestAccess::ExecuteCommandLine(shell, command);
    TestAccess::FlushPendingFileReads(shell);
    Expect(TestAccess::CommandFeedbackText(shell) == because,
           command + " says that git failed, not that nothing changed: " + TestAccess::CommandFeedbackText(shell));
    Expect(HasCompareTabFor(shell, repo_path / "a.txt"), command + " leaves the open review alone");
  };
  refuses("review-branch featrue", "Git could not compare with featrue");
  refuses("review-commit nosuchcommit", "Git could not read the commit nosuchcommit");
}

void TestReviewRunsItsGitOffTheShellThread() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "first", "first commit");
  WriteFile(repo_path / "a.txt", "a2\n");
  CommitAll(repo_path, "second", "second commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  const std::uint64_t posted_before = TestAccess::PostedFileReadCount(shell);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-commit"), "the command is accepted");
  Expect(TestAccess::PostedFileReadCount(shell) == posted_before &&
             CountTabsOfKind(shell, TabEntry::Kind::Compare) == 0,
         "the git work goes to the gather worker, not the file reader; no tab is built on the shell thread yet");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 1,
         "the compare tab opens when the git work lands");
  Expect(TestAccess::CommandFeedbackText(shell) == "Reviewing a.txt, changed in HEAD",
         "and the summary is reported then: " + TestAccess::CommandFeedbackText(shell));
}

void TestConflictMergeOpensOffTheShellThread() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "conflict.txt", "base\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "theirs"}, "create theirs branch");
  WriteFile(repo_path / "conflict.txt", "theirs change\n");
  CommitAll(repo_path, "theirs", "theirs commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "main"}, "back to main");
  WriteFile(repo_path / "conflict.txt", "ours change\n");
  CommitAll(repo_path, "ours", "ours commit");
  RunGitCommand(repo_path, {"merge", "theirs"});

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  const std::uint64_t posted_before = TestAccess::PostedFileReadCount(shell);
  Expect(TestAccess::OpenGitConflictMerge(shell, repo_path / "conflict.txt"),
         "the open is accepted");
  Expect(TestAccess::PostedFileReadCount(shell) == posted_before + 1 &&
             !TestAccess::ActiveTabIsMerge(shell),
         "the stages are read on the file reader; nothing is built on the shell thread yet");
  TestAccess::FlushPendingFileReads(shell);
  Expect(TestAccess::ActiveTabIsMerge(shell), "the merge tab opens when the stages arrive");
  Expect(!TestAccess::ActiveMerge(shell).conflicts.empty(),
         "and it holds the conflict between ours and theirs");
}

void TestReviewConflictsOpensMergeTabsPerConflict() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "conflict.txt", "base\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");

  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "theirs"}, "create theirs branch");
  WriteFile(repo_path / "conflict.txt", "theirs change\n");
  CommitAll(repo_path, "theirs", "theirs commit");

  RequireGitCommandSuccess(repo_path, {"checkout", "main"}, "back to main");
  WriteFile(repo_path / "conflict.txt", "ours change\n");
  CommitAll(repo_path, "ours", "ours commit");

  RunGitCommand(repo_path, {"merge", "theirs"});

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);

  Expect(TestAccess::ExecuteCommandLine(shell, "review-conflicts"),
         "review-conflicts should succeed");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Merge) == 1,
         "review-conflicts opens a merge tab for the conflicted file");
  Expect(HasMergeTabFor(shell, repo_path / "conflict.txt"), "conflicted file gets a merge tab");

  Expect(TestAccess::ExecuteCommandLine(shell, "review-conflicts"),
         "review-conflicts rerun should succeed");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Merge) == 1,
         "rerunning review-conflicts reuses the existing merge tab (no duplicates)");
}

void TestReviewCommitCapsOpenedTabs() {
  using microide::workspace::ReviewSessionCoordinator;
  const std::size_t cap = ReviewSessionCoordinator::kMaxReviewSessionOpenTabs;
  const std::size_t file_count = cap + 5;

  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "seed.txt", "seed\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");

  for (std::size_t i = 0; i < file_count; ++i) {
    WriteFile(repo_path / ("f" + std::to_string(i) + ".txt"), "content\n");
  }
  CommitAll(repo_path, "bulk", "bulk add");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);

  Expect(TestAccess::ExecuteCommandLine(shell, "review-commit"),
         "review-commit should succeed even for a huge changed-file set");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == cap,
         "review opens at most kMaxReviewSessionOpenTabs compare tabs");
  Expect(TestAccess::CommandFeedbackText(shell).find(" more not opened, the review opens at most ") != std::string::npos,
         "the review summary reports the un-opened remainder as truncated");
}

void TestMergeHeaderRepaintsWhenTheResultGoesStale() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "conflict.txt", "base\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "theirs"}, "create theirs branch");
  WriteFile(repo_path / "conflict.txt", "theirs change\n");
  CommitAll(repo_path, "theirs", "theirs commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "main"}, "back to main");
  WriteFile(repo_path / "conflict.txt", "ours change\n");
  CommitAll(repo_path, "ours", "ours commit");
  RunGitCommand(repo_path, {"merge", "theirs"});

  constexpr int kWidth = 1280;
  constexpr int kHeight = 720;
  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  TestAccess::SetWindowSize(shell, kWidth, kHeight);
  Expect(TestAccess::OpenGitConflictMerge(shell, repo_path / "conflict.txt"), "the open is accepted");
  TestAccess::FlushPendingFileReads(shell);
  Expect(TestAccess::ActiveTabIsMerge(shell), "the merge tab opens");
  TestAccess::NoteLayoutInputsChanged(shell);
  SoftwareCanvas canvas(kWidth, kHeight);
  const auto pin = [&]() { TestAccess::HoldCaretLit(shell); };
  pin();
  shell.Render(canvas.renderer(), kWidth, kHeight);
  (void)shell.ConsumePendingRenderInvalidation();

  TestAccess::ActiveMerge(shell).index_stale = true;
  workspace::RenderInvalidation unrelated;
  unrelated.rects.push_back(SDL_FRect{0.0f, 0.0f, static_cast<float>(kWidth), 20.0f});
  const auto diff = PaintAndDiffWithFullRepaint(shell, canvas, kWidth, kHeight, unrelated, pin);
  Expect(diff.identical(), "the merge header should repaint its new status; " + DescribePixelDiff(diff));
}

}

std::filesystem::path RepoWithAFileRemoteDeleted(const TemporaryDirectory& temp_dir) {
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "conflict.txt", "base\n");
  WriteFile(repo_path / "keep.txt", "keep\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "theirs"}, "create theirs branch");
  RequireGitCommandSuccess(repo_path, {"rm", "-q", "conflict.txt"}, "theirs deletes the file");
  CommitAll(repo_path, "theirs", "theirs commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "main"}, "back to main");
  WriteFile(repo_path / "conflict.txt", "ours change\n");
  CommitAll(repo_path, "ours", "ours commit");
  RunGitCommand(repo_path, {"merge", "theirs"});
  return repo_path;
}

void TestAFileRemoteDeletedOpensAsAChoiceToKeepOrDelete() {
  TemporaryDirectory temp_dir;
  const auto repo_path = RepoWithAFileRemoteDeleted(temp_dir);
  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  TestAccess::SetWindowSize(shell, 1280, 720);
  Expect(TestAccess::OpenGitConflictMerge(shell, repo_path / "conflict.txt"), "the open is accepted");
  TestAccess::FlushPendingFileReads(shell);
  Expect(TestAccess::ActiveTabIsMerge(shell), "the merge tab opens");
  if (!TestAccess::ActiveTabIsMerge(shell)) {
    return;
  }
  const auto& conflict = TestAccess::ActiveMerge(shell).file_conflict;
  Expect(conflict.kind == compare::MergeFileConflictKind::DeletedByThem && conflict.requires_existence_choice,
         "a file Remote deleted is a choice between keeping and deleting it, whatever git state the shell has: " +
             conflict.summary);
}

void TestAFileResolvedOutsideOpensNoMerge() {
  TemporaryDirectory temp_dir;
  const auto repo_path = RepoWithAFileRemoteDeleted(temp_dir);
  RequireGitCommandSuccess(repo_path, {"add", "conflict.txt"}, "resolve the conflict outside");
  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  TestAccess::SetWindowSize(shell, 1280, 720);
  (void)TestAccess::OpenGitConflictMerge(shell, repo_path / "conflict.txt");
  TestAccess::FlushPendingFileReads(shell);
  Expect(!TestAccess::ActiveTabIsMerge(shell), "a file with no conflict stages left opens no merge");
}

void TestReviewingTheFirstCommitShowsItsFilesAsAdded() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "first", "first commit");

  EnsureDummySdlVideoInitialized();
  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  TestAccess::SetWindowSize(shell, 1280, 720);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-commit"), "review-commit is accepted");
  TestAccess::FlushPendingFileReads(shell);
  Expect(HasCompareTabFor(shell, repo_path / "a.txt"), "the first commit's file gets a compare tab");
  SoftwareCanvas canvas(1280, 720);
  shell.Render(canvas.renderer(), 1280, 720);
  TestAccess::FlushPendingFileReads(shell);
  if (!TestAccess::ActiveTabIsCompare(shell)) {
    return;
  }
  const auto& compare = TestAccess::ActiveCompare(shell);
  const bool shows_the_added_line = std::ranges::any_of(compare.model.rows, [](const auto& row) {
    return row.kind == microide::compare::CompareRowKind::Added && row.right_text == "a1";
  });
  Expect(!compare.load_pending && shows_the_added_line && compare.model.left_absent,
         "and the file is shown as added by a commit that has no parent");
}

void TestReviewCommitTabsCarryTheirOwnReviewFileIndex() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a1\n");
  WriteFile(repo_path / "b.txt", "b1\n");
  WriteFile(repo_path / "c.txt", "c1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "first", "first commit");

  WriteFile(repo_path / "a.txt", "a2\n");
  WriteFile(repo_path / "b.txt", "b2\n");
  WriteFile(repo_path / "c.txt", "c2\n");
  CommitAll(repo_path, "second", "second commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-commit"), "review-commit should succeed");
  TestAccess::FlushPendingFileReads(shell);

  std::size_t compare_tabs = 0;
  std::vector<std::size_t> indices;
  for (const TabEntry& tab : TestAccess::OpenTabs(shell)) {
    if (tab.kind != TabEntry::Kind::Compare || !tab.compare.has_value()) {
      continue;
    }
    ++compare_tabs;
    Expect(tab.compare->review_files.size() == 3,
           "each review tab lists exactly the commit's changed files");
    Expect(tab.compare->review_file_index < tab.compare->review_files.size(),
           "the review index must address the review list");
    const std::filesystem::path listed =
        (repo_path / tab.compare->review_files[tab.compare->review_file_index]).lexically_normal();
    Expect(listed == tab.compare->path,
           "a tab's review index must point at that tab's own file");
    indices.push_back(tab.compare->review_file_index);
  }
  Expect(compare_tabs == 3, "the fixture opens three compare tabs");
  std::sort(indices.begin(), indices.end());
  Expect(indices == std::vector<std::size_t>({0, 1, 2}),
         "the three tabs occupy three distinct positions, not all of them position 0");
}

void TestReviewCommitTabsShareOneReviewFileList() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  for (const char* name : {"a.txt", "b.txt", "c.txt"}) {
    WriteFile(repo_path / name, "1\n");
  }
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "first", "first commit");
  for (const char* name : {"a.txt", "b.txt", "c.txt"}) {
    WriteFile(repo_path / name, "2\n");
  }
  CommitAll(repo_path, "second", "second commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-commit"), "review-commit should succeed");
  TestAccess::FlushPendingFileReads(shell);

  std::set<const std::filesystem::path*> lists;
  for (const TabEntry& tab : TestAccess::OpenTabs(shell)) {
    if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() && !tab.compare->review_files.empty()) {
      lists.insert(&tab.compare->review_files[0]);
    }
  }
  Expect(lists.size() == 1, "the review's " + std::to_string(TestAccess::OpenTabs(shell).size()) +
                                " tabs hold one list of the commit's files between them, not " +
                                std::to_string(lists.size()) +
                                " (soak eba477dcfb4f: a 20000-file commit's 200 tabs took 1.2 GB, a copy each)");
}

void TestAReviewOfManyFilesActivatesOnlyItsFirstTab() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  constexpr int kFiles = 200;
  const auto file = [](int i) { return "f" + std::to_string(1000 + i) + ".txt"; };
  for (int i = 0; i < kFiles; ++i) {
    WriteFile(repo_path / "wide" / file(i), "1\n");
  }
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "first", "first commit");
  for (int i = 0; i < kFiles; ++i) {
    WriteFile(repo_path / "wide" / file(i), "2\n");
  }
  CommitAll(repo_path, "second", "second commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  TestAccess::SetWindowSize(shell, 1280, 720);
  const CpuTimingWindow timing;
  Expect(TestAccess::ExecuteCommandLine(shell, "review-commit"), "review-commit should succeed");
  TestAccess::FlushPendingFileReads(shell);
  const auto elapsed = timing.Elapsed();

  const std::vector<TabEntry>& tabs = TestAccess::OpenTabs(shell);
  Expect(tabs.size() == kFiles, "the review opens a tab per changed file (" + std::to_string(tabs.size()) + ")");
  const TabEntry& active = tabs[TestAccess::ActiveTabIndex(shell)];
  Expect(active.compare.has_value() && active.compare->path == (repo_path / "wide" / file(0)).lexically_normal(),
         "the review ends on its first file");
  Expect(timing.Within(elapsed, std::chrono::milliseconds(300)),
         "a 200-file review brings each tab into view once at most, not every tab's title per tab opened "
         "(soak 20582af046cc: 2.6 s on the shell thread): " +
             timing.Describe());
}

void TestWorktreePickListsTheTreesAndOpensTheChosenOne() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  const auto agent_path = temp_dir.path() / "repo-agent";
  WriteFile(repo_path / "a.txt", "a1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  RequireGitCommandSuccess(repo_path, {"worktree", "add", "-b", "agent", agent_path.string()},
                           "add a linked working tree");
  WriteFile(agent_path / "a.txt", "a2\n");
  WriteFile(agent_path / "new.txt", "n\n");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "git-worktrees"), "git-worktrees is accepted");
  Expect(TestAccess::QuickPick(shell).loading && TestAccess::QuickPickMatchLabels(shell).empty(),
         "the pick opens before git has answered");
  TestAccess::FlushPendingFileReads(shell);
  const std::vector<std::string> labels = TestAccess::QuickPickMatchLabels(shell);
  Expect(labels == std::vector<std::string>({"repo", "repo-agent"}),
         "both working trees are listed, the main one first: " + std::to_string(labels.size()));
  if (labels.size() != 2) {
    return;
  }
  Expect(TestAccess::QuickPick(shell).matches[0].secondary_label.ends_with("this project") &&
             TestAccess::QuickPick(shell).matches[1].secondary_label.starts_with("agent"),
         "each says its branch, and the open one that it is open");
  Expect(TestAccess::QuickPick(shell).matches[1].secondary_label.find("2 changed") != std::string::npos &&
             TestAccess::QuickPick(shell).matches[0].secondary_label.find("changed") == std::string::npos,
         "and the tree an agent left work in says how much: " +
             TestAccess::QuickPick(shell).matches[1].secondary_label);

  TestAccess::SelectAndConfirmLaunchConfig(shell, 1);
  Expect(TestAccess::ProjectRoot(shell) == agent_path.lexically_normal(),
         "choosing a tree opens it as the project: " + TestAccess::ProjectRoot(shell).string());
}

class GatedGitLauncher final : public LocalLauncherWrapper {
 public:
  static constexpr auto kGiveUpAfter = std::chrono::seconds(5);

  GatedGitLauncher(std::string held_subcommand, std::shared_ptr<std::atomic<int>> runs)
      : held_subcommand_(std::move(held_subcommand)), runs_(std::move(runs)) {}

  platform::SubprocessResult Run(std::vector<std::string> argv, platform::SubprocessOptions options) const override {
    runs_->fetch_add(1);
    if (std::find(argv.begin(), argv.end(), held_subcommand_) != argv.end()) {
      std::unique_lock lock(mutex_);
      if (armed_ && !held_) {
        held_ = true;
        changed_.notify_all();
        gave_up_ = !changed_.wait_for(lock, kGiveUpAfter, [this] { return released_; });
      }
    }
    return local().Run(std::move(argv), std::move(options));
  }
  void HoldFromNowOn(bool armed) const {
    const std::lock_guard lock(mutex_);
    armed_ = armed;
  }
  bool WaitUntilHeld() const {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, kGiveUpAfter, [this] { return held_; });
  }
  void Release() const {
    const std::lock_guard lock(mutex_);
    released_ = true;
    changed_.notify_all();
  }
  bool GaveUp() const {
    const std::lock_guard lock(mutex_);
    return gave_up_;
  }

 private:
  std::string held_subcommand_;
  std::shared_ptr<std::atomic<int>> runs_;
  mutable std::mutex mutex_;
  mutable std::condition_variable changed_;
  mutable bool armed_ = true;
  mutable bool held_ = false;
  mutable bool released_ = false;
  mutable bool gave_up_ = false;
};

struct RepoWithTwoTrees {
  explicit RepoWithTwoTrees(const std::filesystem::path& base)
      : repo(base / "repo"), agent(base / "repo-agent") {
    WriteFile(repo / "a.txt", "a1\n");
    InitializeGitRepo(repo);
    CommitAll(repo, "base", "base commit");
    RequireGitCommandSuccess(repo, {"worktree", "add", "-b", "agent", agent.string()}, "add a linked working tree");
  }
  std::filesystem::path repo;
  std::filesystem::path agent;
};

void TestAGatherHeldOnItsWorkerDoesNotHoldUpProjectClose() {
  TemporaryDirectory temp_dir;
  const RepoWithTwoTrees trees(temp_dir.path());
  const GatedGitLauncher gate("status", std::make_shared<std::atomic<int>>(0));
  WorkspaceShell shell;
  Expect(TestAccess::OpenProjectTabWithLocality(shell, trees.repo,
                                                project::ProjectLocality{.launcher = project::BorrowLauncher(gate)}),
         "the project opens");
  Expect(TestAccess::ExecuteCommandLine(shell, "git-worktrees"), "git-worktrees is accepted");
  Expect(gate.WaitUntilHeld(), "the worktree gather is inside its first git status");
  TestAccess::CloseProject(shell, 0);
  Expect(!gate.GaveUp(), "closing the project did not wait for the git call in flight");
  gate.Release();
}

class HeldReader {
 public:
  static constexpr auto kGiveUpAfter = std::chrono::seconds(5);
  void HoldUntilReleased() {
    std::unique_lock lock(mutex_);
    held_ = true;
    changed_.notify_all();
    gave_up_ = !changed_.wait_for(lock, kGiveUpAfter, [this] { return released_; });
  }
  bool WaitUntilHeld() {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, kGiveUpAfter, [this] { return held_; });
  }
  void Release() {
    const std::lock_guard lock(mutex_);
    released_ = true;
    changed_.notify_all();
  }
  bool GaveUp() {
    const std::lock_guard lock(mutex_);
    return gave_up_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  bool held_ = false;
  bool released_ = false;
  bool gave_up_ = false;
};

struct ReadsOfAProject {
  std::shared_ptr<HeldReader> reader = std::make_shared<HeldReader>();
  std::vector<project::FileReadService::Status> held;
  std::vector<project::FileReadService::Status> queued;

  void Begin(WorkspaceShell& shell, const std::filesystem::path& file) {
    (void)TestAccess::BeginFileRead(
        shell, {.path = file,
                .on_worker = [reader = reader](std::string&) { reader->HoldUntilReleased(); },
                .on_complete = [this](project::FileReadService::Completion done) { held.push_back(done.status); }});
    (void)TestAccess::BeginFileRead(
        shell,
        {.path = file,
         .on_complete = [this](project::FileReadService::Completion done) { queued.push_back(done.status); }});
  }
  [[nodiscard]] bool BothWereCancelledOnce() const {
    const std::vector<project::FileReadService::Status> once{project::FileReadService::Status::Cancelled};
    return held == once && queued == once;
  }
};

void TestAReadHeldOnItsWorkerDoesNotHoldUpProjectClose() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "a.txt", "a1\n");
  WorkspaceShell shell;
  Expect(TestAccess::OpenProjectTab(shell, root), "the project opens");
  ReadsOfAProject reads;
  reads.Begin(shell, root / "a.txt");
  Expect(reads.reader->WaitUntilHeld(), "the reader is inside the first read's worker step");
  TestAccess::CloseProject(shell, 0);
  Expect(!reads.reader->GaveUp(), "closing the project did not wait for the read in flight");
  Expect(reads.BothWereCancelledOnce(),
         "the close told both reads' owners they were cancelled, while their project was still there");
  Expect(TestAccess::PendingFileReadCount(shell) == 0, "and nothing is left pending");
  reads.reader->Release();
  TestAccess::FlushFileReadsLeavingGathers(shell);
  Expect(reads.BothWereCancelledOnce() && TestAccess::PendingFileReadCount(shell) == 0,
         "the read that finished after the close reached nobody");
}

void TestAReadHeldOnItsWorkerDoesNotHoldUpAQuitRequest() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "a.txt", "a1\n");
  ReadsOfAProject reads;
  {
    WorkspaceShell shell;
    Expect(TestAccess::OpenProjectTab(shell, root), "the project opens");
    reads.Begin(shell, root / "a.txt");
    Expect(reads.reader->WaitUntilHeld(), "the reader is inside the first read's worker step");
    shell.RequestQuit();
    Expect(!reads.reader->GaveUp() && shell.ConsumeQuitRequested(),
           "asking to quit did not wait for the read in flight");
    Expect(reads.BothWereCancelledOnce(), "and cancelled both reads");
    reads.reader->Release();
    shell.Shutdown();
  }
  Expect(reads.BothWereCancelledOnce() && !reads.reader->GaveUp(), "the quit ended with the reader joined");
}

void TestAFileReadIsServedWhileAGatherIsHeld() {
  TemporaryDirectory temp_dir;
  const RepoWithTwoTrees trees(temp_dir.path());
  const GatedGitLauncher gate("status", std::make_shared<std::atomic<int>>(0));
  WorkspaceShell shell;
  Expect(TestAccess::OpenProjectTabWithLocality(shell, trees.repo,
                                                project::ProjectLocality{.launcher = project::BorrowLauncher(gate)}),
         "the project opens");
  Expect(TestAccess::ExecuteCommandLine(shell, "git-worktrees"), "git-worktrees is accepted");
  Expect(gate.WaitUntilHeld(), "the worktree gather is inside its first git status");
  std::optional<project::FileReadService::Completion> read;
  (void)TestAccess::BeginFileRead(
      shell, {.path = trees.repo / "a.txt",
              .on_complete = [&read](project::FileReadService::Completion completion) { read = std::move(completion); }});
  TestAccess::FlushFileReadsLeavingGathers(shell);
  Expect(read.has_value() && read->ok() && read->bytes == "a1\n" && !gate.GaveUp(),
         "the file read is served while the git gather is still held");
  gate.Release();
}

void TestAGatherCancelledByLeavingItsProjectRunsNoFurtherGitCall() {
  TemporaryDirectory temp_dir;
  const RepoWithTwoTrees trees(temp_dir.path());
  const std::filesystem::path other = temp_dir.path() / "other";
  WriteFile(other / "b.txt", "b\n");
  const auto runs = std::make_shared<std::atomic<int>>(0);
  const GatedGitLauncher gate("status", runs);
  WorkspaceShell shell;
  Expect(TestAccess::OpenProjectTabWithLocality(shell, trees.repo,
                                                project::ProjectLocality{.launcher = project::BorrowLauncher(gate)}),
         "the project opens");
  Expect(TestAccess::ExecuteCommandLine(shell, "git-worktrees"), "git-worktrees is accepted");
  Expect(gate.WaitUntilHeld(), "the worktree gather is inside the first of its two git status calls");
  Expect(TestAccess::OpenProjectTab(shell, other), "another project is opened over it");
  const int runs_when_left = runs->load();
  gate.Release();
  TestAccess::FlushPendingFileReads(shell);
  Expect(runs->load() == runs_when_left,
         "the second tree's git status never ran: " + std::to_string(runs->load() - runs_when_left));
  Expect(TestAccess::ProjectRoot(shell) == other.lexically_normal() && TestAccess::QuickPickMatchLabels(shell).empty(),
         "and the late result changed nothing in the project now open");
}

void TestClosingAnotherProjectLeavesTheOpenProjectsGatherRunning() {
  TemporaryDirectory temp_dir;
  const RepoWithTwoTrees trees(temp_dir.path());
  const std::filesystem::path other = temp_dir.path() / "other";
  WriteFile(other / "b.txt", "b\n");
  const GatedGitLauncher gate("status", std::make_shared<std::atomic<int>>(0));
  WorkspaceShell shell;
  Expect(TestAccess::OpenProjectTab(shell, other), "project B opens");
  Expect(TestAccess::OpenProjectTabWithLocality(shell, trees.repo,
                                                project::ProjectLocality{.launcher = project::BorrowLauncher(gate)}),
         "project A opens beside it and is the one in front");
  Expect(TestAccess::ExecuteCommandLine(shell, "git-worktrees"), "A's Switch Worktree pick is asked for");
  Expect(gate.WaitUntilHeld(), "and its gather is inside its first git status");
  TestAccess::CloseProject(shell, 0);
  Expect(TestAccess::ProjectCount(shell) == 1 && TestAccess::ProjectRoot(shell) == trees.repo.lexically_normal(),
         "B is closed and A is still in front");
  gate.Release();
  TestAccess::FlushPendingFileReads(shell);
  const std::vector<std::string> labels = TestAccess::QuickPickMatchLabels(shell);
  Expect(!TestAccess::QuickPick(shell).loading && labels == std::vector<std::string>({"repo", "repo-agent"}),
         std::string("closing B left A's pick ") + (TestAccess::QuickPick(shell).loading ? "loading" : "loaded") +
             " with " + std::to_string(labels.size()) + " trees; it should list both");
}

void TestAClosedProjectsLauncherLivesOnlyAsLongAsTheGitCallInFlight() {
  TemporaryDirectory temp_dir;
  const RepoWithTwoTrees trees(temp_dir.path());
  const auto runs = std::make_shared<std::atomic<int>>(0);
  auto owned = std::make_shared<const GatedGitLauncher>("status", runs);
  const std::weak_ptr<const GatedGitLauncher> watched = owned;
  WorkspaceShell shell;
  Expect(TestAccess::OpenProjectTabWithLocality(shell, trees.repo, project::ProjectLocality{.launcher = owned}),
         "the project opens with a launcher only it owns, as a remote project does");
  owned.reset();
  Expect(TestAccess::ExecuteCommandLine(shell, "git-worktrees"), "git-worktrees is accepted");
  Expect(watched.lock()->WaitUntilHeld(), "the worktree gather is inside its first git status");
  TestAccess::CloseProject(shell, 0);
  std::shared_ptr<const GatedGitLauncher> in_flight = watched.lock();
  Expect(in_flight != nullptr, "the closed project's launcher is kept alive by the call still running through it");
  if (in_flight == nullptr) {
    return;
  }
  Expect(!in_flight->GaveUp(), "and closing did not wait for that call");
  const int runs_when_closed = runs->load();
  in_flight->Release();
  in_flight.reset();
  TestAccess::FlushPendingFileReads(shell);
  Expect(watched.expired(), "once that one call returns, nothing holds the closed project's launcher");
  Expect(runs->load() == runs_when_closed,
         "and no further git call ran through it: " + std::to_string(runs->load() - runs_when_closed));
}

struct LauncherOfAProjectToClose {
  explicit LauncherOfAProjectToClose(std::string held_subcommand)
      : launcher(std::move(held_subcommand), std::make_shared<std::atomic<int>>(0)) {}

  std::shared_ptr<const platform::ProcessLauncher> Owned() {
    return std::shared_ptr<const platform::ProcessLauncher>(
        &launcher, [this](const platform::ProcessLauncher*) { let_go.store(true); });
  }

  GatedGitLauncher launcher;
  std::atomic<bool> let_go{false};
};

void ExpectAGitJobKeepsTheLauncherOfItsClosedProject(const std::string& held_subcommand,
                                                     const std::function<bool(WorkspaceShell&)>& start,
                                                     const std::string& what) {
  TemporaryDirectory temp_dir;
  const RepoWithTwoTrees trees(temp_dir.path());
  LauncherOfAProjectToClose closing(held_subcommand);
  closing.launcher.HoldFromNowOn(false);
  {
    WorkspaceShell shell;
    TestAccess::RegisterLifecycleWakeEvents(shell);
    Expect(TestAccess::OpenProjectTabWithLocality(shell, trees.repo, project::ProjectLocality{.launcher = closing.Owned()}),
           "the project opens with a launcher only it owns: " + what);
    closing.launcher.HoldFromNowOn(true);
    Expect(start(shell), what + " starts");
    if (!closing.launcher.WaitUntilHeld()) {
      Expect(false, what + " reaches its git call");
      return;
    }
    TestAccess::CloseProject(shell, 0);
    Expect(!closing.let_go.load(), what + " still running keeps the closed project's launcher alive");
    Expect(!closing.launcher.GaveUp(), "and closing did not wait for it: " + what);
    closing.launcher.Release();
  }
  Expect(closing.let_go.load(), "once it has returned nothing holds that launcher: " + what);
}

void TestAFetchKeepsTheLauncherOfAProjectClosedUnderIt() {
  ExpectAGitJobKeepsTheLauncherOfItsClosedProject(
      "fetch", [](WorkspaceShell& shell) { return TestAccess::ExecuteCommandLine(shell, "git-fetch"); }, "a fetch");
}

void TestAStatusRefreshKeepsTheLauncherOfAProjectClosedUnderIt() {
  ExpectAGitJobKeepsTheLauncherOfItsClosedProject(
      "status",
      [](WorkspaceShell& shell) {
        TestAccess::RefreshGitSidebar(shell);
        return true;
      },
      "a status refresh");
}

void TestACommitKeepsTheLauncherOfAProjectClosedUnderIt() {
  ExpectAGitJobKeepsTheLauncherOfItsClosedProject(
      "commit",
      [](WorkspaceShell& shell) {
        const std::filesystem::path root = TestAccess::ProjectRoot(shell);
        WriteFile(root / "a.txt", "a2\n");
        RequireGitCommandSuccess(root, {"add", "a.txt"}, "stage a change to commit");
        TestAccess::ShowGitSidebar(shell);
        if (!WaitForGitSidebarEntryCount(shell, 1) || !TestAccess::OpenCommitWorkflow(shell)) {
          return false;
        }
        TestAccess::CommitWorkflow(shell).subject.SetText("Change a");
        return TestAccess::RequestCommitWorkflowCommit(shell);
      },
      "a commit");
}

void TestAStageKeepsTheLauncherOfAProjectClosedUnderIt() {
  ExpectAGitJobKeepsTheLauncherOfItsClosedProject(
      "apply",
      [](WorkspaceShell& shell) {
        const std::filesystem::path root = TestAccess::ProjectRoot(shell);
        WriteFile(root / "a.txt", "a2\n");
        TestAccess::ShowGitSidebar(shell);
        if (!WaitForGitSidebarEntryCount(shell, 1) ||
            !TestAccess::OpenWorkingTreeComparison(shell, root / "a.txt", "HEAD", "HEAD")) {
          return false;
        }
        TestAccess::StageCompareHunk(shell);
        return true;
      },
      "staging a hunk");
}

void TestAPickerQueryKeepsTheLauncherOfAProjectClosedUnderIt() {
  ExpectAGitJobKeepsTheLauncherOfItsClosedProject(
      "log",
      [](WorkspaceShell& shell) {
        return TestAccess::OpenComparePickerForPath(shell, TestAccess::ProjectRoot(shell) / "a.txt");
      },
      "a file's history");
  ExpectAGitJobKeepsTheLauncherOfItsClosedProject(
      "for-each-ref",
      [](WorkspaceShell& shell) {
        return TestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitSwitchBranch, {});
      },
      "a branch list");
}

void TestABlameKeepsTheLauncherOfAProjectClosedUnderIt() {
  ExpectAGitJobKeepsTheLauncherOfItsClosedProject(
      "blame",
      [](WorkspaceShell& shell) {
        TestAccess::OpenFile(shell, TestAccess::ProjectRoot(shell) / "a.txt");
        TestAccess::SetWindowSize(shell, 1280, 720);
        (void)TestAccess::ActiveEditorBlameOverlay(shell);
        return true;
      },
      "a blame");
}

void TestReviewCheckpointShowsWhatChangedSinceItWasMarked() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "committed.txt", "c1\n");
  WriteFile(repo_path / "edited.txt", "e1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  WriteFile(repo_path / "untracked-same.txt", "same\n");
  WriteFile(repo_path / "untracked-edited.txt", "u1\n");
  WriteFile(repo_path / "unreadable.bin", "no permission\n");
  std::filesystem::permissions(repo_path / "unreadable.bin", std::filesystem::perms::none);

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint"), "the command is accepted");
  TestAccess::FlushPendingFileReads(shell);
  Expect(TestAccess::CommandFeedbackText(shell).find("No checkpoint marked") == 0,
         "with no checkpoint it says so: " + TestAccess::CommandFeedbackText(shell));

  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint-mark"), "marking is accepted");
  TestAccess::FlushPendingFileReads(shell);
  Expect(TestAccess::CommandFeedbackText(shell).find("Review checkpoint marked") != std::string::npos,
         "and reports the mark: " + TestAccess::CommandFeedbackText(shell));
  Expect(microide::project::ResolveGitReviewCheckpoint(repo_path, microide::platform::LocalProcessLauncher())
             .has_value(),
         "the checkpoint is a ref of this working tree");

  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint"), "a review straight after the mark");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 0 &&
             TestAccess::CommandFeedbackText(shell) == "No changes since the checkpoint",
         "finds nothing changed: " + TestAccess::CommandFeedbackText(shell));

  WriteFile(repo_path / "committed.txt", "c2\n");
  RequireGitCommandSuccess(repo_path, {"commit", "-m", "agent", "--", "committed.txt"}, "the agent's commit");
  WriteFile(repo_path / "edited.txt", "e2\n");
  WriteFile(repo_path / "created.txt", "new\n");
  WriteFile(repo_path / "untracked-edited.txt", "u2\n");

  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint"), "the review is accepted");
  TestAccess::FlushPendingFileReads(shell);
  Expect(HasCompareTabFor(shell, repo_path / "committed.txt"), "a change that was committed since");
  Expect(HasCompareTabFor(shell, repo_path / "edited.txt"), "an uncommitted edit");
  Expect(HasCompareTabFor(shell, repo_path / "created.txt"), "a file created since, never tracked");
  Expect(HasCompareTabFor(shell, repo_path / "untracked-edited.txt"), "an edit to an untracked file");
  Expect(!HasCompareTabFor(shell, repo_path / "untracked-same.txt") &&
             CountTabsOfKind(shell, TabEntry::Kind::Compare) == 4,
         "and not the untracked file that did not change");

  const std::string status =
      microide::project::GitRepository(repo_path, microide::platform::LocalProcessLauncher())
          .Execute({"status", "--porcelain"})
          .output;
  Expect(status.find("?? created.txt") != std::string::npos && status.find("?? untracked-same.txt") != std::string::npos &&
             status.find("?? untracked-edited.txt") != std::string::npos &&
             status.find(" M edited.txt") != std::string::npos,
         "the repository's own index is as it was: untracked files are still untracked\n" + status);
}

void TestReviewCheckpointLeavesSaveTemporariesOut() {
  for (const bool born : {true, false}) {
    TemporaryDirectory temp_dir;
    const auto repo_path = temp_dir.path() / "repo";
    WriteFile(repo_path / "mixed.txt", "m1\n");
    InitializeGitRepo(repo_path);
    if (born) {
      CommitAll(repo_path, "base", "base commit");
    }
    const auto root_temporary = repo_path / ".mixed.txt.microide-staging.2947925.11";
    const auto nested_temporary = repo_path / "sub" / ".notes.md.microide-staging.17.3";
    WriteFile(root_temporary, "m2\n");
    WriteFile(nested_temporary, "n\n");
    WriteFile(repo_path / "sub" / "kept.txt", "k\n");

    const auto& launcher = microide::platform::LocalProcessLauncher();
    const auto marked = microide::project::MarkGitReviewCheckpoint(repo_path, launcher);
    Expect(marked.ok(), std::string("the checkpoint is marked: ") + marked.error);
    const std::string tree = microide::project::GitRepository(repo_path, launcher)
                                 .Execute({"ls-tree", "-r", "--name-only", marked.commit})
                                 .output;
    Expect(tree.find("microide-staging") == std::string::npos && tree.find("sub/kept.txt") != std::string::npos &&
               tree.find("mixed.txt") != std::string::npos,
           std::string(born ? "" : "unborn: ") + "the snapshot has the files and not the temporaries:\n" + tree);

    std::filesystem::remove(root_temporary);
    std::filesystem::remove(nested_temporary);
    WorkspaceShell shell;
    TestAccess::SetProjectRoot(shell, repo_path);
    Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint"), "the review is accepted");
    TestAccess::FlushPendingFileReads(shell);
    Expect(!HasCompareTabFor(shell, root_temporary) && !HasCompareTabFor(shell, nested_temporary) &&
               CountTabsOfKind(shell, TabEntry::Kind::Compare) == 0,
           std::string(born ? "" : "unborn: ") +
               "the review opens no tab for a temporary: " + TestAccess::CommandFeedbackText(shell));
  }
}

void TestAReviewThatLandsUnderAnOverlayEndsIt() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "one.txt", "a\nb\nc\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  TestAccess::SetWindowSize(shell, 1280, 720);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint-mark"), "a checkpoint is marked");
  TestAccess::FlushPendingFileReads(shell);
  WriteFile(repo_path / "one.txt", "a\nB\nc\n");
  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint"), "the review is accepted");
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 0, "the review has not landed yet");
  Expect(TestAccess::ExecuteControlCommand(shell, "command-palette list").ok, "the palette opens over it");
  util::JsonValue ui = TestAccess::ControlQuery(shell, "ui");
  Expect(ui["overlay"]["visible"].AsBool() && ui["focus"].AsString() == "overlay",
         "the palette is shown and has the focus: " + ui["focus"].AsString());

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (CountTabsOfKind(shell, TabEntry::Kind::Compare) == 0 && std::chrono::steady_clock::now() < deadline) {
    (void)TestAccess::ReloadProjectIfFilesChanged(shell);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 1,
         "the review lands from the main loop: " + TestAccess::CommandFeedbackText(shell));
  ui = TestAccess::ControlQuery(shell, "ui");
  Expect(!ui["overlay"]["visible"].AsBool() || ui["focus"].AsString() == "overlay",
         "a shown overlay keeps the focus; focus=" + ui["focus"].AsString() + " textInput=" +
             ui["textInput"].AsString());
  Expect(ui["focus"].AsString() == "editor" && !ui["overlay"]["visible"].AsBool(),
         "the review's first tab has the focus and the palette is gone; focus=" + ui["focus"].AsString());
}

void TestReviewNotesAreHandedOverAsReferences() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "one.txt", "a\nb\nc\n");
  WriteFile(repo_path / "two.txt", "x\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  std::string copied;
  TestAccess::SetClipboardTextWriter(shell, [&](std::string_view text) {
    copied = std::string(text);
    return true;
  });
  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint-mark"), "a checkpoint is marked");
  TestAccess::FlushPendingFileReads(shell);
  WriteFile(repo_path / "one.txt", "a\nB\nc\n");
  WriteFile(repo_path / "two.txt", "y\n");
  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint"), "the review opens");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 2, "one tab per changed file");
  Expect(!TestAccess::IsActionEnabled(shell, WorkspaceShell::ActionId::CopyBranchReviewNotes) &&
             !TestAccess::ExecuteCommandLine(shell, "copy-review-comments"),
         "with no notes there is nothing to copy, and the command says so");

  const auto note_on_active_tab = [&](std::string_view text) {
    Expect(TestAccess::ExecuteCommandLine(shell, "branch-review-comment " + std::string(text)), "a note is taken");
  };
  std::vector<std::size_t> review_tabs;
  for (std::size_t i = 0; i < TestAccess::OpenTabs(shell).size(); ++i) {
    if (TestAccess::OpenTabs(shell)[i].kind == TabEntry::Kind::Compare) {
      review_tabs.push_back(i);
    }
  }
  if (review_tabs.size() != 2) {
    return;
  }
  TestAccess::ActivateTab(shell, review_tabs[0]);
  TestAccess::SettleCompareLoads(shell);
  note_on_active_tab("first note");
  TestAccess::ActivateTab(shell, review_tabs[1]);
  TestAccess::SettleCompareLoads(shell);
  note_on_active_tab("second note");

  Expect(TestAccess::IsActionEnabled(shell, WorkspaceShell::ActionId::CopyBranchReviewNotes) &&
             TestAccess::ExecuteCommandLine(shell, "copy-review-comments"),
         "Copy Review Notes");
  const bool one_first = copied.find("first note") < copied.find("second note");
  Expect(copied == (one_first ? "one.txt:2: first note\ntwo.txt:1: second note"
                              : "one.txt:2: second note\ntwo.txt:1: first note"),
         "both files' notes, by path, each at its hunk's line:\n" + copied);

  Expect(!TestAccess::IsActionEnabled(shell, WorkspaceShell::ActionId::TerminalInsertBranchReviewNotes) &&
             !TestAccess::ExecuteCommandLine(shell, "term-insert-review-comments"),
         "with no terminal there is nowhere to type them");
}

void TestCommitPickListsRecentCommitsAndReviewsTheChosenOne() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.txt", "a1\n");
  WriteFile(repo_path / "b.txt", "b1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  WriteFile(repo_path / "a.txt", "a2\n");
  CommitAll(repo_path, "the agent's first commit", "second commit");
  WriteFile(repo_path / "b.txt", "b2\n");
  CommitAll(repo_path, "the agent's second commit", "third commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "git-commits"), "git-commits is accepted");
  Expect(TestAccess::QuickPick(shell).loading, "the pick opens before git has answered");
  TestAccess::FlushPendingFileReads(shell);
  const std::vector<std::string> labels = TestAccess::QuickPickMatchLabels(shell);
  Expect(labels.size() == 3 && labels[0] == "the agent's second commit" && labels[2] == "base",
         "the commits are listed newest first: " + std::to_string(labels.size()));
  if (labels.size() != 3) {
    return;
  }
  TestAccess::SelectAndConfirmLaunchConfig(shell, 1);
  TestAccess::FlushPendingFileReads(shell);
  Expect(HasCompareTabFor(shell, repo_path / "a.txt") && !HasCompareTabFor(shell, repo_path / "b.txt") &&
             CountTabsOfKind(shell, TabEntry::Kind::Compare) == 1,
         "choosing one reviews exactly what that commit changed");
}

std::vector<std::string> RelativeTabPaths(const WorkspaceShell& shell,
                                          const std::filesystem::path& root,
                                          microide::compare::ReviewKind kind) {
  std::vector<std::string> paths;
  for (const TabEntry& tab : TestAccess::OpenTabs(shell)) {
    if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() && tab.compare->review_kind == kind) {
      paths.push_back(tab.compare->path.lexically_relative(root).generic_string());
    }
  }
  return paths;
}

std::string Joined(const std::vector<std::string>& paths) {
  std::string text;
  for (const std::string& path : paths) {
    text += (text.empty() ? "" : ", ") + path;
  }
  return text;
}

void ExpectAReviewOf(WorkspaceShell& shell,
                     const std::filesystem::path& root,
                     microide::compare::ReviewKind kind,
                     const std::string& kind_line,
                     const std::vector<std::string>& files) {
  TestAccess::SettleCompareLoads(shell);
  const std::vector<std::string> opened = RelativeTabPaths(shell, root, kind);
  Expect(opened == files, kind_line + ": the review's tabs are its files, opened in the order the Changes tree lists "
                          "them (folders first): " + Joined(opened));
  for (const TabEntry& tab : TestAccess::OpenTabs(shell)) {
    if (!tab.compare.has_value() || tab.compare->review_kind != kind) {
      continue;
    }
    std::vector<std::string> listed;
    for (const std::filesystem::path& path : tab.compare->review_files) {
      listed.push_back(path.generic_string());
    }
    Expect(listed == files || (listed.empty() && tab.compare->load_pending),
           kind_line + ": every tab of the review lists all of its files in that order, or collects them when it "
                       "loads: " + Joined(listed));
    Expect(tab.compare->review_header.kind_line == kind_line || tab.compare->load_pending,
           "the header names the review that opened the tab: " + tab.compare->review_header.kind_line);
  }
  const microide::workspace::CompareTabState* active = TestAccess::ActiveCompareOrNull(shell);
  std::vector<std::string> active_listed;
  if (active != nullptr) {
    for (const std::filesystem::path& path : active->review_files) {
      active_listed.push_back(path.generic_string());
    }
  }
  Expect(active_listed == files, kind_line + ": the shown tab lists the review's files: " + Joined(active_listed));
  std::array<char, microide::workspace::kCompareHeaderFactsBytes> buffer{};
  const std::string facts = active == nullptr ? std::string() : std::string(microide::workspace::CompareHeaderFacts(*active, buffer).facts);
  Expect(facts.starts_with(kind_line + " · File 1 of " + std::to_string(files.size()) + " · Change 1 of 1"),
         "the header's facts run from the review and its refs to the file and the change: " + facts +
             (active == nullptr ? std::string(" (no active diff)")
                                : " (left " + active->commit_hash + ", right " + active->right_ref +
                                      ", load pending " + std::to_string(active->load_pending) + ", refresh owed " +
                                      std::to_string(active->refresh_owed) + ")"));
}

void TestEveryReviewNamesItselfAndListsItsFilesInTreeOrder() {
  using microide::compare::ReviewKind;
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "README.md", "r1\n");
  WriteFile(repo_path / "src" / "b.cpp", "b1\n");
  WriteFile(repo_path / "src" / "a.cpp", "a1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "feature"}, "create feature branch");
  WriteFile(repo_path / "README.md", "r2\n");
  WriteFile(repo_path / "src" / "b.cpp", "b2\n");
  WriteFile(repo_path / "src" / "a.cpp", "a2\n");
  CommitAll(repo_path, "feature edits", "feature commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  const std::vector<std::string> all = {"src/a.cpp", "src/b.cpp", "README.md"};

  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint-mark"), "marking is accepted");
  TestAccess::FlushPendingFileReads(shell);
  Expect(TestAccess::CommandFeedbackText(shell) ==
             "Review checkpoint marked: Review Changes Since Checkpoint shows what changes from here",
         "the mark names the command as the Git menu does: " + TestAccess::CommandFeedbackText(shell));
  WriteFile(repo_path / "README.md", "r3\n");
  WriteFile(repo_path / "src" / "a.cpp", "a3\n");

  Expect(TestAccess::ExecuteCommandLine(shell, "review-branch main"), "review-branch is accepted");
  TestAccess::FlushPendingFileReads(shell);
  ExpectAReviewOf(shell, repo_path, ReviewKind::Branch, "Branch review · main → Working tree", all);

  Expect(TestAccess::ExecuteCommandLine(shell, "review-commit"), "review-commit is accepted");
  TestAccess::FlushPendingFileReads(shell);
  ExpectAReviewOf(shell, repo_path, ReviewKind::Commit, "Commit review · HEAD", all);

  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint"), "review-checkpoint is accepted");
  TestAccess::FlushPendingFileReads(shell);
  ExpectAReviewOf(shell, repo_path, ReviewKind::Checkpoint, "Checkpoint review · checkpoint → Working tree",
                  {"src/a.cpp", "README.md"});
}

void TestAReviewTabKeepsItsReviewAcrossARestart() {
  using microide::compare::ReviewKind;
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  WriteFile(repo_path / "README.md", "r1\n");
  WriteFile(repo_path / "src" / "a.cpp", "a1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "feature"}, "create feature branch");
  WriteFile(repo_path / "README.md", "r2\n");
  WriteFile(repo_path / "src" / "a.cpp", "a2\n");
  CommitAll(repo_path, "feature edits", "feature commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-branch main"), "review-branch is accepted");
  TestAccess::FlushPendingFileReads(shell);
  TestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  TestAccess::SetProjectRoot(restored, repo_path);
  Expect(TestAccess::RestoreSessionState(restored), "the session restores");
  TestAccess::FlushPendingFileReads(restored);
  ExpectAReviewOf(restored, repo_path, ReviewKind::Branch, "Branch review · main → Working tree",
                  {"src/a.cpp", "README.md"});
}

void TestAMarkMadeBeforeTheFirstGitRefreshSurvivesIt() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.cpp", "a1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "feature"}, "create feature branch");
  WriteFile(repo_path / "a.cpp", "a2\n");
  CommitAll(repo_path, "feature edit", "feature commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-branch main"), "the branch review opens");
  TestAccess::FlushPendingFileReads(shell);
  TestAccess::SettleCompareLoads(shell);
  Expect(TestAccess::CurrentProjectState(shell).sidebar.git.base_ref.empty(),
         "the Changes view has not refreshed yet, so its base ref is still unknown");
  Expect(TestAccess::ExecuteCommandLine(shell, "mark-branch-file-reviewed"), "a.cpp is marked reviewed");
  TestAccess::SettleGitSidebarRefresh(shell);
  Expect(!TestAccess::CurrentProjectState(shell).sidebar.git.base_ref.empty(), "the refresh lands");
  Expect(microide::workspace::CompareFileFullyReviewed(TestAccess::ActiveCompare(shell)),
         "the mark is still there: the review's target is its diff's refs, not the Changes view's base");
}

std::optional<std::size_t> ReviewTabIndexFor(const WorkspaceShell& shell,
                                             const std::filesystem::path& absolute,
                                             microide::compare::ReviewKind kind) {
  const auto& tabs = TestAccess::OpenTabs(shell);
  for (std::size_t i = 0; i < tabs.size(); ++i) {
    if (tabs[i].kind == TabEntry::Kind::Compare && tabs[i].compare.has_value() &&
        tabs[i].compare->review_kind == kind && tabs[i].compare->path == absolute.lexically_normal()) {
      return i;
    }
  }
  return std::nullopt;
}

void TestAFileShownInAnOpenReviewIsReadAgain() {
  using microide::compare::ReviewKind;
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.cpp", "a1\n");
  WriteFile(repo_path / "b.cpp", "b1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "feature"}, "create feature branch");
  WriteFile(repo_path / "a.cpp", "a2\n");
  WriteFile(repo_path / "b.cpp", "b2\n");
  CommitAll(repo_path, "feature edits", "feature commit");
  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-branch main"), "the branch review opens");
  TestAccess::FlushPendingFileReads(shell);
  Expect(TestAccess::ShowFileInOpenReview(shell, repo_path / "b.cpp"), "b.cpp is in the review");
  TestAccess::SettleCompareLoads(shell);
  Expect(TestAccess::ShowFileInOpenReview(shell, repo_path / "a.cpp"), "a.cpp is in the review");
  TestAccess::SettleCompareLoads(shell);
  WriteFile(repo_path / "b.cpp", "b3\n");
  Expect(TestAccess::ShowFileInOpenReview(shell, repo_path / "b.cpp"), "b.cpp is shown again");
  TestAccess::SettleCompareLoads(shell);
  const auto& shown = TestAccess::ActiveCompare(shell);
  Expect(shown.path == repo_path / "b.cpp" && shown.right_viewport.SerializeDocumentText() == "b3\n",
         "with the file's text of now, as every other way to open a diff: " +
             shown.right_viewport.SerializeDocumentText());
  Expect(shown.review_kind == ReviewKind::Branch && shown.review_files.size() == 2, "and still as a file of the review");
}

void TestStartingAReviewClosesTheLastReviewsCleanTabs() {
  using microide::compare::ReviewKind;
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.cpp", "a1\n");
  WriteFile(repo_path / "b.cpp", "b1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  RequireGitCommandSuccess(repo_path, {"checkout", "-b", "feature"}, "create feature branch");
  WriteFile(repo_path / "a.cpp", "a2\n");
  WriteFile(repo_path / "b.cpp", "b2\n");
  CommitAll(repo_path, "feature edits", "feature commit");

  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint-mark"), "a checkpoint is marked");
  TestAccess::FlushPendingFileReads(shell);
  WriteFile(repo_path / "a.cpp", "a3\n");

  Expect(TestAccess::ExecuteCommandLine(shell, "review-branch main"), "the branch review opens");
  TestAccess::FlushPendingFileReads(shell);
  const std::optional<std::size_t> branch_a = ReviewTabIndexFor(shell, repo_path / "a.cpp", ReviewKind::Branch);
  Expect(branch_a.has_value() && ReviewTabIndexFor(shell, repo_path / "b.cpp", ReviewKind::Branch).has_value(),
         "the branch review opens a.cpp and b.cpp");
  if (!branch_a.has_value()) {
    return;
  }
  TestAccess::ActivateTab(shell, *branch_a);
  TestAccess::SettleCompareLoads(shell);
  Expect(TestAccess::ExecuteCommandLine(shell, "mark-branch-file-reviewed"), "a.cpp is marked reviewed");
  Expect(microide::workspace::CompareFileFullyReviewed(TestAccess::ActiveCompare(shell)),
         "a.cpp shows reviewed once marked: " + std::to_string(TestAccess::ActiveCompare(shell).review_reviewed_hunk_count) +
             " of " + std::to_string(TestAccess::ActiveCompare(shell).model.hunks.size()));

  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint"), "the checkpoint review opens");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 1 &&
             ReviewTabIndexFor(shell, repo_path / "a.cpp", ReviewKind::Checkpoint).has_value(),
         "the checkpoint review shows only its own file; the branch review's clean tabs close");
  Expect(TestAccess::CommandFeedbackText(shell).find("closed 2 from the last review") != std::string::npos,
         "and it says how many it closed: " + TestAccess::CommandFeedbackText(shell));

  Expect(TestAccess::ExecuteCommandLine(shell, "review-branch main"), "the branch review opens again");
  TestAccess::FlushPendingFileReads(shell);
  Expect(CountTabsOfKind(shell, TabEntry::Kind::Compare) == 2,
         "back to the branch review's two files, the checkpoint's tab closed");
  const std::optional<std::size_t> again_a = ReviewTabIndexFor(shell, repo_path / "a.cpp", ReviewKind::Branch);
  const std::optional<std::size_t> again_b = ReviewTabIndexFor(shell, repo_path / "b.cpp", ReviewKind::Branch);
  if (!again_a.has_value() || !again_b.has_value()) {
    Expect(false, "the branch review reopens both files");
    return;
  }
  TestAccess::ActivateTab(shell, *again_a);
  TestAccess::SettleCompareLoads(shell);
  Expect(microide::workspace::CompareFileFullyReviewed(TestAccess::ActiveCompare(shell)),
         "a.cpp's reviewed mark returns with the review: " +
             std::to_string(TestAccess::ActiveCompare(shell).review_reviewed_hunk_count) + " of " +
             std::to_string(TestAccess::ActiveCompare(shell).model.hunks.size()));

  TestAccess::ActivateTab(shell, *again_b);
  TestAccess::SettleCompareLoads(shell);
  auto& b_compare = TestAccess::ActiveCompare(shell);
  b_compare.right_viewport.SetReadOnly(false);
  b_compare.right_viewport.InsertText("unsaved ");
  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint"), "the checkpoint review opens again");
  TestAccess::FlushPendingFileReads(shell);
  Expect(ReviewTabIndexFor(shell, repo_path / "b.cpp", ReviewKind::Branch).has_value() &&
             !ReviewTabIndexFor(shell, repo_path / "a.cpp", ReviewKind::Branch).has_value() &&
             CountTabsOfKind(shell, TabEntry::Kind::Compare) == 2,
         "a tab with unsaved changes stays open; the clean one closes");
  Expect(TestAccess::CommandFeedbackText(shell).find("closed 1 from the last review; kept 1 with unsaved changes") !=
             std::string::npos,
         "and both are counted: " + TestAccess::CommandFeedbackText(shell));
}

struct TwoFileReview {
  TemporaryDirectory temp_dir;
  std::filesystem::path repo_path;
  WorkspaceShell shell;
};

void OpenTwoFileReview(TwoFileReview& review, const std::string& command) {
  review.repo_path = review.temp_dir.path() / "repo";
  WriteFile(review.repo_path / "a.cpp", "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n");
  WriteFile(review.repo_path / "b.cpp", "b1\n");
  InitializeGitRepo(review.repo_path);
  CommitAll(review.repo_path, "base", "base commit");
  RequireGitCommandSuccess(review.repo_path, {"checkout", "-b", "feature"}, "create feature branch");
  WriteFile(review.repo_path / "a.cpp", "one\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\ntwelve\n");
  WriteFile(review.repo_path / "b.cpp", "b2\n");
  CommitAll(review.repo_path, "feature edits", "feature commit");
  TestAccess::SetProjectRoot(review.shell, review.repo_path);
  Expect(TestAccess::ExecuteCommandLine(review.shell, command), command + " opens the review");
  TestAccess::FlushPendingFileReads(review.shell);
  TestAccess::SettleCompareLoads(review.shell);
}

std::string ActiveFileAndChange(WorkspaceShell& shell) {
  TestAccess::SettleCompareLoads(shell);
  const microide::workspace::CompareTabState* active = TestAccess::ActiveCompareOrNull(shell);
  if (active == nullptr) {
    return "no diff";
  }
  return active->path.filename().string() + " change " +
         std::to_string(microide::workspace::CompareTabSelectedHunkIndex(*active)) + " of " +
         std::to_string(active->model.hunks.size());
}

void TestChangeStepsCrossTheReviewsFiles() {
  TwoFileReview review;
  OpenTwoFileReview(review, "review-branch main");
  WorkspaceShell& shell = review.shell;
  Expect(ActiveFileAndChange(shell) == "a.cpp change 0 of 2", "the review opens on a.cpp's first change: " +
                                                                  ActiveFileAndChange(shell));
  const auto step = [&](const char* command, const std::string& expected, const std::string& what) {
    Expect(TestAccess::ExecuteCommandLine(shell, command), std::string(command) + " is accepted");
    Expect(ActiveFileAndChange(shell) == expected, what + ": " + ActiveFileAndChange(shell));
  };
  step("diff-next-change", "a.cpp change 1 of 2", "Next Change moves within the file");
  step("diff-next-change", "b.cpp change 0 of 1", "Next Change on a file's last change goes to the next file's first");
  step("diff-next-change", "b.cpp change 0 of 1", "Next Change on the review's last change stays");
  Expect(TestAccess::StatusMessageText(shell) == "Last change in this review",
         "and says so: " + TestAccess::StatusMessageText(shell));
  step("diff-previous-change", "a.cpp change 1 of 2", "Previous Change on a file's first change goes to the last of the file before");
  step("diff-previous-change", "a.cpp change 0 of 2", "Previous Change moves within the file");
  step("diff-previous-change", "a.cpp change 0 of 2", "Previous Change on the review's first change stays");
  Expect(TestAccess::StatusMessageText(shell) == "First change in this review",
         "and says so: " + TestAccess::StatusMessageText(shell));
}

void TestFileStepsWalkTheReviewAndSayWhereItEnds() {
  for (const char* command : {"review-branch main", "review-commit"}) {
    TwoFileReview review;
    OpenTwoFileReview(review, command);
    WorkspaceShell& shell = review.shell;
    const std::string kind = command;
    Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), kind + ": Next File is accepted");
    Expect(ActiveFileAndChange(shell) == "b.cpp change 0 of 1",
           kind + ": Next File shows the next file at its first change: " + ActiveFileAndChange(shell));
    Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), kind + ": Next File at the end is accepted");
    Expect(ActiveFileAndChange(shell) == "b.cpp change 0 of 1" &&
               TestAccess::StatusMessageText(shell) == "Last file in this review",
           kind + ": at the last file it stays and says so: " + TestAccess::StatusMessageText(shell));
    Expect(TestAccess::ExecuteCommandLine(shell, "diff-previous-file"), kind + ": Previous File is accepted");
    Expect(ActiveFileAndChange(shell) == "a.cpp change 1 of 2",
           kind + ": Previous File shows the file before at its last change: " + ActiveFileAndChange(shell));
    Expect(TestAccess::ExecuteCommandLine(shell, "diff-previous-file"), kind + ": Previous File at the start");
    Expect(TestAccess::StatusMessageText(shell) == "First file in this review",
           kind + ": at the first file it says so: " + TestAccess::StatusMessageText(shell));
  }
}

void TestTheFileStepsHaveChords() {
  EnsureDummySdlVideoInitialized();
  TwoFileReview review;
  OpenTwoFileReview(review, "review-branch main");
  WorkspaceShell& shell = review.shell;
  TestAccess::SetFocusEditor(shell);
  Expect(microide::tests::SendKeyDown(shell, SDLK_RIGHTBRACKET, static_cast<SDL_Keymod>(SDL_KMOD_ALT | SDL_KMOD_SHIFT)),
         "Shift+Alt+] runs");
  Expect(ActiveFileAndChange(shell) == "b.cpp change 0 of 1", "Shift+Alt+] is Next File in Review: " +
                                                                  ActiveFileAndChange(shell));
  Expect(microide::tests::SendKeyDown(shell, SDLK_LEFTBRACKET, static_cast<SDL_Keymod>(SDL_KMOD_ALT | SDL_KMOD_SHIFT)),
         "Shift+Alt+[ runs");
  Expect(ActiveFileAndChange(shell) == "a.cpp change 1 of 2", "Shift+Alt+[ is Previous File in Review: " +
                                                                  ActiveFileAndChange(shell));
}

std::string SelectedChangesRow(WorkspaceShell& shell) {
  const auto& git = TestAccess::CurrentProjectState(shell).sidebar.git;
  const std::size_t selected = TestAccess::GitSidebarSelectedIndex(shell);
  if (selected >= git.entries.size()) {
    return "nothing";
  }
  const auto& entry = git.entries[selected];
  return entry.relative_path +
         (entry.section == microide::workspace::GitSidebarEntry::Section::Outgoing ? " in Outgoing" : " elsewhere");
}

void TestAReviewTabSelectsItsRowInTheChangesView() {
  TwoFileReview review;
  OpenTwoFileReview(review, "review-branch main");
  WorkspaceShell& shell = review.shell;
  TestAccess::SettleGitSidebarRefresh(shell);
  TestAccess::OnFramePresented(shell);
  Expect(SelectedChangesRow(shell) == "a.cpp in Outgoing",
         "the review shows Changes with its first file's row selected: " + SelectedChangesRow(shell));

  Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), "Next File is accepted");
  TestAccess::OnFramePresented(shell);
  Expect(SelectedChangesRow(shell) == "b.cpp in Outgoing",
         "the row follows the review tab that becomes active: " + SelectedChangesRow(shell));

  Expect(TestAccess::ExecuteCommandLine(shell, "sidebar-show tree"), "Files is shown");
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-previous-file"), "Previous File is accepted");
  TestAccess::OnFramePresented(shell);
  Expect(TestAccess::ExecuteCommandLine(shell, "sidebar-show git"), "Changes is shown again");
  TestAccess::OnFramePresented(shell);
  Expect(SelectedChangesRow(shell) == "b.cpp in Outgoing",
         "a tab that became active while Changes was hidden leaves the row the view kept: " +
             SelectedChangesRow(shell));
}

std::string ReviewedFacts(WorkspaceShell& shell) {
  EnsureDummySdlVideoInitialized();
  TestAccess::SetWindowSize(shell, 1280, 800);
  SoftwareCanvas canvas(1280, 800);
  TestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
  const microide::workspace::CompareTabState* active = TestAccess::ActiveCompareOrNull(shell);
  std::array<char, microide::workspace::kComparePositionBytes> buffer{};
  std::string facts = active == nullptr ? std::string("no diff")
                                        : std::string(microide::workspace::CompareHeaderPosition(*active, buffer));
  for (const auto& tab : TestAccess::VisibleEditorTabs(shell)) {
    const auto& entry = TestAccess::OpenTabs(shell)[tab.index];
    if (entry.compare.has_value()) {
      facts += " | " + entry.compare->path.filename().string() +
               (tab.leading_glyph == microide::workspace::StripTabGlyph::Reviewed ? " checked" : " plain");
    }
  }
  const auto& project = TestAccess::CurrentProjectState(shell);
  const auto& presentation =
      microide::workspace::CachedGitSidebarPresentation(project.sidebar.git, project.root);
  for (const auto& line : presentation.lines) {
    if (line.kind == microide::workspace::GitSidebarLine::Kind::Entry) {
      const bool reviewed = microide::workspace::GitSidebarEntryReviewed(
          project.sidebar.git, project.branch_review,
          project.sidebar.git.entries[static_cast<std::size_t>(line.entry_index)]);
      facts += " | row " + line.label + (reviewed ? " checked" : " plain");
    }
  }
  return facts;
}

void TestAReviewedFileIsCheckedInItsTabItsRowAndTheHeader() {
  TwoFileReview review;
  OpenTwoFileReview(review, "review-branch main");
  WorkspaceShell& shell = review.shell;
  TestAccess::SettleGitSidebarRefresh(shell);
  Expect(ReviewedFacts(shell) == "Change 1 of 2 · 0 of 2 files reviewed | a.cpp plain | b.cpp plain | row a.cpp plain | "
                                 "row b.cpp plain",
         "nothing is reviewed yet: " + ReviewedFacts(shell));
  Expect(TestAccess::ExecuteCommandLine(shell, "mark-branch-file-reviewed"), "a.cpp is marked reviewed");
  Expect(ReviewedFacts(shell) == "Change 1 of 2 · 1 of 2 files reviewed | a.cpp checked | b.cpp plain | "
                                 "row a.cpp checked | row b.cpp plain",
         "a.cpp's tab and row carry the check and the header counts files: " + ReviewedFacts(shell));
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), "Next File is accepted");
  TestAccess::FlushPendingFileReads(shell);
  TestAccess::SettleCompareLoads(shell);
  Expect(ReviewedFacts(shell) == "Change 1 of 1 · 1 of 2 files reviewed | a.cpp checked | b.cpp plain | "
                                 "row a.cpp checked | row b.cpp plain",
         "b.cpp's header counts the review's files too: " + ReviewedFacts(shell));
}

std::string NumberedLines(std::string_view prefix, int count) {
  std::string text;
  for (int line = 1; line <= count; ++line) {
    text += std::string(prefix) + std::to_string(line) + "\n";
  }
  return text;
}

std::string WithLine(std::string text, std::string_view line, std::string_view replacement) {
  const std::string from = std::string(line) + "\n";
  text.replace(text.find(from), from.size(), std::string(replacement) + "\n");
  return text;
}

std::string ChangeMarks(WorkspaceShell& shell) {
  const microide::workspace::CompareTabState* active = TestAccess::ActiveCompareOrNull(shell);
  if (active == nullptr) {
    return "no diff";
  }
  std::string marks = active->path.filename().string() + " ";
  for (std::size_t hunk = 0; hunk < active->model.hunks.size(); ++hunk) {
    const auto status = microide::workspace::CompareHunkReviewStatus(*active, static_cast<int>(hunk));
    marks += status == microide::compare::BranchReviewMarkerStatus::Reviewed ? 'R' : '-';
    marks += microide::workspace::CompareHunkToggleLabel(status) == "Unmark" ? 'u' : 'm';
  }
  marks += microide::workspace::CompareFileFullyReviewed(*active) ? " toggle on" : " toggle off";
  return marks;
}

struct LongAndExtraReview {
  TemporaryDirectory temp_dir;
  std::filesystem::path repo_path;
  WorkspaceShell shell;
};

enum class ProjectWatch { Off, On };

void OpenLongAndExtraReview(LongAndExtraReview& review, ProjectWatch watch = ProjectWatch::Off,
                            const platform::ProcessLauncher* launcher = nullptr) {
  review.repo_path = review.temp_dir.path() / "repo";
  WriteFile(review.repo_path / "extra.cpp", NumberedLines("e", 12));
  WriteFile(review.repo_path / "long.cpp", NumberedLines("l", 20));
  InitializeGitRepo(review.repo_path);
  CommitAll(review.repo_path, "base", "base commit");
  RequireGitCommandSuccess(review.repo_path, {"checkout", "-b", "feature"}, "create feature branch");
  WriteFile(review.repo_path / "extra.cpp", WithLine(NumberedLines("e", 12), "e2", "E2"));
  WriteFile(review.repo_path / "long.cpp",
            WithLine(WithLine(WithLine(NumberedLines("l", 20), "l3", "L3"), "l9", "L9"), "l15", "L15"));
  CommitAll(review.repo_path, "feature edits", "feature commit");
  if (launcher != nullptr) {
    Expect(TestAccess::OpenProjectTabWithLocality(
               review.shell, review.repo_path, project::ProjectLocality{.launcher = project::BorrowLauncher(*launcher)}),
           "the project opens on the given launcher");
  } else if (watch == ProjectWatch::On) {
    TestAccess::RegisterLifecycleWakeEvents(review.shell);
    Expect(TestAccess::OpenProjectTab(review.shell, review.repo_path, false, false), "the project opens");
  } else {
    TestAccess::SetProjectRoot(review.shell, review.repo_path);
  }
  Expect(TestAccess::ExecuteCommandLine(review.shell, "review-branch main"), "the branch review opens");
  TestAccess::FlushPendingFileReads(review.shell);
  TestAccess::SettleCompareLoads(review.shell);
  TestAccess::SettleGitSidebarRefresh(review.shell);
}

void MarkExtraWholeAndLongChangeByChange(WorkspaceShell& shell) {
  Expect(ChangeMarks(shell).starts_with("extra.cpp"), "the review opens on extra.cpp: " + ChangeMarks(shell));
  Expect(TestAccess::ExecuteCommandLine(shell, "mark-branch-file-reviewed"), "extra.cpp is marked with the toggle");
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), "on to long.cpp");
  TestAccess::SettleCompareLoads(shell);
  for (int change = 0; change < 3; ++change) {
    if (change > 0) {
      Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-change"), "on to the next change");
    }
    Expect(TestAccess::ExecuteCommandLine(shell, "mark-branch-hunk-reviewed"), "a change of long.cpp is marked");
  }
}

void TestAMarkFollowsItsChangesTextOnEverySurface() {
  LongAndExtraReview review;
  OpenLongAndExtraReview(review);
  WorkspaceShell& shell = review.shell;
  MarkExtraWholeAndLongChangeByChange(shell);
  Expect(ReviewedFacts(shell) == "Change 3 of 3 · 2 of 2 files reviewed | extra.cpp checked | long.cpp checked | "
                                 "row extra.cpp checked | row long.cpp checked",
         "both files read reviewed: " + ReviewedFacts(shell));
  Expect(ChangeMarks(shell) == "long.cpp RuRuRu toggle on", "every change of long.cpp is marked: " + ChangeMarks(shell));

  WriteFile(review.repo_path / "extra.cpp", WithLine(WithLine(NumberedLines("e", 12), "e2", "E2"), "e11", "E11"));
  WriteFile(review.repo_path / "long.cpp",
            "header 1\nheader 2\nheader 3\n" +
                WithLine(WithLine(WithLine(WithLine(NumberedLines("l", 20), "l3", "L3"), "l9", "L9"), "l15", "L15"),
                         "l20", "L20"));
  CommitAll(review.repo_path, "later edits", "later commit");
  Expect(TestAccess::ExecuteCommandLine(shell, "review-branch main"), "the review runs again");
  TestAccess::FlushPendingFileReads(shell);
  TestAccess::SettleCompareLoads(shell);
  TestAccess::SettleGitSidebarRefresh(shell);
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), "on to long.cpp");
  TestAccess::SettleCompareLoads(shell);

  Expect(ChangeMarks(shell) == "long.cpp -mRuRuRu-m toggle off",
         "the three changes whose text is the same keep their marks where they moved, the header and the new "
         "change are unmarked, and the file is not reviewed: " +
             ChangeMarks(shell));
  Expect(ReviewedFacts(shell) == "Change 1 of 5 · 0 of 2 files reviewed | extra.cpp plain | long.cpp plain | "
                                 "row extra.cpp plain | row long.cpp plain",
         "the header count, the tabs and the rows agree that neither file is reviewed: " + ReviewedFacts(shell));
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-previous-file"), "back to extra.cpp");
  TestAccess::SettleCompareLoads(shell);
  Expect(ChangeMarks(shell) == "extra.cpp Ru-m toggle off",
         "extra.cpp keeps its old change's mark and its new change is unmarked: " + ChangeMarks(shell));
}

std::string RightLineOf(WorkspaceShell& shell, std::string_view name, std::size_t line) {
  for (const auto& tab : TestAccess::OpenTabs(shell)) {
    if (tab.compare.has_value() && tab.compare->path.filename() == name) {
      const auto& lines = tab.compare->right_viewport.lines();
      return line < lines.size() ? std::string(lines[line]) : std::string("<short>");
    }
  }
  return "<no tab>";
}

void TestAnOutsideEditUnmarksAReviewedFileOnEverySurfaceAtOnce() {
  LongAndExtraReview review;
  WorkspaceShell& shell = review.shell;
  OpenLongAndExtraReview(review, ProjectWatch::On);
  MarkExtraWholeAndLongChangeByChange(shell);
  Expect(ReviewedFacts(shell) == "Change 3 of 3 · 2 of 2 files reviewed | extra.cpp checked | long.cpp checked | "
                                 "row extra.cpp checked | row long.cpp checked",
         "both files read reviewed: " + ReviewedFacts(shell));
  for (int attempt = 0; attempt < 20 && TestAccess::ReloadProjectIfFilesChanged(shell); ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  WriteFile(review.repo_path / "extra.cpp", WithLine(NumberedLines("e", 12), "e2", "E2 edited"));
  CommitAll(review.repo_path, "agent edit", "the agent's commit while the review is open");
  (void)WaitUntil([&]() { return RightLineOf(shell, "extra.cpp", 1) == "E2 edited"; }, std::chrono::seconds(10),
                  std::chrono::milliseconds(10), [&]() {
                    (void)TestAccess::ReloadProjectIfFilesChanged(shell);
                    TestAccess::FlushPendingFileReads(shell);
                    TestAccess::SettleCompareLoads(shell);
                  });
  Expect(RightLineOf(shell, "extra.cpp", 1) == "E2 edited",
         "extra.cpp's diff, behind long.cpp's, shows the edit: " + RightLineOf(shell, "extra.cpp", 1));
  TestAccess::SettleGitSidebarRefresh(shell);
  Expect(ReviewedFacts(shell) == "Change 3 of 3 · 1 of 2 files reviewed | extra.cpp plain | long.cpp checked | "
                                 "row extra.cpp plain | row long.cpp checked",
         "before extra.cpp is shown, its tab, its row and long.cpp's count agree it is no longer reviewed: " +
             ReviewedFacts(shell));
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-previous-file"), "back to extra.cpp");
  TestAccess::SettleCompareLoads(shell);
  Expect(ChangeMarks(shell) == "extra.cpp -m toggle off", "its edited change is unmarked: " + ChangeMarks(shell));
  Expect(ReviewedFacts(shell) == "Change 1 of 1 · 1 of 2 files reviewed | extra.cpp plain | long.cpp checked | "
                                 "row extra.cpp plain | row long.cpp checked",
         "and with it in front every surface still agrees: " + ReviewedFacts(shell));
}

void PutReviewCaretOnRightLine(microide::workspace::CompareTabState& tab, int line) {
  tab.right_viewport.MoveCursorTo(static_cast<std::size_t>(line - 1), 0, false);
  for (std::size_t row = 0; row < tab.model.rows.size(); ++row) {
    if (tab.model.rows[row].right_line == line) {
      tab.selected_row = microide::compare::ComparePresentationRowForModelRow(tab.presentation, row);
    }
  }
}

void CommentOnRightLine(WorkspaceShell& shell, int line, std::string_view text) {
  microide::workspace::CompareTabState* tab = TestAccess::ActiveCompareOrNull(shell);
  Expect(tab != nullptr, "a diff is in front to comment on");
  PutReviewCaretOnRightLine(*tab, line);
  Expect(TestAccess::ExecuteCommandLine(shell, "add-review-comment") && TestAccess::PromptSurfaceVisible(shell),
         "the comment prompt opens on line " + std::to_string(line));
  TestAccess::CurrentPromptSurface(shell).input.SetText(std::string(text));
  TestAccess::ConfirmPromptSurface(shell);
}

std::string WhereTheCommentIsDrawn(WorkspaceShell& shell, std::string_view text) {
  const microide::workspace::CompareTabState* tab = TestAccess::ActiveCompareOrNull(shell);
  if (tab == nullptr) {
    return "no diff";
  }
  for (std::size_t row = 0; row < tab->presentation.rows.size(); ++row) {
    const microide::compare::ComparePresentationRow& shown = tab->presentation.rows[row];
    if (shown.kind != microide::compare::ComparePresentationRowKind::ReviewNote || shown.summary_text.find(text) ==
                                                                                       std::string::npos) {
      continue;
    }
    int line = 0;
    for (std::size_t above = row; above-- > 0 && line == 0;) {
      const microide::compare::ComparePresentationRow& candidate = tab->presentation.rows[above];
      if (candidate.kind == microide::compare::ComparePresentationRowKind::Model) {
        line = tab->model.rows[candidate.model_row_index].right_line;
      }
    }
    return "under line " + std::to_string(line) + ", " +
           std::string(microide::workspace::CompareNoteCaption(*tab, shown.hunk_index));
  }
  return "not drawn";
}

std::string CopiedReviewComments(WorkspaceShell& shell) {
  std::string copied = "nothing copied";
  TestAccess::SetClipboardTextWriter(shell, [&](std::string_view text) {
    copied = std::string(text);
    return true;
  });
  (void)TestAccess::ExecuteCommandLine(shell, "copy-review-comments");
  return copied;
}

void RerunTheReviewOnLong(LongAndExtraReview& review, const std::string& long_text) {
  WriteFile(review.repo_path / "long.cpp", long_text);
  CommitAll(review.repo_path, "agent edit", "the agent's commit after the comment");
  Expect(TestAccess::ExecuteCommandLine(review.shell, "review-branch main"), "the review runs again");
  TestAccess::FlushPendingFileReads(review.shell);
  TestAccess::SettleCompareLoads(review.shell);
  Expect(TestAccess::ExecuteCommandLine(review.shell, "diff-next-file"), "on to long.cpp");
  TestAccess::SettleCompareLoads(review.shell);
}

void TestACommentWhoseCodeChangedStaysWhereItIsSent() {
  struct Case {
    const char* what;
    std::string long_text;
    std::string drawn;
    std::string sent;
    int edit_on_line = 0;
    std::string commented_text = {};
    int commented_line = 9;
  };
  const std::string reviewed = WithLine(WithLine(WithLine(NumberedLines("l", 20), "l3", "L3"), "l9", "L9"), "l15", "L15");
  const std::string with_an_addition = WithLine(reviewed, "l12", "l12\nadded");
  const std::string three_lines_above = "header 1\nheader 2\nheader 3\n";
  const std::vector<Case> cases = {
      {"its line edited", WithLine(reviewed, "L9", "L9 edited"), "under line 9, Comment \u00b7 code changed: ",
       "long.cpp:9: Why L9?", 9},
      {"its line deleted", std::string(reviewed).erase(reviewed.find("L9\n"), 3),
       "under line 8, Comment \u00b7 code changed: ", "long.cpp (removed line 9): Why L9?"},
      {"its line edited and moved down three", three_lines_above + WithLine(reviewed, "L9", "L9 edited"),
       "under line 12, Comment \u00b7 code changed: ", "long.cpp:12: Why L9?", 12},
      {"its addition deleted and three lines added above", three_lines_above + reviewed,
       "under line 15, Comment (change gone), ", "long.cpp:15: Why L9?", 0, with_an_addition, 13},
      {"its change undone and three lines added above", three_lines_above + WithLine(reviewed, "L9", "l9"),
       "under line 12, Comment (change gone), ", "long.cpp:12: Why L9?"},
  };
  for (const Case& c : cases) {
    LongAndExtraReview review;
    OpenLongAndExtraReview(review);
    WorkspaceShell& shell = review.shell;
    Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), "on to long.cpp");
    TestAccess::SettleCompareLoads(shell);
    if (!c.commented_text.empty()) {
      RerunTheReviewOnLong(review, c.commented_text);
    }
    CommentOnRightLine(shell, c.commented_line, "Why L9?");
    Expect(WhereTheCommentIsDrawn(shell, "Why L9?") ==
               "under line " + std::to_string(c.commented_line) + ", Comment: ",
           std::string("the comment is drawn under its line: ") + WhereTheCommentIsDrawn(shell, "Why L9?"));

    RerunTheReviewOnLong(review, c.long_text);
    Expect(WhereTheCommentIsDrawn(shell, "Why L9?") == c.drawn,
           std::string("with ") + c.what + ", the comment is drawn " + c.drawn + ": " +
               WhereTheCommentIsDrawn(shell, "Why L9?"));
    if (c.edit_on_line != 0) {
      microide::workspace::CompareTabState* tab = TestAccess::ActiveCompareOrNull(shell);
      Expect(tab != nullptr, "long.cpp is in front");
      PutReviewCaretOnRightLine(*tab, c.edit_on_line);
      Expect(TestAccess::ExecuteCommandLine(shell, "add-review-comment") && TestAccess::PromptSurfaceVisible(shell) &&
                 TestAccess::CurrentPromptSurface(shell).input.text() == "Why L9?",
             std::string("commenting on the line it is drawn at edits it: ") +
                 std::string(TestAccess::CurrentPromptSurface(shell).input.text()));
      (void)DispatchEvents(shell, {KeyDownEvent(SDLK_ESCAPE)});
      Expect(!TestAccess::PromptSurfaceVisible(shell), "Escape closes the prompt unchanged");
    }
    const std::string sent = CopiedReviewComments(shell);
    Expect(sent == c.sent, std::string("and it is sent with the line it is drawn at: ") + sent);
  }
}

void CloseEveryDiffTab(WorkspaceShell& shell) {
  for (std::size_t tab = TestAccess::OpenTabs(shell).size(); tab-- > 0;) {
    if (TestAccess::OpenTabs(shell)[tab].kind == TabEntry::Kind::Compare) {
      TestAccess::CloseTab(shell, tab);
    }
  }
}

void TestACommentOnAFileWithNoDiffOpenIsSentWithItsLineNow() {
  LongAndExtraReview review;
  OpenLongAndExtraReview(review);
  WorkspaceShell& shell = review.shell;
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), "on to long.cpp");
  TestAccess::SettleCompareLoads(shell);
  CommentOnRightLine(shell, 9, "Why L9?");
  const std::size_t long_tab = TestAccess::ActiveTabIndex(shell);
  TestAccess::CloseTab(shell, long_tab);
  const std::string reviewed = WithLine(WithLine(WithLine(NumberedLines("l", 20), "l3", "L3"), "l9", "L9"), "l15", "L15");
  WriteFile(review.repo_path / "long.cpp", "header 1\nheader 2\nheader 3\n" + reviewed);

  std::string copied = "nothing copied";
  TestAccess::SetClipboardTextWriter(shell, [&](std::string_view text) {
    copied = std::string(text);
    return true;
  });
  Expect(TestAccess::ExecuteCommandLine(shell, "copy-review-comments"), "the command is taken at once");
  Expect(!TestAccess::ExecuteCommandLine(shell, "copy-review-comments"),
         "a second one while the first is placing its comments is refused");
  TestAccess::FlushPendingFileReads(shell);
  Expect(copied == "long.cpp:12: Why L9?",
         "the comment is sent with the line its code is on now, its diff never opened again: " + copied);
  Expect(!TestAccess::ExecuteCommandLine(shell, "copy-review-comments"), "and it is sent: nothing is left to copy");
}

void TestAChangeCommentThatMovedIsSentWhereItIsAndStaysThere() {
  LongAndExtraReview review;
  OpenLongAndExtraReview(review);
  WorkspaceShell& shell = review.shell;
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), "on to long.cpp");
  TestAccess::SettleCompareLoads(shell);
  microide::workspace::CompareTabState* tab = TestAccess::ActiveCompareOrNull(shell);
  Expect(tab != nullptr, "long.cpp is in front");
  PutReviewCaretOnRightLine(*tab, 9);
  Expect(TestAccess::ExecuteCommandLine(shell, "branch-review-comment Why this change?"),
         "a comment is taken on the change of line 9");
  Expect(WhereTheCommentIsDrawn(shell, "Why this change?") == "under line 9, Comment: ",
         "it is drawn under its change: " + WhereTheCommentIsDrawn(shell, "Why this change?"));

  const std::string reviewed = WithLine(WithLine(WithLine(NumberedLines("l", 20), "l3", "L3"), "l9", "L9"), "l15", "L15");
  const std::string moved = "header 1\nheader 2\nheader 3\n" + reviewed;
  RerunTheReviewOnLong(review, moved);
  Expect(WhereTheCommentIsDrawn(shell, "Why this change?") == "under line 12, Comment: ",
         "three lines added above: it is drawn under its change, three lines down: " +
             WhereTheCommentIsDrawn(shell, "Why this change?"));
  RerunTheReviewOnLong(review, moved + "tail\n");
  Expect(WhereTheCommentIsDrawn(shell, "Why this change?") == "under line 12, Comment: ",
         "and it is still there after the diff is loaded again: " +
             WhereTheCommentIsDrawn(shell, "Why this change?"));
  const std::string sent = CopiedReviewComments(shell);
  Expect(sent == "long.cpp:12: Why this change?", "it is sent with the line its change is on now: " + sent);
}

void TestClosingTheProjectWhileCommentsArePlacedSendsNothing() {
  const auto runs = std::make_shared<std::atomic<int>>(0);
  const GatedGitLauncher gate("cat-file", runs);
  gate.HoldFromNowOn(false);
  LongAndExtraReview review;
  OpenLongAndExtraReview(review, ProjectWatch::Off, &gate);
  WorkspaceShell& shell = review.shell;
  CommentOnRightLine(shell, 2, "Why E2?");
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-file"), "on to long.cpp");
  TestAccess::SettleCompareLoads(shell);
  CommentOnRightLine(shell, 9, "Why L9?");
  CloseEveryDiffTab(shell);
  TestAccess::FlushPendingFileReads(shell);

  std::string copied = "nothing copied";
  TestAccess::SetClipboardTextWriter(shell, [&](std::string_view text) {
    copied = std::string(text);
    return true;
  });
  gate.HoldFromNowOn(true);
  Expect(TestAccess::ExecuteCommandLine(shell, "copy-review-comments"), "the command is taken");
  Expect(gate.WaitUntilHeld(), "the first file's diff is being read from git");
  const int runs_when_closed = runs->load();
  TestAccess::CloseProject(shell, 0);
  Expect(!gate.GaveUp(), "closing the project did not wait for the git call in flight");
  gate.Release();
  TestAccess::FlushPendingFileReads(shell);
  Expect(runs->load() == runs_when_closed,
         "the second file's diff was never read: " + std::to_string(runs->load() - runs_when_closed));
  Expect(copied == "nothing copied", "and nothing was copied: " + copied);
}

void TestARestoredReviewTabCarriesItsMarkUnopened() {
  TemporaryDirectory homes;
  const std::filesystem::path home = homes.path() / "home";
  const std::filesystem::path xdg_state_home = homes.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = homes.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  LongAndExtraReview review;
  OpenLongAndExtraReview(review);
  MarkExtraWholeAndLongChangeByChange(review.shell);
  TestAccess::SaveConfigState(review.shell);
  TestAccess::SaveSessionState(review.shell);

  WorkspaceShell restored;
  TestAccess::SetProjectRoot(restored, review.repo_path);
  Expect(TestAccess::RestoreConfigState(restored), "the marks restore");
  Expect(TestAccess::RestoreSessionState(restored), "the session restores");
  const auto& tabs = TestAccess::OpenTabs(restored);
  const auto extra = std::ranges::find_if(tabs, [](const auto& tab) {
    return tab.compare.has_value() && tab.compare->path.filename() == "extra.cpp";
  });
  Expect(extra != tabs.end() && extra->compare->load_pending, "extra.cpp's tab is back and has not been opened");
  Expect(ReviewedFacts(restored).find("extra.cpp checked | long.cpp checked") != std::string::npos,
         "both review tabs carry their check without being opened: " + ReviewedFacts(restored));
}

std::string DiffTabsOf(WorkspaceShell& shell, std::string_view name) {
  std::string tabs;
  const auto& open = TestAccess::OpenTabs(shell);
  for (std::size_t index = 0; index < open.size(); ++index) {
    const auto& tab = open[index];
    if (!tab.compare.has_value() || tab.compare->path.filename() != name) {
      continue;
    }
    tabs += std::string(tabs.empty() ? "" : " + ") + tab.compare->commit_hash + "→" + tab.compare->right_ref +
            (tab.compare->review_kind == microide::compare::ReviewKind::Branch ? " of the review" : " alone") +
            (index == TestAccess::ActiveTabIndex(shell) ? " active" : "");
  }
  return tabs.empty() ? "none" : tabs;
}

std::size_t OutgoingEntryIndex(WorkspaceShell& shell, std::string_view name) {
  const auto& entries = TestAccess::CurrentProjectState(shell).sidebar.git.entries;
  for (std::size_t index = 0; index < entries.size(); ++index) {
    if (entries[index].section == microide::workspace::GitSidebarEntry::Section::Outgoing &&
        std::filesystem::path(entries[index].relative_path).filename() == name) {
      return index;
    }
  }
  return entries.size();
}

void TestAChangesRowOfAReviewFileShowsTheReviewsTab() {
  TwoFileReview review;
  OpenTwoFileReview(review, "review-branch main");
  WorkspaceShell& shell = review.shell;
  TestAccess::SettleGitSidebarRefresh(shell);
  const std::size_t b_row = OutgoingEntryIndex(shell, "b.cpp");
  Expect(b_row < TestAccess::CurrentProjectState(shell).sidebar.git.entries.size(), "b.cpp has an Outgoing row");
  Expect(TestAccess::OpenGitSidebarEntry(shell, b_row), "clicking b.cpp's row opens something");
  TestAccess::SettleCompareLoads(shell);
  Expect(DiffTabsOf(shell, "b.cpp") == "main→WORKTREE of the review active",
         "the row activates the review's tab for b.cpp, and opens no second one: " + DiffTabsOf(shell, "b.cpp"));

  TestAccess::CloseTab(shell, TestAccess::ActiveTabIndex(shell));
  Expect(DiffTabsOf(shell, "b.cpp") == "none", "b.cpp's review tab is closed");
  Expect(TestAccess::OpenGitSidebarEntry(shell, OutgoingEntryIndex(shell, "b.cpp")), "clicking the row again opens it");
  TestAccess::SettleCompareLoads(shell);
  Expect(DiffTabsOf(shell, "b.cpp") == "main→WORKTREE of the review active",
         "the row opens the review's diff for b.cpp: " + DiffTabsOf(shell, "b.cpp"));
  Expect(ReviewedFacts(shell).starts_with("Change 1 of 1 · 0 of 2 files reviewed"),
         "and it is part of the review: its header counts the review's files: " + ReviewedFacts(shell));
}

void TestAChangeStepOutsideAReviewStopsAtTheFile() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / "a.cpp", "a1\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  WriteFile(repo_path / "a.cpp", "a2\n");
  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, repo_path);
  Expect(TestAccess::OpenWorkingTreeComparison(shell, repo_path / "a.cpp", "HEAD", "HEAD"), "a diff opens");
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-next-change"), "Next Change is accepted");
  Expect(TestAccess::StatusMessageText(shell) == "Last change in this file",
         "a diff no review opened ends at its own last change: " + TestAccess::StatusMessageText(shell));
}

void TestALoadingDiffClaimsNoChangeCount() {
  TwoFileReview review;
  review.repo_path = review.temp_dir.path() / "repo";
  WriteFile(review.repo_path / "a.cpp", "a1\n");
  WriteFile(review.repo_path / "b.cpp", "b1\n");
  InitializeGitRepo(review.repo_path);
  CommitAll(review.repo_path, "base", "base commit");
  RequireGitCommandSuccess(review.repo_path, {"checkout", "-b", "feature"}, "create feature branch");
  WriteFile(review.repo_path / "a.cpp", "a2\n");
  WriteFile(review.repo_path / "b.cpp", "b2\n");
  CommitAll(review.repo_path, "feature edits", "feature commit");
  TestAccess::SetProjectRoot(review.shell, review.repo_path);
  Expect(TestAccess::ExecuteCommandLine(review.shell, "review-branch main"), "the review opens");
  TestAccess::FlushPendingFileReads(review.shell);
  bool saw_loading = false;
  for (const TabEntry& tab : TestAccess::OpenTabs(review.shell)) {
    if (!tab.compare.has_value() || !tab.compare->load_pending) {
      continue;
    }
    saw_loading = true;
    std::array<char, microide::workspace::kCompareHeaderFactsBytes> buffer{};
    const std::string facts(microide::workspace::CompareHeaderFacts(*tab.compare, buffer).facts);
    Expect(facts.find("No changes") == std::string::npos && facts.find("Change") == std::string::npos,
           "a diff still loading shows no change fact: " + facts);
  }
  Expect(saw_loading, "the review's other tab waits to load until it is shown");
}

void TestTheGitMenuGroupsTheReviewCommands() {
  WorkspaceShell shell;
  const std::vector<std::string> git_menu = TestAccess::MenuItemLabels(shell, WorkspaceShell::MenuId::Git);
  const std::vector<std::string> group = {"Review Branch", "Review Commit…", "Review Changes Since Checkpoint",
                                          "Mark Review Checkpoint"};
  const auto first = std::find(git_menu.begin(), git_menu.end(), group.front());
  Expect(first != git_menu.end() && static_cast<std::size_t>(git_menu.end() - first) >= group.size() &&
             std::equal(group.begin(), group.end(), first),
         "the Git menu starts every review from one group: " + Joined(git_menu));
}

void TestACheckpointHoldsAFileTrackedDespiteTheIgnoreRules() {
  TemporaryDirectory temp_dir;
  const auto repo_path = temp_dir.path() / "repo";
  WriteFile(repo_path / ".gitignore", "*.log\n");
  InitializeGitRepo(repo_path);
  CommitAll(repo_path, "base", "base commit");
  const auto& launcher = microide::platform::LocalProcessLauncher();
  Expect(microide::project::MarkGitReviewCheckpoint(repo_path, launcher).ok(), "a first checkpoint");
  WriteFile(repo_path / "kept.log", "one\n");
  RequireGitCommandSuccess(repo_path, {"add", "--force", "kept.log"}, "track the ignored file");
  WriteFile(repo_path / "kept.log", "two\n");
  const auto marked = microide::project::MarkGitReviewCheckpoint(repo_path, launcher);
  Expect(marked.ok(), "the next checkpoint is marked: " + marked.error);
  const std::string held = microide::project::GitRepository(repo_path, launcher)
                               .Execute({"show", marked.commit + ":kept.log"})
                               .output;
  Expect(held == "two\n", "it holds the tracked file as it is on disk: " + held);
}

void RegisterReviewSessionTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ReviewSession/EveryReviewNamesItselfAndListsItsFilesInTreeOrder",
          TestEveryReviewNamesItselfAndListsItsFilesInTreeOrder);
  AddTest(tests, "ReviewSession/AReviewTabKeepsItsReviewAcrossARestart", TestAReviewTabKeepsItsReviewAcrossARestart);
  AddTest(tests, "ReviewSession/AMarkMadeBeforeTheFirstGitRefreshSurvivesIt",
          TestAMarkMadeBeforeTheFirstGitRefreshSurvivesIt);
  AddTest(tests, "ReviewSession/StartingAReviewClosesTheLastReviewsCleanTabs",
          TestStartingAReviewClosesTheLastReviewsCleanTabs);
  AddTest(tests, "ReviewSession/ChangeStepsCrossTheReviewsFiles", TestChangeStepsCrossTheReviewsFiles);
  AddTest(tests, "ReviewSession/FileStepsWalkTheReviewAndSayWhereItEnds", TestFileStepsWalkTheReviewAndSayWhereItEnds);
  AddTest(tests, "ReviewSession/TheFileStepsHaveChords", TestTheFileStepsHaveChords);
  AddTest(tests, "ReviewSession/AReviewTabSelectsItsRowInTheChangesView", TestAReviewTabSelectsItsRowInTheChangesView);
  AddTest(tests, "ReviewSession/AReviewedFileIsCheckedInItsTabItsRowAndTheHeader",
          TestAReviewedFileIsCheckedInItsTabItsRowAndTheHeader);
  AddTest(tests, "ReviewSession/AMarkFollowsItsChangesTextOnEverySurface", TestAMarkFollowsItsChangesTextOnEverySurface);
  AddTest(tests, "ReviewSession/ARestoredReviewTabCarriesItsMarkUnopened", TestARestoredReviewTabCarriesItsMarkUnopened);
  AddTest(tests, "ReviewSession/ACommentWhoseCodeChangedStaysWhereItIsSent",
          TestACommentWhoseCodeChangedStaysWhereItIsSent);
  AddTest(tests, "ReviewSession/ACommentOnAFileWithNoDiffOpenIsSentWithItsLineNow",
          TestACommentOnAFileWithNoDiffOpenIsSentWithItsLineNow);
  AddTest(tests, "ReviewSession/AChangeCommentThatMovedIsSentWhereItIsAndStaysThere",
          TestAChangeCommentThatMovedIsSentWhereItIsAndStaysThere);
  AddTest(tests, "ReviewSession/ClosingTheProjectWhileCommentsArePlacedSendsNothing",
          TestClosingTheProjectWhileCommentsArePlacedSendsNothing);
  AddTest(tests, "ReviewSession/AnOutsideEditUnmarksAReviewedFileOnEverySurfaceAtOnce",
          TestAnOutsideEditUnmarksAReviewedFileOnEverySurfaceAtOnce);
  AddTest(tests, "ReviewSession/AChangesRowOfAReviewFileShowsTheReviewsTab",
          TestAChangesRowOfAReviewFileShowsTheReviewsTab);
  AddTest(tests, "ReviewSession/AChangeStepOutsideAReviewStopsAtTheFile", TestAChangeStepOutsideAReviewStopsAtTheFile);
  AddTest(tests, "ReviewSession/ALoadingDiffClaimsNoChangeCount", TestALoadingDiffClaimsNoChangeCount);
  AddTest(tests, "ReviewSession/TheGitMenuGroupsTheReviewCommands", TestTheGitMenuGroupsTheReviewCommands);
  AddTest(tests, "ReviewSession/CommitPickListsRecentCommitsAndReviewsTheChosenOne",
          TestCommitPickListsRecentCommitsAndReviewsTheChosenOne);
  AddTest(tests, "ReviewSession/NotesAreHandedOverAsReferences", TestReviewNotesAreHandedOverAsReferences);
  AddTest(tests, "ReviewSession/CheckpointShowsWhatChangedSinceItWasMarked",
          TestReviewCheckpointShowsWhatChangedSinceItWasMarked);
  AddTest(tests, "ReviewSession/CheckpointLeavesSaveTemporariesOut", TestReviewCheckpointLeavesSaveTemporariesOut);
  AddTest(tests, "ReviewSession/WorktreePickListsTheTreesAndOpensTheChosenOne",
          TestWorktreePickListsTheTreesAndOpensTheChosenOne);
  AddTest(tests, "ReviewSession/AGatherHeldOnItsWorkerDoesNotHoldUpProjectClose",
          TestAGatherHeldOnItsWorkerDoesNotHoldUpProjectClose);
  AddTest(tests, "ReviewSession/AReadHeldOnItsWorkerDoesNotHoldUpProjectClose",
          TestAReadHeldOnItsWorkerDoesNotHoldUpProjectClose);
  AddTest(tests, "ReviewSession/AReadHeldOnItsWorkerDoesNotHoldUpAQuitRequest",
          TestAReadHeldOnItsWorkerDoesNotHoldUpAQuitRequest);
  AddTest(tests, "ReviewSession/AFileReadIsServedWhileAGatherIsHeld", TestAFileReadIsServedWhileAGatherIsHeld);
  AddTest(tests, "ReviewSession/AGatherCancelledByLeavingItsProjectRunsNoFurtherGitCall",
          TestAGatherCancelledByLeavingItsProjectRunsNoFurtherGitCall);
  AddTest(tests, "ReviewSession/ClosingAnotherProjectLeavesTheOpenProjectsGatherRunning",
          TestClosingAnotherProjectLeavesTheOpenProjectsGatherRunning);
  AddTest(tests, "ReviewSession/AClosedProjectsLauncherLivesOnlyAsLongAsTheGitCallInFlight",
          TestAClosedProjectsLauncherLivesOnlyAsLongAsTheGitCallInFlight);
  AddTest(tests, "ReviewSession/ReviewRunsItsGitOffTheShellThread",
          TestReviewRunsItsGitOffTheShellThread);
  AddTest(tests, "ReviewSession/ConflictMergeOpensOffTheShellThread",
          TestConflictMergeOpensOffTheShellThread);
  AddTest(tests, "ReviewSession/CommitOpensOnItsFirstFile", TestReviewCommitOpensOnItsFirstFile);
  AddTest(tests, "ReviewSession/CommitCapsOpenedTabs",
          TestReviewCommitCapsOpenedTabs);
  AddTest(tests, "ReviewSession/AReviewOfManyFilesActivatesOnlyItsFirstTab",
          TestAReviewOfManyFilesActivatesOnlyItsFirstTab);
  AddTest(tests, "ReviewSession/CommitTabsShareOneReviewFileList", TestReviewCommitTabsShareOneReviewFileList);
  AddTest(tests, "ReviewSession/CommitTabsCarryTheirOwnReviewFileIndex",
          TestReviewCommitTabsCarryTheirOwnReviewFileIndex);
  AddTest(tests, "ReviewSession/CommitOpensCompareTabsPerChangedFile",
          TestReviewCommitOpensCompareTabsPerChangedFile);
  AddTest(tests, "ReviewSession/AReviewOpensItsTabsWithoutReadingThem", TestAReviewOpensItsTabsWithoutReadingThem);
  AddTest(tests, "ReviewSession/AFileShownInAnOpenReviewIsReadAgain", TestAFileShownInAnOpenReviewIsReadAgain);
  AddTest(tests, "ReviewSession/BranchOpensAndCleansCompareTabs",
          TestReviewBranchOpensAndCleansCompareTabs);
  AddTest(tests, "ReviewSession/AFileRemoteDeletedOpensAsAChoiceToKeepOrDelete",
          TestAFileRemoteDeletedOpensAsAChoiceToKeepOrDelete);
  AddTest(tests, "ReviewSession/AFileResolvedOutsideOpensNoMerge", TestAFileResolvedOutsideOpensNoMerge);
  AddTest(tests, "ReviewSession/AFetchKeepsTheLauncherOfAProjectClosedUnderIt",
          TestAFetchKeepsTheLauncherOfAProjectClosedUnderIt);
  AddTest(tests, "ReviewSession/ACommitKeepsTheLauncherOfAProjectClosedUnderIt",
          TestACommitKeepsTheLauncherOfAProjectClosedUnderIt);
  AddTest(tests, "ReviewSession/AStageKeepsTheLauncherOfAProjectClosedUnderIt",
          TestAStageKeepsTheLauncherOfAProjectClosedUnderIt);
  AddTest(tests, "ReviewSession/APickerQueryKeepsTheLauncherOfAProjectClosedUnderIt",
          TestAPickerQueryKeepsTheLauncherOfAProjectClosedUnderIt);
  AddTest(tests, "ReviewSession/ABlameKeepsTheLauncherOfAProjectClosedUnderIt",
          TestABlameKeepsTheLauncherOfAProjectClosedUnderIt);
  AddTest(tests, "ReviewSession/AStatusRefreshKeepsTheLauncherOfAProjectClosedUnderIt",
          TestAStatusRefreshKeepsTheLauncherOfAProjectClosedUnderIt);
  AddTest(tests, "ReviewSession/ReviewingTheFirstCommitShowsItsFilesAsAdded",
          TestReviewingTheFirstCommitShowsItsFilesAsAdded);
  AddTest(tests, "ReviewSession/MergeHeaderRepaintsWhenTheResultGoesStale",
          TestMergeHeaderRepaintsWhenTheResultGoesStale);
  AddTest(tests, "ReviewSession/ConflictsOpensMergeTabsPerConflict",
          TestReviewConflictsOpensMergeTabsPerConflict);
  AddTest(tests, "ReviewSession/AReviewThatLandsUnderAnOverlayEndsIt",
          TestAReviewThatLandsUnderAnOverlayEndsIt);
  AddTest(tests, "ReviewSession/ACheckpointHoldsAFileTrackedDespiteTheIgnoreRules",
          TestACheckpointHoldsAFileTrackedDespiteTheIgnoreRules);
}

}
