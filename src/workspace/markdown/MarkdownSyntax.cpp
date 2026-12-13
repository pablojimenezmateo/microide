#include "workspace/markdown/MarkdownSyntax.h"

namespace microide::workspace::markdown_syntax {

bool IsAsciiPunctuation(char c) {
  return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

bool IsAlnum(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         static_cast<unsigned char>(c) >= 0x80;
}

std::string_view TrimLeft(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  return text;
}

std::string_view TrimRight(std::string_view text) {
  while (!text.empty() && IsSpace(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

std::size_t LeadingSpaces(std::string_view line) {
  std::size_t count = 0;
  while (count < line.size() && line[count] == ' ') {
    ++count;
  }
  return count;
}

std::string_view NextLine(std::string_view text, std::size_t& start) {
  const std::size_t newline = text.find('\n', start);
  const std::size_t stop = newline == std::string_view::npos ? text.size() : newline;
  std::string_view line = text.substr(start, stop - start);
  start = stop + 1;
  if (!line.empty() && line.back() == '\r') {
    line.remove_suffix(1);
  }
  return line;
}

std::optional<Fence> ParseFence(std::string_view line) {
  const std::size_t indent = LeadingSpaces(line);
  if (indent > 3 || indent >= line.size()) {
    return std::nullopt;
  }
  const char marker = line[indent];
  if (marker != '`' && marker != '~') {
    return std::nullopt;
  }
  std::size_t length = 0;
  while (indent + length < line.size() && line[indent + length] == marker) {
    ++length;
  }
  if (length < 3) {
    return std::nullopt;
  }
  const std::string_view info = TrimRight(TrimLeft(line.substr(indent + length)));
  if (marker == '`' && info.find('`') != std::string_view::npos) {
    return std::nullopt;
  }
  return Fence{.marker = marker, .length = length, .indent = indent, .info = info};
}

bool ClosesFence(std::string_view line, const Fence& open) {
  const std::optional<Fence> fence = ParseFence(line);
  return fence.has_value() && fence->marker == open.marker && fence->length >= open.length && fence->info.empty();
}

std::string_view FenceLanguageOf(std::string_view info) {
  const std::size_t end = info.find_first_of(" \t{,");
  std::string_view language = info.substr(0, end);
  if (language.starts_with('.')) {
    language.remove_prefix(1);
  }
  return language;
}

bool IsThematicBreak(std::string_view line) {
  const std::string_view body = TrimRight(TrimLeft(line));
  if (body.empty() || (body.front() != '-' && body.front() != '*' && body.front() != '_')) {
    return false;
  }
  std::size_t marks = 0;
  for (const char c : body) {
    if (c == body.front()) {
      ++marks;
    } else if (c != ' ' && c != '\t') {
      return false;
    }
  }
  return marks >= 3;
}

bool IsSetextUnderline(std::string_view line) {
  const std::string_view body = TrimRight(TrimLeft(line));
  return !body.empty() && (body.front() == '=' || body.front() == '-') &&
         body.find_first_not_of(body.front()) == std::string_view::npos;
}

std::optional<AtxHeading> ParseAtxHeading(std::string_view line) {
  const std::string_view body = TrimLeft(line);
  std::size_t hashes = 0;
  while (hashes < body.size() && body[hashes] == '#') {
    ++hashes;
  }
  if (hashes == 0 || hashes > 6 || (hashes < body.size() && body[hashes] != ' ' && body[hashes] != '\t')) {
    return std::nullopt;
  }
  std::string_view title = TrimRight(TrimLeft(body.substr(hashes)));
  const std::size_t closing = title.find_last_not_of('#');
  if (closing == std::string_view::npos) {
    return AtxHeading{.level = static_cast<int>(hashes), .title = {}};
  }
  if (closing + 1 < title.size() && (title[closing] == ' ' || title[closing] == '\t')) {
    title = TrimRight(title.substr(0, closing + 1));
  }
  return AtxHeading{.level = static_cast<int>(hashes), .title = title};
}

std::optional<ListMarker> ParseListMarker(std::string_view line) {
  const std::size_t indent = LeadingSpaces(line);
  if (indent > 3 || indent >= line.size()) {
    return std::nullopt;
  }
  const std::string_view body = line.substr(indent);
  ListMarker marker{.indent = indent};
  if (body[0] == '-' || body[0] == '*' || body[0] == '+') {
    marker.width = 1;
  } else {
    std::size_t digits = 0;
    std::uint32_t ordinal = 0;
    while (digits < body.size() && digits < 9 && body[digits] >= '0' && body[digits] <= '9') {
      ordinal = ordinal * 10 + static_cast<std::uint32_t>(body[digits] - '0');
      ++digits;
    }
    if (digits == 0 || digits >= body.size() || (body[digits] != '.' && body[digits] != ')')) {
      return std::nullopt;
    }
    marker.ordered = true;
    marker.ordinal = ordinal;
    marker.width = digits + 1;
  }
  if (marker.width < body.size() && body[marker.width] != ' ' && body[marker.width] != '\t') {
    return std::nullopt;
  }
  const std::size_t spaces = LeadingSpaces(body.substr(marker.width));
  const bool blank_rest = TrimRight(body.substr(marker.width)).empty();
  marker.content_offset = indent + marker.width + (blank_rest || spaces == 0 || spaces > 4 ? 1 : spaces);
  return marker;
}

bool StartsListItem(std::string_view line) {
  const std::string_view body = TrimLeft(line);
  if (body.size() >= 2 && (body[0] == '-' || body[0] == '*' || body[0] == '+') &&
      (body[1] == ' ' || body[1] == '\t')) {
    return true;
  }
  std::size_t digits = 0;
  while (digits < body.size() && digits < 9 && body[digits] >= '0' && body[digits] <= '9') {
    ++digits;
  }
  return digits > 0 && digits + 1 < body.size() && (body[digits] == '.' || body[digits] == ')') &&
         (body[digits + 1] == ' ' || body[digits + 1] == '\t');
}

}
