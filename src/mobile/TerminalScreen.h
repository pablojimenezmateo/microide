#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mobile/TerminalKeys.h"
#include "terminal/TerminalCell.h"
#include "terminal/TerminalRowPlan.h"
#include "terminal/TerminalRowSpace.h"
#include "terminal/TerminalSelection.h"
#include "terminal/TerminalSession.h"
#include "util/FontStyle.h"
#include "util/Rgba8.h"

namespace microide::platform {
class ProcessLauncher;
}

namespace microide::mobile {

struct TerminalScreenPalette {
  terminal::TerminalPaintPalette paint;
  util::Rgba8 cursor{};
};

class BellBurst {
 public:
  static constexpr std::chrono::milliseconds kQuiet{250};

  bool Starts(std::chrono::steady_clock::time_point now);

 private:
  std::optional<std::chrono::steady_clock::time_point> last_;
};

struct TerminalStart {
  std::filesystem::path folder;
  std::string command;
  terminal::HostAttach attach;
};

class TerminalScreen {
 public:
  TerminalScreen(std::size_t rows, std::size_t columns);
  ~TerminalScreen();

  TerminalScreen(const TerminalScreen&) = delete;
  TerminalScreen& operator=(const TerminalScreen&) = delete;

  bool Open(const platform::ProcessLauncher& host, TerminalStart start);
  void Detach();
  bool End();
  int wake_fd() const { return wake_read_fd_; }

  void SetPalette(const TerminalScreenPalette& palette);
  void Resize(std::size_t rows, std::size_t columns);
  void Repaint() { every_row_ = true; }
  void Scroll(std::ptrdiff_t rows_toward_older);

  bool Frame(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  std::span<std::int32_t> ops() { return ops_; }
  std::span<char16_t> text() { return text_; }

  bool Key(const AndroidKeyEvent& event);
  void RepeatKey();
  void CommitText(std::string_view text);
  void Paste(std::string_view text);
  void TapModifier(unsigned modifier);

  bool SelectWord(std::size_t row, std::size_t column);
  void ExtendSelection(std::size_t row, std::size_t column);
  void ClearSelection();
  std::string SelectionText() const;
  std::string LinkAt(std::size_t row, std::size_t column) const;

  terminal::TerminalSession& session() { return session_; }

 private:
  void FollowTail();
  void FollowRowSpace();
  std::size_t TailRow(std::size_t line_count) const;
  void DrainWake();
  std::size_t FirstRow() const;
  std::optional<terminal::TerminalSelectionPoint> PointAt(std::size_t row, std::size_t column) const;
  bool WriteHeader(const terminal::TerminalCursorSnapshot& cursor, std::size_t first_row, std::size_t line_count,
                   bool bell);
  void WriteRow(std::size_t row, const terminal::TerminalLine& line);
  bool Room(std::size_t ints) const { return ops_used_ + ints <= ops_.size(); }
  std::int32_t WriteFills();
  std::int32_t WriteGlyphs(const terminal::TerminalLine& line);
  bool PutGlyph(std::size_t column, util::Rgba8 color, util::FontStyle face, std::string_view text);
  std::int32_t WriteDecorations();
  bool PutText(std::string_view utf8, std::int32_t& offset, std::int32_t& length);

  terminal::TerminalSession session_;
  std::size_t rows_;
  std::size_t columns_;
  std::optional<std::size_t> reading_top_row_;
  terminal::TerminalRowSpace row_space_;
  int wake_read_fd_ = -1;
  int wake_write_fd_ = -1;
  std::uint32_t wake_channel_ = 0;
  TerminalScreenPalette palette_;
  StickyModifiers modifiers_;
  std::optional<terminal::TerminalKeyPress> held_key_;
  std::optional<terminal::TerminalSelectionBounds> selection_;
  terminal::TerminalSelectionBounds selection_origin_;
  terminal::TerminalSelectionUnit selection_unit_ = terminal::TerminalSelectionUnit::Word;
  bool selection_changed_ = false;
  BellBurst bell_burst_;
  terminal::TerminalLineRangeSnapshot snapshot_;
  std::size_t snapshot_first_row_ = 0;
  terminal::TerminalLine blank_line_;
  terminal::TerminalRowPaintPlan plan_;
  std::vector<std::uint64_t> row_keys_;
  std::vector<std::int32_t> header_;
  bool every_row_ = true;
  std::vector<std::int32_t> ops_;
  std::vector<char16_t> text_;
  std::size_t ops_used_ = 0;
  std::size_t text_used_ = 0;
};

}
