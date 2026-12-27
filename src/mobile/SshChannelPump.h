#pragma once

#include <libssh/callbacks.h>
#include <libssh/libssh.h>

#include <atomic>
#include <functional>
#include <string>
#include <thread>

#include "project/remote/RemoteStreamLink.h"
#include "util/PosixFd.h"

namespace microide::mobile {

struct ChannelPump {
  ssh_session session = nullptr;
  ssh_channel channel = nullptr;
  int local_fd = -1;
  int session_fd = -1;
  util::UniqueFd wake;
  std::atomic<bool> stop{false};
  bool local_open = true;
  bool channel_closed = false;
  project::remote::StreamExit exit;
  std::string stderr_tail;
  ssh_channel_callbacks_struct callbacks{};
  std::thread thread;
};

void SetTimeout(ssh_session session, long seconds, long microseconds);

[[nodiscard]] bool PreparePump(ChannelPump& pump, ssh_session session, ssh_channel channel, int local_fd);
void StartPump(ChannelPump& pump, std::function<void()> finished = {});
void StopPump(ChannelPump& pump);

}
