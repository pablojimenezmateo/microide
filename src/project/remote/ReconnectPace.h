#pragma once

#include <algorithm>
#include <chrono>

namespace microide::project::remote {

class ReconnectPace {
 public:
  using Clock = std::chrono::steady_clock;

  ReconnectPace(std::chrono::milliseconds shortest, std::chrono::milliseconds longest)
      : shortest_(shortest), longest_(longest) {}

  void LinkUp(Clock::time_point now) { up_since_ = now; }
  void Restart() { pause_ = std::chrono::milliseconds{0}; }

  [[nodiscard]] std::chrono::milliseconds PauseAfterLoss(Clock::time_point now) {
    if (now - up_since_ >= longest_) {
      Restart();
    }
    const std::chrono::milliseconds pause = pause_;
    pause_ = pause.count() == 0 ? shortest_ : std::min(pause * 2, longest_);
    return pause;
  }

 private:
  std::chrono::milliseconds shortest_;
  std::chrono::milliseconds longest_;
  std::chrono::milliseconds pause_{0};
  Clock::time_point up_since_;
};

}
