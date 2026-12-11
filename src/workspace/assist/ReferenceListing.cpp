#include "workspace/assist/ReferenceListing.h"

#include <string_view>
#include <unordered_map>
#include <utility>

#include "util/StringUtil.h"
#include "util/TextFileIO.h"
#include "workspace/WorkspaceOutputChannels.h"
#include "workspace/WorkspacePathUtils.h"

namespace microide::workspace::reference_listing {

namespace {

constexpr std::uintmax_t kSnippetScanBytes = 2ull * 1024 * 1024;

struct FileWindow {
  std::size_t first_line = 1;
  std::size_t last_line = 0;
  std::vector<std::string> lines;
};

std::size_t TargetLine(std::size_t line) { return line > 0 ? line : 1; }

using FileWindows = std::unordered_map<std::string, FileWindow>;

FileWindows ReadFileWindows(const std::vector<Entry>& entries) {
  FileWindows windows;
  for (const Entry& entry : entries) {
    if (entry.snippet_captured) {
      continue;
    }
    const std::size_t first = SnippetFirstLine(entry.line);
    const std::size_t last = SnippetLastLine(entry.line);
    auto [it, inserted] = windows.try_emplace(entry.path.native());
    if (inserted) {
      it->second.first_line = first;
      it->second.last_line = last;
      continue;
    }
    it->second.first_line = std::min(it->second.first_line, first);
    it->second.last_line = std::max(it->second.last_line, last);
  }
  for (auto& [path, window] : windows) {
    window.lines =
        util::ReadFileLineWindow(path, window.first_line, window.last_line, kSnippetScanBytes);
  }
  return windows;
}

struct SnippetRow {
  std::size_t number = 0;
  std::string_view text;
};

void AppendEntry(const Entry& entry, const std::filesystem::path& root, const FileWindows& windows,
                 std::vector<std::string>& out) {
  if (!entry.heading.empty()) {
    out.push_back(entry.heading);
  }
  const std::size_t target_line = TargetLine(entry.line);
  const std::size_t first_line = SnippetFirstLine(entry.line);
  const std::size_t last_line = SnippetLastLine(entry.line);

  SnippetRow rows[3];
  std::size_t row_count = 0;
  const auto take_rows = [&](std::size_t source_first, const std::vector<std::string>& source) {
    for (std::size_t number = first_line; number <= last_line && row_count < std::size(rows);
         ++number) {
      if (number < source_first || number - source_first >= source.size()) {
        continue;
      }
      rows[row_count++] = SnippetRow{number, source[number - source_first]};
    }
  };
  if (entry.snippet_captured) {
    take_rows(entry.captured_first_line, entry.captured_lines);
  } else if (const auto it = windows.find(entry.path.native()); it != windows.end()) {
    take_rows(it->second.first_line, it->second.lines);
  }

  std::size_t display_column = entry.column.DisplayFallback();
  for (std::size_t i = 0; i < row_count; ++i) {
    if (rows[i].number != target_line) {
      continue;
    }
    const std::string_view text = rows[i].text;
    const std::size_t byte_column =
        entry.column.units == Column::Units::LspCodeUnit0Based
            ? lsp_encoding::LspCharacterToByteColumn(text, entry.column.value,
                                                     entry.column.encoding)
            : std::min(entry.column.value > 0 ? entry.column.value - 1 : 0, text.size());
    display_column = util::Utf8CodepointCount(text.substr(0, byte_column)) + 1;
    break;
  }

  std::string location = root.empty() ? entry.path.generic_string()
                                      : RelativePathLabel(root, entry.path);
  location += ':';
  location += std::to_string(entry.line);
  location += ':';
  location += std::to_string(display_column);
  out.push_back(std::move(location));
  if (row_count == 0) {
    return;
  }
  for (std::size_t i = 0; i < row_count; ++i) {
    std::string row = rows[i].number == target_line ? " > " : "   ";
    row += std::to_string(rows[i].number);
    row += ' ';
    row += kContextSnippetGutterRule;
    row += rows[i].text;
    out.push_back(std::move(row));
  }
  if (entry.separator_after) {
    out.emplace_back();
  }
}

}

std::size_t SnippetFirstLine(std::size_t line) {
  const std::size_t target = TargetLine(line);
  return target > 1 ? target - 1 : 1;
}

std::size_t SnippetLastLine(std::size_t line) { return TargetLine(line) + 1; }

std::vector<std::string> Render(const Request& request) {
  const FileWindows windows = ReadFileWindows(request.entries);
  std::vector<std::string> out = request.lead;
  out.reserve(out.size() + request.entries.size() * 5);
  for (const Entry& entry : request.entries) {
    AppendEntry(entry, request.root, windows, out);
  }
  return out;
}

}
