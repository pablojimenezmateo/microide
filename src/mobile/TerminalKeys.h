#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "terminal/TerminalInput.h"

namespace microide::terminal {
class TerminalSession;
}

namespace microide::mobile {

inline constexpr unsigned kModifierCtrl = 1u << 0;
inline constexpr unsigned kModifierAlt = 1u << 1;
inline constexpr unsigned kModifierShift = 1u << 2;
inline constexpr unsigned kStickyModifiers = kModifierCtrl | kModifierAlt | kModifierShift;

class StickyModifiers {
 public:
  void Tap(unsigned modifier);
  unsigned armed() const { return armed_; }
  unsigned locked() const { return locked_; }
  unsigned held() const { return armed_ | locked_; }
  unsigned Take();

 private:
  unsigned armed_ = 0;
  unsigned locked_ = 0;
};

struct AndroidKeyEvent {
  int keycode = 0;
  int meta_state = 0;
  char32_t unicode = 0;
  char32_t base = 0;
};

std::optional<terminal::TerminalKeyPress> AndroidKeyPress(const AndroidKeyEvent& event, unsigned modifiers);

bool SendAndroidText(terminal::TerminalSession& session, const AndroidKeyEvent& event, StickyModifiers& modifiers);

void SendCommittedText(terminal::TerminalSession& session, std::string_view text, StickyModifiers& modifiers);

}
