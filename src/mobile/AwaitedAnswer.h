#pragma once

#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

#include "mobile/CancelSignal.h"
#include "util/Poll.h"
#include "util/PosixFd.h"

namespace microide::mobile {

template <typename Value>
class AwaitedAnswer {
 public:
  [[nodiscard]] bool armed() const { return readable_once_given_.IsValid(); }

  void Give(Value value) {
    const std::lock_guard lock(mutex_);
    value_ = std::move(value);
    const std::uint64_t one = 1;
    (void)!::write(readable_once_given_.Get(), &one, sizeof one);
  }

  [[nodiscard]] std::optional<Value> Await(const CancelSignal& cancelled,
                                           std::chrono::steady_clock::time_point deadline) {
    pollfd watched[2] = {{.fd = readable_once_given_.Get(), .events = POLLIN, .revents = 0},
                         {.fd = cancelled.fd(), .events = POLLIN, .revents = 0}};
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    (void)util::PollThroughSignals(watched, static_cast<int>(std::max<std::int64_t>(0, left.count())));
    const std::lock_guard lock(mutex_);
    return std::exchange(value_, std::nullopt);
  }

 private:
  std::mutex mutex_;
  std::optional<Value> value_;
  util::UniqueFd readable_once_given_{::eventfd(0, EFD_CLOEXEC)};
};

}
