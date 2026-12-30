#include "terminal/TerminalHostWire.h"

#include <algorithm>
#include <limits>
#include <tuple>

#include "util/ByteCodec.h"
#include "util/Hex.h"

namespace microide::terminal {
namespace {

using util::ByteReader;
using util::PutBytes;
using util::PutVarint;

constexpr std::uint8_t kHasForeground = 1u << 0;
constexpr std::uint8_t kHasBackground = 1u << 1;
constexpr std::uint8_t kHasExtra = 1u << 2;

constexpr std::uint8_t kHasTitle = 1u << 0;
constexpr std::uint8_t kHasWorkingDirectory = 1u << 1;
constexpr std::uint8_t kHasClipboard = 1u << 2;
constexpr std::uint8_t kHasNotification = 1u << 3;
constexpr std::uint8_t kHasExtras = 1u << 4;
constexpr std::uint8_t kHasOpenUrl = 1u << 5;
constexpr std::uint8_t kHasUnderlineColors = 1u << 6;
constexpr std::uint8_t kHasEdit = 1u << 7;

constexpr std::uint8_t kHasProgramStatus = 1u << 0;
constexpr std::uint8_t kHasExitCode = 1u << 1;

void PutProgramStatus(std::string& out, const std::vector<ProgramStatusRecord>& records) {
  PutVarint(out, records.size());
  for (const ProgramStatusRecord& record : records) {
    PutBytes(out, record.id);
    out.push_back(static_cast<char>(record.state));
    out.push_back(static_cast<char>(record.kind));
    out.push_back(static_cast<char>(record.progress));
    PutBytes(out, record.app);
    PutBytes(out, record.title);
    PutBytes(out, record.msg);
    PutVarint(out, record.serial);
  }
}

std::optional<std::vector<ProgramStatusRecord>> GetProgramStatus(ByteReader& in) {
  const std::uint64_t count = in.Varint();
  if (in.failed() || count > ProgramStatusLimits::kRecords) {
    return std::nullopt;
  }
  std::vector<ProgramStatusRecord> records(static_cast<std::size_t>(count));
  for (ProgramStatusRecord& record : records) {
    record.id = std::string(in.Bytes(ProgramStatusLimits::kIdBytes));
    const std::uint64_t state = in.Le(1);
    const std::uint64_t kind = in.Le(1);
    record.progress = static_cast<std::uint8_t>(in.Le(1));
    record.app = std::string(in.Bytes(ProgramStatusLimits::kAppBytes));
    record.title = std::string(in.Bytes(ProgramStatusLimits::kTitleBytes));
    record.msg = std::string(in.Bytes(ProgramStatusLimits::kMsgBytes));
    record.serial = in.Varint();
    if (in.failed() || state >= kProgramStateCount || kind >= kProgramBlockKindCount) {
      return std::nullopt;
    }
    record.state = static_cast<ProgramState>(state);
    record.kind = static_cast<ProgramBlockKind>(kind);
    if (!IsValidProgramStatusRecord(record)) {
      return std::nullopt;
    }
  }
  return records;
}

void PutColor(std::string& out, TerminalColor terminal_color) {
  const util::Rgba8 color = terminal_color.wire();
  out.push_back(static_cast<char>(color.r));
  out.push_back(static_cast<char>(color.g));
  out.push_back(static_cast<char>(color.b));
  out.push_back(static_cast<char>(color.a));
}

TerminalColor GetColor(ByteReader& in) {
  const std::uint64_t value = in.Le(4);
  return TerminalColor::FromWire(util::Rgba8{static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
                                             static_cast<std::uint8_t>(value >> 16),
                                             static_cast<std::uint8_t>(value >> 24)});
}

void PutRunStyle(std::string& out, const TerminalCell& cell) {
  const TerminalStyle& style = cell.style;
  PutVarint(out, style.attrs);
  out.push_back(static_cast<char>((style.foreground ? kHasForeground : 0) |
                                  (style.background ? kHasBackground : 0) |
                                  (cell.extra != 0 ? kHasExtra : 0)));
  if (style.foreground) {
    PutColor(out, style.foreground);
  }
  if (style.background) {
    PutColor(out, style.background);
  }
  if (cell.extra != 0) {
    PutVarint(out, cell.extra);
  }
}

void GetRunStyle(ByteReader& in, TerminalCell& cell) {
  TerminalStyle& style = cell.style;
  style.attrs = static_cast<std::uint16_t>(in.Varint());
  const std::uint64_t colors = in.Le(1);
  if ((colors & kHasForeground) != 0) {
    style.foreground = GetColor(in);
  }
  if ((colors & kHasBackground) != 0) {
    style.background = GetColor(in);
  }
  if ((colors & kHasExtra) != 0) {
    const std::uint64_t extra = in.Varint();
    if (extra == 0 || extra > 0xffffu) {
      in.Fail();
      return;
    }
    cell.extra = static_cast<std::uint16_t>(extra);
  }
}

bool SameRun(const TerminalCell& a, const TerminalCell& b) {
  return a.extra == b.extra && a.style.attrs == b.style.attrs &&
         a.style.foreground == b.style.foreground && a.style.background == b.style.background;
}

void PutGlyph(std::string& out, const TerminalCell& cell) {
  if (cell.length == 1 && static_cast<unsigned char>(cell.bytes[0]) >= 0x20 &&
      static_cast<unsigned char>(cell.bytes[0]) < 0x7f) {
    out.push_back(cell.bytes[0]);
    return;
  }
  out.push_back(static_cast<char>(cell.length));
  out.append(cell.bytes.data(), cell.length);
}

void GetGlyph(ByteReader& in, TerminalCell& cell) {
  const auto lead = static_cast<std::uint8_t>(in.Le(1));
  if (lead >= 0x20) {
    cell.bytes[0] = static_cast<char>(lead);
    cell.length = 1;
    return;
  }
  if (lead > cell.bytes.size()) {
    in.Fail();
    return;
  }
  for (std::uint8_t i = 0; i < lead; ++i) {
    cell.bytes[i] = static_cast<char>(in.Le(1));
  }
  cell.length = lead;
}

bool GetLine(ByteReader& in, TerminalLine& line) {
  const std::uint64_t header = in.Varint();
  const std::uint64_t cells = header >> 1;
  line.wrapped_from_previous = (header & 1u) != 0;
  if (in.failed() || cells > kMaxHostTerminalLineCells || cells > in.remaining()) {
    in.Fail();
    return false;
  }
  line.cells.resize(static_cast<std::size_t>(cells));
  std::size_t at = 0;
  while (at < line.cells.size() && !in.failed()) {
    const std::uint64_t run = in.Varint();
    if (run == 0 || run > line.cells.size() - at) {
      in.Fail();
      break;
    }
    TerminalCell run_cell;
    GetRunStyle(in, run_cell);
    for (std::uint64_t i = 0; i < run && !in.failed(); ++i, ++at) {
      TerminalCell& cell = line.cells[at];
      cell = run_cell;
      GetGlyph(in, cell);
    }
  }
  return !in.failed();
}

bool GetLines(ByteReader& in, std::vector<TerminalLine>& lines, std::uint64_t max_count) {
  const std::uint64_t count = in.Varint();
  if (in.failed() || count > max_count || count > in.remaining()) {
    return false;
  }
  lines.resize(static_cast<std::size_t>(count));
  for (TerminalLine& line : lines) {
    if (!GetLine(in, line)) {
      return false;
    }
  }
  return true;
}

void PutLines(std::string& out, const std::vector<TerminalLine>& lines) {
  PutVarint(out, lines.size());
  for (const TerminalLine& line : lines) {
    EncodeTerminalLine(out, line);
  }
}

}

void EncodeTerminalLine(std::string& out, const TerminalLine& line) {
  PutVarint(out, (static_cast<std::uint64_t>(line.cells.size()) << 1) |
                     (line.wrapped_from_previous ? 1u : 0u));
  std::size_t at = 0;
  while (at < line.cells.size()) {
    std::size_t end = at + 1;
    while (end < line.cells.size() && SameRun(line.cells[end], line.cells[at])) {
      ++end;
    }
    PutVarint(out, end - at);
    PutRunStyle(out, line.cells[at]);
    for (std::size_t i = at; i < end; ++i) {
      PutGlyph(out, line.cells[i]);
    }
    at = end;
  }
}

void EncodeTerminalHostFrame(std::string& out, const TerminalHostFrame& frame) {
  std::size_t colored = 0;
  for (const TerminalHostCellExtra& extra : frame.extras) {
    colored += extra.underline_color.has_value() ? 1 : 0;
  }
  const TerminalHostEdit* edit = frame.edit.has_value() ? &*frame.edit : nullptr;
  PutVarint(out, frame.rows);
  PutVarint(out, frame.columns);
  PutVarint(out, frame.flags);
  out.push_back(static_cast<char>(frame.cursor_shape));
  PutVarint(out, frame.echo_ack);
  PutVarint(out, frame.previous_top);
  PutVarint(out, frame.screen_top);
  PutVarint(out, frame.cursor_row);
  PutVarint(out, frame.cursor_column);

  PutVarint(out, frame.scrollback.size());
  for (const TerminalHostRun& run : frame.scrollback) {
    out.push_back(static_cast<char>(run.kind));
    PutVarint(out, run.count);
  }
  PutLines(out, frame.scrollback_lines);

  PutVarint(out, frame.screen_keep.size());
  std::uint8_t bits = 0;
  for (std::size_t i = 0; i < frame.screen_keep.size(); ++i) {
    bits |= static_cast<std::uint8_t>(frame.screen_keep[i] ? 1u << (i % 8) : 0u);
    if (i % 8 == 7 || i + 1 == frame.screen_keep.size()) {
      out.push_back(static_cast<char>(bits));
      bits = 0;
    }
  }
  PutLines(out, frame.screen_lines);

  out.push_back(static_cast<char>((frame.title ? kHasTitle : 0) |
                                  (frame.working_directory ? kHasWorkingDirectory : 0) |
                                  (frame.clipboard ? kHasClipboard : 0) |
                                  (frame.notification ? kHasNotification : 0) |
                                  (frame.extras.empty() ? 0 : kHasExtras) |
                                  (frame.open_url ? kHasOpenUrl : 0) |
                                  (colored != 0 ? kHasUnderlineColors : 0) |
                                  (edit != nullptr ? kHasEdit : 0)));
  for (const auto* field : {&frame.title, &frame.working_directory, &frame.clipboard}) {
    if (*field) {
      PutBytes(out, **field);
    }
  }
  if (frame.notification) {
    PutBytes(out, frame.notification->title);
    PutBytes(out, frame.notification->body);
  }
  if (!frame.extras.empty()) {
    PutVarint(out, frame.extras.size());
    for (const TerminalHostCellExtra& extra : frame.extras) {
      PutVarint(out, extra.id);
      PutBytes(out, extra.uri);
    }
  }
  if (frame.open_url) {
    PutBytes(out, *frame.open_url);
  }
  if (colored != 0) {
    PutVarint(out, colored);
    for (const TerminalHostCellExtra& extra : frame.extras) {
      if (extra.underline_color.has_value()) {
        PutVarint(out, extra.id);
        PutColor(out, extra.underline_color);
      }
    }
  }
  if (edit != nullptr) {
    PutVarint(out, edit->token);
    PutBytes(out, edit->path);
    PutVarint(out, edit->line);
    PutBytes(out, edit->text);
  }
  out.push_back(static_cast<char>((frame.program_status ? kHasProgramStatus : 0) |
                                  (frame.exit_code ? kHasExitCode : 0)));
  if (frame.program_status) {
    PutProgramStatus(out, *frame.program_status);
  }
  if (frame.exit_code) {
    PutVarint(out, *frame.exit_code);
  }
}

std::optional<TerminalHostFrame> DecodeTerminalHostFrame(std::string_view bytes) {
  ByteReader in(bytes);
  TerminalHostFrame frame;
  const std::uint64_t rows = in.Varint();
  const std::uint64_t columns = in.Varint();
  const std::uint64_t flags = in.Varint();
  const std::uint64_t shape = in.Le(1);
  if (in.failed() || rows == 0 || columns == 0 || rows > kMaxHostTerminalDimension ||
      columns > kMaxHostTerminalDimension || flags > 0xffffu ||
      shape > static_cast<std::uint8_t>(TerminalCursorShape::Bar)) {
    return std::nullopt;
  }
  frame.rows = static_cast<std::uint32_t>(rows);
  frame.columns = static_cast<std::uint32_t>(columns);
  frame.flags = static_cast<std::uint16_t>(flags);
  frame.cursor_shape = static_cast<TerminalCursorShape>(shape);
  frame.echo_ack = in.Varint();
  frame.previous_top = in.Varint();
  frame.screen_top = in.Varint();
  const std::uint64_t cursor_row = in.Varint();
  const std::uint64_t cursor_column = in.Varint();
  if (in.failed() || cursor_row >= rows || cursor_column >= columns) {
    return std::nullopt;
  }
  frame.cursor_row = static_cast<std::uint32_t>(cursor_row);
  frame.cursor_column = static_cast<std::uint32_t>(cursor_column);

  const std::uint64_t moved =
      frame.screen_top >= frame.previous_top ? frame.screen_top - frame.previous_top : 0;
  const std::uint64_t runs = in.Varint();
  if (in.failed() || runs > in.remaining()) {
    return std::nullopt;
  }
  frame.scrollback.resize(static_cast<std::size_t>(runs));
  std::uint64_t covered = 0;
  std::uint64_t line_runs = 0;
  std::uint64_t promoted = 0;
  for (TerminalHostRun& run : frame.scrollback) {
    const std::uint64_t kind = in.Le(1);
    run.count = in.Varint();
    const bool dropped = kind == static_cast<std::uint8_t>(TerminalHostRun::Kind::Dropped);
    if (in.failed() || kind > static_cast<std::uint8_t>(TerminalHostRun::Kind::Dropped) ||
        (dropped && covered != 0) || (run.count == 0 && !dropped) || run.count > moved - covered) {
      return std::nullopt;
    }
    run.kind = static_cast<TerminalHostRun::Kind>(kind);
    covered += run.count;
    line_runs += run.kind == TerminalHostRun::Kind::Lines ? run.count : 0;
    promoted += run.kind == TerminalHostRun::Kind::Promote ? run.count : 0;
    if (promoted > kMaxHostTerminalDimension) {
      return std::nullopt;
    }
  }
  if (covered != moved || !GetLines(in, frame.scrollback_lines, line_runs) ||
      frame.scrollback_lines.size() != line_runs) {
    return std::nullopt;
  }

  const std::uint64_t screen = in.Varint();
  if (in.failed() || screen > rows) {
    return std::nullopt;
  }
  frame.screen_keep.resize(static_cast<std::size_t>(screen));
  std::size_t sent_rows = 0;
  for (std::size_t i = 0; i < frame.screen_keep.size(); i += 8) {
    const std::uint64_t bits = in.Le(1);
    for (std::size_t bit = 0; bit < 8 && i + bit < frame.screen_keep.size(); ++bit) {
      frame.screen_keep[i + bit] = (bits & (1u << bit)) != 0;
      sent_rows += frame.screen_keep[i + bit] ? 0 : 1;
    }
  }
  if (in.failed() || !GetLines(in, frame.screen_lines, sent_rows) ||
      frame.screen_lines.size() != sent_rows) {
    return std::nullopt;
  }

  const std::uint64_t present = in.Le(1);
  for (auto [bit, field] : {std::pair{kHasTitle, &frame.title},
                            std::pair{kHasWorkingDirectory, &frame.working_directory},
                            std::pair{kHasClipboard, &frame.clipboard}}) {
    if ((present & bit) != 0) {
      *field = std::string(in.Bytes(kMaxHostTerminalTextBytes));
    }
  }
  if ((present & kHasNotification) != 0) {
    TerminalHostNotification notification;
    notification.title = std::string(in.Bytes(kMaxHostTerminalTextBytes));
    notification.body = std::string(in.Bytes(kMaxHostTerminalTextBytes));
    frame.notification = std::move(notification);
  }
  if ((present & kHasExtras) != 0) {
    const std::uint64_t count = in.Varint();
    if (in.failed() || count == 0 || count > 0xffffu || count > in.remaining()) {
      return std::nullopt;
    }
    frame.extras.resize(static_cast<std::size_t>(count));
    for (TerminalHostCellExtra& extra : frame.extras) {
      const std::uint64_t id = in.Varint();
      if (in.failed() || id == 0 || id > 0xffffu) {
        return std::nullopt;
      }
      extra.id = static_cast<std::uint16_t>(id);
      extra.uri = std::string(in.Bytes(kMaxHostTerminalTextBytes));
    }
  }
  if ((present & kHasOpenUrl) != 0) {
    frame.open_url = std::string(in.Bytes(kMaxHostOpenUrlBytes));
  }
  if ((present & kHasUnderlineColors) != 0) {
    const std::uint64_t count = in.Varint();
    if (in.failed() || count == 0 || count > frame.extras.size()) {
      return std::nullopt;
    }
    for (std::uint64_t i = 0; i < count; ++i) {
      const std::uint64_t id = in.Varint();
      const auto found = std::ranges::lower_bound(frame.extras, id, {}, [](const TerminalHostCellExtra& extra) {
        return static_cast<std::uint64_t>(extra.id);
      });
      if (in.failed() || found == frame.extras.end() || found->id != id) {
        return std::nullopt;
      }
      found->underline_color = GetColor(in);
    }
  }
  if ((present & kHasEdit) != 0) {
    TerminalHostEdit edit;
    edit.token = in.Varint();
    edit.path = std::string(in.Bytes(kMaxHostEditPathBytes));
    const std::uint64_t line = in.Varint();
    edit.text = std::string(in.Bytes(kMaxHostEditBytes));
    if (in.failed() || edit.token == 0 || edit.path.empty() || line > 0xffffffffu) {
      return std::nullopt;
    }
    edit.line = static_cast<std::uint32_t>(line);
    frame.edit = std::move(edit);
  }
  const std::uint64_t more = in.Le(1);
  if ((more & ~static_cast<std::uint64_t>(kHasProgramStatus | kHasExitCode)) != 0) {
    return std::nullopt;
  }
  if ((more & kHasProgramStatus) != 0) {
    frame.program_status = GetProgramStatus(in);
    if (!frame.program_status) {
      return std::nullopt;
    }
  }
  if ((more & kHasExitCode) != 0) {
    const std::uint64_t exit_code = in.Varint();
    if (in.failed() || exit_code > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) {
      return std::nullopt;
    }
    frame.exit_code = static_cast<std::uint32_t>(exit_code);
  }
  if (in.failed() || !in.at_end()) {
    return std::nullopt;
  }
  return frame;
}

void EncodeTerminalLines(std::string& out, const std::vector<TerminalLine>& lines) {
  PutLines(out, lines);
}

std::optional<std::vector<TerminalLine>> DecodeTerminalLines(std::string_view bytes,
                                                             std::uint64_t max_lines) {
  ByteReader in(bytes);
  std::vector<TerminalLine> lines;
  if (!GetLines(in, lines, max_lines) || !in.at_end()) {
    return std::nullopt;
  }
  return lines;
}

void EncodeTerminalInputEvent(std::string& out, const TerminalInputEvent& event) {
  out.push_back(static_cast<char>(event.kind));
  PutVarint(out, event.seq);
  switch (event.kind) {
    case TerminalInputEvent::Kind::Key:
      out.push_back(static_cast<char>(event.key.key));
      PutVarint(out, event.key.codepoint);
      out.push_back(static_cast<char>((event.key.shift ? 1 : 0) | (event.key.alt ? 2 : 0) |
                                      (event.key.ctrl ? 4 : 0) | (event.key.super ? 8 : 0)));
      break;
    case TerminalInputEvent::Kind::Paste:
    case TerminalInputEvent::Kind::Bytes:
      PutBytes(out, event.text);
      break;
    case TerminalInputEvent::Kind::MouseButton:
    case TerminalInputEvent::Kind::MouseMotion:
      out.push_back(static_cast<char>(event.button));
      out.push_back(static_cast<char>(event.pressed ? 1 : 0));
      PutVarint(out, event.row);
      PutVarint(out, event.column);
      PutVarint(out, event.modifiers);
      break;
    case TerminalInputEvent::Kind::Focus:
      out.push_back(static_cast<char>(event.pressed ? 1 : 0));
      break;
  }
}

bool DecodeTerminalInputEvents(std::string_view bytes, std::vector<TerminalInputEvent>& out) {
  ByteReader in(bytes);
  while (!in.at_end()) {
    TerminalInputEvent event;
    const std::uint64_t kind = in.Le(1);
    event.seq = in.Varint();
    if (in.failed() || kind > TerminalInputEvent::kLastKind) {
      return false;
    }
    event.kind = static_cast<TerminalInputEvent::Kind>(kind);
    switch (event.kind) {
      case TerminalInputEvent::Kind::Key: {
        const std::uint64_t key = in.Le(1);
        const std::uint64_t codepoint = in.Varint();
        const std::uint64_t mods = in.Le(1);
        if (key > TerminalKeyPress::kLastKey || codepoint > 0x10ffffu) {
          return false;
        }
        event.key.key = static_cast<TerminalKeyPress::Key>(key);
        event.key.codepoint = static_cast<char32_t>(codepoint);
        event.key.shift = (mods & 1) != 0;
        event.key.alt = (mods & 2) != 0;
        event.key.ctrl = (mods & 4) != 0;
        event.key.super = (mods & 8) != 0;
        break;
      }
      case TerminalInputEvent::Kind::Paste:
      case TerminalInputEvent::Kind::Bytes:
        event.text = std::string(in.Bytes(kMaxHostTerminalTextBytes));
        break;
      case TerminalInputEvent::Kind::MouseButton:
      case TerminalInputEvent::Kind::MouseMotion: {
        const std::uint64_t button = in.Le(1);
        event.pressed = in.Le(1) != 0;
        const std::uint64_t row = in.Varint();
        const std::uint64_t column = in.Varint();
        const std::uint64_t modifiers = in.Varint();
        if (button > static_cast<std::uint8_t>(TerminalMouseButton::WheelDown) ||
            row > kMaxHostTerminalDimension || column > kMaxHostTerminalDimension ||
            modifiers > 0xffffu) {
          return false;
        }
        event.button = static_cast<TerminalMouseButton>(button);
        event.row = static_cast<std::uint32_t>(row);
        event.column = static_cast<std::uint32_t>(column);
        event.modifiers = static_cast<util::KeyModifiers>(modifiers);
        break;
      }
      case TerminalInputEvent::Kind::Focus:
        event.pressed = in.Le(1) != 0;
        break;
    }
    if (in.failed()) {
      return false;
    }
    out.push_back(std::move(event));
  }
  return true;
}


namespace {

constexpr std::size_t kTerminalColorCount = 2 + std::tuple_size_v<util::AnsiPalette>;

template <class Colors, class Visit>
void ForEachTerminalColor(Colors& colors, Visit&& visit) {
  visit(colors.foreground);
  visit(colors.background);
  for (auto& entry : colors.ansi) {
    visit(entry);
  }
}

}

std::string EncodeTerminalColors(const TerminalColors& colors) {
  std::string out;
  out.reserve(kTerminalColorCount * 6);
  ForEachTerminalColor(colors, [&](const util::Rgba8& color) {
    util::AppendHexByte(out, color.r);
    util::AppendHexByte(out, color.g);
    util::AppendHexByte(out, color.b);
  });
  return out;
}

std::optional<TerminalColors> DecodeTerminalColors(std::string_view text) {
  if (text.size() != kTerminalColorCount * 6) {
    return std::nullopt;
  }
  TerminalColors colors;
  bool valid = true;
  std::size_t at = 0;
  ForEachTerminalColor(colors, [&](util::Rgba8& color) {
    const auto red = util::ParseHexByte(text[at], text[at + 1]);
    const auto green = util::ParseHexByte(text[at + 2], text[at + 3]);
    const auto blue = util::ParseHexByte(text[at + 4], text[at + 5]);
    at += 6;
    valid = valid && red && green && blue;
    color = util::Rgba8{red.value_or(0), green.value_or(0), blue.value_or(0), 0xff};
  });
  return valid ? std::optional<TerminalColors>(colors) : std::nullopt;
}

}
