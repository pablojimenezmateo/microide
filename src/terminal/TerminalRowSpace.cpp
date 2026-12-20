#include "terminal/TerminalRowSpace.h"

#include "terminal/TerminalSession.h"

namespace microide::terminal {

namespace {

std::size_t Trimmed(std::size_t row, std::uint64_t trimmed) {
  return static_cast<std::uint64_t>(row) > trimmed ? row - static_cast<std::size_t>(trimmed) : 0;
}

std::size_t AfterTrims(std::size_t row, const TerminalRowSpaceChange& change) {
  if (change.rows_restored > 0) {
    return row + static_cast<std::size_t>(change.rows_restored);
  }
  return Trimmed(row, change.rows_trimmed);
}

}

std::size_t TerminalRowSpaceChange::MapRow(std::size_t row) const {
  for (const TerminalHostHistory::RowShift& shift : shifts) {
    if (trim_base + row > shift.after_row) {
      row += static_cast<std::size_t>(shift.added);
    }
  }
  return AfterTrims(row, *this);
}

std::size_t TerminalRowSpaceChange::MapTopRow(std::size_t row) const {
  return row == 0 ? AfterTrims(row, *this) : MapRow(row);
}

TerminalRowSpaceChange TerminalRowSpace::Observe(const TerminalSession& session) {
  TerminalRowSpaceChange change;
  if (const bool alternate = session.using_alternate_screen(); alternate != alternate_screen_) {
    alternate_screen_ = alternate;
    change.screen_switched = true;
  }
  change.trim_base = trim_total_;
  shifts_.clear();
  if (const std::uint64_t sequence = session.RowShiftSequence(); sequence != shift_sequence_) {
    if (!session.RowShiftsSince(shift_sequence_, shifts_)) {
      shifts_.clear();
    }
    shift_sequence_ = sequence;
  }
  change.shifts = shifts_;
  const std::uint64_t total = session.ScrollbackTrimTotal();
  if (total < trim_total_) {
    change.rows_restored = trim_total_ - total;
  } else {
    change.rows_trimmed = total - trim_total_;
  }
  trim_total_ = total;
  return change;
}

void TerminalRowSpace::Restart() {
  trim_total_ = 0;
  shift_sequence_ = 0;
}

}
