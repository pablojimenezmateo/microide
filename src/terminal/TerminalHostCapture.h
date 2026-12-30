#pragma once

#include "terminal/TerminalHostWire.h"

#include <cstdint>
#include <vector>

namespace microide::terminal {

struct TerminalHostCapture {
  TerminalHostFrame header;
  std::uint64_t first_line = 0;
  std::uint64_t scrollback_clears = 0;
  std::uint64_t scrollback_cleared_before = 0;
  std::vector<TerminalLine> lines;
  std::uint64_t generation = 0;
  std::uint64_t output_count = 0;
  std::uint64_t program_status_generation = 0;
};

}
