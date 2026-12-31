#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "util/Hex.h"

namespace microide::tests {

inline constexpr int kTinyPhotoWidth = 16;
inline constexpr int kTinyPhotoHeight = 8;
inline constexpr std::string_view kTinyPhotoDarkLeftHalf =
    "ffd8ffe000104a46494600010100000100010000ffdb0043000d090a0b0a080d0b0a0b0e0e0d0f13201513121213271c"
    "1e17202e2931302e292d2c333a4a3e333646372c2d405741464c4e525352323e5a615a50604a51524fffc0000b080008"
    "001001011100ffc4001500010100000000000000000000000000000708ffc40014100100000000000000000000000000"
    "000000ffda0008010100003f003053afffd9";

inline std::vector<std::byte> BytesOfHex(std::string_view hex) {
  std::vector<std::byte> bytes;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    bytes.push_back(static_cast<std::byte>(util::ParseHexByte(hex[i], hex[i + 1]).value()));
  }
  return bytes;
}

inline std::vector<std::byte> TinyPhoto(int orientation, bool little_endian) {
  const std::string value = "0" + std::to_string(orientation);
  const std::string tiff = little_endian ? "49492a00080000000100" "1201" "0300" "01000000" + value + "000000" "00000000"
                                         : "4d4d002a000000080001" "0112" "0003" "00000001" "00" + value + "0000" "00000000";
  return BytesOfHex("ffd8" "ffe10022" "457869660000" + tiff + std::string(kTinyPhotoDarkLeftHalf.substr(4)));
}

}
