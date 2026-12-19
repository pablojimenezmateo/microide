#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "terminal/TerminalCell.h"

namespace microide::terminal {

struct TerminalSelectionPoint {
  std::size_t row = 0;
  std::size_t column = 0;
  friend bool operator==(const TerminalSelectionPoint&, const TerminalSelectionPoint&) = default;
};

struct TerminalSelectionBounds {
  TerminalSelectionPoint start{};
  TerminalSelectionPoint end{};
  friend bool operator==(const TerminalSelectionBounds&, const TerminalSelectionBounds&) = default;
};

std::optional<TerminalSelectionBounds> NormalizeTerminalSelection(
    std::optional<TerminalSelectionPoint> anchor,
    std::optional<TerminalSelectionPoint> head);

std::string TerminalLineSliceText(const TerminalLine& line,
                                  std::size_t start,
                                  std::size_t end,
                                  bool trim_trailing);
void AppendTerminalLineSlice(std::string& out,
                             const TerminalLine& line,
                             std::size_t start,
                             std::size_t end);
std::string TerminalLineText(const TerminalLine& line);
std::string TrimTrailingTerminalBlanks(std::string text);
inline constexpr std::size_t kDefaultTerminalSelectionCopyMaxBytes = 8u * 1024u * 1024u;
std::string ExtractTerminalSelectionText(const std::vector<TerminalLine>& lines,
                                         const TerminalSelectionBounds& selection,
                                         std::size_t max_bytes = kDefaultTerminalSelectionCopyMaxBytes);

class TerminalSelectionTextBuilder {
 public:
  explicit TerminalSelectionTextBuilder(const TerminalSelectionBounds& selection,
                                        std::size_t max_bytes = kDefaultTerminalSelectionCopyMaxBytes)
      : selection_(selection), max_bytes_(max_bytes) {}
  bool AddRow(std::size_t row, const TerminalLine& line);
  std::string Finish(bool next_row_continues);

 private:
  bool SettlePending(bool continued, bool more_rows);

  TerminalSelectionBounds selection_;
  std::size_t max_bytes_;
  std::string text_;
  std::size_t pending_content_end_ = 0;
  bool pending_ = false;
  bool done_ = false;
};
bool TerminalSelectionContainsCell(const TerminalSelectionBounds& selection,
                                   std::size_t row,
                                   std::size_t column);

std::optional<TerminalSelectionBounds> TerminalWordBoundsAt(const TerminalLine& line,
                                                            std::size_t row,
                                                            std::size_t column);
std::optional<TerminalSelectionBounds> TerminalLineBoundsAt(const TerminalLine& line,
                                                            std::size_t row);

enum class TerminalSelectionUnit : std::uint8_t { Cell, Word, Line };

struct TerminalSelectionEnds {
  TerminalSelectionPoint anchor{};
  TerminalSelectionPoint head{};
};

TerminalSelectionEnds ExtendTerminalSelection(TerminalSelectionUnit unit,
                                              const TerminalSelectionBounds& origin,
                                              const TerminalLine& line,
                                              TerminalSelectionPoint point);

}
