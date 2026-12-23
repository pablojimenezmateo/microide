#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <optional>

namespace microide::workspace {

class ServerStartBudget {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;
  static constexpr std::size_t kStarts = 5;
  static constexpr std::chrono::minutes kWindow{3};

  [[nodiscard]] bool Take(TimePoint now) {
    std::optional<TimePoint>& oldest = starts_[next_];
    if (oldest.has_value() && now - *oldest < kWindow) {
      return false;
    }
    oldest = now;
    next_ = (next_ + 1) % kStarts;
    return true;
  }

 private:
  std::array<std::optional<TimePoint>, kStarts> starts_;
  std::size_t next_ = 0;
};

}
