#pragma once

#include <string>
#include <string_view>

#include "util/StringUtil.h"

namespace microide::workspace {

inline void ComposeWindowTitle(std::string& out, std::string_view editor_title, bool dirty,
                               std::string_view project_label) {
  out.clear();
  if (!editor_title.empty()) {
    if (dirty) {
      out.append("\u25CF ");
    }
    out.append(editor_title).append(" \u2014 ");
  }
  if (!project_label.empty()) {
    out.append(project_label).append(" \u2014 ");
  }
  out.append("microide");
  (void)util::ReplaceInvalidUtf8WithReplacementCharacter(out);
}

}
