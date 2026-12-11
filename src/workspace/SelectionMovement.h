#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>

namespace microide::workspace {

inline bool MoveSelectionIndex(std::size_t item_count, std::size_t* selected_index, int delta) {
  if (item_count == 0 || selected_index == nullptr || delta == 0) {
    return false;
  }
  const int current = static_cast<int>(*selected_index);
  const int max_index = static_cast<int>(item_count) - 1;
  *selected_index = static_cast<std::size_t>(std::clamp(current + delta, 0, max_index));
  return true;
}

template <typename Wanted>
std::optional<std::size_t> NearestWantedIndexWrapping(std::size_t item_count, long long anchor, int delta,
                                                      Wanted&& wanted) {
  if (item_count == 0 || delta == 0) {
    return std::nullopt;
  }
  const auto count = static_cast<long long>(item_count);
  const long long step = delta > 0 ? 1 : -1;
  for (long long offset = 1; offset <= count; ++offset) {
    const auto index = static_cast<std::size_t>((((anchor + step * offset) % count) + count) % count);
    if (wanted(index)) {
      return index;
    }
  }
  return std::nullopt;
}

template <typename Range>
bool MoveSelectionIndex(const Range& range, std::size_t* selected_index, int delta) {
  return MoveSelectionIndex(range.size(), selected_index, delta);
}

}
