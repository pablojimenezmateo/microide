#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "terminal/TerminalCell.h"
#include "terminal/TerminalHostChannel.h"
#include "terminal/TerminalHostHistory.h"
#include "terminal/TerminalHostWire.h"

namespace microide::terminal {

struct TerminalHostRequests {
  std::optional<std::string> open_url;
  std::optional<TerminalHostEdit> edit;
};

struct TerminalHostOutage {
  std::chrono::steady_clock::time_point lost_at;
  std::chrono::steady_clock::time_point last_heard;
  std::optional<std::chrono::steady_clock::time_point> link_back_at;
  std::string cause;
  bool typed = false;
  bool typing_off_noted = false;
  bool typing_off_pending = false;
  bool detached_seen = false;
};

struct HostStatus {
  bool link_down = false;
  bool detached = false;
  bool shell_exited = false;
  bool shell_returns_with_link = false;
  std::optional<std::chrono::milliseconds> detach_in;
};

struct HostOutageNews {
  bool detached = false;
  bool typing_off = false;
  std::string host;
};

inline constexpr std::chrono::milliseconds kHostDetachGrace{2000};

struct TerminalHostReplay {
  enum class State : std::uint8_t { None, Awaiting, Applied };
  State state = State::None;
  std::uint64_t before = 0;
  std::uint64_t after = 0;
};

struct TerminalHostMode {
  std::shared_ptr<TerminalHostChannel> channel;
  std::uint64_t next_input_seq = 1;
  std::uint64_t screen_top = 0;
  std::size_t screen_lines = 0;
  bool alternate = false;
  bool mirrored = false;
  std::optional<std::deque<TerminalLine>> primary_stash;
  std::size_t primary_stash_screen_lines = 0;
  TerminalHostHistory history;

  struct PendingStart {
    std::filesystem::path working_directory;
    std::string command;
    std::vector<std::string> shell_argv;
    HostIdentity attach;
  };
  std::optional<PendingStart> pending;
  HostIdentity detached_identity;
  bool link_down = false;
  std::optional<TerminalHostOutage> outage;
  std::chrono::milliseconds detach_grace = kHostDetachGrace;
  TerminalHostRequests requests;
  bool announce_reattach = false;
  TerminalHostReplay replay;
};

}
