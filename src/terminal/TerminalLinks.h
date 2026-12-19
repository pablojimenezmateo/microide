#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "terminal/TerminalCell.h"

namespace microide::terminal {

class TerminalSession;

struct TerminalLinkSpan {
  std::size_t row = 0;
  std::size_t begin_column = 0;
  std::size_t end_row = 0;
  std::size_t end_column = 0;
  friend bool operator==(const TerminalLinkSpan&, const TerminalLinkSpan&) = default;
};

struct TerminalLink {
  std::string target;
  TerminalLinkSpan span;
};

struct TerminalTextLink {
  std::string target;
  std::size_t begin = 0;
  std::size_t end = 0;
};

using TerminalTextLinkFinder = std::function<std::optional<TerminalTextLink>(std::string_view text, std::size_t byte)>;

bool IsTerminalUrlTerminator(char character);

std::optional<TerminalTextLink> TerminalUrlAtColumn(std::string_view text, std::size_t target_byte);

std::optional<TerminalLink> TerminalLinkAt(const TerminalSession& session, const std::vector<TerminalLine>& lines,
                                           std::size_t hit_index, std::size_t column,
                                           const TerminalTextLinkFinder& fallback = {});

}
