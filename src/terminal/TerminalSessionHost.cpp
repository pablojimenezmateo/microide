#include "terminal/TerminalSession.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <ranges>
#include <utility>
#include <vector>

#include "platform/ProcessLauncher.h"
#include "terminal/TerminalHostScrollback.h"
#include "terminal/TerminalHostStatusLine.h"
#include "terminal/TerminalInternalConstants.h"
#include "util/StringUtil.h"

namespace microide::terminal {

std::string GapText(const TerminalHostHistory::Gap& gap) {
  const std::string_view why =
      gap.unfillable ? " lost: output outran the connection" : " not received yet";
  return "\xe2\x8b\xaf " + std::to_string(gap.count) + (gap.count == 1 ? " line" : " lines") +
         std::string(why) + " \xe2\x8b\xaf";
}

TerminalLine MakeStatusLine(std::string_view text, bool dim) {
  TerminalLine line;
  TerminalStyle style;
  style.set(cell_attr::kDim, dim);
  for (std::size_t at = 0; at < text.size();) {
    const std::size_t length = std::max<std::size_t>(1, util::Utf8SequenceLength(text, at));
    TerminalCell cell;
    cell.SetUtf8(text.substr(at, length));
    cell.style = style;
    line.cells.push_back(cell);
    at += length;
  }
  return line;
}

namespace {

std::uint64_t ScreenFingerprint(const std::deque<TerminalLine>& lines, const TerminalHostMode& host,
                                std::size_t cursor_row, std::size_t cursor_column) {
  constexpr std::uint64_t kPrime = 1099511628211ULL;
  std::uint64_t hash = 14695981039346656037ULL;
  const auto mix = [&](std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
      hash = (hash ^ ((value >> shift) & 0xffU)) * kPrime;
    }
  };
  const std::size_t screen_from = lines.size() - std::min(host.screen_lines, lines.size());
  mix(host.alternate ? 0 : host.screen_top);
  mix(host.alternate ? 1 : 0);
  mix(cursor_row >= screen_from ? cursor_row - screen_from : 0);
  mix(cursor_column);
  for (std::size_t row = screen_from; row < lines.size(); ++row) {
    const TerminalLine& line = lines[row];
    mix(line.cells.size() | (line.wrapped_from_previous ? std::uint64_t{1} << 63 : 0));
    for (const TerminalCell& cell : line.cells) {
      std::uint64_t bytes = cell.style.attrs;
      for (std::uint8_t i = 0; i < cell.length; ++i) {
        bytes = (bytes << 8) | static_cast<unsigned char>(cell.bytes[i]);
      }
      mix(bytes);
    }
  }
  return hash;
}

std::string OutageDuration(std::chrono::steady_clock::duration gone) {
  const std::int64_t seconds =
      std::max<std::int64_t>(1, std::chrono::duration_cast<std::chrono::seconds>(gone).count());
  if (seconds < 60) {
    return std::to_string(seconds) + " s";
  }
  const std::int64_t minutes = seconds / 60;
  if (minutes < 60) {
    return std::to_string(minutes) + " min" +
           (seconds % 60 != 0 ? " " + std::to_string(seconds % 60) + " s" : std::string());
  }
  return std::to_string(minutes / 60) + " h" +
         (minutes % 60 != 0 ? " " + std::to_string(minutes % 60) + " min" : std::string());
}

std::string OutageText(std::string_view host, const TerminalHostOutage& outage,
                       std::chrono::steady_clock::duration gone) {
  std::string text = "[";
  text += host.empty() ? std::string_view("the host") : host;
  text += " was unreachable for ";
  text += OutageDuration(gone);
  if (!outage.cause.empty()) {
    text += ": ";
    text += outage.cause;
  }
  if (outage.typed) {
    text += "; what you typed meanwhile was not sent";
  }
  text += ']';
  return text;
}

bool HostDetachedAt(const TerminalHostMode& host, std::chrono::steady_clock::time_point now) {
  return host.channel != nullptr && host.link_down &&
         (!host.outage.has_value() || now - host.outage->lost_at >= host.detach_grace);
}

void InsertHostRule(std::deque<TerminalLine>& lines, TerminalHostMode& host,
                    std::uint64_t trim_total, std::size_t& cursor_row, TerminalLine line) {
  const std::size_t at = lines.size() - std::min(host.screen_lines, lines.size());
  if (!host.alternate) {
    host.history.AddGap(trim_total + at, 0);
  }
  lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(at), std::move(line));
  ++cursor_row;
}

bool IsBlankLine(const TerminalLine& line) {
  return std::ranges::all_of(line.cells, [](const TerminalCell& cell) {
    const std::string_view text = cell.DisplayText();
    return text.empty() || text == " ";
  });
}

void EndHostScreen(std::deque<TerminalLine>& lines, TerminalHostMode& host, std::uint64_t trim_total,
                   std::size_t& cursor_row, std::size_t& cursor_column, TerminalLine line) {
  for (; host.screen_lines > 0 && !lines.empty() && IsBlankLine(lines.back()); --host.screen_lines) {
    lines.pop_back();
  }
  if (!host.alternate) {
    host.history.AddGap(trim_total + lines.size(), 0);
  }
  cursor_row = lines.size();
  cursor_column = 0;
  lines.push_back(std::move(line));
  host.screen_lines = 0;
}

void TakeBackHostRows(std::deque<TerminalLine>& lines, TerminalHostHistory& history, std::uint64_t trim_total,
                      std::uint64_t back) {
  std::vector<TerminalLine> rules;
  while (back > 0 && !lines.empty()) {
    const std::uint64_t row = trim_total + lines.size() - 1;
    if (!history.gaps.empty() && history.gaps.back().row == row) {
      TerminalHostHistory::Gap& gap = history.gaps.back();
      if (gap.count == 0) {
        rules.push_back(std::move(lines.back()));
      } else if (gap.count > back) {
        gap.count -= back;
        lines.back() = MakeStatusLine(GapText(gap), true);
        break;
      }
      back -= gap.count;
      history.gaps.pop_back();
    } else {
      --back;
    }
    lines.pop_back();
  }
  for (TerminalLine& rule : rules | std::views::reverse) {
    history.AddGap(trim_total + lines.size(), 0);
    lines.push_back(std::move(rule));
  }
}

std::deque<TerminalLine> TakeClientWrittenRows(std::deque<TerminalLine>& primary, const TerminalHostHistory& history,
                                               std::uint64_t trim_total) {
  std::deque<TerminalLine> written;
  for (const TerminalHostHistory::Gap& gap : history.gaps) {
    if (gap.count == 0 && gap.row >= trim_total && gap.row - trim_total < primary.size()) {
      written.push_back(std::move(primary[static_cast<std::size_t>(gap.row - trim_total)]));
    }
  }
  return written;
}

void ForgetHostRows(std::deque<TerminalLine>& lines, std::uint64_t& trim_total, TerminalHostMode& host,
                    std::uint64_t first_line) {
  std::deque<TerminalLine> none;
  std::deque<TerminalLine>& primary =
      !host.alternate ? lines : host.primary_stash.has_value() ? *host.primary_stash : none;
  lines = TakeClientWrittenRows(primary, host.history, trim_total);
  host.screen_lines = 0;
  host.primary_stash.reset();
  host.primary_stash_screen_lines = 0;
  host.alternate = false;
  host.screen_top = first_line;
  host.history.gaps.clear();
  host.history.first_line = first_line;
  host.history.exhausted = false;
  trim_total = std::max(trim_total, TerminalHostHistory::kRowBase);
  for (std::size_t row = 0; row < lines.size(); ++row) {
    host.history.AddGap(trim_total + row, 0);
  }
}

void SwitchHostScreen(std::deque<TerminalLine>& lines, TerminalHostMode& host) {
  if (host.alternate) {
    lines = host.primary_stash.has_value() ? std::move(*host.primary_stash) : std::deque<TerminalLine>{};
    host.primary_stash.reset();
    host.screen_lines = host.primary_stash_screen_lines;
  } else {
    host.primary_stash = std::move(lines);
    host.primary_stash_screen_lines = host.screen_lines;
    lines.clear();
    host.screen_lines = 0;
  }
  host.alternate = !host.alternate;
}

void EndHostOutage(std::deque<TerminalLine>& lines, TerminalHostMode& host, std::uint64_t trim_total,
                   std::size_t& cursor_row, std::chrono::steady_clock::time_point now) {
  if (!host.outage.has_value()) {
    return;
  }
  const std::chrono::steady_clock::time_point ended = host.outage->link_back_at.value_or(now);
  if (ended - host.outage->lost_at >= host.detach_grace) {
    const std::string label = host.channel != nullptr ? host.channel->host_label() : std::string();
    InsertHostRule(lines, host, trim_total, cursor_row,
                   MakeStatusLine(OutageText(label, *host.outage, ended - host.outage->last_heard), false));
  }
  host.outage.reset();
}

void NoteLinkBack(TerminalHostMode& host, std::chrono::steady_clock::time_point now) {
  if (!host.outage.has_value()) {
    return;
  }
  if (now - host.outage->lost_at < host.detach_grace) {
    host.outage.reset();
    return;
  }
  host.outage->link_back_at = now;
}

void NoteLinkLost(TerminalHostMode& host, std::chrono::steady_clock::time_point now, std::string_view reason,
                  std::optional<std::chrono::steady_clock::time_point> last_heard) {
  host.link_down = true;
  if (host.outage.has_value() && host.outage->link_back_at.has_value()) {
    host.outage->link_back_at.reset();
    return;
  }
  host.outage = TerminalHostOutage{
      .lost_at = now, .last_heard = std::min(last_heard.value_or(now), now), .cause = std::string(reason)};
}

}

bool WaitsForTheHostsList(const HostAttach& attach) {
  const auto* recorded = std::get_if<RecordedTerminal>(&attach);
  return recorded != nullptr && !recorded->identity.empty();
}

HostIdentity IdentityOf(HostAttach attach) {
  if (auto* recorded = std::get_if<RecordedTerminal>(&attach)) {
    return std::move(recorded->identity);
  }
  if (auto* listed = std::get_if<ListedTerminal>(&attach)) {
    return std::move(listed->identity);
  }
  return {};
}

const HostTerminalSource* HostTerminalsFor(const platform::ProcessLauncher& launcher) {
  return dynamic_cast<const HostTerminalSource*>(&launcher);
}

bool TerminalSession::is_host_terminal() const {
  std::scoped_lock lock(mutex_);
  return host_.channel != nullptr;
}

std::shared_ptr<TerminalHostChannel> TerminalSession::HostChannel() const {
  std::scoped_lock lock(mutex_);
  return host_.channel;
}

bool TerminalSession::StartOnHost(const HostTerminalSource& source,
                                  const std::filesystem::path& working_directory,
                                  std::string_view command, std::vector<std::string> shell_argv,
                                  HostAttach attach) {
  const bool ready = source.Ready() && !WaitsForTheHostsList(attach);
  HostTerminalSource::OpenRequest request{.working_directory = working_directory,
                                          .command = std::string(command),
                                          .shell = std::move(shell_argv),
                                          .attach = IdentityOf(std::move(attach))};
  {
    std::scoped_lock lock(mutex_);
    ReseedForStartLocked(working_directory, std::string(command));
    request.rows = rows_;
    request.columns = columns_;
    request.scrollback_lines = max_scrollback_lines_;
    host_.screen_top = 0;
    host_.screen_lines = lines_.size();
    host_.alternate = false;
    host_.primary_stash.reset();
    host_.primary_stash_screen_lines = 0;
    host_.mirrored = false;
    host_.link_down = false;
    host_.outage.reset();
    host_.next_input_seq = 1;
    host_.replay = request.attach.empty() ? TerminalHostReplay{}
                                          : TerminalHostReplay{.state = TerminalHostReplay::State::Awaiting};
    stop_requested_ = false;
    if (!ready) {
      lines_ = {MakeStatusLine("[waiting for the host connection\xe2\x80\xa6]", false)};
      rows_id_ = NextTerminalRowsId();
      host_.screen_lines = lines_.size();
      cursor_visible_ = false;
      running_ = false;
      host_.pending = TerminalHostMode::PendingStart{.working_directory = std::move(request.working_directory),
                                                     .command = std::move(request.command),
                                                     .shell_argv = std::move(request.shell),
                                                     .attach = std::move(request.attach)};
      AdvanceSnapshotGenerationLocked();
    }
  }
  if (!ready) {
    PushWakeEvent();
    return true;
  }
  std::string error;
  std::shared_ptr<TerminalHostChannel> channel = source.OpenTerminal(std::move(request), *this, &error);
  {
    std::scoped_lock lock(mutex_);
    if (host_.channel != channel) {
      host_.channel = channel;
      running_ = channel != nullptr;
    }
    if (channel == nullptr) {
      start_failure_ = error;
      lines_ = {MakeStatusLine("[could not open a terminal on the host: " + error + "]", false)};
      rows_id_ = NextTerminalRowsId();
      cursor_row_ = 0;
      cursor_column_ = 0;
      host_.screen_lines = lines_.size();
    }
    AdvanceSnapshotGenerationLocked();
  }
  PushWakeEvent();
  return channel != nullptr;
}

void TerminalSession::StopHost(const std::shared_ptr<TerminalHostChannel>& channel) {
  if (channel != nullptr) {
    channel->Leave(HostLeave::EndIfLast);
  }
  std::scoped_lock lock(mutex_);
  if (channel != nullptr) {
    prediction_.WithdrawAndClear(PredictionViewLocked());
    host_.channel.reset();
    host_.primary_stash.reset();
  }
  host_.pending.reset();
  host_.detached_identity = {};
  host_.link_down = false;
  host_.outage.reset();
  host_.announce_reattach = false;
}

bool TerminalSession::host_pending() const {
  std::scoped_lock lock(mutex_);
  return host_.pending.has_value();
}

void TerminalSession::SetPendingStatus(std::string_view text) {
  {
    std::scoped_lock lock(mutex_);
    if (!host_.pending.has_value()) {
      return;
    }
    lines_ = {MakeStatusLine(text, false)};
    rows_id_ = NextTerminalRowsId();
    host_.screen_lines = lines_.size();
    AdvanceSnapshotGenerationLocked();
  }
  PushWakeEvent();
}

bool TerminalSession::StartPendingOnHost(const platform::ProcessLauncher& launcher) {
  std::optional<TerminalHostMode::PendingStart> pending;
  {
    std::scoped_lock lock(mutex_);
    pending.swap(host_.pending);
  }
  const HostTerminalSource* host = HostTerminalsFor(launcher);
  if (!pending.has_value() || host == nullptr) {
    return false;
  }
  Stop();
  return StartOnHost(*host, pending->working_directory, pending->command, std::move(pending->shell_argv),
                     ListedTerminal{std::move(pending->attach)});
}

HostIdentity TerminalSession::host_identity() const {
  std::shared_ptr<TerminalHostChannel> channel;
  {
    std::scoped_lock lock(mutex_);
    if (host_.pending.has_value()) {
      return host_.pending->attach;
    }
    if (host_.channel == nullptr) {
      return host_.detached_identity;
    }
    channel = host_.channel;
  }
  return channel->identity();
}

std::uint64_t TerminalSession::host_screen_fingerprint() const {
  std::scoped_lock lock(mutex_);
  return host_.mirrored ? ScreenFingerprint(lines_, host_, cursor_row_, cursor_column_) : 0;
}

TerminalHostReplay TerminalSession::TakeHostReplay() {
  std::scoped_lock lock(mutex_);
  const TerminalHostReplay replay = host_.replay;
  if (replay.state == TerminalHostReplay::State::Applied) {
    host_.replay = {};
  }
  return replay;
}

std::uint64_t TerminalSession::host_handle() const {
  std::shared_ptr<TerminalHostChannel> channel;
  {
    std::scoped_lock lock(mutex_);
    if (host_.pending.has_value()) {
      return host_.pending->attach.handle;
    }
    if (host_.channel == nullptr) {
      return host_.detached_identity.handle;
    }
    channel = host_.channel;
  }
  return channel->handle();
}

HostReattach TerminalSession::host_reattach() const {
  const std::shared_ptr<TerminalHostChannel> channel = HostChannel();
  return channel != nullptr ? channel->reattach() : HostReattach::None;
}

void TerminalSession::LeaveHost(HostLeave how) {
  const std::shared_ptr<TerminalHostChannel> channel = HostChannel();
  if (channel == nullptr) {
    return;
  }
  HostIdentity identity = how == HostLeave::Detach ? channel->identity() : HostIdentity{};
  channel->Leave(how);
  {
    std::scoped_lock lock(mutex_);
    if (host_.channel != channel) {
      return;
    }
    prediction_.WithdrawAndClear(PredictionViewLocked());
    host_.channel.reset();
    running_ = false;
    host_.detached_identity = std::move(identity);
    AdvanceSnapshotGenerationLocked();
  }
  PushWakeEvent();
}

HostStatus TerminalSession::host_status() const {
  std::scoped_lock lock(mutex_);
  const auto now = std::chrono::steady_clock::now();
  HostStatus status{.link_down = host_.channel != nullptr && host_.link_down,
                    .detached = HostDetachedAt(host_, now),
                    .shell_exited = host_.channel != nullptr && host_.mirrored && !running_ && !host_.link_down,
                    .shell_returns_with_link = host_.channel != nullptr && host_.link_down && host_.outage.has_value()};
  if (status.link_down && !status.detached && host_.outage.has_value()) {
    status.detach_in = std::max(std::chrono::milliseconds(1),
                                std::chrono::ceil<std::chrono::milliseconds>(host_.outage->lost_at +
                                                                            host_.detach_grace - now));
  }
  return status;
}

HostOutageNews TerminalSession::ConsumeHostOutageNews() {
  HostOutageNews news;
  std::shared_ptr<TerminalHostChannel> channel;
  {
    std::scoped_lock lock(mutex_);
    if (!host_.outage.has_value()) {
      return news;
    }
    if (HostDetachedAt(host_, std::chrono::steady_clock::now()) && !host_.outage->detached_seen) {
      host_.outage->detached_seen = true;
      news.detached = true;
    }
    news.typing_off = std::exchange(host_.outage->typing_off_pending, false);
    if (news.typing_off) {
      channel = host_.channel;
    }
  }
  if (channel != nullptr) {
    news.host = channel->host_label();
  }
  return news;
}

void TerminalSession::NoteHostReattached() {
  std::scoped_lock lock(mutex_);
  host_.announce_reattach = true;
  host_.replay = TerminalHostReplay{.state = TerminalHostReplay::State::Awaiting};
}

TerminalPredictionOverlay::View TerminalSession::PredictionViewLocked() {
  return TerminalPredictionOverlay::View{.lines = lines_,
                                         .cursor_row = cursor_row_,
                                         .cursor_column = cursor_column_,
                                         .columns = std::max<std::size_t>(1, columns_),
                                         .cursor_visible = cursor_visible_,
                                         .alternate_screen = use_alternate_screen_};
}

void TerminalSession::SetPredictionMode(TerminalPredictionOverlay::Mode mode) {
  std::scoped_lock lock(mutex_);
  if (mode == TerminalPredictionOverlay::Mode::Never && prediction_.Withdraw(PredictionViewLocked())) {
    AdvanceSnapshotGenerationLocked();
  }
  prediction_.set_mode(mode);
}

std::size_t TerminalSession::PendingPredictions() const {
  std::scoped_lock lock(mutex_);
  return prediction_.pending();
}

bool TerminalSession::SendToHost(TerminalInputEvent event) {
  std::shared_ptr<TerminalHostChannel> channel;
  {
    std::scoped_lock lock(mutex_);
    if (host_.channel == nullptr) {
      return false;
    }
    const bool typing = event.kind == TerminalInputEvent::Kind::Key ||
                        event.kind == TerminalInputEvent::Kind::Paste ||
                        event.kind == TerminalInputEvent::Kind::Bytes;
    if (typing && host_.link_down && host_.outage.has_value()) {
      host_.outage->typed = true;
    }
    if (HostDetachedAt(host_, std::chrono::steady_clock::now())) {
      if (!typing || !host_.outage.has_value() || host_.outage->typing_off_noted) {
        return true;
      }
      host_.outage->typing_off_noted = true;
      host_.outage->typing_off_pending = true;
    } else {
      channel = host_.channel;
      event.seq = host_.next_input_seq++;
    }
  }
  if (channel == nullptr) {
    PushWakeEvent();
    return true;
  }
  const std::optional<std::chrono::milliseconds> round_trip = channel->RoundTrip();
  bool predicted = false;
  {
    std::scoped_lock lock(mutex_);
    if (host_.channel == channel) {
      prediction_.set_round_trip(round_trip);
      predicted = prediction_.Typed(event, PredictionViewLocked());
      if (predicted) {
        AdvanceSnapshotGenerationLocked();
      }
    }
  }
  channel->Send(event);
  if (predicted) {
    PushWakeEvent();
  }
  return true;
}

namespace {

template <typename Intern>
void RemapHostExtras(TerminalHostFrame& frame, Intern&& intern) {
  std::vector<std::uint16_t> local(frame.extras.size());
  for (std::size_t i = 0; i < frame.extras.size(); ++i) {
    local[i] = intern(frame.extras[i].uri, frame.extras[i].underline_color);
  }
  const auto remap = [&](std::vector<TerminalLine>& lines) {
    for (TerminalLine& line : lines) {
      for (TerminalCell& cell : line.cells) {
        if (cell.extra == 0) {
          continue;
        }
        const auto found = std::ranges::lower_bound(frame.extras, cell.extra, {}, &TerminalHostCellExtra::id);
        cell.extra = found != frame.extras.end() && found->id == cell.extra
                        ? local[static_cast<std::size_t>(found - frame.extras.begin())]
                        : 0;
      }
    }
  };
  remap(frame.scrollback_lines);
  remap(frame.screen_lines);
}

}

bool TerminalSession::ApplyHostFrame(TerminalHostFrame frame) {
  bool consistent = true;
  {
    std::scoped_lock lock(mutex_);
    if (host_.channel == nullptr) {
      return true;
    }
    prediction_.Withdraw(PredictionViewLocked());
    MakeRoomForExtrasLocked(frame.extras.size());
    RemapHostExtras(frame, [this](std::string_view uri, TerminalColor underline_color) {
      return InternExtraLocked(uri, underline_color);
    });
    const bool alternate = frame.has(TerminalHostFrame::kAlternateScreen);
    if (host_.replay.state == TerminalHostReplay::State::Applied) {
      host_.replay = {};
    }
    const bool replaying = host_.replay.state == TerminalHostReplay::State::Awaiting;
    const std::uint64_t replay_before =
        replaying && host_.mirrored ? ScreenFingerprint(lines_, host_, cursor_row_, cursor_column_) : 0;
    if (frame.has(TerminalHostFrame::kReset)) {
      prediction_.Clear();
      ForgetHostRows(lines_, scrollback_trims_.total, host_, frame.previous_top);
      rows_id_ = NextTerminalRowsId();
    }
    if (alternate != host_.alternate) {
      SwitchHostScreen(lines_, host_);
      rows_id_ = NextTerminalRowsId();
    }

    std::vector<TerminalLine> old_screen;
    old_screen.reserve(host_.screen_lines);
    const std::size_t screen_from = lines_.size() - std::min(host_.screen_lines, lines_.size());
    for (std::size_t i = screen_from; i < lines_.size(); ++i) {
      old_screen.push_back(std::move(lines_[i]));
    }
    lines_.resize(screen_from);
    const std::uint64_t old_top = alternate ? 0 : host_.screen_top;
    const auto take_old = [&](std::uint64_t absolute, TerminalLine& out) {
      if (absolute < old_top || absolute - old_top >= old_screen.size()) {
        consistent = false;
        out = TerminalLine{};
        return;
      }
      out = std::move(old_screen[static_cast<std::size_t>(absolute - old_top)]);
    };

    if (!alternate) {
      if (frame.previous_top != host_.screen_top) {
        consistent = false;
      }
      if (frame.screen_top < frame.previous_top) {
        TakeBackHostRows(lines_, host_.history, scrollback_trims_.total, frame.previous_top - frame.screen_top);
      }
      std::uint64_t absolute = frame.previous_top;
      std::size_t next_line = 0;
      for (const TerminalHostRun& run : frame.scrollback) {
        switch (run.kind) {
          case TerminalHostRun::Kind::Promote:
            for (std::uint64_t i = 0; i < run.count; ++i) {
              take_old(absolute + i, lines_.emplace_back());
            }
            break;
          case TerminalHostRun::Kind::Lines:
            for (std::uint64_t i = 0; i < run.count; ++i) {
              lines_.push_back(std::move(frame.scrollback_lines[next_line++]));
            }
            break;
          case TerminalHostRun::Kind::Gap:
            host_.history.AddGap(scrollback_trims_.total + lines_.size(), run.count);
            lines_.push_back(MakeStatusLine(GapText(host_.history.gaps.back()), true));
            break;
          case TerminalHostRun::Kind::Dropped:
            DropHostRows(lines_, scrollback_trims_.total, host_.history, lines_.size());
            host_.history.first_line += run.count;
            host_.history.exhausted = true;
            break;
        }
        absolute += run.count;
      }
    }

    const std::uint64_t top = alternate ? 0 : frame.screen_top;
    std::size_t next_row = 0;
    for (std::size_t row = 0; row < frame.screen_keep.size(); ++row) {
      if (frame.screen_keep[row]) {
        take_old(top + row, lines_.emplace_back());
      } else {
        lines_.push_back(std::move(frame.screen_lines[next_row++]));
      }
    }
    if (frame.screen_keep.empty()) {
      lines_.emplace_back();
    }
    host_.screen_lines = std::max<std::size_t>(1, frame.screen_keep.size());
    if (!alternate) {
      host_.screen_top = frame.screen_top;
    }
    host_.mirrored = true;
    host_.link_down = false;

    rows_ = frame.rows;
    columns_ = frame.columns;
    if (!alternate) {
      TrimHostScrollback(lines_, scrollback_trims_.total, host_, max_scrollback_lines_);
    }
    cursor_row_ = lines_.size() - host_.screen_lines + frame.cursor_row;
    cursor_column_ = frame.cursor_column;
    if (consistent) {
      EndHostOutage(lines_, host_, scrollback_trims_.total, cursor_row_, std::chrono::steady_clock::now());
    }
    if (replaying) {
      host_.replay = TerminalHostReplay{.state = TerminalHostReplay::State::Applied,
                                        .before = replay_before,
                                        .after = ScreenFingerprint(lines_, host_, cursor_row_, cursor_column_)};
    }
    if (host_.announce_reattach && frame.has(TerminalHostFrame::kReset)) {
      host_.announce_reattach = false;
      if (!alternate) {
        InsertHostRule(lines_, host_, scrollback_trims_.total, cursor_row_,
                       MakeStatusLine("\xe2\x8b\xaf reattached \xe2\x8b\xaf", true));
      }
    }
    if (alternate != use_alternate_screen_) {
      pointer_.hover.Reset();
    }
    use_alternate_screen_ = alternate;
    cursor_visible_ = frame.has(TerminalHostFrame::kCursorVisible);
    screen_reverse_video_ = frame.has(TerminalHostFrame::kReverseVideo);
    cursor_blinking_ = frame.has(TerminalHostFrame::kCursorBlinking);
    cursor_shape_ = frame.cursor_shape;
    const TerminalMouseModes was = mouse_;
    mouse_.normal = frame.has(TerminalHostFrame::kMouseNormal);
    mouse_.drag = frame.has(TerminalHostFrame::kMouseDrag);
    mouse_.any = frame.has(TerminalHostFrame::kMouseAny);
    mouse_.pointer_shape = frame.pointer_shape();
    if (mouse_.normal != was.normal || mouse_.drag != was.drag || mouse_.any != was.any) {
      pointer_.last_motion.reset();
    }
    focus_event_mode_ = frame.has(TerminalHostFrame::kFocusEvents);
    running_ = frame.has(TerminalHostFrame::kRunning);
    if (frame.has(TerminalHostFrame::kBell)) {
      pending_bell_ = true;
    }
    if (frame.title) {
      program_title_ = std::move(*frame.title);
    }
    if (frame.working_directory) {
      reported_working_directory_ = std::move(*frame.working_directory);
    }
    if (frame.exit_code) {
      failed_exit_code_ = static_cast<int>(*frame.exit_code);
    }
    if (frame.clipboard) {
      pending_clipboard_text_ = std::move(*frame.clipboard);
    }
    if (frame.open_url) {
      host_.requests.open_urls.push_back(std::move(*frame.open_url));
    }
    if (frame.edit) {
      host_.requests.edits.push_back(std::move(*frame.edit));
    }
    if (frame.notification) {
      pending_notification_ = Notification{.title = std::move(frame.notification->title),
                                           .body = std::move(frame.notification->body)};
    }
    program_status_.Replace(std::move(frame.program_status));
    prediction_.Judge(frame.echo_ack, PredictionViewLocked());
    AdvanceSnapshotGenerationLocked();
  }
  PushWakeEvent();
  return consistent;
}

void TerminalSession::HostEnded(HostEnd end, std::string_view reason,
                                std::optional<std::chrono::steady_clock::time_point> last_heard) {
  {
    std::scoped_lock lock(mutex_);
    const bool gone = end == HostEnd::TerminalGone;
    if (host_.channel == nullptr || (gone ? !host_.link_down : !running_)) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    running_ = false;
    prediction_.WithdrawAndClear(PredictionViewLocked());
    switch (end) {
      case HostEnd::LinkLost:
        NoteLinkLost(host_, now, reason, last_heard);
        break;
      case HostEnd::OpenFailed:
        host_.link_down = true;
        host_.outage.reset();
        InsertHostRule(lines_, host_, scrollback_trims_.total, cursor_row_,
                       MakeStatusLine("[" + std::string(reason) + "]", false));
        break;
      case HostEnd::TerminalGone:
        EndHostOutage(lines_, host_, scrollback_trims_.total, cursor_row_, now);
        host_.link_down = false;
        program_status_.DropTransient();
        EndHostScreen(lines_, host_, scrollback_trims_.total, cursor_row_, cursor_column_,
                      MakeStatusLine("[" + std::string(reason) + ": the shell ended; Enter starts a new one]", false));
        break;
    }
    AdvanceSnapshotGenerationLocked();
  }
  PushWakeEvent();
}

std::optional<TerminalSession::HostResumePoint> TerminalSession::host_resume_point() const {
  std::scoped_lock lock(mutex_);
  if (host_.channel == nullptr || !host_.mirrored) {
    return std::nullopt;
  }
  return HostResumePoint{.screen_top = host_.screen_top, .alternate = host_.alternate};
}

void TerminalSession::ReattachHost(std::shared_ptr<TerminalHostChannel> channel) {
  {
    std::scoped_lock lock(mutex_);
    prediction_.WithdrawAndClear(PredictionViewLocked());
    host_.channel = std::move(channel);
    host_.next_input_seq = 1;
    host_.replay = TerminalHostReplay{.state = TerminalHostReplay::State::Awaiting};
    running_ = host_.channel != nullptr;
    NoteLinkBack(host_, std::chrono::steady_clock::now());
    host_.link_down = false;
    AdvanceSnapshotGenerationLocked();
  }
  PushWakeEvent();
}

void TerminalSession::SetOutputObserver(std::function<void()> observer) {
  std::scoped_lock lock(mutex_);
  output_observer_ = std::move(observer);
}

std::uint64_t TerminalSession::OutputCount() const {
  std::scoped_lock lock(mutex_);
  return output_count_;
}

bool TerminalSession::HasUnreadOutput() const {
  std::shared_ptr<platform::TerminalBackend> backend;
  {
    std::scoped_lock lock(mutex_);
    backend = backend_;
  }
  return backend != nullptr && backend->HasUnreadOutput();
}

}
