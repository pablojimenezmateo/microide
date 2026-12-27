#pragma once

#include "project/remote/HeldDeletes.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>

namespace microide::tests {

struct HoldClock {
  std::shared_ptr<std::atomic<std::int64_t>> seconds = std::make_shared<std::atomic<std::int64_t>>(3600);

  [[nodiscard]] std::function<project::remote::HeldDeletes::TimePoint()> Reader() const {
    return [seconds = seconds] {
      return project::remote::HeldDeletes::TimePoint{} + std::chrono::seconds(seconds->load());
    };
  }
  void Advance(std::chrono::seconds by) const { seconds->fetch_add(by.count()); }
};

}
