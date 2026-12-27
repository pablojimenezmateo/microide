#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace microide::editor {

struct MarkdownListMarker {
  bool ordered = false;
  std::uint32_t ordinal = 0;
  char delimiter = 0;
  std::size_t width = 0;
};

namespace markdown_list_detail {

inline bool IsBlank(char c) { return c == ' ' || c == '\t'; }

inline std::size_t SkipBlanks(std::string_view text, std::size_t at) {
  while (at < text.size() && IsBlank(text[at])) {
    ++at;
  }
  return at;
}

inline constexpr std::size_t kMaxOrdinalDigits = 9;

}

inline std::optional<MarkdownListMarker> MatchMarkdownListMarker(std::string_view body) {
  using markdown_list_detail::IsBlank;
  if (body.empty()) {
    return std::nullopt;
  }
  MarkdownListMarker marker;
  if (body[0] == '-' || body[0] == '*' || body[0] == '+') {
    marker.delimiter = body[0];
    marker.width = 1;
  } else {
    std::size_t digits = 0;
    while (digits < body.size() && digits < markdown_list_detail::kMaxOrdinalDigits && body[digits] >= '0' &&
           body[digits] <= '9') {
      marker.ordinal = marker.ordinal * 10 + static_cast<std::uint32_t>(body[digits] - '0');
      ++digits;
    }
    if (digits == 0 || digits >= body.size() || (body[digits] != '.' && body[digits] != ')')) {
      return std::nullopt;
    }
    marker.ordered = true;
    marker.delimiter = body[digits];
    marker.width = digits + 1;
  }
  if (marker.width < body.size() && !IsBlank(body[marker.width])) {
    return std::nullopt;
  }
  return marker;
}

struct MarkdownListItem {
  std::size_t indent = 0;
  std::size_t content_start = 0;
  MarkdownListMarker marker;
  std::optional<std::size_t> task_box;
};

inline std::optional<MarkdownListItem> ParseMarkdownListItem(std::string_view line) {
  using namespace markdown_list_detail;
  MarkdownListItem item;
  item.indent = SkipBlanks(line, 0);
  const std::optional<MarkdownListMarker> marker = MatchMarkdownListMarker(line.substr(item.indent));
  if (!marker.has_value()) {
    return std::nullopt;
  }
  item.marker = *marker;
  std::size_t at = SkipBlanks(line, item.indent + marker->width);
  if (at + 2 < line.size() && line[at] == '[' && line[at + 2] == ']' &&
      (line[at + 1] == ' ' || line[at + 1] == 'x' || line[at + 1] == 'X') &&
      (at + 3 == line.size() || IsBlank(line[at + 3]))) {
    item.task_box = at;
    at = SkipBlanks(line, at + 3);
  }
  item.content_start = at;
  return item;
}

struct MarkdownListContinuation {
  std::size_t erase_from = 0;
  std::size_t erase_to = 0;
  std::string text;
};

inline std::optional<MarkdownListContinuation> ContinueMarkdownList(std::string_view line, std::size_t column) {
  const std::optional<MarkdownListItem> item = ParseMarkdownListItem(line);
  if (!item.has_value() || column < item->content_start || column > line.size()) {
    return std::nullopt;
  }
  if (item->content_start == line.size()) {
    return MarkdownListContinuation{.erase_from = 0, .erase_to = line.size(), .text = {}};
  }
  std::string text = "\n";
  text.append(line.substr(0, item->indent));
  if (item->marker.ordered) {
    text.append(std::to_string(static_cast<std::uint64_t>(item->marker.ordinal) + 1));
  }
  text.push_back(item->marker.delimiter);
  text.push_back(' ');
  if (item->task_box.has_value()) {
    text.append("[ ] ");
  }
  return MarkdownListContinuation{
      .erase_from = column, .erase_to = markdown_list_detail::SkipBlanks(line, column), .text = std::move(text)};
}

template <typename LineAt>
bool AnEmptyItemInterruptsAParagraph(const LineAt& line_at, std::size_t line) {
  for (std::size_t above = line; above-- > 0;) {
    const std::string_view text = line_at(above);
    if (markdown_list_detail::SkipBlanks(text, 0) == text.size()) {
      return above + 1 != line;
    }
    if (ParseMarkdownListItem(text).has_value()) {
      return false;
    }
  }
  return line != 0;
}

template <typename LineAt>
std::uint64_t OrdinalAfterPreviousSibling(const LineAt& line_at, std::size_t line, std::size_t indent) {
  for (std::size_t above = line; above-- > 0;) {
    const std::string_view text = line_at(above);
    const std::size_t lead = markdown_list_detail::SkipBlanks(text, 0);
    if (lead == text.size() || lead > indent) {
      continue;
    }
    const std::optional<MarkdownListItem> sibling = ParseMarkdownListItem(text);
    if (lead < indent || !sibling.has_value() || !sibling->marker.ordered) {
      return 1;
    }
    return static_cast<std::uint64_t>(sibling->marker.ordinal) + 1;
  }
  return 1;
}

struct MarkdownListPrefix {
  std::size_t replace_to = 0;
  std::string text;
};

inline MarkdownListPrefix MovedMarkdownListPrefix(std::string_view line, const MarkdownListItem& item,
                                                  std::string_view indent, std::uint64_t ordinal) {
  std::string text(indent);
  if (item.marker.ordered) {
    text.append(std::to_string(ordinal));
    text.push_back(item.marker.delimiter);
  } else {
    text.append(line.substr(item.indent, item.marker.width));
  }
  const std::size_t after_marker = item.indent + item.marker.width;
  text.append(line.substr(after_marker, item.content_start - after_marker));
  return MarkdownListPrefix{.replace_to = item.content_start, .text = std::move(text)};
}

template <typename LineAt>
std::optional<MarkdownListPrefix> NestMarkdownListItem(const LineAt& line_at, std::size_t line, std::size_t column,
                                                       std::string_view indent_step) {
  const std::string_view text = line_at(line);
  const std::optional<MarkdownListItem> item = ParseMarkdownListItem(text);
  if (!item.has_value() || column != item->content_start) {
    return std::nullopt;
  }
  std::string indent(indent_step);
  indent.append(text.substr(0, item->indent));
  const std::uint64_t ordinal = OrdinalAfterPreviousSibling(line_at, line, indent.size());
  return MovedMarkdownListPrefix(text, *item, indent, ordinal);
}

template <typename LineAt>
std::optional<MarkdownListPrefix> UnnestMarkdownListItem(const LineAt& line_at, std::size_t line,
                                                         std::size_t indent_width) {
  const std::string_view text = line_at(line);
  const std::optional<MarkdownListItem> item = ParseMarkdownListItem(text);
  if (!item.has_value() || !item->marker.ordered || item->indent == 0) {
    return std::nullopt;
  }
  std::size_t strip = 0;
  if (text[0] == '\t') {
    strip = 1;
  } else {
    while (strip < indent_width && strip < item->indent && text[strip] == ' ') {
      ++strip;
    }
  }
  const std::string_view indent = text.substr(strip, item->indent - strip);
  const std::uint64_t ordinal = OrdinalAfterPreviousSibling(line_at, line, indent.size());
  return MovedMarkdownListPrefix(text, *item, indent, ordinal);
}

}
