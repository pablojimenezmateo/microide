#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "project/remote/MirrorReconcile.h"
#include "project/remote/RecentlyDeleted.h"

namespace microide::project::remote {

class HeldDeletes {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;
  static constexpr std::chrono::seconds kSameCheckout{10};

  struct Limits {
    std::size_t min_rows = 0;
    double fraction = 0.0;
  };

  void HoldAMassDelete(MirrorPlan& plan, std::size_t previously_remote, RecentlyDeleted& recently_deleted,
                       Limits limits, TimePoint now);
  void RepositoryMoved(MirrorPlan& plan, TimePoint now);
  [[nodiscard]] bool InBranchEvent(TimePoint now) const;

  void Hold(std::string path) { held_.insert(std::move(path)); }
  void Release(std::string_view path);
  void Clear() { held_.clear(); }
  [[nodiscard]] std::vector<std::string> TakeAll();
  [[nodiscard]] std::size_t size() const { return held_.size(); }

 private:
  std::set<std::string, std::less<>> held_;
  TimePoint held_at_{};
  std::optional<TimePoint> repository_moved_at_;
};

}
