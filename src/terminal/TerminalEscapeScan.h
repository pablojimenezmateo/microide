#pragma once

#include <string>

namespace microide::terminal {

enum class TerminalEscapeMode {
  None,
  AfterEscape,
  Csi,
  Osc,
  Intermediate,
  StringPayload,
};

struct TerminalEscapeScan {
  TerminalEscapeMode mode = TerminalEscapeMode::None;
  std::string sequence;
  bool osc_escape_pending = false;
  std::string pending_utf8;

  void Enter(TerminalEscapeMode to) {
    sequence.clear();
    mode = to;
    osc_escape_pending = false;
  }

  void Reset() {
    Enter(TerminalEscapeMode::None);
    pending_utf8.clear();
  }
};

}
