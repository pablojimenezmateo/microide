#pragma once

#include "terminal/TerminalInput.h"

namespace microide::terminal {

class TerminalSession;

void ApplyHostInput(TerminalSession& session, const TerminalInputEvent& event);

}
