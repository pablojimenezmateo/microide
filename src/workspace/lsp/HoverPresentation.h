#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "workspace/markdown/MarkdownRuns.h"

namespace microide::workspace {

struct HoverPresentation {
  MarkdownText markdown;
  std::vector<std::uint32_t> header_lines;
  std::vector<std::uint32_t> body_lines;
  std::string source;
  std::string footer;

  bool empty() const { return header_lines.empty() && body_lines.empty(); }
  std::string PlainText() const;
};

void PresentHover(MarkdownRenderer& renderer, std::string_view markdown, std::string_view definition_chord,
                  HoverPresentation& out);

}
