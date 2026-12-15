#pragma once

#include <cstdint>

namespace microide::workspace {

enum class StripTabGlyph : std::uint8_t { None, List, ReadingView, Changes, Note, Reviewed };

}
