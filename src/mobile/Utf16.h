#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <string_view>

#include "util/StringUtil.h"

namespace microide::mobile {

template <typename Visit>
void ForEachCodepoint(std::string_view utf8, Visit&& visit) {
  for (std::size_t index = 0; index < utf8.size();) {
    const std::size_t size = std::max<std::size_t>(util::Utf8SequenceLength(utf8, index), 1);
    visit(util::DecodeUtf8Codepoint(utf8.substr(index, size)));
    index += size;
  }
}

template <typename Unit>
std::size_t EncodeUtf16(char32_t codepoint, Unit (&out)[2]) {
  if (codepoint <= 0xFFFF) {
    out[0] = static_cast<Unit>(codepoint);
    return 1;
  }
  const char32_t value = codepoint - 0x10000;
  out[0] = static_cast<Unit>(0xD800 + (value >> 10));
  out[1] = static_cast<Unit>(0xDC00 + (value & 0x3FF));
  return 2;
}

template <typename Unit>
char32_t DecodeUtf16(std::span<const Unit> units, std::size_t& index) {
  const char32_t unit = units[index++];
  if (unit >= 0xD800 && unit < 0xDC00 && index < units.size() && units[index] >= 0xDC00 && units[index] < 0xE000) {
    return 0x10000 + ((unit - 0xD800) << 10) + (static_cast<char32_t>(units[index++]) - 0xDC00);
  }
  return unit >= 0xD800 && unit < 0xE000 ? 0xFFFD : unit;
}

}
