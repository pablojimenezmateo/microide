#include "TestSupport.h"
#include "TerminalSessionTestAccess.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "terminal/TerminalInput.h"
#include "terminal/TerminalSession.h"

namespace microide::tests {
namespace {

using Key = terminal::TerminalKeyPress::Key;

enum class Shape { Cursor, Tilde, Function, Tab, Escape };

struct RowKey {
  std::string_view name;
  Key key;
  Shape shape;
  std::string_view code;
};

constexpr std::array kRowKeys{
    RowKey{"Esc", Key::Escape, Shape::Escape, ""},
    RowKey{"Tab", Key::Tab, Shape::Tab, ""},
    RowKey{"Up", Key::Up, Shape::Cursor, "A"},
    RowKey{"Down", Key::Down, Shape::Cursor, "B"},
    RowKey{"Right", Key::Right, Shape::Cursor, "C"},
    RowKey{"Left", Key::Left, Shape::Cursor, "D"},
    RowKey{"Home", Key::Home, Shape::Cursor, "H"},
    RowKey{"End", Key::End, Shape::Cursor, "F"},
    RowKey{"Ins", Key::Insert, Shape::Tilde, "2"},
    RowKey{"Del", Key::Delete, Shape::Tilde, "3"},
    RowKey{"PgUp", Key::PageUp, Shape::Tilde, "5"},
    RowKey{"PgDn", Key::PageDown, Shape::Tilde, "6"},
    RowKey{"F1", Key::F1, Shape::Function, "P"},
    RowKey{"F2", Key::F2, Shape::Function, "Q"},
    RowKey{"F3", Key::F3, Shape::Function, "R"},
    RowKey{"F4", Key::F4, Shape::Function, "S"},
    RowKey{"F5", Key::F5, Shape::Tilde, "15"},
    RowKey{"F6", Key::F6, Shape::Tilde, "17"},
    RowKey{"F7", Key::F7, Shape::Tilde, "18"},
    RowKey{"F8", Key::F8, Shape::Tilde, "19"},
    RowKey{"F9", Key::F9, Shape::Tilde, "20"},
    RowKey{"F10", Key::F10, Shape::Tilde, "21"},
    RowKey{"F11", Key::F11, Shape::Tilde, "23"},
    RowKey{"F12", Key::F12, Shape::Tilde, "24"},
};

struct Modifiers {
  bool shift = false;
  bool alt = false;
  bool ctrl = false;

  int Param() const { return 1 + (shift ? 1 : 0) + (alt ? 2 : 0) + (ctrl ? 4 : 0); }
  std::string Name() const {
    std::string name;
    name += ctrl ? "Ctrl+" : "";
    name += alt ? "Alt+" : "";
    name += shift ? "Shift+" : "";
    return name;
  }
};

std::string XtermBytes(const RowKey& row, Modifiers modifiers, bool application_cursor) {
  const std::string param = std::to_string(modifiers.Param());
  const bool modified = modifiers.Param() > 1;
  const std::string code(row.code);
  switch (row.shape) {
    case Shape::Cursor:
      if (modified) {
        return "\x1b[1;" + param + code;
      }
      return (application_cursor ? "\x1bO" : "\x1b[") + code;
    case Shape::Function:
      return modified ? "\x1b[1;" + param + code : "\x1bO" + code;
    case Shape::Tilde:
      return "\x1b[" + code + (modified ? ";" + param : std::string()) + "~";
    case Shape::Tab:
      if (modifiers.shift) {
        return "\x1b[Z";
      }
      return modifiers.alt ? "\x1b\t" : "\t";
    case Shape::Escape:
      return modifiers.alt ? "\x1b\x1b" : "\x1b";
  }
  return {};
}

std::string Visible(std::string_view bytes) {
  std::string out;
  for (const char c : bytes) {
    if (c == '\x1b') {
      out += "^[";
    } else if (c == '\t') {
      out += "^I";
    } else {
      out += c;
    }
  }
  return out;
}

std::string SentFor(terminal::TerminalSession& session, const terminal::TerminalKeyPress& press) {
  TerminalSessionTestAccess::ClearSentBytes(session);
  session.SendKeyPress(press);
  return TerminalSessionTestAccess::SentBytes(session);
}

void TestEveryRowKeyEncodesAsXtermWithEachModifierInBothCursorModes() {
  std::size_t checked = 0;
  std::string mismatches;
  for (const bool application_cursor : {false, true}) {
    terminal::TerminalSession session;
    TerminalSessionTestAccess::Reset(session, 24, 80);
    TerminalSessionTestAccess::AppendOutput(session, application_cursor ? "\x1b[?1h" : "\x1b[?1l");
    for (const RowKey& row : kRowKeys) {
      for (int bits = 0; bits < 8; ++bits) {
        const Modifiers modifiers{.shift = (bits & 1) != 0, .alt = (bits & 2) != 0, .ctrl = (bits & 4) != 0};
        terminal::TerminalKeyPress press;
        press.key = row.key;
        press.shift = modifiers.shift;
        press.alt = modifiers.alt;
        press.ctrl = modifiers.ctrl;
        const std::string sent = SentFor(session, press);
        const std::string wanted = XtermBytes(row, modifiers, application_cursor);
        if (sent != wanted) {
          mismatches += "\n  " + modifiers.Name() + std::string(row.name) +
                        (application_cursor ? " in application cursor mode" : "") + " sends " + Visible(sent) +
                        ", xterm sends " + Visible(wanted);
        }
        ++checked;
      }
    }
  }
  Expect(checked == kRowKeys.size() * 8 * 2, "every key, modifier set and cursor mode is checked");
  Expect(mismatches.empty(), [&] { return "row keys that differ from xterm:" + mismatches; });
}

void TestEscapeUnderTheKittyProtocolStaysCsiU() {
  terminal::TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 24, 80);
  TerminalSessionTestAccess::AppendOutput(session, "\x1b[=1;1u");
  terminal::TerminalKeyPress escape;
  escape.key = Key::Escape;
  Expect(SentFor(session, escape) == "\x1b[27u", "Esc is CSI 27 u");
  escape.alt = true;
  Expect(SentFor(session, escape) == "\x1b[27;3u", "Alt+Esc is CSI 27;3 u, not the legacy ESC ESC");
}

}

void RegisterTerminalKeyEncodingTests(std::vector<TestCase>& tests) {
  AddTest(tests, "TerminalKeyEncoding/EveryRowKeyEncodesAsXtermWithEachModifierInBothCursorModes",
          TestEveryRowKeyEncodesAsXtermWithEachModifierInBothCursorModes);
  AddTest(tests, "TerminalKeyEncoding/EscapeUnderTheKittyProtocolStaysCsiU", TestEscapeUnderTheKittyProtocolStaysCsiU);
}

}
