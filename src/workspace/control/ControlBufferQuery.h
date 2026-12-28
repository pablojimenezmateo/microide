#pragma once

#include <cstddef>
#include <span>
#include <string>

#include "util/JsonValue.h"

namespace microide::editor {
class TextViewport;
}

namespace microide::workspace {

struct ControlBufferQueryOptions {
  std::size_t max_text_bytes = 1u << 20;
  std::size_t max_cursors = 1000;
};

struct ControlActiveBuffer {
  const editor::TextViewport* viewport = nullptr;
  const char* kind = "editor";
  bool save_pending = false;
  std::span<const std::string> ghost_lines;
};

util::JsonValue BuildControlBufferJson(const ControlActiveBuffer& active,
                                       const ControlBufferQueryOptions& options = {});

}
