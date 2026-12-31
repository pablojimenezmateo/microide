#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace microide::render {

struct ExifOrientation {
  bool sideways = false;
  bool columns_mirrored = false;
  bool rows_mirrored = false;

  bool Upright() const { return !sideways && !columns_mirrored && !rows_mirrored; }
};

[[nodiscard]] ExifOrientation JpegOrientation(std::span<const std::byte> bytes);

[[nodiscard]] std::vector<std::uint8_t> TurnedUpright(std::span<const std::uint8_t> rgba, int& width, int& height,
                                                      ExifOrientation orientation);

}
