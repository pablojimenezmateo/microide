#pragma once

#include <cstdint>

#include "util/PerformanceCounters.h"

namespace microide::tests {

class CounterDelta {
 public:
  explicit CounterDelta(util::PerfCounterId id) : id_(id), start_(util::ReadPerformanceCounter(id)) {}

  [[nodiscard]] std::uint64_t operator()() const { return util::ReadPerformanceCounter(id_) - start_; }

 private:
  util::PerfCounterId id_;
  std::uint64_t start_;
};

}
