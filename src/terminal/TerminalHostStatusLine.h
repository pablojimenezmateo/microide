#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "terminal/TerminalCell.h"
#include "terminal/TerminalHostHistory.h"

namespace microide::terminal {

std::string GapText(const TerminalHostHistory::Gap& gap);
TerminalLine MakeStatusLine(std::string_view text, bool dim);

}
