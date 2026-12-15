#include "util/AnsiPalette.h"

#include <cstdint>

namespace microide::util {

Rgba8 Ansi256Color(int index, const AnsiPalette& basic) {
  if (index < 0 || index > 255) {
    return basic[0];
  }
  if (index < 16) {
    return basic[static_cast<std::size_t>(index)];
  }
  if (index < 232) {
    const int value = index - 16;
    static constexpr std::array<std::uint8_t, 6> kCube = {0x00, 0x5f, 0x87, 0xaf, 0xd7, 0xff};
    return Rgba8{kCube[static_cast<std::size_t>(value / 36)], kCube[static_cast<std::size_t>((value / 6) % 6)],
                 kCube[static_cast<std::size_t>(value % 6)], 0xff};
  }
  const auto gray = static_cast<std::uint8_t>(8 + (index - 232) * 10);
  return Rgba8{gray, gray, gray, 0xff};
}

}
