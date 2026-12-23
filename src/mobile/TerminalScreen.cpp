#include "mobile/TerminalScreen.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <bit>
#include <cerrno>
#include <mutex>
#include <unordered_map>

#include "mobile/TerminalFrameLayout.h"
#include "mobile/Utf16.h"
#include "terminal/TerminalLinks.h"
#include "util/Fnv1a.h"
#include "util/StringUtil.h"
#include "util/Waker.h"

namespace microide::mobile {

namespace {

constexpr std::size_t kLinkWrapRows = 64;

struct WakeRegistry {
  std::mutex mutex;
  std::unordered_map<util::WakeChannel, int> fds;
  util::WakeChannel next = 1;
  bool installed = false;
};

WakeRegistry& Wakes() {
  static WakeRegistry registry;
  return registry;
}

util::WakeChannel RegisterWake(int fd) {
  WakeRegistry& wakes = Wakes();
  std::lock_guard lock(wakes.mutex);
  if (!wakes.installed) {
    wakes.installed = true;
    util::SetWakePusher([](util::WakeChannel channel) {
      WakeRegistry& registry = Wakes();
      std::lock_guard pusher_lock(registry.mutex);
      const auto it = registry.fds.find(channel);
      if (it == registry.fds.end()) {
        return false;
      }
      const char byte = 'w';
      return ::write(it->second, &byte, 1) == 1 || errno == EAGAIN;
    });
  }
  const util::WakeChannel channel = wakes.next++;
  wakes.fds.emplace(channel, fd);
  return channel;
}

void UnregisterWake(util::WakeChannel channel) {
  WakeRegistry& wakes = Wakes();
  std::lock_guard lock(wakes.mutex);
  wakes.fds.erase(channel);
}

std::int32_t Argb(util::Rgba8 color) {
  return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(color.a) << 24 |
                                     static_cast<std::uint32_t>(color.r) << 16 |
                                     static_cast<std::uint32_t>(color.g) << 8 | static_cast<std::uint32_t>(color.b));
}

std::int32_t Int(std::size_t value) {
  return static_cast<std::int32_t>(std::min<std::size_t>(value, static_cast<std::size_t>(INT32_MAX)));
}

bool IsAscii(std::string_view text) {
  return std::all_of(text.begin(), text.end(), [](char ch) { return static_cast<unsigned char>(ch) < 0x80; });
}

std::uint64_t RowKey(const terminal::TerminalLine& line, const terminal::TerminalRowEmphasis& emphasis) {
  std::uint64_t key = util::Fnv1aBytes(
      util::kFnv1aOffsetBasis,
      std::string_view(reinterpret_cast<const char*>(line.cells.data()), line.cells.size() * sizeof(terminal::TerminalCell)));
  key = util::Fnv1aValue(key, line.cells.size());
  key = util::Fnv1aValue(key, emphasis.selection_begin);
  key = util::Fnv1aValue(key, emphasis.selection_end);
  return util::Fnv1aValue(key, emphasis.selection_runs_past_row ? 1 : 0);
}

bool IsOpenableLink(std::string_view target) {
  return target.starts_with("https://") || target.starts_with("http://");
}

}

TerminalScreen::TerminalScreen(std::size_t rows, std::size_t columns) : rows_(0), columns_(0) {
  Resize(rows, columns);
}

TerminalScreen::~TerminalScreen() {
  session_.SetWakeChannel(0);
  session_.Stop();
  if (wake_channel_ != 0) {
    UnregisterWake(wake_channel_);
  }
  if (wake_read_fd_ >= 0) {
    ::close(wake_read_fd_);
  }
  if (wake_write_fd_ >= 0) {
    ::close(wake_write_fd_);
  }
}

bool TerminalScreen::Open(const platform::ProcessLauncher& host, TerminalStart start) {
  int fds[2] = {-1, -1};
  if (::pipe2(fds, O_CLOEXEC | O_NONBLOCK) != 0) {
    return false;
  }
  wake_read_fd_ = fds[0];
  wake_write_fd_ = fds[1];
  wake_channel_ = RegisterWake(wake_write_fd_);
  session_.SetWakeChannel(wake_channel_);
  return session_.StartArgv(host, start.folder, start.command, {}, std::move(start.attach));
}

void TerminalScreen::Detach() { session_.LeaveHost(terminal::HostLeave::Detach); }

bool TerminalScreen::End() {
  if (session_.host_status().shell_returns_with_link) {
    return false;
  }
  session_.LeaveHost(terminal::HostLeave::End);
  return true;
}

void TerminalScreen::SetPalette(const TerminalScreenPalette& palette) {
  palette_ = palette;
  session_.SetColors(terminal::TerminalColors{
      .foreground = palette.paint.foreground, .background = palette.paint.background, .ansi = palette.paint.ansi});
  every_row_ = true;
}

void TerminalScreen::Resize(std::size_t rows, std::size_t columns) {
  rows = std::max<std::size_t>(rows, 1);
  columns = std::max<std::size_t>(columns, 1);
  if (rows == rows_ && columns == columns_) {
    return;
  }
  rows_ = rows;
  columns_ = columns;
  session_.Resize(rows, columns);
  row_keys_.assign(rows, 0);
  header_.assign(frame::kHeaderInts, -1);
  ops_.assign(frame::OpsCapacity(rows, columns), 0);
  text_.assign(frame::TextCapacity(rows, columns), 0);
  blank_line_.cells.assign(columns, terminal::TerminalCell{});
  snapshot_.generation = 0;
  every_row_ = true;
}

std::size_t TerminalScreen::TailRow(std::size_t line_count) const { return line_count > rows_ ? line_count - rows_ : 0; }

void TerminalScreen::Scroll(std::ptrdiff_t rows_toward_older) {
  FollowRowSpace();
  const std::size_t tail_row = TailRow(session_.LineCount());
  const std::size_t top = std::min(reading_top_row_.value_or(tail_row), tail_row);
  const std::size_t moved = static_cast<std::size_t>(rows_toward_older < 0 ? -rows_toward_older : rows_toward_older);
  const std::size_t next = rows_toward_older < 0 ? top + moved : (moved >= top ? 0 : top - moved);
  reading_top_row_ = next >= tail_row ? std::nullopt : std::optional<std::size_t>(next);
}

void TerminalScreen::FollowTail() {
  reading_top_row_.reset();
  ClearSelection();
}

void TerminalScreen::FollowRowSpace() {
  const terminal::TerminalRowSpaceChange change = row_space_.Observe(session_);
  if (change.screen_switched) {
    ClearSelection();
  }
  if (reading_top_row_.has_value()) {
    reading_top_row_ = change.MapTopRow(*reading_top_row_);
  }
  if (selection_.has_value()) {
    for (terminal::TerminalSelectionBounds* bounds : {&*selection_, &selection_origin_}) {
      bounds->start.row = change.MapRow(bounds->start.row);
      bounds->end.row = change.MapRow(bounds->end.row);
    }
  }
}

void TerminalScreen::DrainWake() {
  char sink[64];
  while (wake_read_fd_ >= 0 && ::read(wake_read_fd_, sink, sizeof(sink)) > 0) {
  }
}

std::size_t TerminalScreen::FirstRow() const { return snapshot_first_row_; }

bool BellBurst::Starts(std::chrono::steady_clock::time_point now) {
  const bool starts = !last_.has_value() || now - *last_ >= kQuiet;
  last_ = now;
  return starts;
}

bool TerminalScreen::Frame(std::chrono::steady_clock::time_point now) {
  DrainWake();
  (void)session_.ConsumeWakeEvent();
  FollowRowSpace();
  const std::size_t line_count = session_.LineCount();
  const std::size_t tail_row = TailRow(line_count);
  if (reading_top_row_.has_value() && *reading_top_row_ >= tail_row) {
    reading_top_row_.reset();
  }
  const std::size_t first_row = reading_top_row_.value_or(tail_row);
  if (reading_top_row_.has_value()) {
    if (first_row == 0) {
      session_.RequestOlderHostHistory();
    }
    session_.RequestHostGapFill(first_row, rows_);
  }
  terminal::TerminalCursorSnapshot cursor;
  const std::uint64_t known = first_row == snapshot_first_row_ ? snapshot_.generation : 0;
  const bool lines_changed = session_.SnapshotLineRangeIfChanged(first_row, rows_, known, &snapshot_, &cursor);
  snapshot_first_row_ = first_row;
  const bool rows_may_change = every_row_ || lines_changed || selection_changed_;
  selection_changed_ = false;
  text_used_ = 0;
  const bool bell = session_.ConsumeBell() && bell_burst_.Starts(now);
  const bool header_changed = WriteHeader(cursor, first_row, line_count, bell);
  ops_used_ = frame::kHeaderInts;
  std::size_t damaged = 0;
  for (std::size_t row = 0; rows_may_change && row < rows_; ++row) {
    const terminal::TerminalLine& line = row < snapshot_.lines.size() ? snapshot_.lines[row] : blank_line_;
    const terminal::TerminalRowEmphasis emphasis = terminal::TerminalRowSelectionEmphasis(selection_, first_row + row);
    const std::uint64_t key = RowKey(line, emphasis);
    if (!every_row_ && key == row_keys_[row]) {
      continue;
    }
    row_keys_[row] = key;
    terminal::PlanTerminalRow(line, columns_, emphasis, palette_.paint, plan_, snapshot_.underline_colors);
    WriteRow(row, line);
    ++damaged;
  }
  const bool changed = header_changed || damaged > 0;
  ops_[frame::kFlags] = (changed ? frame::kChanged : 0) | (every_row_ ? frame::kEveryRow : 0);
  ops_[frame::kDamagedRows] = Int(damaged);
  every_row_ = false;
  return changed;
}

bool TerminalScreen::WriteHeader(const terminal::TerminalCursorSnapshot& cursor, std::size_t first_row,
                                 std::size_t line_count, bool bell) {
  std::span<std::int32_t> header(ops_.data(), frame::kHeaderInts);
  std::fill(header.begin(), header.end(), 0);
  header[frame::kRows] = Int(rows_);
  header[frame::kColumns] = Int(columns_);
  header[frame::kFirstRow] = Int(first_row);
  header[frame::kLineCount] = Int(line_count);
  header[frame::kScrollBack] = Int(TailRow(line_count) - first_row);
  header[frame::kBackground] = Argb(palette_.paint.base());
  header[frame::kArmed] = static_cast<std::int32_t>(modifiers_.armed());
  header[frame::kLocked] = static_cast<std::int32_t>(modifiers_.locked());
  header[frame::kSelecting] = selection_.has_value() ? 1 : 0;
  header[frame::kBell] = bell ? 1 : 0;
  const bool shown = cursor.visible && cursor.row >= first_row && cursor.row - first_row < rows_ &&
                     cursor.column < columns_;
  if (shown) {
    header[frame::kCursorShown] = 1;
    header[frame::kCursorRow] = Int(cursor.row - first_row);
    header[frame::kCursorColumn] = Int(cursor.column);
    header[frame::kCursorShape] = static_cast<std::int32_t>(cursor.shape);
    header[frame::kCursorColor] = Argb(palette_.cursor);
    const std::size_t row = cursor.row - first_row;
    if (row < snapshot_.lines.size() && cursor.column < snapshot_.lines[row].cells.size()) {
      const terminal::TerminalCell& cell = snapshot_.lines[row].cells[cursor.column];
      const std::string_view glyph = cell.DisplayText();
      if (!glyph.empty() && glyph != " " && !cell.style.wide_trailing()) {
        header[frame::kCursorGlyphColor] =
            Argb(terminal::ResolveTerminalCellColors(cell.style, palette_.paint).background);
        header[frame::kCursorGlyphFace] =
            static_cast<std::int32_t>(util::FontStyleFor(cell.style.bold(), cell.style.italic()));
        std::int32_t offset = 0;
        std::int32_t length = 0;
        if (PutText(glyph, offset, length)) {
          header[frame::kCursorGlyphOffset] = offset;
          header[frame::kCursorGlyphLength] = length;
        }
      }
    }
  }
  bool changed = bell;
  for (std::size_t index = frame::kRows; index < frame::kStateHeaderInts; ++index) {
    changed = changed || header_[index] != header[index];
    header_[index] = header[index];
  }
  return changed;
}

void TerminalScreen::WriteRow(std::size_t row, const terminal::TerminalLine& line) {
  const std::size_t start = ops_used_;
  if (!Room(frame::kRowHeaderInts)) {
    return;
  }
  ops_used_ += frame::kRowHeaderInts;
  const std::int32_t fills = WriteFills();
  const std::int32_t glyphs = WriteGlyphs(line);
  const std::int32_t decorations = WriteDecorations();
  ops_[start] = Int(row);
  ops_[start + 1] = fills;
  ops_[start + 2] = glyphs;
  ops_[start + 3] = decorations;
}

std::int32_t TerminalScreen::WriteFills() {
  std::int32_t fills = 0;
  for (const terminal::TerminalRowPaintPlan::Fill& fill : plan_.fills) {
    if (!Room(frame::kFillInts)) {
      break;
    }
    ops_[ops_used_++] = Int(fill.begin);
    ops_[ops_used_++] = Int(fill.end);
    ops_[ops_used_++] = Argb(fill.color);
    ++fills;
  }
  return fills;
}

std::int32_t TerminalScreen::WriteGlyphs(const terminal::TerminalLine& line) {
  std::int32_t glyphs = 0;
  for (const terminal::TerminalRowPaintPlan::TextRun& run : plan_.text_runs) {
    const std::string_view text = plan_.RunText(run);
    if (IsAscii(text)) {
      glyphs += PutGlyph(run.column, run.color, run.face, text) ? 1 : 0;
      continue;
    }
    for (std::size_t column = run.column; column < run.end && column < line.cells.size(); ++column) {
      const terminal::TerminalCell& cell = line.cells[column];
      const std::string_view glyph = cell.DisplayText();
      if (!cell.style.wide_trailing() && !glyph.empty() && glyph != " ") {
        glyphs += PutGlyph(column, run.color, run.face, glyph) ? 1 : 0;
      }
    }
  }
  return glyphs;
}

bool TerminalScreen::PutGlyph(std::size_t column, util::Rgba8 color, util::FontStyle face, std::string_view text) {
  std::int32_t offset = 0;
  std::int32_t length = 0;
  if (!Room(frame::kGlyphInts) || !PutText(text, offset, length)) {
    return false;
  }
  ops_[ops_used_++] = Int(column);
  ops_[ops_used_++] = Argb(color);
  ops_[ops_used_++] = static_cast<std::int32_t>(face);
  ops_[ops_used_++] = offset;
  ops_[ops_used_++] = length;
  return true;
}

std::int32_t TerminalScreen::WriteDecorations() {
  std::int32_t decorations = 0;
  for (const terminal::TerminalRowPaintPlan::Decoration& stroke : plan_.decorations) {
    if (!Room(frame::kDecorationInts)) {
      break;
    }
    ops_[ops_used_++] = Int(stroke.begin);
    ops_[ops_used_++] = Int(stroke.end);
    ops_[ops_used_++] = stroke.bits;
    ops_[ops_used_++] = static_cast<std::int32_t>(stroke.variant);
    ops_[ops_used_++] = Argb(stroke.color);
    ops_[ops_used_++] = Argb(stroke.underline_color);
    ++decorations;
  }
  return decorations;
}

bool TerminalScreen::PutText(std::string_view utf8, std::int32_t& offset, std::int32_t& length) {
  const std::size_t begin = text_used_;
  std::size_t at = begin;
  bool fits = true;
  ForEachCodepoint(utf8, [&](char32_t codepoint) {
    char16_t units[2];
    const std::size_t count = EncodeUtf16(codepoint, units);
    if (!fits || at + count > text_.size()) {
      fits = false;
      return;
    }
    std::copy_n(units, count, text_.begin() + static_cast<std::ptrdiff_t>(at));
    at += count;
  });
  if (!fits) {
    return false;
  }
  text_used_ = at;
  offset = Int(begin);
  length = Int(at - begin);
  return true;
}

bool TerminalScreen::Key(const AndroidKeyEvent& event) {
  held_key_ = AndroidKeyPress(event, modifiers_.held());
  if (held_key_.has_value()) {
    modifiers_.Take();
    session_.SendKeyPress(*held_key_);
  } else if (!SendAndroidText(session_, event, modifiers_)) {
    return false;
  }
  FollowTail();
  return true;
}

void TerminalScreen::RepeatKey() {
  if (held_key_.has_value()) {
    session_.SendKeyPress(*held_key_);
    FollowTail();
  }
}

void TerminalScreen::CommitText(std::string_view text) {
  held_key_.reset();
  SendCommittedText(session_, text, modifiers_);
  FollowTail();
}

void TerminalScreen::Paste(std::string_view text) {
  session_.PasteText(text);
  FollowTail();
}

void TerminalScreen::TapModifier(unsigned modifier) { modifiers_.Tap(modifier); }

std::optional<terminal::TerminalSelectionPoint> TerminalScreen::PointAt(std::size_t row, std::size_t column) const {
  if (row >= rows_) {
    return std::nullopt;
  }
  return terminal::TerminalSelectionPoint{.row = FirstRow() + row, .column = std::min(column, columns_)};
}

bool TerminalScreen::SelectWord(std::size_t row, std::size_t column) {
  const std::optional<terminal::TerminalSelectionPoint> point = PointAt(row, column);
  if (!point.has_value() || row >= snapshot_.lines.size()) {
    return false;
  }
  const std::optional<terminal::TerminalSelectionBounds> word =
      terminal::TerminalWordBoundsAt(snapshot_.lines[row], point->row, point->column);
  if (!word.has_value()) {
    return false;
  }
  selection_ = word;
  selection_changed_ = true;
  selection_origin_ = *word;
  selection_unit_ = terminal::TerminalSelectionUnit::Word;
  return true;
}

void TerminalScreen::ExtendSelection(std::size_t row, std::size_t column) {
  const std::optional<terminal::TerminalSelectionPoint> point = PointAt(row, column);
  if (!selection_.has_value() || !point.has_value()) {
    return;
  }
  const terminal::TerminalLine& line = row < snapshot_.lines.size() ? snapshot_.lines[row] : blank_line_;
  const terminal::TerminalSelectionEnds ends =
      terminal::ExtendTerminalSelection(selection_unit_, selection_origin_, line, *point);
  selection_ = terminal::NormalizeTerminalSelection(ends.anchor, ends.head);
  selection_changed_ = true;
}

void TerminalScreen::ClearSelection() {
  selection_changed_ = selection_changed_ || selection_.has_value();
  selection_.reset();
}

std::string TerminalScreen::SelectionText() const {
  if (!selection_.has_value()) {
    return {};
  }
  const std::size_t first = selection_->start.row;
  const std::vector<terminal::TerminalLine> lines =
      session_.SnapshotLineRange(first, selection_->end.row - first + 1);
  terminal::TerminalSelectionBounds shifted = *selection_;
  shifted.start.row -= first;
  shifted.end.row -= first;
  return terminal::ExtractTerminalSelectionText(lines, shifted);
}

std::string TerminalScreen::LinkAt(std::size_t row, std::size_t column) const {
  const std::optional<terminal::TerminalSelectionPoint> point = PointAt(row, column);
  if (!point.has_value()) {
    return {};
  }
  const std::size_t base = point->row >= kLinkWrapRows ? point->row - kLinkWrapRows : 0;
  const std::vector<terminal::TerminalLine> lines =
      session_.SnapshotLineRange(base, point->row - base + kLinkWrapRows + 1);
  if (point->row - base >= lines.size()) {
    return {};
  }
  std::optional<terminal::TerminalLink> link =
      terminal::TerminalLinkAt(session_, lines, point->row - base, point->column);
  if (!link.has_value() || !IsOpenableLink(link->target)) {
    return {};
  }
  return std::move(link->target);
}

}
