#include "render/RasterDecode.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "render/ExifOrientation.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_MAX_DIMENSIONS microide::render::kRasterMaxDimension
#define STBI_ASSERT(x) ((void)0)
#include "stb_image.h"

namespace microide::render {
namespace {

constexpr std::array<std::uint8_t, 8> kPngSignature{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
constexpr std::size_t kPngChunkHeaderBytes = 8;

bool StartsWithPngSignature(std::span<const std::byte> bytes) {
  return bytes.size() >= kPngSignature.size() &&
         std::memcmp(bytes.data(), kPngSignature.data(), kPngSignature.size()) == 0;
}

std::uint32_t BigEndian32At(std::span<const std::byte> bytes, std::size_t at) {
  return (std::to_integer<std::uint32_t>(bytes[at]) << 24) | (std::to_integer<std::uint32_t>(bytes[at + 1]) << 16) |
         (std::to_integer<std::uint32_t>(bytes[at + 2]) << 8) | std::to_integer<std::uint32_t>(bytes[at + 3]);
}

bool PngChunksFitTheInput(std::span<const std::byte> bytes) {
  std::size_t at = kPngSignature.size();
  while (bytes.size() - at >= kPngChunkHeaderBytes) {
    const std::size_t length = BigEndian32At(bytes, at);
    const std::size_t data_room = bytes.size() - at - kPngChunkHeaderBytes;
    if (length > data_room) {
      return false;
    }
    at += kPngChunkHeaderBytes + length + std::min<std::size_t>(4, data_room - length);
  }
  return true;
}

}

bool DecodeRasterToRgba(std::span<const std::byte> bytes, std::vector<std::uint8_t>& out_rgba,
                        int& out_width, int& out_height) {
  out_rgba.clear();
  out_width = 0;
  out_height = 0;
  if (bytes.empty() || bytes.size() > kRasterMaxEncodedBytes) {
    return false;
  }
  if (StartsWithPngSignature(bytes) && !PngChunksFitTheInput(bytes)) {
    return false;
  }
  int w = 0;
  int h = 0;
  int channels = 0;
  stbi_uc* pixels =
      stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()),
                            static_cast<int>(bytes.size()), &w, &h, &channels, 4);
  if (pixels == nullptr) {
    return false;
  }
  if (w <= 0 || h <= 0 || w > kRasterMaxDimension || h > kRasterMaxDimension) {
    stbi_image_free(pixels);
    return false;
  }
  const std::size_t byte_count = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4;
  if (const ExifOrientation orientation = JpegOrientation(bytes); orientation.Upright()) {
    out_rgba.assign(pixels, pixels + byte_count);
  } else {
    out_rgba = TurnedUpright(std::span(pixels, byte_count), w, h, orientation);
  }
  stbi_image_free(pixels);
  out_width = w;
  out_height = h;
  return true;
}

}
