#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>

#include "terminal/TerminalHostHistory.h"
#include "terminal/TerminalHostMode.h"

namespace microide::terminal {

inline void DropHostRows(std::deque<TerminalLine>& lines, std::uint64_t& trim_total,
                  TerminalHostHistory& history, std::size_t rows) {
  lines.erase(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(rows));
  trim_total += rows;
  std::uint64_t host_lines = rows;
  std::erase_if(history.gaps, [&](const TerminalHostHistory::Gap& gap) {
    if (gap.row >= trim_total) {
      return false;
    }
    host_lines = host_lines + gap.count - 1;
    return true;
  });
  history.first_line += host_lines;
}

inline void TrimHostScrollback(std::deque<TerminalLine>& lines, std::uint64_t& trim_total,
                        TerminalHostMode& host, std::size_t max_scrollback_lines) {
  const std::size_t keep = max_scrollback_lines + host.screen_lines;
  if (lines.size() > keep + keep / 4) {
    DropHostRows(lines, trim_total, host.history, lines.size() - keep);
  }
}

}
