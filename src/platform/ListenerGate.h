#pragma once

#include <poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>

namespace microide::platform {

class ListenerGate {
 public:
  static constexpr int kRetryMs = 250;

  explicit ListenerGate(int listen_fd) : listen_fd_(listen_fd) {}

  pollfd Watched() const { return pollfd{out_of_resources_ ? -1 : listen_fd_, POLLIN, 0}; }
  int TimeoutMs(int wanted) const {
    if (!out_of_resources_) {
      return wanted;
    }
    return wanted < 0 ? kRetryMs : std::min(wanted, kRetryMs);
  }

  template <typename OnClient>
  void AcceptWaiting(OnClient&& on_client) {
    out_of_resources_ = false;
    for (;;) {
      const int client = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
      if (client >= 0) {
        on_client(client);
        continue;
      }
      if (errno == EINTR || errno == ECONNABORTED) {
        continue;
      }
      out_of_resources_ = errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM;
      return;
    }
  }
  bool out_of_resources() const { return out_of_resources_; }

 private:
  int listen_fd_;
  bool out_of_resources_ = false;
};

}
