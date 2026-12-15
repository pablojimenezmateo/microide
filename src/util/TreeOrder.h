#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string_view>
#include <vector>

namespace microide::util {

inline bool TreeOrderLess(std::string_view left, std::string_view right) {
  while (true) {
    const std::size_t left_slash = left.find('/');
    const std::size_t right_slash = right.find('/');
    const bool left_is_folder = left_slash != std::string_view::npos;
    const bool right_is_folder = right_slash != std::string_view::npos;
    if (left_is_folder != right_is_folder) {
      return left_is_folder;
    }
    const std::string_view left_name = left.substr(0, left_slash);
    const std::string_view right_name = right.substr(0, right_slash);
    if (!left_is_folder || left_name != right_name) {
      return left_name < right_name;
    }
    left.remove_prefix(left_slash + 1);
    right.remove_prefix(right_slash + 1);
  }
}

inline void SortInTreeOrder(std::vector<std::filesystem::path>& paths) {
  std::ranges::sort(paths, [](const std::filesystem::path& left, const std::filesystem::path& right) {
    return TreeOrderLess(left.native(), right.native());
  });
}

}
