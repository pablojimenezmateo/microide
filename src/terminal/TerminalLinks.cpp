#include "terminal/TerminalLinks.h"

#include <algorithm>
#include <cstddef>
#include <utility>

#include "terminal/TerminalSelection.h"
#include "terminal/TerminalSession.h"
#include "util/StringUtil.h"

namespace microide::terminal {

namespace {

std::string TrimTerminalUrl(std::string url) {
  const auto has_unmatched_closer = [&](char open, char close) {
    std::ptrdiff_t depth = 0;
    for (const char ch : url) {
      if (ch == open) ++depth;
      else if (ch == close) --depth;
    }
    return depth < 0;
  };
  while (!url.empty()) {
    const char tail = url.back();
    if (tail == '.' || tail == ',' || tail == ';' || tail == ':' || tail == '!' || tail == '?') {
      url.pop_back();
      continue;
    }
    if ((tail == ')' && has_unmatched_closer('(', ')')) ||
        (tail == ']' && has_unmatched_closer('[', ']')) ||
        (tail == '}' && has_unmatched_closer('{', '}'))) {
      url.pop_back();
      continue;
    }
    break;
  }
  return url;
}

std::size_t TerminalColumnToByteOffset(const TerminalLine& line, std::size_t column) {
  const std::size_t clamped = std::min(column, line.cells.size());
  std::size_t byte_offset = 0;
  for (std::size_t cell_index = 0; cell_index < clamped; ++cell_index) {
    const auto& cell = line.cells[cell_index];
    if (cell.style.wide_trailing()) {
      continue;
    }
    const auto display_text = cell.DisplayText();
    byte_offset += display_text.empty() ? 1 : display_text.size();
  }
  return byte_offset;
}


std::size_t TerminalByteOffsetToColumn(const TerminalLine& line, std::size_t byte) {
  std::size_t offset = 0;
  for (std::size_t cell_index = 0; cell_index < line.cells.size(); ++cell_index) {
    const auto& cell = line.cells[cell_index];
    if (cell.style.wide_trailing()) {
      continue;
    }
    if (offset >= byte) {
      return cell_index;
    }
    const auto display_text = cell.DisplayText();
    offset += display_text.empty() ? 1 : display_text.size();
  }
  return line.cells.size();
}

struct TerminalLogicalLine {
  std::size_t first = 0;
  std::string text;
  std::vector<std::size_t> row_starts;
};

TerminalLogicalLine JoinTerminalLogicalLine(const std::vector<TerminalLine>& lines,
                                            std::size_t hit) {
  std::size_t first = hit;
  while (first > 0 && lines[first].wrapped_from_previous) {
    --first;
  }
  std::size_t last = hit;
  while (last + 1 < lines.size() && lines[last + 1].wrapped_from_previous) {
    ++last;
  }
  TerminalLogicalLine joined{.first = first};
  joined.row_starts.reserve(last - first + 1);
  for (std::size_t row = first; row <= last; ++row) {
    joined.row_starts.push_back(joined.text.size());
    joined.text += TerminalLineSliceText(lines[row], 0, lines[row].cells.size(), row == last);
  }
  return joined;
}

std::pair<std::size_t, std::size_t> TerminalLogicalByteToCell(
    const std::vector<TerminalLine>& lines, const TerminalLogicalLine& joined,
    std::size_t byte, bool exclusive_end) {
  std::size_t index = 0;
  while (index + 1 < joined.row_starts.size() &&
         (exclusive_end ? joined.row_starts[index + 1] < byte : joined.row_starts[index + 1] <= byte)) {
    ++index;
  }
  const std::size_t row = joined.first + index;
  return {row, TerminalByteOffsetToColumn(lines[row], byte - joined.row_starts[index])};
}

}

bool IsTerminalUrlTerminator(char character) {
  return util::IsAsciiSpace(static_cast<unsigned char>(character)) != 0 || character == '"' ||
         character == '\'' || character == '<' || character == '>';
}

std::optional<TerminalTextLink> TerminalUrlAtColumn(std::string_view text, std::size_t target_byte) {
  static constexpr std::string_view kSchemes[] = {
      "https://",
      "http://",
      "ftp://",
      "file://",
      "git://",
  };

  std::string lowered(text);
  for (char& ch : lowered) {
    ch = util::ToLowerAsciiChar(static_cast<char>(ch));
  }
  const std::string_view lowered_view(lowered);

  for (std::string_view scheme : kSchemes) {
    std::size_t start = lowered_view.find(scheme);
    while (start != std::string_view::npos) {
      std::size_t end = start + scheme.size();
      while (end < text.size() && !IsTerminalUrlTerminator(text[end])) {
        ++end;
      }
      std::string url = TrimTerminalUrl(std::string(text.substr(start, end - start)));
      const std::size_t trimmed_end = start + url.size();
      if (target_byte >= start && target_byte < trimmed_end && !url.empty()) {
        return TerminalTextLink{.target = std::move(url), .begin = start, .end = trimmed_end};
      }
      start = lowered_view.find(scheme, start + 1);
    }
  }

  return std::nullopt;
}

std::optional<TerminalLink> TerminalLinkAt(const TerminalSession& session, const std::vector<TerminalLine>& lines,
                                           std::size_t hit_index, std::size_t column,
                                           const TerminalTextLinkFinder& fallback) {
  if (hit_index >= lines.size()) {
    return std::nullopt;
  }
  const TerminalLine& hit_line = lines[hit_index];
  if (column < hit_line.cells.size() && hit_line.cells[column].extra != 0) {
    const auto id = hit_line.cells[column].extra;
    std::string uri = session.LinkUri(id);
    if (!uri.empty() && (!uri.starts_with("file://") || uri.starts_with("file:///"))) {
      std::size_t begin_index = hit_index;
      std::size_t begin = column;
      while (true) {
        const auto& cells = lines[begin_index].cells;
        while (begin > 0 && cells[begin - 1].extra == id) {
          --begin;
        }
        if (begin != 0 || !lines[begin_index].wrapped_from_previous || begin_index == 0 ||
            lines[begin_index - 1].cells.empty() || lines[begin_index - 1].cells.back().extra != id) {
          break;
        }
        --begin_index;
        begin = lines[begin_index].cells.size();
      }
      std::size_t end_index = hit_index;
      std::size_t end = column + 1;
      while (true) {
        const auto& cells = lines[end_index].cells;
        while (end < cells.size() && cells[end].extra == id) {
          ++end;
        }
        if (end != cells.size() || end_index + 1 >= lines.size() ||
            !lines[end_index + 1].wrapped_from_previous || lines[end_index + 1].cells.empty() ||
            lines[end_index + 1].cells.front().extra != id) {
          break;
        }
        ++end_index;
        end = 0;
      }
      return TerminalLink{.target = std::move(uri),
                          .span = {.row = begin_index, .begin_column = begin, .end_row = end_index, .end_column = end}};
    }
  }
  const TerminalLogicalLine joined = JoinTerminalLogicalLine(lines, hit_index);
  const std::string& line_text = joined.text;
  const std::size_t target_byte = joined.row_starts[hit_index - joined.first] +
                                  TerminalColumnToByteOffset(hit_line, column);
  const auto hit = [&](TerminalTextLink link) {
    const auto [begin_index, begin_column] =
        TerminalLogicalByteToCell(lines, joined, link.begin, false);
    const auto [end_index, end_column] =
        TerminalLogicalByteToCell(lines, joined, link.end, true);
    return TerminalLink{.target = std::move(link.target),
                        .span = {.row = begin_index,
                                 .begin_column = begin_column,
                                 .end_row = end_index,
                                 .end_column = end_column}};
  };
  if (auto url = TerminalUrlAtColumn(line_text, target_byte); url.has_value()) {
    return hit(std::move(*url));
  }
  if (!fallback) {
    return std::nullopt;
  }
  if (auto text_link = fallback(line_text, target_byte); text_link.has_value()) {
    return hit(std::move(*text_link));
  }
  return std::nullopt;
}

}
