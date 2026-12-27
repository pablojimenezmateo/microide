#pragma once

#include <poll.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mobile/MobileBridge.h"
#include "mobile/TerminalFrameLayout.h"
#include "mobile/TerminalScreen.h"
#include "mobile/Utf16.h"
#include "util/StringUtil.h"

namespace microide::tests::phone {

namespace frame = mobile::frame;

struct Glyph {
  std::int32_t column = 0;
  std::int32_t color = 0;
  std::int32_t face = 0;
  std::string text;
};

struct Row {
  std::vector<std::array<std::int32_t, 3>> fills;
  std::vector<Glyph> glyphs;
  std::vector<std::array<std::int32_t, 6>> decorations;

  std::string Text() const {
    std::string text;
    for (const Glyph& glyph : glyphs) {
      while (util::Utf8CodepointCount(text) < static_cast<std::size_t>(glyph.column)) {
        text.push_back(' ');
      }
      text += glyph.text;
    }
    return text;
  }

  const Glyph* GlyphAt(std::int32_t column) const {
    for (const Glyph& glyph : glyphs) {
      if (column >= glyph.column &&
          column < glyph.column + static_cast<std::int32_t>(util::Utf8CodepointCount(glyph.text))) {
        return &glyph;
      }
    }
    return nullptr;
  }
};

struct Model {
  std::array<std::int32_t, frame::kHeaderInts> header{};
  std::map<std::int32_t, Row> rows;
  std::size_t frames = 0;
  std::size_t bells = 0;
  std::size_t last_damaged = 0;
  std::string cursor_glyph;

  std::string RowText(std::int32_t row) const {
    const auto it = rows.find(row);
    return it == rows.end() ? std::string() : it->second.Text();
  }

  bool AnyRowContains(std::string_view needle) const {
    return std::ranges::any_of(rows, [&](const auto& entry) { return entry.second.Text().find(needle) != std::string::npos; });
  }

  std::string ScreenText() const {
    std::string text;
    for (std::int32_t row = 0; row < header[frame::kRows]; ++row) {
      text += RowText(row) + "\n";
    }
    return text;
  }

  std::size_t RowsEqualTo(std::string_view text) const {
    return static_cast<std::size_t>(std::ranges::count_if(rows, [&](const auto& entry) { return entry.second.Text() == text; }));
  }
};

inline std::string Utf8(const unsigned short* text, std::int32_t offset, std::int32_t length) {
  const std::span<const unsigned short> units(text + offset, static_cast<std::size_t>(length));
  std::string out;
  for (std::size_t index = 0; index < units.size();) {
    util::AppendUtf8(out, mobile::DecodeUtf16(units, index));
  }
  return out;
}

inline void Apply(const int* ops, const unsigned short* text, Model& model) {
  std::copy(ops, ops + frame::kHeaderInts, model.header.begin());
  if ((ops[frame::kFlags] & frame::kEveryRow) != 0) {
    model.rows.clear();
  }
  model.cursor_glyph = Utf8(text, ops[frame::kCursorGlyphOffset], ops[frame::kCursorGlyphLength]);
  std::size_t at = frame::kHeaderInts;
  model.last_damaged = static_cast<std::size_t>(ops[frame::kDamagedRows]);
  for (std::size_t damaged = 0; damaged < model.last_damaged; ++damaged) {
    Row row;
    const std::int32_t index = ops[at];
    const std::int32_t fills = ops[at + 1];
    const std::int32_t glyphs = ops[at + 2];
    const std::int32_t decorations = ops[at + 3];
    at += frame::kRowHeaderInts;
    for (std::int32_t fill = 0; fill < fills; ++fill, at += frame::kFillInts) {
      row.fills.push_back({ops[at], ops[at + 1], ops[at + 2]});
    }
    for (std::int32_t glyph = 0; glyph < glyphs; ++glyph, at += frame::kGlyphInts) {
      row.glyphs.push_back(Glyph{.column = ops[at],
                                 .color = ops[at + 1],
                                 .face = ops[at + 2],
                                 .text = Utf8(text, ops[at + 3], ops[at + 4])});
    }
    for (std::int32_t stroke = 0; stroke < decorations; ++stroke, at += frame::kDecorationInts) {
      row.decorations.push_back({ops[at], ops[at + 1], ops[at + 2], ops[at + 3], ops[at + 4], ops[at + 5]});
    }
    model.rows[index] = std::move(row);
  }
  ++model.frames;
  model.bells += ops[frame::kBell] != 0 ? 1 : 0;
}

inline void Apply(MiTerminal* terminal, Model& model) {
  std::size_t op_count = 0;
  std::size_t text_count = 0;
  const int* ops = mi_terminal_ops(terminal, &op_count);
  Apply(ops, mi_terminal_text(terminal, &text_count), model);
}

inline bool FrameInto(MiTerminal* terminal, Model& model) {
  if (mi_terminal_frame(terminal) == 0) {
    return false;
  }
  Apply(terminal, model);
  return true;
}

inline bool WokenWithin(MiTerminal* terminal, std::chrono::milliseconds timeout) {
  pollfd fd{.fd = mi_terminal_wake_fd(terminal), .events = POLLIN, .revents = 0};
  return ::poll(&fd, 1, static_cast<int>(timeout.count())) > 0;
}

inline bool PumpUntil(MiTerminal* terminal, Model& model, const std::function<bool(const Model&)>& done,
               std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    FrameInto(terminal, model);
    if (done(model)) {
      return true;
    }
    WokenWithin(terminal, std::chrono::milliseconds(50));
  }
  return false;
}

class WatchedScreen {
 public:
  WatchedScreen(std::size_t rows, std::size_t columns) : screen(rows, columns) {}

  void Frame(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
    if (screen.Frame(now)) {
      Apply(screen.ops().data(), reinterpret_cast<const unsigned short*>(screen.text().data()), model);
    }
  }

  bool Reaches(const std::function<bool(const Model&)>& done,
               const std::function<std::chrono::steady_clock::time_point()>& now = std::chrono::steady_clock::now,
               std::chrono::milliseconds timeout = std::chrono::seconds(20)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      Frame(now());
      if (done(model)) {
        return true;
      }
      pollfd wake{.fd = screen.wake_fd(), .events = POLLIN, .revents = 0};
      ::poll(&wake, 1, 50);
    }
    return false;
  }

  void AwaitShown(std::string_view text) {
    Await([&] {
      Frame();
      return model.ScreenText().find(text) != std::string::npos;
    }, [&] { return "the phone to show '" + std::string(text) + "':\n" + model.ScreenText(); });
  }

  mobile::TerminalScreen screen;
  Model model;
};

struct Closer {
  void operator()(MiTerminal* terminal) const { mi_terminal_close(terminal); }
};
using Terminal = std::unique_ptr<MiTerminal, Closer>;

}
