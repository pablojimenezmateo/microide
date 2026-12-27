#include "mobile/SshChannelPump.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <poll.h>
#include <utility>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

namespace microide::mobile {

namespace {

constexpr long kStalledWriteSeconds = 15;
constexpr std::size_t kStderrTailBytes = 4096;

bool SendAll(int fd, const char* data, std::size_t size) {
  while (size > 0) {
    const ssize_t n = ::send(fd, data, size, MSG_NOSIGNAL);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return false;
    }
    data += n;
    size -= static_cast<std::size_t>(n);
  }
  return true;
}

int OnChannelData(ssh_session, ssh_channel, void* data, std::uint32_t length, int is_stderr, void* userdata) {
  auto* pump = static_cast<ChannelPump*>(userdata);
  const auto* bytes = static_cast<const char*>(data);
  if (is_stderr != 0) {
    pump->stderr_tail.append(bytes, length);
    if (pump->stderr_tail.size() > kStderrTailBytes) {
      pump->stderr_tail.erase(0, pump->stderr_tail.size() - kStderrTailBytes);
    }
    return static_cast<int>(length);
  }
  if (!SendAll(pump->local_fd, bytes, length)) {
    pump->stop = true;
  }
  return static_cast<int>(length);
}

void OnChannelEof(ssh_session, ssh_channel, void* userdata) {
  ::shutdown(static_cast<ChannelPump*>(userdata)->local_fd, SHUT_WR);
}

void OnChannelClose(ssh_session, ssh_channel, void* userdata) {
  static_cast<ChannelPump*>(userdata)->channel_closed = true;
}

void OnExitStatus(ssh_session, ssh_channel, int status, void* userdata) {
  auto* pump = static_cast<ChannelPump*>(userdata);
  pump->exit.known = true;
  pump->exit.code = static_cast<std::uint32_t>(status);
}

void OnExitSignal(ssh_session, ssh_channel, const char* signal, int, const char*, const char*, void* userdata) {
  auto* pump = static_cast<ChannelPump*>(userdata);
  pump->exit.known = true;
  pump->exit.signal = signal != nullptr ? signal : "";
}

int OnLocalReadable(socket_t fd, int, void* userdata) {
  auto* pump = static_cast<ChannelPump*>(userdata);
  char buffer[32768];
  const ssize_t n = ::read(fd, buffer, sizeof buffer);
  if (n > 0) {
    if (ssh_channel_write(pump->channel, buffer, static_cast<std::uint32_t>(n)) != n) {
      pump->stop = true;
    }
    return 0;
  }
  if (n < 0 && errno == EINTR) {
    return 0;
  }
  pump->local_open = false;
  ssh_channel_send_eof(pump->channel);
  return 0;
}

int OnWake(socket_t fd, int, void*) {
  std::uint64_t count = 0;
  (void)!::read(fd, &count, sizeof count);
  return 0;
}

bool SessionEnded(ssh_session session) { return (ssh_get_status(session) & (SSH_CLOSED | SSH_CLOSED_ERROR)) != 0; }

void RunChannelPump(ChannelPump& pump) {
  ssh_event event = ssh_event_new();
  ssh_event_add_session(event, pump.session);
  ssh_event_add_fd(event, pump.local_fd, POLLIN, OnLocalReadable, &pump);
  ssh_event_add_fd(event, pump.wake.Get(), POLLIN, OnWake, &pump);
  bool watching_local = true;
  while (!pump.stop && !pump.channel_closed && !SessionEnded(pump.session)) {
    if (watching_local && !pump.local_open) {
      ssh_event_remove_fd(event, pump.local_fd);
      watching_local = false;
    }
    if (ssh_event_dopoll(event, -1) == SSH_ERROR) {
      break;
    }
  }
  if (watching_local) {
    ssh_event_remove_fd(event, pump.local_fd);
  }
  ssh_event_remove_fd(event, pump.wake.Get());
  ssh_event_remove_session(event, pump.session);
  ssh_event_free(event);
  ::shutdown(pump.local_fd, SHUT_RDWR);
}

}

void SetTimeout(ssh_session session, long seconds, long microseconds) {
  ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &seconds);
  ssh_options_set(session, SSH_OPTIONS_TIMEOUT_USEC, &microseconds);
}

bool PreparePump(ChannelPump& pump, ssh_session session, ssh_channel channel, int local_fd) {
  pump.session = session;
  pump.channel = channel;
  pump.local_fd = local_fd;
  pump.session_fd = ssh_get_fd(session);
  pump.wake = util::UniqueFd(::eventfd(0, EFD_CLOEXEC));
  if (!pump.wake.IsValid()) {
    return false;
  }
  pump.callbacks.userdata = &pump;
  pump.callbacks.channel_data_function = OnChannelData;
  pump.callbacks.channel_eof_function = OnChannelEof;
  pump.callbacks.channel_close_function = OnChannelClose;
  pump.callbacks.channel_exit_status_function = OnExitStatus;
  pump.callbacks.channel_exit_signal_function = OnExitSignal;
  ssh_callbacks_init(&pump.callbacks);
  ssh_set_channel_callbacks(channel, &pump.callbacks);
  return true;
}

void StartPump(ChannelPump& pump, std::function<void()> finished) {
  SetTimeout(pump.session, kStalledWriteSeconds, 0);
  pump.thread = std::thread([&pump, finished = std::move(finished)] {
    RunChannelPump(pump);
    if (finished) {
      finished();
    }
  });
}

void StopPump(ChannelPump& pump) {
  pump.stop = true;
  if (pump.wake.IsValid()) {
    const std::uint64_t one = 1;
    (void)!::write(pump.wake.Get(), &one, sizeof one);
  }
  if (pump.local_fd >= 0) {
    ::shutdown(pump.local_fd, SHUT_RDWR);
  }
  if (pump.session_fd >= 0) {
    ::shutdown(pump.session_fd, SHUT_RDWR);
  }
  if (pump.thread.joinable()) {
    pump.thread.join();
  }
  if (pump.channel != nullptr) {
    ssh_channel_free(pump.channel);
    pump.channel = nullptr;
  }
}

}
