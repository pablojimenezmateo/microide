#include "terminal/TerminalSession.h"

#include <algorithm>
#include <atomic>

#include "terminal/TerminalSearch.h"

namespace microide::terminal {

std::uint64_t NextTerminalRowsId() {
  static std::atomic<std::uint64_t> next{0};
  return next.fetch_add(1, std::memory_order_relaxed) + 1;
}

TerminalSearchScan TerminalSession::FindMatches(const TerminalSearchQuery& query,
                                                const TerminalSearchPosition& scanned,
                                                const std::size_t max_matches,
                                                TerminalSearchScratch& scratch,
                                                std::vector<TerminalSearchMatch>& matches) const {
  std::scoped_lock lock(mutex_);
  TerminalSearchScan scan;
  scan.line_count = lines_.size();
  scan.position = {.rows_id = rows_id_,
                   .row_shift_sequence = host_.history.row_shift_sequence,
                   .trim_total = scrollback_trims_.total,
                   .settled_row_end = PrimaryScreenTopLocked()};
  scan.full_rescan = scanned.rows_id != rows_id_ ||
                     scanned.row_shift_sequence != scan.position.row_shift_sequence ||
                     scanned.trim_total > scrollback_trims_.total;
  std::size_t start_row = 0;
  if (scan.full_rescan) {
    matches.clear();
  } else {
    scan.rows_trimmed = static_cast<std::size_t>(scrollback_trims_.total - scanned.trim_total);
    const std::size_t settled = std::max(scanned.settled_row_end, scan.rows_trimmed) - scan.rows_trimmed;
    start_row = std::min(settled, scan.position.settled_row_end);
    std::erase_if(matches, [&](const TerminalSearchMatch& match) {
      return match.row < scan.rows_trimmed || match.row - scan.rows_trimmed >= start_row;
    });
    for (TerminalSearchMatch& match : matches) {
      match.row -= scan.rows_trimmed;
    }
  }
  if (query.empty() || max_matches == 0) {
    return scan;
  }
  for (std::size_t row = start_row; row < lines_.size(); ++row) {
    if (!FindTerminalLineMatches(lines_[row], query, row, max_matches, scratch, matches)) {
      scan.truncated = true;
      scan.position.settled_row_end = std::min(scan.position.settled_row_end, row);
      break;
    }
  }
  return scan;
}

}
