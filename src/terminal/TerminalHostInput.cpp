#include "terminal/TerminalHostInput.h"

#include "terminal/TerminalSession.h"

namespace microide::terminal {

void ApplyHostInput(TerminalSession& session, const TerminalInputEvent& event) {
  using Kind = TerminalInputEvent::Kind;
  switch (event.kind) {
    case Kind::Key:
      (void)session.SendKeyPress(event.key);
      break;
    case Kind::Paste:
      session.PasteText(event.text);
      break;
    case Kind::Bytes:
      session.SendBytes(event.text);
      break;
    case Kind::MouseButton:
      (void)session.SendMouseButton(event.button, event.pressed, event.row, event.column, event.modifiers);
      break;
    case Kind::MouseMotion:
      (void)session.SendMouseMotion(event.button, event.row, event.column, event.modifiers);
      break;
    case Kind::Focus:
      session.SendFocusEvent(event.pressed);
      break;
  }
}

}
