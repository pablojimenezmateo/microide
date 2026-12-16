#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <vector>

#include "workspace/state/ReviewFileList.h"

namespace microide::workspace {

struct ReviewTabRef {
  std::filesystem::path path;
  std::size_t index = 0;
  bool dirty = false;
  bool reusable = true;
};

struct ReviewTabPlan {
  std::vector<std::size_t> to_open;
  std::vector<std::size_t> to_close;
  std::vector<std::size_t> reused;
  std::vector<std::filesystem::path> kept_dirty;
};

ReviewTabPlan ComputeReviewTabPlan(std::span<const ReviewTabRef> existing, const ReviewFileList& targets);

}
