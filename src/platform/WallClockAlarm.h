#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <thread>

#include "util/PosixFd.h"

namespace microide::platform {

class WallClockAlarm {
 public:
  explicit WallClockAlarm(std::function<void()> on_due);
  ~WallClockAlarm();

  WallClockAlarm(const WallClockAlarm&) = delete;
  WallClockAlarm& operator=(const WallClockAlarm&) = delete;

  [[nodiscard]] bool Arm(std::optional<std::int64_t> due_unix_seconds);
  [[nodiscard]] bool Started() const { return thread_.joinable(); }

 private:
  [[nodiscard]] bool Start();
  void Run();

  std::function<void()> on_due_;
  util::UniqueFd timer_;
  util::UniqueFd stop_;
  std::thread thread_;
};

}
