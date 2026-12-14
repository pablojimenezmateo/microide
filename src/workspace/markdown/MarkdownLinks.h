#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "workspace/markdown/MarkdownBlocks.h"
#include "workspace/markdown/MarkdownScope.h"

namespace microide::workspace {

enum class MarkdownLinkKind { Web, Heading, File, Unsupported };

struct MarkdownLinkTarget {
  MarkdownLinkKind kind = MarkdownLinkKind::Unsupported;
  std::string text;
  int line = 0;
  int column = 0;
};

MarkdownLinkTarget ClassifyMarkdownLink(std::string_view destination);

struct MarkdownSourceLink {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string destination;
};

std::optional<MarkdownSourceLink> MarkdownLinkAt(std::string_view line, std::size_t column);

enum class MarkdownFileLinkKind { Text, Other, Program, NotFound, Outside };

struct MarkdownFileLink {
  MarkdownFileLinkKind kind = MarkdownFileLinkKind::NotFound;
  std::filesystem::path path;
};

MarkdownFileLink ResolveMarkdownFileLink(std::string_view relative, const std::filesystem::path& document,
                                         const MarkdownScope& scope);

std::optional<std::uint32_t> FindMarkdownHeading(const MarkdownDocument& doc, std::string_view slug);

std::string MarkdownLinkRefusal(MarkdownFileLinkKind kind, MarkdownTreeKind tree, std::string_view destination);

}
