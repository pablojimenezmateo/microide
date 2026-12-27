#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace microide::workspace {

struct NoteClock {
  std::int64_t ahead_seconds = 0;

  [[nodiscard]] static std::int64_t WallNow() {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  }

  [[nodiscard]] std::int64_t Now() const { return WallNow() + ahead_seconds; }

  [[nodiscard]] std::optional<std::int64_t> WallTimeOf(std::optional<std::int64_t> due) const {
    return due.has_value() ? std::optional<std::int64_t>(*due - ahead_seconds) : std::nullopt;
  }
};

}
