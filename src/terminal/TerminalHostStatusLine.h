#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "terminal/TerminalCell.h"

namespace microide::terminal {

std::string GapText(std::uint64_t count);
TerminalLine MakeStatusLine(std::string_view text, bool dim);

}
