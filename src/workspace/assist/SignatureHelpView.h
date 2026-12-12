#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

#include "editor/EditTypes.h"

namespace microide::workspace {

struct SignatureHelpView {
  std::string label;
  std::size_t active_begin = 0;
  std::size_t active_end = 0;
  std::string position;
  std::string documentation;

  bool empty() const { return label.empty(); }
  std::string_view active_parameter() const {
    return std::string_view(label).substr(active_begin, active_end - active_begin);
  }
};

struct SignatureHelpPopup {
  SignatureHelpView view;
  std::filesystem::path path;
  std::size_t cursor_line = 0;
  std::size_t cursor_column = 0;
  editor::TextPosition open_paren;
};

inline std::size_t OpenParenColumn(std::string_view line, std::size_t caret) {
  std::size_t depth = 0;
  for (std::size_t at = std::min(caret, line.size()); at > 0; --at) {
    const char c = line[at - 1];
    if (c == ')') {
      ++depth;
    } else if (c == '(') {
      if (depth == 0) {
        return at - 1;
      }
      --depth;
    }
  }
  return caret;
}

}
