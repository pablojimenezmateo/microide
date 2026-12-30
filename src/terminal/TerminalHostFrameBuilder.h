#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "terminal/TerminalHostWire.h"
#include "terminal/TerminalSession.h"

namespace microide::terminal {

class TerminalHostFrameBuilder {
 public:
  void Reset();
  void Resume(std::uint64_t screen_top, bool alternate);
  void set_drops_past_scrollback(bool drops) { drops_past_scrollback_ = drops; }

  std::uint64_t capture_from() const { return reset_ ? 0 : primary_top_; }
  std::size_t capture_lines_before_screen(std::size_t prefetch) const {
    return reset_ ? prefetch : std::numeric_limits<std::size_t>::max();
  }

  std::size_t Build(const TerminalSession::HostCapture& capture,
                    std::size_t scrollback_budget_bytes, TerminalHostFrame& frame);

  bool UpToDate(const TerminalSession::HostCapture& capture) const;
  std::uint64_t program_status_generation() const { return program_status_generation_; }

  static std::size_t EstimateLineBytes(const TerminalLine& line);

 private:
  bool reset_ = true;
  bool ClearedSinceLastFrame(const TerminalSession::HostCapture& capture) const;

  std::optional<std::uint64_t> scrollback_clears_ = 0;
  bool drops_past_scrollback_ = false;
  bool alternate_ = false;
  std::uint64_t primary_top_ = 0;
  std::uint64_t shadow_top_ = 0;
  std::vector<TerminalLine> shadow_;
  std::uint64_t generation_ = 0;
  std::string title_;
  std::string working_directory_;
  std::uint32_t exit_code_ = 0;
  std::uint64_t program_status_generation_ = 0;
};

}
