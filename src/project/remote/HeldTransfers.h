#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <utility>

namespace microide::project::remote {

class HeldTransfers {
 public:
  using Rule = std::function<bool(std::uint64_t bytes)>;

  explicit HeldTransfers(Rule waits) : waits_(std::move(waits)) {}

  [[nodiscard]] bool PullWaits(std::uint64_t bytes) const { return waits_ && waits_(bytes); }

  [[nodiscard]] bool PushWaits(const std::string& path, std::uint64_t bytes) {
    if (!waits_) {
      return false;
    }
    const bool waits = waits_(bytes);
    std::lock_guard lock(mutex_);
    if (waits) {
      pushes_.insert(path);
    } else {
      pushes_.erase(path);
    }
    return waits;
  }

  template <typename StillWaits>
  [[nodiscard]] std::size_t Pushes(StillWaits&& still_waits) const {
    std::lock_guard lock(mutex_);
    return static_cast<std::size_t>(std::ranges::count_if(pushes_, still_waits));
  }

 private:
  Rule waits_;
  mutable std::mutex mutex_;
  std::set<std::string, std::less<>> pushes_;
};

}
