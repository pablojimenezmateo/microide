#include "workspace/WorkspaceTestController.h"

#include "util/PerformanceCounters.h"

namespace microide::workspace {

namespace {

bool IsFailure(TestResultState state) {
  return state == TestResultState::Failed || state == TestResultState::Errored;
}

}

TestController::TestController() = default;

TestController::~TestController() = default;

void TestController::RegisterTestItem(const TestItem& item) {
  const auto [it, inserted] = item_index_by_id_.try_emplace(item.id, test_items_.size());
  if (inserted) {
    test_items_.push_back(item);
  } else {
    test_items_[it->second] = item;
  }
}

const TestItem* TestController::FindTestItem(const std::string& id) const {
  const auto it = item_index_by_id_.find(id);
  return it == item_index_by_id_.end() ? nullptr : &test_items_[it->second];
}

void TestController::RecordTestResult(const TestResult& result) {
  const auto [latest, inserted] = latest_result_by_id_.try_emplace(result.test_id, result);
  const bool was_failing = !inserted && IsFailure(latest->second.state);
  latest->second = result;
  failed_count_ = failed_count_ - (was_failing ? 1 : 0) + (IsFailure(result.state) ? 1 : 0);
  util::AddPerformanceCounter(util::PerfCounterId::SidebarBadgeCountsKept);
  results_.push_back(result);
  if (results_.size() > kMaxRetainedResults) {
    results_.pop_front();
  }
}

std::vector<TestResult> TestController::TestResults(const std::string& test_id) const {
  std::vector<TestResult> filtered;
  for (const auto& result : results_) {
    if (result.test_id == test_id) {
      filtered.push_back(result);
    }
  }
  return filtered;
}

const TestResult* TestController::LatestTestResult(const std::string& test_id) const {
  const auto it = latest_result_by_id_.find(test_id);
  return it == latest_result_by_id_.end() ? nullptr : &it->second;
}

void TestController::Clear() {
  test_items_.clear();
  item_index_by_id_.clear();
  results_.clear();
  latest_result_by_id_.clear();
  failed_count_ = 0;
}

}
