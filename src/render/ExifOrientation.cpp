#include "render/ExifOrientation.h"

#include <array>
#include <cstring>
#include <optional>
#include <string_view>
#include <utility>

namespace microide::render {
namespace {

constexpr std::string_view kExifMark{"Exif\0\0", 6};
constexpr std::uint8_t kApp1 = 0xe1;
constexpr std::uint8_t kStartOfScan = 0xda;
constexpr std::uint32_t kOrientationTag = 0x0112;
constexpr std::uint32_t kShortType = 3;
constexpr std::size_t kDirectoryEntryBytes = 12;
constexpr std::size_t kPixelBytes = 4;

class Fields {
 public:
  Fields(std::span<const std::byte> bytes, bool little_endian) : bytes_(bytes), little_endian_(little_endian) {}

  std::optional<std::uint32_t> At(std::size_t at, std::size_t size) const {
    if (at > bytes_.size() || size > bytes_.size() - at) {
      return std::nullopt;
    }
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < size; ++i) {
      value = (value << 8) | std::to_integer<std::uint32_t>(bytes_[at + (little_endian_ ? size - 1 - i : i)]);
    }
    return value;
  }

 private:
  std::span<const std::byte> bytes_;
  bool little_endian_;
};

bool StartsWith(std::span<const std::byte> bytes, std::string_view text) {
  return bytes.size() >= text.size() && std::memcmp(bytes.data(), text.data(), text.size()) == 0;
}

std::uint32_t OrientationIn(std::span<const std::byte> tiff) {
  if (!StartsWith(tiff, "II") && !StartsWith(tiff, "MM")) {
    return 1;
  }
  const Fields fields(tiff, StartsWith(tiff, "II"));
  const std::size_t directory = fields.At(4, 4).value_or(0);
  const std::size_t entries = fields.At(directory, 2).value_or(0);
  for (std::size_t i = 0; i < entries; ++i) {
    const std::size_t entry = directory + 2 + i * kDirectoryEntryBytes;
    const std::optional<std::uint32_t> tag = fields.At(entry, 2);
    if (!tag.has_value()) {
      return 1;
    }
    if (*tag == kOrientationTag) {
      return fields.At(entry + 2, 2) == kShortType ? fields.At(entry + 8, 2).value_or(1) : 1;
    }
  }
  return 1;
}

ExifOrientation Named(std::uint32_t orientation) {
  static constexpr std::array<ExifOrientation, 9> kOrientations{{
      {},
      {},
      {.columns_mirrored = true},
      {.columns_mirrored = true, .rows_mirrored = true},
      {.rows_mirrored = true},
      {.sideways = true},
      {.sideways = true, .rows_mirrored = true},
      {.sideways = true, .columns_mirrored = true, .rows_mirrored = true},
      {.sideways = true, .columns_mirrored = true},
  }};
  return orientation < kOrientations.size() ? kOrientations[orientation] : ExifOrientation{};
}

}

ExifOrientation JpegOrientation(std::span<const std::byte> bytes) {
  const Fields fields(bytes, false);
  if (fields.At(0, 2) != 0xffd8u) {
    return {};
  }
  std::size_t at = 2;
  while (true) {
    const std::optional<std::uint32_t> marker = fields.At(at, 2);
    const std::optional<std::uint32_t> length = fields.At(at + 2, 2);
    if (!marker.has_value() || !length.has_value() || (*marker >> 8) != 0xff || (*marker & 0xff) == kStartOfScan ||
        *length < 2 || *length > bytes.size() - at - 2) {
      return {};
    }
    const std::span<const std::byte> segment = bytes.subspan(at + 4, *length - 2);
    if ((*marker & 0xff) == kApp1 && StartsWith(segment, kExifMark)) {
      return Named(OrientationIn(segment.subspan(kExifMark.size())));
    }
    at += 2 + *length;
  }
}

std::vector<std::uint8_t> TurnedUpright(std::span<const std::uint8_t> rgba, int& width, int& height,
                                        ExifOrientation orientation) {
  const std::size_t columns = static_cast<std::size_t>(width);
  const std::size_t rows = static_cast<std::size_t>(height);
  if (orientation.sideways) {
    std::swap(width, height);
  }
  std::vector<std::uint8_t> turned(rgba.size());
  std::uint8_t* out = turned.data();
  for (std::size_t y = 0; y < static_cast<std::size_t>(height); ++y) {
    for (std::size_t x = 0; x < static_cast<std::size_t>(width); ++x) {
      std::size_t column = orientation.sideways ? y : x;
      std::size_t row = orientation.sideways ? x : y;
      column = orientation.columns_mirrored ? columns - 1 - column : column;
      row = orientation.rows_mirrored ? rows - 1 - row : row;
      std::memcpy(out, rgba.data() + (row * columns + column) * kPixelBytes, kPixelBytes);
      out += kPixelBytes;
    }
  }
  return turned;
}

}
