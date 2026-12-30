#pragma once

#include <atomic>

#include "util/WakePipe.h"

namespace microide::platform {

class RunCancellation {
 public:
  void Cancel() {
    cancelled_.store(true, std::memory_order_release);
    wake_.Wake();
  }

  void Rearm() {
    cancelled_.store(false, std::memory_order_release);
    wake_.Drain();
  }

  [[nodiscard]] bool cancelled() const { return cancelled_.load(std::memory_order_acquire); }

  [[nodiscard]] int ReadableOnceCancelled() {
    wake_.Open();
    return wake_.read_fd();
  }

 private:
  std::atomic<bool> cancelled_{false};
  util::WakePipe wake_;
};

}
