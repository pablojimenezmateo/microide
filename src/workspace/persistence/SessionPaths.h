#pragma once

#include <filesystem>

namespace microide::workspace {

inline std::filesystem::path ResolveSessionPath(const std::filesystem::path& root, std::filesystem::path path) {
  if (path.empty()) {
    return path;
  }
  if (path.is_relative()) {
    path = root / path;
  }
  return path.lexically_normal();
}

}
