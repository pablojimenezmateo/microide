#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace microide::workspace::markdown_syntax {

bool IsAsciiPunctuation(char c);
bool IsSpace(char c);
bool IsAlnum(char c);
std::string_view TrimLeft(std::string_view text);
std::string_view TrimRight(std::string_view text);
std::size_t LeadingSpaces(std::string_view line);
std::string_view NextLine(std::string_view text, std::size_t& start);

struct Fence {
  char marker = 0;
  std::size_t length = 0;
  std::size_t indent = 0;
  std::string_view info;
};

std::optional<Fence> ParseFence(std::string_view line);
bool ClosesFence(std::string_view line, const Fence& open);
std::string_view FenceLanguageOf(std::string_view info);
bool IsThematicBreak(std::string_view line);
bool IsSetextUnderline(std::string_view line);

struct AtxHeading {
  int level = 0;
  std::string_view title;
};

std::optional<AtxHeading> ParseAtxHeading(std::string_view line);

struct ListMarker {
  bool ordered = false;
  std::uint32_t ordinal = 0;
  std::size_t indent = 0;
  std::size_t width = 0;
  std::size_t content_offset = 0;
};

std::optional<ListMarker> ParseListMarker(std::string_view line);
bool StartsListItem(std::string_view line);

std::optional<std::string> AutolinkDestination(std::string_view inside_angles);

}
