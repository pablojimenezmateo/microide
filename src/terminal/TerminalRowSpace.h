#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "terminal/TerminalHostHistory.h"

namespace microide::terminal {

class TerminalSession;

struct TerminalRowSpaceChange {
  std::span<const TerminalHostHistory::RowShift> shifts;
  std::uint64_t trim_base = 0;
  std::uint64_t rows_restored = 0;
  std::uint64_t rows_trimmed = 0;
  bool screen_switched = false;

  std::size_t MapRow(std::size_t row) const;
  std::size_t MapTopRow(std::size_t row) const;
};

class TerminalRowSpace {
 public:
  TerminalRowSpace() { shifts_.reserve(TerminalHostHistory::kMaxRowShifts); }
  TerminalRowSpaceChange Observe(const TerminalSession& session);
  void Restart();

 private:
  std::uint64_t trim_total_ = 0;
  std::uint64_t shift_sequence_ = 0;
  bool alternate_screen_ = false;
  std::vector<TerminalHostHistory::RowShift> shifts_;
};

}
