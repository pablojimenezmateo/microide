#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "workspace/markdown/MarkdownLayout.h"

namespace microide::workspace {

struct MarkdownImageScope {
  bool local = false;
  std::filesystem::path tree;
};

struct MarkdownImageSize {
  int width = 0;
  int height = 0;
};

struct MarkdownImageLoad {
  std::uint64_t key = 0;
  std::vector<std::byte> bytes;
  MarkdownImageSize size;
};

struct MarkdownImageScan {
  std::vector<MarkdownImageSlot> slots;
  std::vector<MarkdownImageLoad> loads;
};

using MarkdownKnownImages = std::unordered_map<std::uint64_t, MarkdownImageSize>;

std::optional<MarkdownImageSize> PngDimensions(std::span<const std::byte> head);
std::optional<std::filesystem::path> ResolveMarkdownImagePath(std::string_view destination,
                                                              const std::filesystem::path& document,
                                                              const std::filesystem::path& tree);
MarkdownImageScan ScanMarkdownImages(const MarkdownDocument& doc, const std::filesystem::path& document,
                                     const MarkdownImageScope& scope, const MarkdownKnownImages& known);

}
