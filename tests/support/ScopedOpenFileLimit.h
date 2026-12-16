#pragma once

#include <sys/resource.h>

#include "platform/OpenFileLimit.h"

namespace microide::tests {

class ScopedOpenFileLimit {
 public:
  explicit ScopedOpenFileLimit(rlim_t soft) {
    getrlimit(RLIMIT_NOFILE, &saved_);
    saved_inherited_ = platform::open_file_limit_detail::inherited_soft;
    platform::open_file_limit_detail::inherited_soft = RLIM_INFINITY;
    rlimit lowered = saved_;
    lowered.rlim_cur = soft;
    setrlimit(RLIMIT_NOFILE, &lowered);
  }
  ~ScopedOpenFileLimit() {
    setrlimit(RLIMIT_NOFILE, &saved_);
    platform::open_file_limit_detail::inherited_soft = saved_inherited_;
  }
  ScopedOpenFileLimit(const ScopedOpenFileLimit&) = delete;
  ScopedOpenFileLimit& operator=(const ScopedOpenFileLimit&) = delete;

 private:
  rlimit saved_{};
  rlim_t saved_inherited_ = RLIM_INFINITY;
};

}
