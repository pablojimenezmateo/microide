#include "perf/PerfHarness.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "compare/CompareModel.h"
#include "compare/MergeModel.h"
#include "platform/Subprocess.h"
#include "project/GitStatusService.h"
#include "util/PerformanceCounters.h"
#include "workspace/CompareInput.h"
#include "workspace/coordinators/WorkspaceDiffTabCoordinator.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/git/ReviewSessionCoordinator.h"
#include "workspace/git/WorkspaceGitSidebarPresentation.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

namespace microide::tests::perf {
namespace {

using TA = microide::workspace::WorkspaceShell::TestAccess;

constexpr const char* kLargeStatusFixture = "tests/perf/fixtures/git_1000_changed_project";
constexpr const char* kManyUntrackedFixture = "tests/perf/fixtures/git_many_untracked_project";
constexpr const char* k1000ChangedFixture = "tests/perf/fixtures/git_1000_changed_project";
constexpr const char* kLargeDiffFixture = "tests/perf/fixtures/git_large_diff_project";
constexpr const char* kLargeStagedFixture = "tests/perf/fixtures/git_large_staged_project";
constexpr const char* kManyConflictsFixture = "tests/perf/fixtures/git_many_conflicts_project";
constexpr const char* kWideBranchFixture = "tests/perf/fixtures/git_wide_branch_project";
constexpr std::size_t kWideBranchFiles = 20000;
constexpr int kWideBranchSelectionSteps = 20;

void PrimeGitWorkstationFixture(ScenarioContext& context, const std::filesystem::path& fixture,
                                const char* scenario_label) {
  if (!DirectoryExistsNoThrow(fixture)) {
    throw std::runtime_error(std::string(scenario_label) + ": missing fixture " + fixture.string());
  }
  std::error_code error;
  const std::filesystem::path resolved =
      std::filesystem::absolute(fixture, error).lexically_normal();
  if (error || resolved.empty()) {
    throw std::runtime_error(std::string(scenario_label) + ": invalid fixture path");
  }
  TA::PerfPrimeGitRepository(context.Shell(), resolved);
  context.PumpFrames(2);
}

void PrimeGitWorkstationProject(ScenarioContext& context, const std::filesystem::path& fixture,
                                const char* scenario_label) {
  if (!DirectoryExistsNoThrow(fixture)) {
    throw std::runtime_error(std::string(scenario_label) + ": missing fixture " + fixture.string());
  }
  if (!context.Open(fixture)) {
    throw std::runtime_error(std::string(scenario_label) + ": failed to open fixture project");
  }
  context.PumpFrames(2);
  PrimeGitWorkstationFixture(context, fixture, scenario_label);
}

void PumpGitRefreshCycle(ScenarioContext& context, std::size_t min_entries) {
  TA::OnFramePresented(context.Shell());
  context.ShowGitSidebar();
  context.PumpFrames(2);
  context.Measure("git.refresh_dispatch", [&] {
    TA::PerfRunGitSidebarRefreshSync(context.Shell());
    if (TA::GitSidebarEntries(context.Shell()).size() < min_entries) {
      throw std::runtime_error("git sidebar refresh did not publish expected entries");
    }
  });
  context.PumpFrames(3);
}

void RunGitSidebarRefreshLargeRepo(ScenarioContext& context) {
  PrimeGitWorkstationFixture(context, kLargeStatusFixture, "git_sidebar_refresh_large_repo");
  PumpGitRefreshCycle(context, 500);
}

void RunGitSidebarRefreshManyUntracked(ScenarioContext& context) {
  PrimeGitWorkstationFixture(context, kManyUntrackedFixture, "git_sidebar_refresh_many_untracked");
  PumpGitRefreshCycle(context, 1000);
}

void RunDiffOpen1000FileChanges(ScenarioContext& context) {
  PrimeGitWorkstationFixture(context, k1000ChangedFixture, "diff_open_1000_file_changes");
  context.ShowGitSidebar();
  context.PumpFrames(2);
  context.Measure("diff.open_first_changed_file", [&] {
    TA::PerfRunGitSidebarRefreshSync(context.Shell());
    const auto& entries = TA::GitSidebarEntries(context.Shell());
    if (entries.empty()) {
      throw std::runtime_error("diff_open_1000_file_changes: expected changed sidebar entries");
    }
    if (!TA::OpenWorkingTreeComparison(context.Shell(), entries.front().path, "HEAD", "HEAD")) {
      throw std::runtime_error("diff_open_1000_file_changes: compare open failed");
    }
    context.PumpFrames(4);
  });
}

void RunDiffNextHunkLargeFile(ScenarioContext& context) {
  PrimeGitWorkstationFixture(context, kLargeDiffFixture, "diff_next_hunk_large_file");
  const std::filesystem::path source =
      TA::ProjectRoot(context.Shell()) / "src" / "large.cpp";
  context.Measure("diff.open_large_compare", [&] {
    if (!TA::OpenWorkingTreeComparison(context.Shell(), source, "HEAD", "HEAD")) {
      throw std::runtime_error("diff_next_hunk_large_file: compare open failed");
    }
    context.PumpFrames(4);
  });
  auto& compare = TA::ActiveCompare(context.Shell());
  if (compare.model.hunks.size() < 2) {
    throw std::runtime_error("diff_next_hunk_large_file: expected a multi-hunk diff, got " +
                             std::to_string(compare.model.hunks.size()) + " hunk(s)");
  }
  for (int i = 0; i < 40; ++i) {
    context.JumpCompareHunk(-1);
  }
  const std::size_t selected_row_before = TA::ActiveCompare(context.Shell()).selected_row;
  const std::size_t first_hunk_row =
      workspace::CompareHunkPresentationRow(TA::ActiveCompare(context.Shell()), 0);
  if (selected_row_before != first_hunk_row) {
    throw std::runtime_error(
        "diff_next_hunk_large_file: 40 previous-hunk jumps left the selection on row " +
        std::to_string(selected_row_before) + ", not the first hunk's row " +
        std::to_string(first_hunk_row) + "; hunk navigation is not reaching the compare tab");
  }
  context.Measure("diff.next_hunk_burst", [&] {
    for (int i = 0; i < 24; ++i) {
      context.JumpCompareHunk(1);
      context.PumpFrames(1);
    }
  });
  const std::vector<compare::CompareHunk>& hunks = TA::ActiveCompare(context.Shell()).model.hunks;
  const std::size_t expected_hunk = std::min<std::size_t>(24, hunks.size() - 1);
  const auto expected_row =
      workspace::CompareTabPresentationRowForHunk(TA::ActiveCompare(context.Shell()),
                                                  hunks[expected_hunk].index);
  const std::size_t landed_row = TA::ActiveCompare(context.Shell()).selected_row;
  if (!expected_row.has_value() || landed_row != *expected_row) {
    throw std::runtime_error(
        "diff_next_hunk_large_file: 24 next-hunk jumps from hunk 0 landed on row " +
        std::to_string(landed_row) + ", not hunk " + std::to_string(expected_hunk) +
        "'s row " + (expected_row.has_value() ? std::to_string(*expected_row) : "<none>") +
        " (of " + std::to_string(hunks.size()) + " hunks, " +
        std::to_string(TA::ActiveCompare(context.Shell()).presentation.rows.size()) +
        " presentation rows); the burst did not navigate");
  }
}

void RunDiffStageHunkLargePatch(ScenarioContext& context) {
  PrimeGitWorkstationFixture(context, kLargeDiffFixture, "diff_stage_hunk_large_patch");
  context.PumpFrames(2);
  const std::filesystem::path source =
      TA::ProjectRoot(context.Shell()) / "src" / "large.cpp";
  context.Measure("diff.open_large_patch", [&] {
    if (!TA::OpenWorkingTreeComparison(context.Shell(), source, "HEAD", "HEAD")) {
      throw std::runtime_error("diff_stage_hunk_large_patch: compare open failed");
    }
    context.PumpFrames(4);
  });
  context.Measure("diff.stage_hunk", [&] {
    context.StageCompareHunk();
    TA::PerfRunGitSidebarRefreshSync(context.Shell());
    context.PumpFrames(2);
  });
}

void RunDiffStageSelectedLines(ScenarioContext& context) {
  PrimeGitWorkstationFixture(context, kLargeDiffFixture, "diff_stage_selected_lines");
  const std::filesystem::path source =
      TA::ProjectRoot(context.Shell()) / "src" / "large.cpp";
  if (!TA::OpenWorkingTreeComparison(context.Shell(), source, "HEAD", "HEAD")) {
    throw std::runtime_error("diff_stage_selected_lines: compare open failed");
  }
  context.PumpFrames(3);
  auto& compare = TA::ActiveCompare(context.Shell());
  compare.right_view_active = true;
  compare.right_viewport.MoveCursorTo(40, 0, false);
  compare.right_viewport.MoveCursorTo(80, 0, true);
  context.Measure("diff.stage_selected_lines", [&] {
    context.StageCompareSelectedLines();
    TA::PerfRunGitSidebarRefreshSync(context.Shell());
    context.PumpFrames(2);
  });
}

void RunMergeOpenManyConflicts(ScenarioContext& context) {
  PrimeGitWorkstationFixture(context, kManyConflictsFixture, "merge_open_many_conflicts");
  context.PumpFrames(2);
  context.CloseActiveTab();
  context.Measure("merge.open_many_conflicts", [&] {
    if (!context.ExecuteCommand(
            "merge base.cpp incoming.cpp current.cpp result.cpp")) {
      throw std::runtime_error("merge_open_many_conflicts: merge command failed");
    }
    context.PumpFrames(4);
  });
  const auto& merge = TA::ActiveMerge(context.Shell());
  if (merge.model.hunks.size() < 100) {
    throw std::runtime_error("merge_open_many_conflicts: expected many merge hunks");
  }
}

void RunMergeNextConflictLargeFile(ScenarioContext& context) {
  constexpr int kBlocks = 420;
  const std::filesystem::path temp_root =
      std::filesystem::temp_directory_path() / "microide-perf-merge-next-conflict";
  std::error_code error;
  std::filesystem::remove_all(temp_root, error);
  std::filesystem::create_directories(temp_root, error);

  auto write = [&](const char* name, const std::string& text) {
    std::ofstream output(temp_root / name, std::ios::binary | std::ios::trunc);
    output << text;
  };

  std::string base;
  std::string incoming;
  std::string current;
  for (int i = 0; i < kBlocks; ++i) {
    base += "void unit_" + std::to_string(i) + "() {\n  int value_" + std::to_string(i) +
            " = " + std::to_string(i) + ";\n  sink(value_" + std::to_string(i) + ");\n}\n\n";
    incoming += "void unit_" + std::to_string(i) + "() {\n  int value_" + std::to_string(i) +
                " = " + std::to_string(i + 1000) + ";\n  sink(value_" + std::to_string(i) +
                ");\n}\n\n";
    current += "void unit_" + std::to_string(i) + "() {\n  int value_" + std::to_string(i) +
               " = " + std::to_string(i + 2000) + ";\n  sink(value_" + std::to_string(i) +
               ");\n}\n\n";
  }
  write("base.cpp", base);
  write("incoming.cpp", incoming);
  write("current.cpp", current);

  if (!context.Open(temp_root)) {
    throw std::runtime_error("merge_next_conflict_large_file: failed to open temp project");
  }
  context.Measure("merge.open_interleaved", [&] {
    if (!context.ExecuteCommand("merge base.cpp incoming.cpp current.cpp result.cpp")) {
      throw std::runtime_error("merge_next_conflict_large_file: merge command failed");
    }
    context.PumpFrames(4);
  });
  const auto& merge = TA::ActiveMerge(context.Shell());
  if (merge.conflicts.size() < 200) {
    throw std::runtime_error("merge_next_conflict_large_file: expected hundreds of conflicts");
  }
  context.Measure("merge.next_conflict_burst", [&] {
    for (int i = 0; i < 64; ++i) {
      context.MoveMergeConflict(1);
    }
  });
}

void RunMergeAcceptHunkInterleaved(ScenarioContext& context) {
  constexpr int kBlocks = 320;
  const std::filesystem::path temp_root =
      std::filesystem::temp_directory_path() / "microide-perf-merge-accept-interleaved";
  std::error_code error;
  std::filesystem::remove_all(temp_root, error);
  std::filesystem::create_directories(temp_root, error);

  auto write = [&](const char* name, const std::string& text) {
    std::ofstream output(temp_root / name, std::ios::binary | std::ios::trunc);
    output << text;
  };

  std::string base;
  std::string incoming;
  std::string current;
  for (int i = 0; i < kBlocks; ++i) {
    base += "void unit_" + std::to_string(i) + "() {\n  int value_" + std::to_string(i) +
            " = " + std::to_string(i) + ";\n  sink(value_" + std::to_string(i) + ");\n}\n\n";
    incoming += "void unit_" + std::to_string(i) + "() {\n  int value_" + std::to_string(i) +
                " = " + std::to_string(i + (i % 3 == 0 ? 1000 : 0)) + ";\n  sink(value_" +
                std::to_string(i) + ");\n}\n\n";
    current += "void unit_" + std::to_string(i) + "() {\n  int value_" + std::to_string(i) +
               " = " + std::to_string(i + (i % 3 == 1 ? 2000 : 0)) + ";\n  sink(value_" +
               std::to_string(i) + ");\n}\n\n";
  }
  write("base.cpp", base);
  write("incoming.cpp", incoming);
  write("current.cpp", current);

  if (!context.Open(temp_root)) {
    throw std::runtime_error("merge_accept_hunk_interleaved: failed to open temp project");
  }
  if (!context.ExecuteCommand("merge base.cpp incoming.cpp current.cpp result.cpp")) {
    throw std::runtime_error("merge_accept_hunk_interleaved: merge command failed");
  }
  context.PumpFrames(3);
  context.Measure("merge.accept_interleaved_burst", [&] {
    const compare::MergeChoice choices[] = {compare::MergeChoice::Incoming,
                                            compare::MergeChoice::Current,
                                            compare::MergeChoice::Both,
                                            compare::MergeChoice::Base};
    for (int i = 0; i < 96; ++i) {
      context.ApplyMergeChoice(choices[i % 4]);
      if ((i & 3) == 3) {
        context.MoveMergeConflict(1);
      }
    }
  });
}

void RunMergeEditResultThenScroll(ScenarioContext& context) {
  constexpr int kBlocks = 280;
  const std::filesystem::path temp_root =
      std::filesystem::temp_directory_path() / "microide-perf-merge-edit-scroll";
  std::error_code error;
  std::filesystem::remove_all(temp_root, error);
  std::filesystem::create_directories(temp_root, error);

  auto write = [&](const char* name, const std::string& text) {
    std::ofstream output(temp_root / name, std::ios::binary | std::ios::trunc);
    output << text;
  };

  std::string base;
  std::string incoming;
  std::string current;
  for (int i = 0; i < kBlocks; ++i) {
    base += "void unit_" + std::to_string(i) + "() {\n  int value_" + std::to_string(i) +
            " = " + std::to_string(i) + ";\n  sink(value_" + std::to_string(i) + ");\n}\n\n";
    incoming += "void unit_" + std::to_string(i) + "() {\n  int value_" + std::to_string(i) +
                " = " + std::to_string(i + 500) + ";\n  sink(value_" + std::to_string(i) +
                ");\n}\n\n";
    current += "void unit_" + std::to_string(i) + "() {\n  int value_" + std::to_string(i) +
               " = " + std::to_string(i + 900) + ";\n  sink(value_" + std::to_string(i) +
               ");\n}\n\n";
  }
  write("base.cpp", base);
  write("incoming.cpp", incoming);
  write("current.cpp", current);

  if (!context.Open(temp_root)) {
    throw std::runtime_error("merge_edit_result_then_scroll: failed to open temp project");
  }
  if (!context.ExecuteCommand("merge base.cpp incoming.cpp current.cpp result.cpp")) {
    throw std::runtime_error("merge_edit_result_then_scroll: merge command failed");
  }
  context.PumpFrames(3);
  for (int i = 0; i < 24; ++i) {
    context.ApplyMergeChoice(compare::MergeChoice::Incoming);
    context.MoveMergeConflict(1);
  }
  context.Measure("merge.edit_result_typing", [&] {
    context.Type("// perf merge edit\n");
    context.PumpFrames(8);
  });
  context.Measure("merge.edit_result_scroll", [&] {
    for (int i = 0; i < 64; ++i) {
      context.Scroll((i & 1) == 0 ? -3 : 3);
      context.PumpFrames(1);
    }
  });
}

void RunCompareTypeInWrappedDiff(ScenarioContext& context) {
  PrimeGitWorkstationFixture(context, kLargeDiffFixture, "compare_type_in_wrapped_diff");
  const std::filesystem::path source =
      TA::ProjectRoot(context.Shell()) / "src" / "large.cpp";
  if (!TA::OpenWorkingTreeComparison(context.Shell(), source, "HEAD", "HEAD")) {
    throw std::runtime_error("compare_type_in_wrapped_diff: compare open failed");
  }
  context.SetSetting("editor.wrap", "word");
  context.PumpFrames(4);

  auto& compare = TA::ActiveCompare(context.Shell());
  if (!compare.right_editable) {
    throw std::runtime_error(
        "compare_type_in_wrapped_diff: the working-tree pane is not editable, so this "
        "scenario would measure nothing");
  }
  if (!compare.wrap_layout.active()) {
    throw std::runtime_error(
        "compare_type_in_wrapped_diff: editor.wrap=word did not reach the compare surface");
  }
  const std::size_t model_rows = compare.model.rows.size();
  if (model_rows < 500) {
    throw std::runtime_error(
        "compare_type_in_wrapped_diff: expected a large diff, got " +
        std::to_string(model_rows) + " rows");
  }

  context.Measure("compare.type_in_wrapped_diff", [&] {
    for (int i = 0; i < 16; ++i) {
      context.Type("x");
      context.PumpFrames(1);
    }
  });
}

std::string LinesOfABigFile(std::size_t bytes) {
  std::string text;
  text.reserve(bytes + 64);
  while (text.size() < bytes) {
    text += "line " + std::to_string(text.size()) + " of a file compared with a copy of itself\n";
  }
  return text;
}

void RequireBuiltComparison(ScenarioContext& context, std::string_view after) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (TA::ActiveCompare(context.Shell()).pending_build.armed() ||
         TA::ActiveCompare(context.Shell()).model.rows.empty()) {
    if (std::chrono::steady_clock::now() > deadline) {
      throw std::runtime_error("compare_type_in_big_comparison: no built comparison after " + std::string(after));
    }
    (void)context.Wait(std::chrono::milliseconds(1));
  }
}

void RunCompareTypeInBigComparison(ScenarioContext& context) {
  constexpr std::size_t kFileBytes = 4 * workspace::DiffTabCoordinator::kAsyncCompareRebuildBytes;
  if (!context.Open("tests/perf/fixtures/small_project")) {
    throw std::runtime_error("compare_type_in_big_comparison: the small project did not open");
  }
  const std::string text = LinesOfABigFile(kFileBytes);
  static int runs = 0;
  const std::filesystem::path copy = std::filesystem::temp_directory_path() / "microide_perf_big_comparison" /
                                     ("copy_" + std::to_string(++runs) + ".txt");
  std::filesystem::create_directories(copy.parent_path());
  std::ofstream(copy, std::ios::binary) << text;
  if (!TA::OpenPlainComparison(
          context.Shell(),
          workspace::CompareInput{.content = compare::MakeCompareText(text), .label = "left", .path = {}, .editable = false},
          workspace::CompareInput{.content = compare::MakeCompareText(text), .label = "right", .path = copy, .editable = true})) {
    throw std::runtime_error("compare_type_in_big_comparison: compare open failed");
  }
  context.PumpFrames(2);
  RequireBuiltComparison(context, "opening");
  if (!TA::ActiveCompare(context.Shell()).right_editable) {
    throw std::runtime_error("compare_type_in_big_comparison: the right side cannot be typed in");
  }
  TA::ActiveCompare(context.Shell()).right_view_active = true;

  constexpr auto kSerialized = util::PerfCounterId::EditorDocumentSerializedBytes;
  constexpr int kKeystrokes = 4;
  std::uint64_t on_this_thread = 0;
  const std::uint64_t before = util::ReadPerformanceCounter(kSerialized);
  for (int i = 0; i < kKeystrokes; ++i) {
    context.Measure("compare.type_in_big_comparison", [&] {
      const std::uint64_t before_key = util::ReadPerformanceCounterOfThisThread(kSerialized);
      context.Type("x");
      context.PumpFrames(1);
      on_this_thread += util::ReadPerformanceCounterOfThisThread(kSerialized) - before_key;
    });
    RequireBuiltComparison(context, "a keystroke");
  }
  if (on_this_thread != 0) {
    throw std::runtime_error("compare_type_in_big_comparison: " + std::to_string(kKeystrokes) +
                             " keystrokes serialized " + std::to_string(on_this_thread) +
                             " bytes of the document on the shell thread");
  }
  const std::uint64_t everywhere = util::ReadPerformanceCounter(kSerialized) - before;
  if (everywhere < kKeystrokes * kFileBytes) {
    throw std::runtime_error("compare_type_in_big_comparison: the comparison was not rebuilt for every keystroke: " +
                             std::to_string(everywhere) + " bytes serialized in all");
  }
  std::filesystem::remove_all(copy.parent_path());
}

void RunCommitOpenWithLargeStagedSet(ScenarioContext& context) {
  PrimeGitWorkstationFixture(context, kLargeStagedFixture, "commit_open_with_large_staged_set");
  context.PumpFrames(2);
  context.Measure("commit.open_staged_sidebar", [&] {
    PumpGitRefreshCycle(context, 400);
    const auto& entries = TA::GitSidebarEntries(context.Shell());
    if (entries.size() < 400) {
      throw std::runtime_error(
          "commit_open_with_large_staged_set: expected a large staged sidebar set");
    }
  });
}

void RunExternalChangeRefreshOpenDiff(ScenarioContext& context) {
  PrimeGitWorkstationProject(context, kLargeDiffFixture, "external_change_refresh_open_diff");
  const std::filesystem::path source =
      TA::ProjectRoot(context.Shell()) / "src" / "large.cpp";
  if (!TA::OpenWorkingTreeComparison(context.Shell(), source, "HEAD", "HEAD")) {
    throw std::runtime_error("external_change_refresh_open_diff: compare open failed");
  }
  context.PumpFrames(3);
  const auto hunk_count_before = TA::ActiveCompare(context.Shell()).model.hunks.size();
  context.Measure("external.refresh_open_diff", [&] {
    context.SimulateExternalFileChange("src/large.cpp", "\n// external refresh diff\n");
    context.PumpFrames(6);
  });
  if (TA::ActiveCompare(context.Shell()).model.hunks.size() < hunk_count_before) {
    throw std::runtime_error("external_change_refresh_open_diff: compare model shrank unexpectedly");
  }
}

void RunExternalChangeRefreshOpenMerge(ScenarioContext& context) {
  PrimeGitWorkstationProject(context, kManyConflictsFixture, "external_change_refresh_open_merge");
  if (!context.ExecuteCommand("merge base.cpp incoming.cpp current.cpp result.cpp")) {
    throw std::runtime_error("external_change_refresh_open_merge: merge command failed");
  }
  context.PumpFrames(3);
  const auto conflict_count_before = TA::ActiveMerge(context.Shell()).conflicts.size();
  context.Measure("external.refresh_open_merge", [&] {
    context.SimulateExternalFileChange("current.cpp", "\n// external refresh merge\n");
    context.PumpFrames(6);
  });
  if (TA::ActiveMerge(context.Shell()).conflicts.size() != conflict_count_before) {
    throw std::runtime_error(
        "external_change_refresh_open_merge: conflict tracking changed unexpectedly");
  }
}

void ExpectSidebarRebuilds(std::uint64_t before, std::uint64_t expected, const char* what) {
  const std::uint64_t rebuilds = workspace::GitSidebarPresentationCacheMissesForTesting() - before;
  if (rebuilds != expected) {
    throw std::runtime_error(std::string("review_open_wide_branch: ") + what + ": rebuilt " +
                             std::to_string(rebuilds) + " times, expected " + std::to_string(expected));
  }
}

void RunReviewOpenWideBranch(ScenarioContext& context) {
  PrimeGitWorkstationProject(context, kWideBranchFixture, "review_open_wide_branch");
  workspace::WorkspaceShell& shell = context.Shell();
  TA::PerfGatherGitSidebarRefreshSync(shell);
  const std::uint64_t before_snapshot = workspace::GitSidebarPresentationCacheMissesForTesting();
  context.Measure("git.snapshot_apply_wide_branch", [&] {
    TA::PerfApplyGitSidebarRefresh(shell);
    if (TA::GitSidebarEntries(shell).size() < kWideBranchFiles) {
      throw std::runtime_error("review_open_wide_branch: the git view did not list the branch's files");
    }
  });
  context.Measure("git.sidebar_first_frame_wide_branch", [&] { context.PumpFrames(1); });
  ExpectSidebarRebuilds(before_snapshot, 1, "a snapshot and the frame that shows it build the rows once");

  TA::SetFocusSidebar(shell);
  context.PumpFrames(1);
  const std::size_t selected_before = TA::CurrentProjectState(shell).sidebar.git.selected_index;
  const std::uint64_t before_keys = workspace::GitSidebarPresentationCacheMissesForTesting();
  context.Measure("git.select_down_wide_branch", [&] {
    for (int key = 0; key < kWideBranchSelectionSteps; ++key) {
      context.KeyDown(SDLK_DOWN);
      context.PumpFrames(1);
    }
  });
  if (TA::CurrentProjectState(shell).sidebar.git.selected_index != selected_before + kWideBranchSelectionSteps) {
    throw std::runtime_error("review_open_wide_branch: Down did not move the git view's selection");
  }
  ExpectSidebarRebuilds(before_keys, 0, "moving the selection builds no rows");

  if (!context.ExecuteCommand("review-branch main")) {
    throw std::runtime_error("review_open_wide_branch: review-branch did not dispatch");
  }
  TA::WaitForGathersLeavingTheirResults(shell);
  context.Measure("review.apply_wide_branch", [&] {
    TA::ApplyGatherResults(shell);
    if (TA::OpenTabs(shell).size() < workspace::ReviewSessionCoordinator::kMaxReviewSessionOpenTabs ||
        TA::ActiveCompareOrNull(shell) == nullptr) {
      throw std::runtime_error("review_open_wide_branch: the review did not open on its first file");
    }
  });
  const std::uint64_t before_review_frames = workspace::GitSidebarPresentationCacheMissesForTesting();
  context.PumpFrames(2);
  ExpectSidebarRebuilds(before_review_frames, 0, "showing the review's marks builds no rows");
  TA::SettleCompareLoads(shell);
  const std::uint64_t before_mark = workspace::GitSidebarPresentationCacheMissesForTesting();
  context.Measure("review.mark_file_wide_branch", [&] {
    if (!context.ExecuteCommand("mark-branch-file-reviewed")) {
      throw std::runtime_error("review_open_wide_branch: the first file could not be marked reviewed");
    }
    context.PumpFrames(1);
  });
  ExpectSidebarRebuilds(before_mark, 0, "marking a file reviewed builds no rows");
}

#define REGISTER_GIT_WORKSTATION_SCENARIO(NAME, RUNNER)                       \
  const ScenarioRegistration g_perf_git_workstation_##NAME({                  \
      .name = #NAME,                                                          \
      .smoke = false,                                                         \
      .baseline_gated = true,                                                 \
      .run_by_default = true,                                                 \
      .run = RUNNER,                                                          \
  })

REGISTER_GIT_WORKSTATION_SCENARIO(git_sidebar_refresh_large_repo, RunGitSidebarRefreshLargeRepo);
REGISTER_GIT_WORKSTATION_SCENARIO(git_sidebar_refresh_many_untracked,
                                 RunGitSidebarRefreshManyUntracked);
REGISTER_GIT_WORKSTATION_SCENARIO(diff_open_1000_file_changes, RunDiffOpen1000FileChanges);
const ScenarioRegistration g_perf_git_workstation_diff_next_hunk_large_file({
    .name = "diff_next_hunk_large_file",
    .smoke = false,
    .baseline_gated = true,
    .run_by_default = true,
    .warmup_iterations = 5,
    .measurement_revision = 3,
    .run = RunDiffNextHunkLargeFile,
});
const ScenarioRegistration g_perf_git_workstation_diff_stage_hunk_large_patch({
    .name = "diff_stage_hunk_large_patch",
    .smoke = false,
    .baseline_gated = true,
    .run_by_default = true,
    .tolerance_rss_percent = 150.0,
    .measurement_revision = 3,
    .run = RunDiffStageHunkLargePatch,
});
const ScenarioRegistration g_perf_git_workstation_diff_stage_selected_lines({
    .name = "diff_stage_selected_lines",
    .smoke = false,
    .baseline_gated = true,
    .run_by_default = true,
    .tolerance_rss_percent = 150.0,
    .measurement_revision = 3,
    .run = RunDiffStageSelectedLines,
});
const ScenarioRegistration g_perf_git_workstation_merge_open_many_conflicts({
    .name = "merge_open_many_conflicts",
    .smoke = false,
    .baseline_gated = true,
    .run_by_default = true,
    .measurement_revision = 2,
    .run = RunMergeOpenManyConflicts,
});
const ScenarioRegistration g_perf_git_workstation_merge_next_conflict_large_file({
    .name = "merge_next_conflict_large_file",
    .smoke = false,
    .baseline_gated = true,
    .run_by_default = true,
    .warmup_iterations = 8,
    .run = RunMergeNextConflictLargeFile,
});
REGISTER_GIT_WORKSTATION_SCENARIO(merge_accept_hunk_interleaved, RunMergeAcceptHunkInterleaved);
const ScenarioRegistration g_perf_git_workstation_merge_edit_result_then_scroll({
    .name = "merge_edit_result_then_scroll",
    .smoke = false,
    .baseline_gated = true,
    .run_by_default = true,
    .warmup_iterations = 12,
    .run = RunMergeEditResultThenScroll,
});
const ScenarioRegistration g_perf_git_workstation_compare_type_in_wrapped_diff({
    .name = "compare_type_in_wrapped_diff",
    .smoke = false,
    .baseline_gated = true,
    .run_by_default = true,
    .measurement_revision = 3,
    .run = RunCompareTypeInWrappedDiff,
});
const ScenarioRegistration g_perf_git_workstation_compare_type_in_big_comparison({
    .name = "compare_type_in_big_comparison",
    .smoke = true,
    .baseline_gated = false,
    .run = RunCompareTypeInBigComparison,
});
REGISTER_GIT_WORKSTATION_SCENARIO(commit_open_with_large_staged_set, RunCommitOpenWithLargeStagedSet);
const ScenarioRegistration g_perf_git_workstation_external_change_refresh_open_diff({
    .name = "external_change_refresh_open_diff",
    .smoke = false,
    .baseline_gated = true,
    .run_by_default = true,
    .tolerance_rss_percent = 150.0,
    .measurement_revision = 3,
    .run = RunExternalChangeRefreshOpenDiff,
});
const ScenarioRegistration g_perf_git_workstation_external_change_refresh_open_merge({
    .name = "external_change_refresh_open_merge",
    .smoke = false,
    .baseline_gated = true,
    .run_by_default = true,
    .measurement_revision = 2,
    .run = RunExternalChangeRefreshOpenMerge,
});

const ScenarioRegistration g_perf_git_workstation_review_open_wide_branch({
    .name = "review_open_wide_branch",
    .smoke = false,
    .baseline_gated = true,
    .run_by_default = true,
    .warmup_iterations = 1,
    .run = RunReviewOpenWideBranch,
});

#undef REGISTER_GIT_WORKSTATION_SCENARIO

}
}
