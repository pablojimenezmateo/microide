#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "mobile/BridgeSupport.h"
#include "mobile/BridgeText.h"
#include "mobile/LinkTerminalHost.h"
#include "mobile/MobileLink.h"
#include "project/remote/RemoteConnection.h"
#include "mobile/RecordedTerminalHost.h"
#include "mobile/TerminalFrameLayout.h"
#include "mobile/TerminalScreen.h"

struct MiTerminal {
  MiTerminal(std::unique_ptr<microide::mobile::TerminalOnlyLauncher> host, std::size_t rows, std::size_t columns,
             bool on_link)
      : host(std::move(host)), screen(rows, columns), on_link(on_link) {}
  MiTerminal(const MiTerminal&) = delete;
  MiTerminal& operator=(const MiTerminal&) = delete;
  ~MiTerminal() {
    if (on_link) {
      screen.Detach();
    }
  }

  std::unique_ptr<microide::mobile::TerminalOnlyLauncher> host;
  microide::mobile::TerminalScreen screen;
  const bool on_link;
};

namespace {

namespace mobile = microide::mobile;
namespace frame = microide::mobile::frame;

std::size_t Count(int value) { return value > 0 ? static_cast<std::size_t>(value) : 0; }

MiTerminal* Opened(std::unique_ptr<microide::mobile::TerminalOnlyLauncher> host, int rows, int columns,
                   microide::mobile::TerminalStart start, bool on_link) {
  auto terminal = std::make_unique<MiTerminal>(std::move(host), Count(rows), Count(columns), on_link);
  if (!terminal->screen.Open(*terminal->host, std::move(start))) {
    return nullptr;
  }
  return terminal.release();
}

MiTerminal* OpenedOnLink(MiLink* link, int rows, int columns, mobile::TerminalStart start) {
  auto host = std::make_unique<mobile::LinkTerminalHost>(link->link->connection());
  if (!host->Ready()) {
    return nullptr;
  }
  return Opened(std::move(host), rows, columns, std::move(start), true);
}

microide::util::Rgba8 FromArgb(unsigned int argb) {
  return microide::util::Rgba8{.r = static_cast<std::uint8_t>(argb >> 16),
                               .g = static_cast<std::uint8_t>(argb >> 8),
                               .b = static_cast<std::uint8_t>(argb),
                               .a = static_cast<std::uint8_t>(argb >> 24)};
}

}

MiTerminal* mi_terminal_open_recording(MiText recording_path, MiText shell_path, MiText after, int rows,
                                       int columns, int prefetch_lines) {
  if (recording_path.bytes == nullptr || shell_path.bytes == nullptr || after.bytes == nullptr) {
    return nullptr;
  }
  return Opened(std::make_unique<mobile::RecordedTerminalHost>(std::string(mobile::Text(recording_path)),
                                                               std::string(mobile::Text(shell_path)),
                                                               std::string(mobile::Text(after)), Count(prefetch_lines)),
                rows, columns, {}, false);
}

MiTerminal* mi_terminal_attach(MiLink* link, long long handle, int rows, int columns) {
  if (link == nullptr || handle <= 0) {
    return nullptr;
  }
  return OpenedOnLink(
      link, rows, columns,
      {.attach = microide::terminal::ListedTerminal{{.handle = static_cast<std::uint64_t>(handle)}}});
}

MiTerminal* mi_terminal_start(MiLink* link, MiText root, MiText command, int rows, int columns) {
  const std::string_view folder = mobile::Text(root);
  if (link == nullptr || root.bytes == nullptr || command.bytes == nullptr || (!folder.empty() && folder.front() != '/')) {
    return nullptr;
  }
  return OpenedOnLink(link, rows, columns, {.folder = std::string(folder), .command = std::string(mobile::Text(command))});
}

int mi_terminal_end(MiTerminal* terminal) { return terminal->screen.End() ? 1 : 0; }

void mi_terminal_close(MiTerminal* terminal) { delete terminal; }

int mi_terminal_wake_fd(MiTerminal* terminal) { return terminal->screen.wake_fd(); }

void mi_terminal_set_palette(MiTerminal* terminal, const unsigned int* argb, size_t count) {
  if (argb == nullptr || count < frame::kPaletteSlots) {
    return;
  }
  mobile::TerminalScreenPalette palette;
  palette.paint.foreground = FromArgb(argb[frame::kPaletteForeground]);
  palette.paint.background = FromArgb(argb[frame::kPaletteBackground]);
  palette.paint.selection = FromArgb(argb[frame::kPaletteSelection]);
  palette.paint.find_match = FromArgb(argb[frame::kPaletteFindMatch]);
  palette.paint.find_current = FromArgb(argb[frame::kPaletteFindCurrent]);
  palette.cursor = FromArgb(argb[frame::kPaletteCursor]);
  for (std::size_t index = 0; index < palette.paint.ansi.size(); ++index) {
    palette.paint.ansi[index] = FromArgb(argb[frame::kPaletteAnsi + index]);
  }
  terminal->screen.SetPalette(palette);
}

void mi_terminal_resize(MiTerminal* terminal, int rows, int columns) {
  terminal->screen.Resize(Count(rows), Count(columns));
}

void mi_terminal_repaint(MiTerminal* terminal) { terminal->screen.Repaint(); }

void mi_terminal_scroll(MiTerminal* terminal, int rows_toward_older) { terminal->screen.Scroll(rows_toward_older); }

void mi_terminal_follow_output(MiTerminal* terminal) { terminal->screen.FollowTail(); }

int mi_terminal_frame(MiTerminal* terminal) { return terminal->screen.Frame() ? 1 : 0; }

int* mi_terminal_ops(MiTerminal* terminal, size_t* count) {
  const std::span<std::int32_t> ops = terminal->screen.ops();
  *count = ops.size();
  return ops.data();
}

unsigned short* mi_terminal_text(MiTerminal* terminal, size_t* count) {
  const std::span<char16_t> text = terminal->screen.text();
  *count = text.size();
  return reinterpret_cast<unsigned short*>(text.data());
}

int mi_terminal_key(MiTerminal* terminal, int keycode, int meta_state, int unicode, int base) {
  return terminal->screen.Key(mobile::AndroidKeyEvent{.keycode = keycode,
                                                       .meta_state = meta_state,
                                                       .unicode = static_cast<char32_t>(std::max(unicode, 0)),
                                                       .base = static_cast<char32_t>(std::max(base, 0))})
             ? 1
             : 0;
}

void mi_terminal_commit_text(MiTerminal* terminal, MiText utf8) { terminal->screen.CommitText(mobile::Text(utf8)); }

void mi_terminal_paste(MiTerminal* terminal, MiText utf8) { terminal->screen.Paste(mobile::Text(utf8)); }

void mi_terminal_repeat_key(MiTerminal* terminal) { terminal->screen.RepeatKey(); }

void mi_terminal_tap_modifier(MiTerminal* terminal, int modifier) {
  terminal->screen.TapModifier(static_cast<unsigned>(std::max(modifier, 0)));
}

int mi_terminal_select_word(MiTerminal* terminal, int row, int column) {
  return terminal->screen.SelectWord(Count(row), Count(column)) ? 1 : 0;
}

void mi_terminal_extend_selection(MiTerminal* terminal, int row, int column) {
  terminal->screen.ExtendSelection(Count(row), Count(column));
}

void mi_terminal_clear_selection(MiTerminal* terminal) { terminal->screen.ClearSelection(); }

char* mi_terminal_selection_text(MiTerminal* terminal) {
  return mobile::BridgeText(terminal->screen.SelectionText());
}

char* mi_terminal_link_at(MiTerminal* terminal, int row, int column) {
  return mobile::BridgeText(terminal->screen.LinkAt(Count(row), Count(column)));
}
