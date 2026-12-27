#pragma once

#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

namespace microide::platform {

inline int OpenPidFd([[maybe_unused]] pid_t pid) {
#if defined(SYS_pidfd_open)
  return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0u));
#else
  return -1;
#endif
}

}
