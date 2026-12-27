#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "editor/LineSpan.h"

namespace microide::editor {

enum class SyntaxTokenKind : std::uint8_t {
  Plain,
  Keyword,
  Type,
  String,
  Comment,
  Number,
  Constant,
  Preprocessor,
  Operator,
};

struct SyntaxState {
  static constexpr std::size_t kMaxRegionDepth = 8;

  std::uint32_t definition_id = 0;
  std::uint8_t region_depth = 0;
  std::uint32_t region_stack[kMaxRegionDepth] = {};

  bool operator==(const SyntaxState& other) const {
    if (definition_id != other.definition_id || region_depth != other.region_depth) {
      return false;
    }
    for (std::size_t i = 0; i < region_depth; ++i) {
      if (region_stack[i] != other.region_stack[i]) {
        return false;
      }
    }
    return true;
  }
  bool operator!=(const SyntaxState& other) const { return !(*this == other); }
};

struct HighlightedLine {
  std::vector<SyntaxTokenKind> tokens;
  SyntaxState end_state;
};

class SyntaxHighlighter {
 public:
  static SyntaxState InitialState(const std::filesystem::path& path, LineSpan lines,
                                  bool* content_consulted = nullptr);
  static SyntaxState InitialState(const std::filesystem::path& path, std::string_view text);
  static HighlightedLine HighlightLine(std::string_view line,
                                       const std::filesystem::path& path,
                                       const SyntaxState& state = {},
                                       std::string_view first_line = {});
  static SyntaxState HighlightLineInto(std::string_view line,
                                       const std::filesystem::path& path,
                                       const SyntaxState& state,
                                       std::vector<SyntaxTokenKind>* tokens,
                                       std::string_view first_line = {});
  static SyntaxState AdvanceState(std::string_view line,
                                  const std::filesystem::path& path,
                                  const SyntaxState& state = {},
                                  std::string_view first_line = {});
};

}
