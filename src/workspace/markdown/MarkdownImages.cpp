#include "workspace/markdown/MarkdownImages.h"

#include <array>
#include <cstring>
#include <string>
#include <utility>

#include "render/RasterDecode.h"
#include "util/Fnv1a.h"
#include "util/TextFileIO.h"

namespace microide::workspace {

namespace {

constexpr std::array<unsigned char, 8> kPngSignature = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
constexpr std::size_t kPngHeaderBytes = 24;

std::uint32_t BigEndian32(std::span<const std::byte> bytes, std::size_t at) {
  return static_cast<std::uint32_t>(bytes[at]) << 24 | static_cast<std::uint32_t>(bytes[at + 1]) << 16 |
         static_cast<std::uint32_t>(bytes[at + 2]) << 8 | static_cast<std::uint32_t>(bytes[at + 3]);
}

bool HasScheme(std::string_view destination) {
  const std::size_t colon = destination.find(':');
  return colon != std::string_view::npos && destination.find('/') > colon;
}

bool InsideTree(const std::filesystem::path& path, const std::filesystem::path& tree) {
  const std::filesystem::path relative = path.lexically_relative(tree);
  return !relative.empty() && *relative.begin() != "..";
}

std::uint64_t ImageKey(const std::filesystem::path& path, const util::FileSignature& signature) {
  return util::Fnv1aValue(util::Fnv1aValue(util::Fnv1aHash(path.native()), signature.size), signature.mtime_ticks);
}

std::optional<MarkdownImageLoad> ReadImage(const std::filesystem::path& path, std::uint64_t key) {
  std::optional<std::string> text = util::ReadTextFile(path);
  if (!text.has_value() || text->size() > render::kRasterMaxEncodedBytes) {
    return std::nullopt;
  }
  std::vector<std::byte> bytes(text->size());
  std::memcpy(bytes.data(), text->data(), text->size());
  const std::optional<MarkdownImageSize> size = PngDimensions(bytes);
  if (!size.has_value()) {
    return std::nullopt;
  }
  return MarkdownImageLoad{.key = key, .bytes = std::move(bytes), .size = *size};
}

MarkdownImageSlot ScanImage(std::uint32_t link, std::string_view destination, const std::filesystem::path& document,
                            const MarkdownImageScope& scope, const MarkdownKnownImages& known,
                            std::vector<MarkdownImageLoad>& loads) {
  MarkdownImageSlot slot{.link = link};
  if (!scope.local) {
    return slot;
  }
  const std::optional<std::filesystem::path> path = ResolveMarkdownImagePath(destination, document, scope.tree);
  if (!path.has_value()) {
    return slot;
  }
  const util::FileSignature signature = util::StatFileSignature(*path);
  if (!signature.exists || signature.error || signature.size == 0 || signature.size > render::kRasterMaxEncodedBytes) {
    return slot;
  }
  slot.path = path->string();
  slot.key = ImageKey(*path, signature);
  if (const auto found = known.find(slot.key); found != known.end()) {
    slot.state = MarkdownImageState::Ready;
    slot.width = found->second.width;
    slot.height = found->second.height;
    return slot;
  }
  for (const MarkdownImageLoad& load : loads) {
    if (load.key == slot.key) {
      slot.state = MarkdownImageState::Ready;
      slot.width = load.size.width;
      slot.height = load.size.height;
      return slot;
    }
  }
  std::optional<MarkdownImageLoad> load = ReadImage(*path, slot.key);
  if (!load.has_value()) {
    return slot;
  }
  slot.state = MarkdownImageState::Ready;
  slot.width = load->size.width;
  slot.height = load->size.height;
  loads.push_back(std::move(*load));
  return slot;
}

}

std::optional<MarkdownImageSize> PngDimensions(std::span<const std::byte> head) {
  if (head.size() < kPngHeaderBytes ||
      std::memcmp(head.data(), kPngSignature.data(), kPngSignature.size()) != 0 ||
      std::memcmp(head.data() + 12, "IHDR", 4) != 0) {
    return std::nullopt;
  }
  const std::uint32_t width = BigEndian32(head, 16);
  const std::uint32_t height = BigEndian32(head, 20);
  if (width == 0 || height == 0 || width > static_cast<std::uint32_t>(render::kRasterMaxDimension) ||
      height > static_cast<std::uint32_t>(render::kRasterMaxDimension)) {
    return std::nullopt;
  }
  return MarkdownImageSize{.width = static_cast<int>(width), .height = static_cast<int>(height)};
}

std::optional<std::filesystem::path> ResolveMarkdownImagePath(std::string_view destination,
                                                              const std::filesystem::path& document,
                                                              const std::filesystem::path& tree) {
  destination = destination.substr(0, destination.find_first_of("?#"));
  if (destination.empty() || HasScheme(destination)) {
    return std::nullopt;
  }
  const std::filesystem::path relative{std::string(destination)};
  const std::filesystem::path path =
      (relative.is_absolute() ? tree / relative.relative_path() : document.parent_path() / relative).lexically_normal();
  if (!InsideTree(path, tree.lexically_normal())) {
    return std::nullopt;
  }
  return path;
}

MarkdownImageScan ScanMarkdownImages(const MarkdownDocument& doc, const std::filesystem::path& document,
                                     const MarkdownImageScope& scope, const MarkdownKnownImages& known) {
  MarkdownImageScan scan;
  for (const MarkdownBlock& block : doc.blocks) {
    if (block.kind != MarkdownBlockKind::Image) {
      continue;
    }
    scan.slots.push_back(ScanImage(block.image, doc.text.Destination(block.image), document, scope, known, scan.loads));
  }
  return scan;
}

}
