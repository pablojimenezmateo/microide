#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "util/SaturatingMath.h"

namespace microide::editor {

struct RowInset {
  std::size_t line = 0;
  std::size_t visual_column = 0;
  std::size_t cells = 0;
  std::size_t source_index = 0;
};

struct RowInsets {
  std::uint64_t content_revision = 0;
  std::uint64_t source_key = 0;
  std::vector<RowInset> by_line;

  std::span<const RowInset> OfLine(std::size_t line) const {
    const auto found = std::ranges::equal_range(by_line, line, {}, &RowInset::line);
    return {found.begin(), found.end()};
  }
};

inline std::span<const RowInset> InsetsOfLine(const RowInsets* insets, std::size_t line) {
  return insets != nullptr ? insets->OfLine(line) : std::span<const RowInset>{};
}

inline bool TakeTheSameCells(std::span<const RowInset> a, std::span<const RowInset> b) {
  return std::ranges::equal(a, b, [](const RowInset& x, const RowInset& y) {
    return x.visual_column == y.visual_column && x.cells == y.cells;
  });
}

struct NoInsetsInLine {
  constexpr NoInsetsInLine RowFrom(std::size_t) const { return {}; }
  constexpr std::size_t CellsThrough(std::size_t) const { return 0; }
};

class LineInsets {
 public:
  explicit LineInsets(std::span<const RowInset> insets) : insets_(insets) {}

  class Row {
   public:
    explicit Row(std::span<const RowInset> insets) : rest_(insets) {}
    std::size_t CellsThrough(std::size_t visual_column) {
      while (!rest_.empty() && rest_.front().visual_column <= visual_column) {
        cells_ = util::SaturatingAdd(cells_, rest_.front().cells);
        rest_ = rest_.subspan(1);
      }
      return cells_;
    }

   private:
    std::span<const RowInset> rest_;
    std::size_t cells_ = 0;
  };

  Row RowFrom(std::size_t row_visual_start) const {
    const auto first = std::ranges::lower_bound(insets_, row_visual_start, {}, &RowInset::visual_column);
    return Row(insets_.subspan(static_cast<std::size_t>(first - insets_.begin())));
  }

 private:
  std::span<const RowInset> insets_;
};

}
