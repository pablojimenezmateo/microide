#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <vector>

#include <unistd.h>

namespace microide::tests {

inline std::optional<gid_t> AnotherGroupOfThisUser() {
  std::vector<gid_t> groups(static_cast<std::size_t>(std::max(0, ::getgroups(0, nullptr))));
  const int count = ::getgroups(static_cast<int>(groups.size()), groups.data());
  groups.resize(static_cast<std::size_t>(std::max(0, count)));
  const auto other = std::ranges::find_if(groups, [](gid_t group) { return group != ::getegid(); });
  return other == groups.end() ? std::nullopt : std::optional(*other);
}

}
