#pragma once

#include <poll.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <span>

namespace microide::util {

inline int PollThroughSignals(std::span<pollfd> fds, int timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  int ready = ::poll(fds.data(), fds.size(), timeout_ms);
  while (ready < 0 && errno == EINTR) {
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    ready = ::poll(fds.data(), fds.size(),
                   timeout_ms < 0 ? -1 : static_cast<int>(std::max<std::int64_t>(0, left.count())));
  }
  return ready;
}

}
