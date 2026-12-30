#include "terminal/TerminalSession.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "terminal/TerminalHostScrollback.h"
#include "terminal/TerminalHostStatusLine.h"

namespace microide::terminal {

void TerminalSession::RequestOlderHostHistory() {
  constexpr std::size_t kPageLines = 500;
  std::shared_ptr<TerminalHostChannel> channel;
  std::uint64_t before = 0;
  std::size_t count = 0;
  {
    std::scoped_lock lock(mutex_);
    if (host_.channel == nullptr || !host_.mirrored || use_alternate_screen_ ||
        host_.history.in_flight || host_.history.exhausted || host_.history.first_line == 0) {
      return;
    }
    const std::size_t keep = max_scrollback_lines_ + host_.screen_lines;
    if (lines_.size() >= keep) {
      return;
    }
    count = std::min(kPageLines, keep - lines_.size());
    before = host_.history.first_line;
    channel = host_.channel;
    host_.history.in_flight = true;
  }
  const bool sent = channel->FetchHistory(
      before, count, [this](std::uint64_t first, HostHistoryPage page) {
        PrependHostHistory(first, std::move(page));
      });
  if (!sent) {
    std::scoped_lock lock(mutex_);
    host_.history.in_flight = false;
  }
}

void TerminalSession::PrependHostHistory(std::uint64_t first, HostHistoryPage page) {
  {
    std::scoped_lock lock(mutex_);
    host_.history.in_flight = false;
    if (!page.has_value()) {
      return;
    }
    std::vector<TerminalLine>& lines = *page;
    if (lines.empty()) {
      host_.history.exhausted = true;
      return;
    }
    if (use_alternate_screen_ || first + lines.size() != host_.history.first_line ||
        lines.size() > scrollback_trims_.total) {
      return;
    }
    const std::size_t count = lines.size();
    lines_.insert(lines_.begin(), std::make_move_iterator(lines.begin()),
                  std::make_move_iterator(lines.end()));
    scrollback_trims_.total -= count;
    cursor_row_ += count;
    host_.history.first_line = first;
    AdvanceSnapshotGenerationLocked();
  }
  PushWakeEvent();
}

void TerminalSession::RequestHostGapFill(std::size_t first_row, std::size_t rows) {
  constexpr std::size_t kPageLines = 500;
  std::shared_ptr<TerminalHostChannel> channel;
  std::uint64_t gap_id = 0;
  std::uint64_t before = 0;
  std::size_t count = 0;
  {
    std::scoped_lock lock(mutex_);
    if (host_.channel == nullptr || !host_.mirrored || use_alternate_screen_) {
      return;
    }
    const std::uint64_t first = scrollback_trims_.total + first_row;
    const std::uint64_t end = first + rows;
    for (TerminalHostHistory::Gap& gap : host_.history.gaps) {
      if (gap.row >= end) {
        break;
      }
      if (gap.row < first || gap.count == 0 || gap.unfillable) {
        continue;
      }
      if (gap.fill_in_flight) {
        return;
      }
      before = host_.history.HostIndexOfRow(gap.row, scrollback_trims_.total) + gap.count;
      count = static_cast<std::size_t>(std::min<std::uint64_t>(gap.count, kPageLines));
      gap.fill_in_flight = true;
      gap_id = gap.id;
      channel = host_.channel;
      break;
    }
  }
  if (channel == nullptr) {
    return;
  }
  const bool sent = channel->FetchHistory(
      before, count, [this, gap_id, before](std::uint64_t first, HostHistoryPage page) {
        FillHostGap(gap_id, before, first, std::move(page));
      });
  if (!sent) {
    std::scoped_lock lock(mutex_);
    for (TerminalHostHistory::Gap& gap : host_.history.gaps) {
      if (gap.id == gap_id) {
        gap.fill_in_flight = false;
      }
    }
  }
}

void TerminalSession::FillHostGap(std::uint64_t gap_id, std::uint64_t before, std::uint64_t first,
                                  HostHistoryPage page) {
  {
    std::scoped_lock lock(mutex_);
    const auto gap_it =
        std::find_if(host_.history.gaps.begin(), host_.history.gaps.end(),
                     [gap_id](const TerminalHostHistory::Gap& gap) { return gap.id == gap_id; });
    if (gap_it == host_.history.gaps.end()) {
      return;
    }
    gap_it->fill_in_flight = false;
    if (!page.has_value()) {
      return;
    }
    std::vector<TerminalLine>& lines = *page;
    if (lines.empty()) {
      gap_it->unfillable = true;
      std::deque<TerminalLine>& primary =
          host_.alternate && host_.primary_stash.has_value() ? *host_.primary_stash : lines_;
      const std::uint64_t row = gap_it->row - scrollback_trims_.total;
      if (row < primary.size()) {
        primary[static_cast<std::size_t>(row)] = MakeStatusLine(GapText(*gap_it), true);
        AdvanceSnapshotGenerationLocked();
      }
    } else {
      const std::uint64_t gap_end =
          host_.history.HostIndexOfRow(gap_it->row, scrollback_trims_.total) + gap_it->count;
      if (use_alternate_screen_ || before != gap_end || first + lines.size() != gap_end ||
          lines.size() > gap_it->count) {
        return;
      }
      const std::size_t at = static_cast<std::size_t>(gap_it->row - scrollback_trims_.total);
      const std::uint64_t gap_row = gap_it->row;
      const std::size_t count = lines.size();
      std::uint64_t added = 0;
      if (count == gap_it->count) {
        lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(at));
        lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(at),
                      std::make_move_iterator(lines.begin()), std::make_move_iterator(lines.end()));
        added = count - 1;
        host_.history.gaps.erase(gap_it);
      } else {
        gap_it->count -= count;
        lines_[at] = MakeStatusLine(GapText(*gap_it), true);
        lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(at + 1),
                      std::make_move_iterator(lines.begin()), std::make_move_iterator(lines.end()));
        added = count;
      }
      for (TerminalHostHistory::Gap& gap : host_.history.gaps) {
        if (gap.row > gap_row) {
          gap.row += added;
        }
      }
      cursor_row_ += added;
      host_.history.RecordRowShift(gap_row, added);
      const std::size_t before_trim = lines_.size();
      TrimHostScrollback(lines_, scrollback_trims_.total, host_, max_scrollback_lines_);
      cursor_row_ -= before_trim - lines_.size();
      AdvanceSnapshotGenerationLocked();
    }
  }
  PushWakeEvent();
}

std::uint64_t TerminalSession::RowShiftSequence() const {
  std::scoped_lock lock(mutex_);
  return host_.history.row_shift_sequence;
}

bool TerminalSession::RowShiftsSince(std::uint64_t sequence,
                                     std::vector<TerminalHostHistory::RowShift>& out) const {
  std::scoped_lock lock(mutex_);
  out.clear();
  const std::uint64_t held_from = host_.history.row_shift_sequence - host_.history.row_shifts.size();
  if (sequence < held_from) {
    return false;
  }
  for (std::uint64_t i = sequence - held_from; i < host_.history.row_shifts.size(); ++i) {
    out.push_back(host_.history.row_shifts[static_cast<std::size_t>(i)]);
  }
  return true;
}

std::uint64_t TerminalSession::CaptureHostHistory(std::uint64_t before, std::size_t count,
                                                  std::vector<TerminalLine>& out) const {
  std::scoped_lock lock(mutex_);
  out.clear();
  const std::deque<TerminalLine>& primary = use_alternate_screen_ ? primary_screen_.lines : lines_;
  const std::uint64_t held_end = scrollback_trims_.total + primary.size();
  const std::uint64_t end = std::min(before, held_end);
  if (end <= scrollback_trims_.total) {
    return end;
  }
  const std::uint64_t first =
      std::max<std::uint64_t>(scrollback_trims_.total, end > count ? end - count : 0);
  out.reserve(static_cast<std::size_t>(end - first));
  for (std::uint64_t absolute = first; absolute < end; ++absolute) {
    TerminalLine& line = out.emplace_back(primary[static_cast<std::size_t>(absolute - scrollback_trims_.total)]);
    for (TerminalCell& cell : line.cells) {
      cell.extra = 0;
    }
  }
  return first;
}

void TerminalSession::CaptureForHost(std::uint64_t from, std::size_t max_lines_before_screen,
                                     std::uint64_t known_program_status_generation, HostCapture& out) {
  std::scoped_lock lock(mutex_);
  TerminalHostFrame& header = out.header;
  header.rows = static_cast<std::uint32_t>(std::max<std::size_t>(1, rows_));
  header.columns = static_cast<std::uint32_t>(std::max<std::size_t>(1, columns_));
  header.flags = 0;
  const auto flag = [&](std::uint16_t bit, bool on) {
    if (on) {
      header.flags |= bit;
    }
  };
  flag(TerminalHostFrame::kAlternateScreen, use_alternate_screen_);
  flag(TerminalHostFrame::kCursorVisible, cursor_visible_);
  flag(TerminalHostFrame::kReverseVideo, screen_reverse_video_);
  flag(TerminalHostFrame::kCursorBlinking, cursor_blinking_);
  flag(TerminalHostFrame::kMouseNormal, mouse_.normal);
  flag(TerminalHostFrame::kMouseDrag, mouse_.drag);
  flag(TerminalHostFrame::kMouseAny, mouse_.any);
  header.flags |= TerminalHostFrame::PointerShapeFlags(mouse_.pointer_shape);
  flag(TerminalHostFrame::kFocusEvents, focus_event_mode_);
  flag(TerminalHostFrame::kRunning, running_);
  flag(TerminalHostFrame::kBell, pending_host_bell_);
  pending_host_bell_ = false;
  header.cursor_shape = cursor_shape_;

  const std::size_t screen_row = PrimaryScreenTopLocked();
  const std::uint64_t screen_top = use_alternate_screen_ ? 0 : scrollback_trims_.total + screen_row;
  header.screen_top = screen_top;
  header.cursor_row = static_cast<std::uint32_t>(std::min<std::size_t>(
      cursor_row_ >= screen_row ? cursor_row_ - screen_row : 0, header.rows - 1));
  header.cursor_column =
      static_cast<std::uint32_t>(std::min<std::size_t>(cursor_column_, header.columns - 1));
  header.title = program_title_;
  header.exit_code = static_cast<std::uint32_t>(failed_exit_code_);
  header.working_directory = reported_working_directory_.string();
  header.clipboard = std::move(pending_clipboard_text_);
  pending_clipboard_text_.reset();
  header.notification.reset();
  if (pending_notification_) {
    header.notification = TerminalHostNotification{.title = std::move(pending_notification_->title),
                                                   .body = std::move(pending_notification_->body)};
    pending_notification_.reset();
  }
  header.program_status = program_status_.ChangedSince(known_program_status_generation, out.program_status_generation);

  out.scrollback_clears = scrollback_trims_.clears;
  out.scrollback_cleared_before = scrollback_trims_.cleared_before;
  std::uint64_t first = use_alternate_screen_ ? 0 : std::max(from, scrollback_trims_.total);
  if (!use_alternate_screen_ && screen_top - std::min(first, screen_top) > max_lines_before_screen) {
    first = screen_top - max_lines_before_screen;
  }
  first = std::min(first, screen_top);
  const std::size_t begin = use_alternate_screen_
                                ? 0
                                : static_cast<std::size_t>(first - scrollback_trims_.total);
  out.first_line = first;
  out.lines.resize(lines_.size() - begin);
  for (std::size_t i = begin; i < lines_.size(); ++i) {
    TerminalLine& dest = out.lines[i - begin];
    dest.cells.assign(lines_[i].cells.begin(), lines_[i].cells.end());
    dest.wrapped_from_previous = lines_[i].wrapped_from_previous;
  }
  out.generation = snapshot_generation_.value();
  out.output_count = output_count_;

  header.extras.clear();
  if (extras_.size() != 0) {
    std::vector<bool> seen(TerminalCellExtraTable::kMaxEntries + 1, false);
    for (const TerminalLine& line : out.lines) {
      for (const TerminalCell& cell : line.cells) {
        if (cell.extra != 0 && !seen[cell.extra]) {
          seen[cell.extra] = true;
          header.extras.push_back(TerminalHostCellExtra{.id = cell.extra,
                                                        .uri = std::string(extras_.Uri(cell.extra)),
                                                        .underline_color = extras_.UnderlineColor(cell.extra)});
        }
      }
    }
    std::ranges::sort(header.extras, {}, &TerminalHostCellExtra::id);
  }
}

}
