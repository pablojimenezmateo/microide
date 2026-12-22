#include "platform/WallClockAlarm.h"

#include <array>
#include <cerrno>
#include <cstdint>
#include <ctime>
#include <utility>

#include "util/ThreadName.h"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

namespace microide::platform {

WallClockAlarm::WallClockAlarm(std::function<void()> on_due) : on_due_(std::move(on_due)) {}

WallClockAlarm::~WallClockAlarm() {
  if (!thread_.joinable()) {
    return;
  }
  const std::uint64_t one = 1;
  (void)!::write(stop_.Get(), &one, sizeof(one));
  thread_.join();
}

bool WallClockAlarm::Start() {
  util::UniqueFd timer(::timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK));
  util::UniqueFd stop(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
  if (!timer.IsValid() || !stop.IsValid()) {
    return false;
  }
  timer_ = std::move(timer);
  stop_ = std::move(stop);
  thread_ = std::thread([this] { Run(); });
  return true;
}

bool WallClockAlarm::Arm(std::optional<std::int64_t> due_unix_seconds) {
  if (!due_unix_seconds) {
    if (!thread_.joinable()) {
      return true;
    }
    const itimerspec disarmed{};
    return ::timerfd_settime(timer_.Get(), TFD_TIMER_ABSTIME, &disarmed, nullptr) == 0;
  }
  if (!thread_.joinable() && !Start()) {
    return false;
  }
  itimerspec spec{};
  spec.it_value.tv_sec = static_cast<std::time_t>(*due_unix_seconds > 0 ? *due_unix_seconds : 1);
  return ::timerfd_settime(timer_.Get(), TFD_TIMER_ABSTIME, &spec, nullptr) == 0;
}

void WallClockAlarm::Run() {
  util::NameCurrentThread("note-alarm");
  std::array<pollfd, 2> fds{{{timer_.Get(), POLLIN, 0}, {stop_.Get(), POLLIN, 0}}};
  while (true) {
    if (::poll(fds.data(), fds.size(), -1) < 0) {
      if (errno == EINTR) {
        continue;
      }
      return;
    }
    if ((fds[1].revents & POLLIN) != 0) {
      return;
    }
    if ((fds[0].revents & POLLIN) == 0) {
      continue;
    }
    std::uint64_t expirations = 0;
    if (::read(timer_.Get(), &expirations, sizeof(expirations)) == static_cast<ssize_t>(sizeof(expirations))) {
      on_due_();
    }
  }
}

}
