#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "workspace/lsp/LspPositionEncoding.h"

namespace microide::workspace::reference_listing {

struct Column {
  enum class Units { PluginByte1Based, LspCodeUnit0Based };
  std::size_t value = 0;
  Units units = Units::PluginByte1Based;
  lsp_encoding::PositionEncoding encoding = lsp_encoding::PositionEncoding::Utf8;

  static Column PluginByte(std::size_t column) {
    return Column{.value = column, .units = Units::PluginByte1Based};
  }
  static Column LspCharacter(int character, lsp_encoding::PositionEncoding encoding) {
    return Column{.value = static_cast<std::size_t>(std::max(0, character)),
                  .units = Units::LspCodeUnit0Based,
                  .encoding = encoding};
  }
  std::size_t DisplayFallback() const {
    return units == Units::LspCodeUnit0Based ? value + 1 : value;
  }
};

struct Entry {
  std::string heading;
  std::filesystem::path path;
  std::size_t line = 1;
  Column column;
  bool separator_after = false;
  bool snippet_captured = false;
  std::size_t captured_first_line = 1;
  std::vector<std::string> captured_lines;
};

struct Request {
  std::filesystem::path root;
  std::vector<std::string> lead;
  std::vector<Entry> entries;
};

std::size_t SnippetFirstLine(std::size_t line);
std::size_t SnippetLastLine(std::size_t line);

std::vector<std::string> Render(const Request& request);

}
