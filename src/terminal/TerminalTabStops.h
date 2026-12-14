#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace microide::terminal {

class TerminalTabStops {
 public:
  void Clear() { stops_.clear(); }
  std::size_t size() const { return stops_.size(); }

  void Resize(std::size_t columns) {
    const std::size_t width = std::max<std::size_t>(1, columns);
    if (stops_.empty()) {
      Reset(width);
      return;
    }
    const std::size_t old_size = stops_.size();
    stops_.resize(width, false);
    for (std::size_t column = kDefaultSpacing; column < width; column += kDefaultSpacing) {
      if (column >= old_size) {
        stops_[column] = true;
      }
    }
  }

  void Set(std::size_t column, std::size_t columns, bool on) {
    if (stops_.empty()) {
      Reset(std::max<std::size_t>(1, columns));
    }
    if (column < stops_.size()) {
      stops_[column] = on;
    }
  }

  void ClearAll(std::size_t columns) {
    if (stops_.empty()) {
      Reset(std::max<std::size_t>(1, columns));
    }
    std::fill(stops_.begin(), stops_.end(), false);
  }

  std::size_t Next(std::size_t column, std::size_t columns) const {
    const std::size_t width = std::max<std::size_t>(1, columns);
    if (column >= width - 1) {
      return column;
    }
    if (stops_.empty()) {
      return std::min(((column / kDefaultSpacing) + 1) * kDefaultSpacing, width - 1);
    }
    for (std::size_t candidate = column + 1; candidate < width; ++candidate) {
      if (candidate < stops_.size() && stops_[candidate]) {
        return candidate;
      }
    }
    return width - 1;
  }

  std::size_t Previous(std::size_t column) const {
    if (column == 0) {
      return 0;
    }
    if (stops_.empty()) {
      return ((column - 1) / kDefaultSpacing) * kDefaultSpacing;
    }
    for (std::size_t candidate = column; candidate-- > 0;) {
      if (candidate < stops_.size() && stops_[candidate]) {
        return candidate;
      }
    }
    return 0;
  }

 private:
  static constexpr std::size_t kDefaultSpacing = 8;

  void Reset(std::size_t width) {
    stops_.assign(width, false);
    for (std::size_t column = kDefaultSpacing; column < width; column += kDefaultSpacing) {
      stops_[column] = true;
    }
  }

  std::vector<bool> stops_;
};

}
