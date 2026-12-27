#include "project/remote/HeldDeletes.h"

#include <utility>

namespace microide::project::remote {

void HeldDeletes::HoldAMassDelete(MirrorPlan& plan, std::size_t previously_remote, RecentlyDeleted& recently_deleted,
                                  Limits limits, TimePoint now) {
  recently_deleted.ExpireBefore(now - kSameCheckout);
  if (InBranchEvent(now)) {
    return;
  }
  const std::size_t window = recently_deleted.size();
  const std::size_t removing = plan.deletes.size() + window;
  const double share = limits.fraction * static_cast<double>(previously_remote + window);
  if (!plan.deletes.empty() && removing >= limits.min_rows && static_cast<double>(removing) > share) {
    held_.insert(plan.deletes.begin(), plan.deletes.end());
    held_at_ = now;
    plan.deletes.clear();
    plan.restores = recently_deleted.TakeAll();
  }
}

void HeldDeletes::RepositoryMoved(MirrorPlan& plan, TimePoint now) {
  repository_moved_at_ = now;
  if (!held_.empty() && now - held_at_ <= kSameCheckout) {
    plan.deletes.insert(plan.deletes.end(), held_.begin(), held_.end());
    held_.clear();
  }
}

bool HeldDeletes::InBranchEvent(TimePoint now) const {
  return repository_moved_at_.has_value() && now - *repository_moved_at_ <= kSameCheckout;
}

void HeldDeletes::Release(std::string_view path) {
  if (const auto it = held_.find(path); it != held_.end()) {
    held_.erase(it);
  }
}

std::vector<std::string> HeldDeletes::TakeAll() {
  std::vector<std::string> all(held_.begin(), held_.end());
  held_.clear();
  return all;
}

}
