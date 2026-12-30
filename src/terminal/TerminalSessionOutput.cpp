#include "terminal/TerminalSession.h"

#include "terminal/TerminalAnsiColors.h"
#include "terminal/TerminalCsiParser.h"
#include "terminal/TerminalInternalConstants.h"
#include "terminal/TerminalMouseEncoder.h"
#include "terminal/TerminalOscClipboard.h"
#include "platform/TerminalBackend.h"
#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"
#include "util/StringUtil.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include <unistd.h>

namespace microide::terminal {

namespace {

constexpr std::size_t kMaxEscapeSequenceLength = 8192;

}

struct TerminalSession::OutputScanner {
  enum class ControlStringByte { Consumed, Reprocess };

  TerminalSession& s;
  TerminalEscapeScan& scan;

  void Abandon();
  void ConsumeGroundByte(unsigned char byte);
  void ConsumeUtf8Byte(unsigned char byte);
  void ConsumeAfterEscapeByte(unsigned char byte);
  void ConsumeIntermediateByte(unsigned char byte);
  void ConsumeCsiByte(unsigned char byte);
  ControlStringByte ConsumeControlStringByte(unsigned char byte);
};

void TerminalSession::OutputScanner::Abandon() {
  util::AddPerformanceCounter(util::PerfCounterId::TerminalEscapeSequencesAborted);
  scan.Enter(TerminalEscapeMode::None);
}

namespace {

constexpr std::string_view kProcessExited = "[process exited]";
constexpr std::string_view kShellExited = "[process exited · Enter starts a new shell]";

}

void TerminalSession::EmitProcessExitMarkerLocked() {
  OutputScanner{*this, escape_}.Abandon();
  escape_.pending_utf8.clear();
  if (use_alternate_screen_) {
    SetAlternateScreenLocked(false, false);
  }
  ResetTerminalModesLocked();
  ResetScrollRegionLocked();
  if (lines_.empty()) {
    lines_.push_back(TerminalLine{});
  }
  if (!lines_.back().cells.empty()) {
    lines_.push_back(TerminalLine{});
  }
  cursor_row_ = lines_.size() - 1;
  cursor_column_ = lines_.back().cells.size();
  AppendOutputLocked(launch_command_.empty() && !working_directory_.empty() ? kShellExited : kProcessExited);
  lines_.push_back(TerminalLine{});
  TrimScrollbackLocked();
  AdvanceSnapshotGenerationLocked();
}

namespace {

constexpr bool IsCanOrSub(unsigned char byte) { return byte == 0x18 || byte == 0x1a; }

}

void TerminalSession::ExecuteC0Locked(unsigned char byte) {
  switch (byte) {
    case '\r':
      cursor_column_ = 0;
      break;
    case '\n':
    case '\v':
    case '\f':
      AdvanceCursorRowLocked();
      break;
    case '\b':
      ClampPendingWrapColumn(cursor_column_, columns_);
      if (cursor_column_ > 0) {
        --cursor_column_;
      }
      break;
    case '\a':
      pending_bell_ = true;
      pending_host_bell_ = true;
      break;
    case 0x0e:
      charsets_.shifted_out = true;
      break;
    case 0x0f:
      charsets_.shifted_out = false;
      break;
    case '\t': {
      cursor_column_ = tab_stops_.Next(cursor_column_, columns_);
      break;
    }
    default:
      break;
  }
}

void TerminalSession::AppendOutputLocked(std::string_view data) {
  util::PerformanceTrace::Scope perf_scope("terminal::AppendOutput");
  util::AddPerformanceCounter(util::PerfCounterId::TerminalOutputBytesParsed, data.size());
  if (lines_.empty()) {
    lines_.push_back(TerminalLine{});
  }

  OutputScanner scanner{*this, escape_};
  for (std::size_t data_index = 0; data_index < data.size(); ++data_index) {
    const unsigned char byte = static_cast<unsigned char>(data[data_index]);
    switch (escape_.mode) {
      case TerminalEscapeMode::None:
        if (byte >= 0x20 && byte < 0x7F && escape_.pending_utf8.empty()) {
          if (const std::size_t consumed = PutAsciiRunLocked(data.substr(data_index));
              consumed > 0) {
            data_index += consumed - 1;
            continue;
          }
        }
        scanner.ConsumeGroundByte(byte);
        break;
      case TerminalEscapeMode::AfterEscape:
        scanner.ConsumeAfterEscapeByte(byte);
        break;
      case TerminalEscapeMode::Intermediate:
        scanner.ConsumeIntermediateByte(byte);
        break;
      case TerminalEscapeMode::Csi:
        scanner.ConsumeCsiByte(byte);
        break;
      case TerminalEscapeMode::Osc:
      case TerminalEscapeMode::StringPayload:
        if (scanner.ConsumeControlStringByte(byte) == OutputScanner::ControlStringByte::Reprocess) {
          --data_index;
        }
        break;
    }
  }

  TrimScrollbackLocked();
  AdvanceSnapshotGenerationLocked();
}

void TerminalSession::FullResetLocked() {
  SetAlternateScreenLocked(false, false);
  ResetTerminalModesLocked();
  tab_stops_.Clear();
  ResetScrollRegionLocked();
  cursor_row_ = PrimaryScreenTopLocked();
  cursor_column_ = 0;
  EraseInDisplayLocked(2);
  program_status_.Reset();
  AdvanceSnapshotGenerationLocked();
}

void TerminalSession::ReverseIndexLocked() {
  const std::size_t screen_top = PrimaryScreenTopLocked();
  const std::size_t region_top = ActiveScrollRegionTopLocked();
  if (cursor_row_ == screen_top + region_top) {
    ScrollRegionLocked(region_top, ActiveScrollRegionBottomLocked(), 1, ScrollDirection::Down);
  } else if (cursor_row_ > screen_top) {
    --cursor_row_;
  }
}

void TerminalSession::OutputScanner::ConsumeGroundByte(unsigned char byte) {
  if (byte == '\x1b') {
    if (!scan.pending_utf8.empty()) {
      s.PutGlyphLocked(util::kUtf8ReplacementChar);
      scan.pending_utf8.clear();
    }
    scan.Enter(TerminalEscapeMode::AfterEscape);
    return;
  }
  if (!scan.pending_utf8.empty() && byte < 0x80) {
    s.PutGlyphLocked(util::kUtf8ReplacementChar);
    scan.pending_utf8.clear();
  }
  switch (byte) {
    case '\r':
    case '\n':
    case '\v':
    case '\f':
    case '\b':
    case '\a':
    case 0x0e:
    case 0x0f:
    case '\t':
      s.ExecuteC0Locked(byte);
      return;
    case 0x7f:
      return;
    default:
      break;
  }
  if (byte < 0x20) {
    return;
  }
  if (byte < 0x80) {
    const char glyph = static_cast<char>(byte);
    s.PutGlyphLocked(std::string_view(&glyph, 1));
    return;
  }
  ConsumeUtf8Byte(byte);
}

void TerminalSession::OutputScanner::ConsumeUtf8Byte(unsigned char byte) {
  if (!scan.pending_utf8.empty() && !util::IsUtf8ContinuationByte(byte)) {
    s.PutGlyphLocked(util::kUtf8ReplacementChar);
    scan.pending_utf8.clear();
  }
  if (scan.pending_utf8.empty()) {
    const std::size_t sequence_length = util::Utf8SequenceLength(byte);
    if (sequence_length == 0) {
      s.PutGlyphLocked(util::kUtf8ReplacementChar);
      return;
    }
    scan.pending_utf8.push_back(static_cast<char>(byte));
    if (sequence_length == 1) {
      s.PutGlyphLocked(scan.pending_utf8);
      scan.pending_utf8.clear();
    }
    return;
  }
  scan.pending_utf8.push_back(static_cast<char>(byte));
  const std::size_t sequence_length =
      util::Utf8SequenceLength(static_cast<unsigned char>(scan.pending_utf8.front()));
  if (sequence_length != 0 && scan.pending_utf8.size() >= sequence_length) {
    s.PutGlyphLocked(scan.pending_utf8);
    scan.pending_utf8.clear();
  }
}

void TerminalSession::OutputScanner::ConsumeAfterEscapeByte(unsigned char byte) {
  if (byte < 0x20 && !IsCanOrSub(byte)) {
    s.ExecuteC0Locked(byte);
    return;
  }
  if (byte >= 0x20 && byte <= 0x2f) {
    scan.Enter(TerminalEscapeMode::Intermediate);
    scan.sequence.push_back(static_cast<char>(byte));
    return;
  }
  switch (byte) {
    case '[':
      scan.Enter(TerminalEscapeMode::Csi);
      scan.sequence.push_back('[');
      return;
    case ']':
      scan.Enter(TerminalEscapeMode::Osc);
      scan.sequence.push_back(']');
      return;
    case 'P':
    case 'X':
    case '^':
    case '_':
      scan.Enter(TerminalEscapeMode::StringPayload);
      return;
    case '7':
      s.SaveCursorLocked();
      break;
    case '8':
      s.RestoreCursorLocked();
      break;
    case 'H':
      s.tab_stops_.Set(s.cursor_column_, s.columns_, true);
      break;
    case 'c':
      s.FullResetLocked();
      break;
    case 'Z':
      s.SendBytesLocked("\x1b[?1;2c");
      break;
    case 'D':
      s.AdvanceCursorRowLocked();
      break;
    case 'E':
      s.AdvanceCursorRowLocked();
      s.cursor_column_ = 0;
      break;
    case 'M':
      s.ReverseIndexLocked();
      break;
    default:
      break;
  }
  scan.Enter(TerminalEscapeMode::None);
}

void TerminalSession::OutputScanner::ConsumeIntermediateByte(unsigned char byte) {
  if (byte == 0x1b) {
    scan.Enter(TerminalEscapeMode::AfterEscape);
    return;
  }
  if (IsCanOrSub(byte)) {
    scan.Enter(TerminalEscapeMode::None);
    return;
  }
  if (byte >= 0x20 && byte <= 0x2f) {
    if (scan.sequence.size() > kMaxEscapeSequenceLength) {
      Abandon();
      return;
    }
    scan.sequence.push_back(static_cast<char>(byte));
    return;
  }
  if (scan.sequence.size() == 1) {
    const bool graphics = byte == '0';
    if (scan.sequence.front() == '(') {
      s.charsets_.g0_dec_graphics = graphics;
    } else if (scan.sequence.front() == ')') {
      s.charsets_.g1_dec_graphics = graphics;
    }
  }
  scan.Enter(TerminalEscapeMode::None);
}

void TerminalSession::OutputScanner::ConsumeCsiByte(unsigned char byte) {
  if (byte == 0x1b) {
    scan.Enter(TerminalEscapeMode::AfterEscape);
    return;
  }
  if (IsCanOrSub(byte)) {
    scan.Enter(TerminalEscapeMode::None);
    return;
  }
  if (byte < 0x20) {
    s.ExecuteC0Locked(byte);
    return;
  }
  scan.sequence.push_back(static_cast<char>(byte));
  if (byte >= '@' && byte <= '~') {
    s.HandleEscapeSequenceLocked(scan.sequence);
    scan.Enter(TerminalEscapeMode::None);
  } else if (scan.sequence.size() > kMaxEscapeSequenceLength) {
    Abandon();
  }
}

TerminalSession::OutputScanner::ControlStringByte TerminalSession::OutputScanner::ConsumeControlStringByte(
    unsigned char byte) {
  const bool osc = scan.mode == TerminalEscapeMode::Osc;
  const auto finish = [this, osc](TerminalEscapeMode next) {
    if (osc) {
      s.HandleOscSequenceLocked(scan.sequence);
    }
    scan.Enter(next);
  };
  if (IsCanOrSub(byte)) {
    scan.Enter(TerminalEscapeMode::None);
    return ControlStringByte::Consumed;
  }
  if (scan.osc_escape_pending) {
    scan.osc_escape_pending = false;
    if (byte == '\\') {
      finish(TerminalEscapeMode::None);
      return ControlStringByte::Consumed;
    }
    finish(TerminalEscapeMode::AfterEscape);
    return ControlStringByte::Reprocess;
  }
  if (byte == '\a') {
    finish(TerminalEscapeMode::None);
    return ControlStringByte::Consumed;
  }
  if (byte == '\x1b') {
    scan.osc_escape_pending = true;
    return ControlStringByte::Consumed;
  }
  if (!osc) {
    return ControlStringByte::Consumed;
  }
  if (scan.sequence.size() > kMaxEscapeSequenceLength) {
    util::AddPerformanceCounter(util::PerfCounterId::TerminalEscapeSequencesAborted);
    s.oversized_osc52_dropped_ =
        s.oversized_osc52_dropped_ || std::string_view(scan.sequence).starts_with("]52;");
    scan.Enter(TerminalEscapeMode::StringPayload);
    return ControlStringByte::Consumed;
  }
  scan.sequence.push_back(static_cast<char>(byte));
  return ControlStringByte::Consumed;
}

}
