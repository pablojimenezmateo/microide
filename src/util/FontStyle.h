#pragma once

#include <cstddef>
#include <cstdint>

namespace microide::util {

enum class FontStyle : std::uint8_t {
  Regular = 0,
  Bold = 1,
  Italic = 2,
  BoldItalic = 3,
};
inline constexpr std::size_t kFontStyleCount = 4;
inline constexpr FontStyle FontStyleFor(bool bold, bool italic) {
  return static_cast<FontStyle>((bold ? 1 : 0) | (italic ? 2 : 0));
}

}
