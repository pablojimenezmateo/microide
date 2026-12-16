#include "workspace/git/ReviewTabPlan.h"

#include <algorithm>
#include <functional>
#include <optional>

namespace microide::workspace {

ReviewTabPlan ComputeReviewTabPlan(std::span<const ReviewTabRef> existing, const ReviewFileList& targets) {
  ReviewTabPlan plan;

  for (const ReviewTabRef& tab : existing) {
    const std::optional<std::size_t> target = tab.reusable ? targets.IndexOf(tab.path) : std::nullopt;
    if (target.has_value()) {
      plan.reused.push_back(*target);
    } else if (tab.dirty) {
      plan.kept_dirty.push_back(tab.path);
    } else {
      plan.to_close.push_back(tab.index);
    }
  }

  std::sort(plan.reused.begin(), plan.reused.end());
  plan.reused.erase(std::unique(plan.reused.begin(), plan.reused.end()), plan.reused.end());

  plan.to_open.reserve(targets.size() - plan.reused.size());
  auto next_reused = plan.reused.begin();
  for (std::size_t target = 0; target < targets.size(); ++target) {
    if (next_reused != plan.reused.end() && *next_reused == target) {
      ++next_reused;
      continue;
    }
    plan.to_open.push_back(target);
  }

  std::sort(plan.to_close.begin(), plan.to_close.end(), std::greater<>());
  plan.to_close.erase(std::unique(plan.to_close.begin(), plan.to_close.end()), plan.to_close.end());

  return plan;
}

}
