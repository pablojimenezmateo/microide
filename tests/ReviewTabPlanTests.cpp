#include "TestSupport.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include "workspace/git/ReviewTabPlan.h"
#include "workspace/state/ReviewFileList.h"

namespace microide::tests {
namespace {

using microide::workspace::ComputeReviewTabPlan;
using microide::workspace::ReviewFileList;
using microide::workspace::ReviewTabPlan;
using microide::workspace::ReviewTabRef;

std::filesystem::path P(const char* p) { return std::filesystem::path(p); }

ReviewFileList Targets(std::vector<std::filesystem::path> paths) { return ReviewFileList(std::move(paths)); }

void TestReviewPlanOpensAllNewTargets() {
  const std::vector<ReviewTabRef> existing;
  const ReviewFileList targets = Targets({P("a.cpp"), P("b.cpp")});
  const ReviewTabPlan plan = ComputeReviewTabPlan(existing, targets);
  Expect(plan.to_open.size() == 2, "all targets open when nothing is already open");
  Expect(plan.reused.empty(), "nothing reused when nothing open");
  Expect(plan.to_close.empty(), "nothing to close when nothing open");
  Expect(targets[plan.to_open[0]] == P("a.cpp") && targets[plan.to_open[1]] == P("b.cpp"),
         "target order preserved");
}

void TestReviewPlanDedupsAlreadyOpenTargets() {
  const std::vector<ReviewTabRef> existing{{P("a.cpp"), 0, false}};
  const ReviewFileList targets = Targets({P("a.cpp"), P("b.cpp")});
  const ReviewTabPlan plan = ComputeReviewTabPlan(existing, targets);
  Expect(plan.reused.size() == 1 && targets[plan.reused[0]] == P("a.cpp"), "open target reused");
  Expect(plan.to_open.size() == 1 && targets[plan.to_open[0]] == P("b.cpp"), "only the new target opens");
  Expect(plan.to_close.empty(), "a still-wanted tab is not closed");
}

void TestReviewPlanClosesStaleCleanTabs() {
  const std::vector<ReviewTabRef> existing{{P("a.cpp"), 0, false}, {P("b.cpp"), 1, false}};
  const ReviewFileList targets = Targets({P("a.cpp")});
  const ReviewTabPlan plan = ComputeReviewTabPlan(existing, targets);
  Expect(plan.reused.size() == 1 && targets[plan.reused[0]] == P("a.cpp"), "wanted tab reused");
  Expect(plan.to_close.size() == 1 && plan.to_close[0] == 1, "stale clean tab queued to close");
  Expect(plan.kept_dirty.empty(), "no dirty tabs to keep");
}

void TestReviewPlanKeepsStaleDirtyTabs() {
  const std::vector<ReviewTabRef> existing{{P("a.cpp"), 0, false}, {P("b.cpp"), 1, true}};
  const ReviewFileList targets;
  const ReviewTabPlan plan = ComputeReviewTabPlan(existing, targets);
  Expect(plan.to_close.size() == 1 && plan.to_close[0] == 0, "stale clean tab closes");
  Expect(plan.kept_dirty.size() == 1 && plan.kept_dirty[0] == P("b.cpp"),
         "stale dirty tab is preserved, never closed");
}

void TestReviewPlanClosesInDescendingIndexOrder() {
  const std::vector<ReviewTabRef> existing{
      {P("a.cpp"), 0, false}, {P("b.cpp"), 1, false}, {P("c.cpp"), 2, false}};
  const ReviewFileList targets;
  const ReviewTabPlan plan = ComputeReviewTabPlan(existing, targets);
  Expect(plan.to_close.size() == 3, "all stale clean tabs close");
  Expect(plan.to_close[0] == 2 && plan.to_close[1] == 1 && plan.to_close[2] == 0,
         "close indices are descending so the caller can close without re-indexing");
}

void TestReviewPlanCollapsesDuplicateTargets() {
  const std::vector<ReviewTabRef> existing;
  const ReviewFileList targets = Targets({P("a.cpp"), P("a.cpp")});
  const ReviewTabPlan plan = ComputeReviewTabPlan(existing, targets);
  Expect(plan.to_open.size() == 1 && targets[plan.to_open[0]] == P("a.cpp"),
         "duplicate targets collapse to a single open");
}

std::vector<std::filesystem::path> WideTree(std::size_t count) {
  std::vector<std::filesystem::path> paths;
  paths.reserve(count);
  for (std::size_t file = 0; file < count; ++file) {
    paths.push_back(std::filesystem::path("d" + std::to_string(file % 10)) / ("e" + std::to_string(file % 7)) /
                    ("f" + std::to_string(file) + ".txt"));
  }
  return paths;
}

void TestReviewPlanOverAWideTargetListReusesOpensAndClosesByPath() {
  const ReviewFileList targets(WideTree(20000));
  const std::vector<ReviewTabRef> existing{{P("d3/e3/f3.txt"), 0, false},
                                           {P("gone.txt"), 1, false},
                                           {P("d9/e0/f19999.txt"), 2, false},
                                           {P("edited.txt"), 3, true},
                                           {P("d1/e1/f1.txt"), 4, false, false}};
  const ReviewTabPlan plan = ComputeReviewTabPlan(existing, targets);
  Expect(plan.reused.size() == 2, "the two open review files are reused");
  Expect(targets[plan.reused[0]] == P("d3/e3/f3.txt") || targets[plan.reused[1]] == P("d3/e3/f3.txt"),
         "a reused index names its file");
  Expect(plan.reused[0] < plan.reused[1], "reused files keep the list's order");
  Expect(plan.to_open.size() == 19998, "every file not already open is planned to open");
  Expect(std::is_sorted(plan.to_open.begin(), plan.to_open.end()), "files open in the list's order");
  Expect(std::ranges::find(plan.to_open, plan.reused[0]) == plan.to_open.end(), "a reused file does not open twice");
  Expect(plan.to_close == std::vector<std::size_t>{4, 1}, "a stale tab and a tab of another review close");
  Expect(plan.kept_dirty == std::vector<std::filesystem::path>{P("edited.txt")}, "a stale dirty tab is kept");
}

void TestReviewFileListFindsEveryPathAndCollapsesDuplicates() {
  std::vector<std::filesystem::path> paths = WideTree(5000);
  paths.push_back(P("d2/e2/f2.txt"));
  const ReviewFileList list(std::move(paths));
  Expect(list.size() == 5000, "a duplicate path is listed once");
  for (std::size_t position = 0; position < list.size(); ++position) {
    if (list.IndexOf(list[position]) != position) {
      Expect(false, "every listed path is found at its own position");
      return;
    }
  }
  Expect(!list.IndexOf(P("d2/e2")).has_value(), "a directory of the list is not a listed file");
  Expect(!ReviewFileList().IndexOf(P("a.txt")).has_value(), "an empty list finds nothing");
}

void TestReviewPlanEmptyInputsProduceEmptyPlan() {
  const std::vector<ReviewTabRef> existing;
  const ReviewFileList targets;
  const ReviewTabPlan plan = ComputeReviewTabPlan(existing, targets);
  Expect(plan.to_open.empty() && plan.reused.empty() && plan.to_close.empty() &&
             plan.kept_dirty.empty(),
         "empty inputs yield an empty plan");
}

}

void RegisterReviewTabPlanTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ReviewTabPlan/OpensAllNewTargets", TestReviewPlanOpensAllNewTargets);
  AddTest(tests, "ReviewTabPlan/DedupsAlreadyOpenTargets", TestReviewPlanDedupsAlreadyOpenTargets);
  AddTest(tests, "ReviewTabPlan/ClosesStaleCleanTabs", TestReviewPlanClosesStaleCleanTabs);
  AddTest(tests, "ReviewTabPlan/KeepsStaleDirtyTabs", TestReviewPlanKeepsStaleDirtyTabs);
  AddTest(tests, "ReviewTabPlan/ClosesInDescendingIndexOrder",
          TestReviewPlanClosesInDescendingIndexOrder);
  AddTest(tests, "ReviewTabPlan/CollapsesDuplicateTargets", TestReviewPlanCollapsesDuplicateTargets);
  AddTest(tests, "ReviewTabPlan/OverAWideTargetListReusesOpensAndClosesByPath",
          TestReviewPlanOverAWideTargetListReusesOpensAndClosesByPath);
  AddTest(tests, "ReviewTabPlan/ReviewFileListFindsEveryPathAndCollapsesDuplicates",
          TestReviewFileListFindsEveryPathAndCollapsesDuplicates);
  AddTest(tests, "ReviewTabPlan/EmptyInputsProduceEmptyPlan",
          TestReviewPlanEmptyInputsProduceEmptyPlan);
}

}
