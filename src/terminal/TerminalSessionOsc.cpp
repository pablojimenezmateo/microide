#include "terminal/TerminalSession.h"

#include "terminal/TerminalAnsiColors.h"
#include "terminal/TerminalOscClipboard.h"
#include "util/AnsiPalette.h"
#include "util/Hex.h"
#include "util/Parse.h"
#include "util/StringUtil.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <unistd.h>

namespace microide::terminal {

namespace {

int CommandFinishedExitCode(std::string_view payload) {
  const std::size_t start = payload.find(';');
  if (start == std::string_view::npos) {
    return 0;
  }
  std::string_view code = payload.substr(start + 1);
  code = code.substr(0, code.find(';'));
  const std::optional<std::int64_t> parsed = util::ParseInt64(code);
  return parsed.has_value() && *parsed > 0 && *parsed <= std::numeric_limits<std::int32_t>::max()
             ? static_cast<int>(*parsed)
             : 0;
}

std::string FormatOscRgbReply(util::Rgba8 color) {
  static constexpr char kHex[] = "0123456789abcdef";
  const auto component = [](std::uint8_t value) {
    std::string out;
    out.push_back(kHex[value >> 4]);
    out.push_back(kHex[value & 0xF]);
    out.push_back(kHex[value >> 4]);
    out.push_back(kHex[value & 0xF]);
    return out;
  };
  return "rgb:" + component(color.r) + "/" + component(color.g) + "/" + component(color.b);
}

std::string LocalHostNameLower() {
  char buffer[256] = {0};
  if (::gethostname(buffer, sizeof(buffer) - 1) != 0) {
    return {};
  }
  std::string name(buffer);
  if (const std::size_t dot = name.find('.'); dot != std::string::npos) {
    name.resize(dot);
  }
  for (char& ch : name) {
    ch = util::ToLowerAsciiChar(static_cast<char>(ch));
  }
  return name;
}

bool Osc7HostIsLocal(std::string_view host) {
  if (host.empty()) {
    return true;
  }
  std::string host_lower(host);
  for (char& ch : host_lower) {
    ch = util::ToLowerAsciiChar(static_cast<char>(ch));
  }
  if (const std::size_t dot = host_lower.find('.'); dot != std::string::npos) {
    host_lower.resize(dot);
  }
  if (host_lower == "localhost") {
    return true;
  }
  const std::string local = LocalHostNameLower();
  return !local.empty() && host_lower == local;
}

std::string DecodeOsc7Path(std::string_view payload) {
  std::string_view path = payload;
  if (path.rfind("file://", 0) == 0) {
    path.remove_prefix(7);
    const std::size_t slash = path.find('/');
    if (slash == std::string_view::npos) {
      return {};
    }
    if (!Osc7HostIsLocal(path.substr(0, slash))) {
      return {};
    }
    path = path.substr(slash);
  }
  return util::PercentDecode(path);
}

std::string NormalizeLinkUri(std::string_view uri) {
  constexpr std::string_view kFile = "file://";
  if (uri.size() < kFile.size() ||
      !util::EqualsAsciiCaseInsensitive(uri.substr(0, kFile.size()), kFile)) {
    return std::string(uri);
  }
  const std::string_view rest = uri.substr(kFile.size());
  const std::size_t slash = rest.find('/');
  if (slash == std::string_view::npos || !Osc7HostIsLocal(rest.substr(0, slash))) {
    return std::string(uri);
  }
  return std::string(kFile) + util::PercentDecode(rest.substr(slash));
}

}

void TerminalSession::HandleOscSequenceLocked(std::string_view sequence) {
  if (sequence.empty() || sequence.front() != ']') {
    return;
  }

  if (const auto clipboard = DecodeOsc52ClipboardPayload(sequence)) {
    pending_clipboard_text_ = *clipboard;
    return;
  }

  const std::string_view body = sequence.substr(1);
  const std::size_t separator = body.find(';');
  if (separator == std::string_view::npos) {
    return;
  }

  const std::string_view command = body.substr(0, separator);
  const std::string_view payload = body.substr(separator + 1);

  if (command == "0" || command == "1" || command == "2") {
    AssignSanitizedOscTitle(program_title_, payload);
    return;
  }

  if (command == "7501") {
    if (const std::string_view reply = program_status_.Handle(payload); !reply.empty()) {
      SendBytesLocked(std::string(reply));
    }
    return;
  }

  if (command == "133") {
    if (payload == "A" || payload.starts_with("A;")) {
      program_status_.DropTransient();
    } else if (payload == "D" || payload.starts_with("D;")) {
      failed_exit_code_ = CommandFinishedExitCode(payload);
    }
    return;
  }

  if (command == "22") {
    if (const std::optional<TerminalPointerShape> shape = TerminalPointerShapeFromOsc22(payload);
        shape.has_value() && *shape != mouse_.pointer_shape) {
      mouse_.pointer_shape = *shape;
      AdvanceSnapshotGenerationLocked();
    }
    return;
  }

  if (command == "7") {
    std::string decoded = DecodeOsc7Path(payload);
    if (!decoded.empty()) {
      reported_working_directory_ = std::filesystem::path(std::move(decoded));
    }
    return;
  }

  if (command == "10" || command == "11" || command == "12") {
    if (payload.find('?') != std::string_view::npos) {
      const util::Rgba8 color = command == "11" ? colors_.background : colors_.foreground;
      SendBytesLocked("\x1b]" + std::string(command) + ";" + FormatOscRgbReply(color) + "\x1b\\");
    }
    return;
  }

  if (command == "4") {
    const std::size_t inner = payload.find(';');
    if (inner != std::string_view::npos &&
        payload.find('?', inner) != std::string_view::npos) {
      const int index = static_cast<int>(std::clamp<std::int64_t>(
          util::ParseInt64(payload.substr(0, inner)).value_or(0), 0, 255));
      SendBytesLocked("\x1b]4;" + std::to_string(index) + ";" +
                      FormatOscRgbReply(util::Ansi256Color(index, colors_.ansi)) + "\x1b\\");
    }
    return;
  }

  const auto sanitized = [](std::string_view text) {
    constexpr std::size_t kMaxNotificationBytes = 512;
    std::string out;
    out.reserve(std::min(text.size(), kMaxNotificationBytes));
    for (const char c : text.substr(0, util::Utf8ByteBudgetPrefixLength(text, kMaxNotificationBytes))) {
      out.push_back(static_cast<unsigned char>(c) < 0x20 ? ' ' : c);
    }
    return out;
  };
  if (command == "9") {
    const std::size_t digits = payload.find_first_not_of("0123456789");
    const bool subcommand = digits != 0 && digits != std::string_view::npos && payload[digits] == ';';
    if (!subcommand && !payload.empty()) {
      pending_notification_ = Notification{.title = {}, .body = sanitized(payload)};
    }
    return;
  }
  if (command == "777") {
    if (payload.rfind("notify;", 0) == 0) {
      const std::string_view rest = payload.substr(7);
      const std::size_t split = rest.find(';');
      pending_notification_ =
          Notification{.title = sanitized(rest.substr(0, split)),
                       .body = split == std::string_view::npos ? std::string()
                                                               : sanitized(rest.substr(split + 1))};
    }
    return;
  }

  if (command == "8") {
    const std::size_t split = payload.find(';');
    const std::string_view uri =
        split == std::string_view::npos ? std::string_view{} : payload.substr(split + 1);
    pen_link_uri_ = uri.empty() ? std::string() : NormalizeLinkUri(uri);
    current_extra_ = InternExtraLocked(pen_link_uri_, pen_underline_color_);
    return;
  }
}

std::optional<TerminalSession::Notification> TerminalSession::ConsumeNotification() {
  std::scoped_lock lock(mutex_);
  std::optional<Notification> pending = std::move(pending_notification_);
  pending_notification_.reset();
  return pending;
}

std::vector<ProgramStatusRecord> TerminalSession::ProgramStatusSnapshot(std::uint64_t* generation) const {
  std::scoped_lock lock(mutex_);
  if (generation != nullptr) {
    *generation = program_status_.table().generation();
  }
  const std::span<const ProgramStatusRecord> records = program_status_.table().records();
  return {records.begin(), records.end()};
}

std::uint16_t TerminalSession::InternExtraLocked(std::string_view uri, TerminalColor underline_color) {
  if (const std::uint16_t id = extras_.Intern(uri, underline_color); id != 0 || extras_.HasRoomFor(1)) {
    return id;
  }
  MakeRoomForExtrasLocked(1);
  return extras_.Intern(uri, underline_color);
}

void TerminalSession::MakeRoomForExtrasLocked(std::size_t count) {
  if (extras_.HasRoomFor(count)) {
    return;
  }
  std::vector<bool> live(TerminalCellExtraTable::kMaxEntries + 1, false);
  live[current_extra_] = true;
  const auto mark = [&live](const std::deque<TerminalLine>& lines) {
    for (const TerminalLine& line : lines) {
      for (const TerminalCell& cell : line.cells) {
        live[cell.extra] = true;
      }
    }
  };
  mark(lines_);
  mark(primary_screen_.lines);
  mark(alternate_screen_.lines);
  if (host_.primary_stash.has_value()) {
    mark(*host_.primary_stash);
  }
  live[0] = false;
  extras_.Retain(live);
}

std::string TerminalSession::LinkUri(std::uint16_t extra) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return std::string(extras_.Uri(extra));
}

bool TerminalSession::HasProgramTitle() const {
  std::scoped_lock lock(mutex_);
  return !program_title_.empty();
}

void TerminalSession::SetColors(const TerminalColors& colors) {
  std::shared_ptr<TerminalHostChannel> host;
  {
    std::scoped_lock lock(mutex_);
    if (colors_ == colors) {
      return;
    }
    const bool was_dark = util::IsDarkColor(colors_.background);
    colors_ = colors;
    host = host_.channel;
    if (host == nullptr && color_scheme_updates_ && util::IsDarkColor(colors_.background) != was_dark) {
      SendBytesLocked(util::IsDarkColor(colors_.background) ? "\x1b[?997;1n" : "\x1b[?997;2n");
    }
  }
  if (host != nullptr) {
    host->SetColors(colors);
    return;
  }
  FlushPendingReply();
}

TerminalColors TerminalSession::Colors() const {
  std::scoped_lock lock(mutex_);
  return colors_;
}

}
