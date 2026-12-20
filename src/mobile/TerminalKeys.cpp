#include "mobile/TerminalKeys.h"

#include <optional>
#include <string>

#include "terminal/TerminalInput.h"
#include "terminal/TerminalSession.h"
#include "util/StringUtil.h"

namespace microide::mobile {

namespace {

constexpr int kMetaShift = 0x1;
constexpr int kMetaAlt = 0x2;
constexpr int kMetaCtrl = 0x1000;
constexpr int kMetaMeta = 0x10000;

constexpr int kKeycodeDpadUp = 19;
constexpr int kKeycodeDpadDown = 20;
constexpr int kKeycodeDpadLeft = 21;
constexpr int kKeycodeDpadRight = 22;
constexpr int kKeycodeTab = 61;
constexpr int kKeycodeEnter = 66;
constexpr int kKeycodeDel = 67;
constexpr int kKeycodePageUp = 92;
constexpr int kKeycodePageDown = 93;
constexpr int kKeycodeEscape = 111;
constexpr int kKeycodeForwardDel = 112;
constexpr int kKeycodeMoveHome = 122;
constexpr int kKeycodeMoveEnd = 123;
constexpr int kKeycodeInsert = 124;
constexpr int kKeycodeF1 = 131;
constexpr int kKeycodeF12 = 142;
constexpr int kKeycodeNumpadEnter = 160;

using Key = terminal::TerminalKeyPress::Key;

std::optional<Key> SpecialKey(int keycode) {
  switch (keycode) {
    case kKeycodeEnter:
    case kKeycodeNumpadEnter:
      return Key::Enter;
    case kKeycodeEscape:
      return Key::Escape;
    case kKeycodeDel:
      return Key::Backspace;
    case kKeycodeTab:
      return Key::Tab;
    case kKeycodeDpadUp:
      return Key::Up;
    case kKeycodeDpadDown:
      return Key::Down;
    case kKeycodeDpadLeft:
      return Key::Left;
    case kKeycodeDpadRight:
      return Key::Right;
    case kKeycodeMoveHome:
      return Key::Home;
    case kKeycodeMoveEnd:
      return Key::End;
    case kKeycodePageUp:
      return Key::PageUp;
    case kKeycodePageDown:
      return Key::PageDown;
    case kKeycodeInsert:
      return Key::Insert;
    case kKeycodeForwardDel:
      return Key::Delete;
    default:
      break;
  }
  if (keycode >= kKeycodeF1 && keycode <= kKeycodeF12) {
    return static_cast<Key>(static_cast<int>(Key::F1) + (keycode - kKeycodeF1));
  }
  return std::nullopt;
}

char32_t Shifted(char32_t codepoint, unsigned modifiers) {
  return (modifiers & kModifierShift) != 0 && codepoint >= 'a' && codepoint <= 'z' ? codepoint - 0x20 : codepoint;
}

terminal::TerminalKeyPress Press(Key key, char32_t codepoint, int meta_state, unsigned modifiers) {
  terminal::TerminalKeyPress press;
  press.key = key;
  press.codepoint = codepoint;
  press.shift = (meta_state & kMetaShift) != 0 || (modifiers & kModifierShift) != 0;
  press.alt = (meta_state & kMetaAlt) != 0 || (modifiers & kModifierAlt) != 0;
  press.ctrl = (meta_state & kMetaCtrl) != 0 || (modifiers & kModifierCtrl) != 0;
  press.super = (meta_state & kMetaMeta) != 0;
  return press;
}

bool Printable(char32_t codepoint) { return codepoint >= 0x20 && codepoint < 0x7F; }

}

void StickyModifiers::Tap(unsigned modifier) {
  modifier &= kStickyModifiers;
  if ((locked_ & modifier) != 0) {
    locked_ &= ~modifier;
  } else if ((armed_ & modifier) != 0) {
    armed_ &= ~modifier;
    locked_ |= modifier;
  } else {
    armed_ |= modifier;
  }
}

unsigned StickyModifiers::Take() {
  const unsigned taken = held();
  armed_ = 0;
  return taken;
}

std::optional<terminal::TerminalKeyPress> AndroidKeyPress(const AndroidKeyEvent& event, unsigned modifiers) {
  if (const std::optional<Key> key = SpecialKey(event.keycode); key.has_value()) {
    return Press(*key, 0, event.meta_state, modifiers);
  }
  const bool ctrl = (event.meta_state & kMetaCtrl) != 0 || (modifiers & kModifierCtrl) != 0;
  const bool alt = (event.meta_state & kMetaAlt) != 0 || (modifiers & kModifierAlt) != 0;
  if (ctrl && Printable(event.base)) {
    return Press(Key::Char, event.base, event.meta_state, modifiers);
  }
  if (alt && Printable(event.unicode)) {
    return Press(Key::Char, Shifted(event.unicode, modifiers), event.meta_state, modifiers);
  }
  return std::nullopt;
}

bool SendAndroidText(terminal::TerminalSession& session, const AndroidKeyEvent& event, StickyModifiers& modifiers) {
  if (event.unicode == 0) {
    return false;
  }
  std::string text;
  util::AppendUtf8(text, Shifted(event.unicode, modifiers.Take()));
  session.SendBytes(text);
  return true;
}

void SendCommittedText(terminal::TerminalSession& session, std::string_view text, StickyModifiers& modifiers) {
  if (text.empty()) {
    return;
  }
  if (modifiers.held() != 0) {
    const std::size_t first = util::Utf8SequenceLength(text, 0);
    const char32_t codepoint = util::DecodeUtf8Codepoint(text.substr(0, first));
    if (Printable(codepoint)) {
      const AndroidKeyEvent key{.unicode = codepoint, .base = codepoint};
      if (const std::optional<terminal::TerminalKeyPress> press = AndroidKeyPress(key, modifiers.held())) {
        modifiers.Take();
        session.SendKeyPress(*press);
      } else {
        SendAndroidText(session, key, modifiers);
      }
      text.remove_prefix(first);
    }
  }
  for (std::size_t newline = text.find('\n'); newline != std::string_view::npos; newline = text.find('\n')) {
    if (newline > 0) {
      session.SendBytes(text.substr(0, newline));
    }
    session.SendKeyPress(terminal::TerminalKeyPress{.key = Key::Enter});
    text.remove_prefix(newline + 1);
  }
  if (!text.empty()) {
    session.SendBytes(text);
  }
}

}
