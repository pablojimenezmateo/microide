#include "project/remote/LocalChangesUnderway.h"

#include <algorithm>
#include <iterator>

namespace microide::project::remote {

void LocalChangesUnderway::Expect(std::vector<std::string> paths) {
  std::lock_guard lock(mutex_);
  expected_.insert(expected_.end(), std::make_move_iterator(paths.begin()), std::make_move_iterator(paths.end()));
}

void LocalChangesUnderway::Settle(const std::vector<std::string>& paths) {
  std::lock_guard lock(mutex_);
  for (const std::string& path : paths) {
    if (const auto found = std::ranges::find(expected_, path); found != expected_.end()) {
      expected_.erase(found);
    }
  }
}

bool LocalChangesUnderway::Covers(std::string_view path) const {
  std::lock_guard lock(mutex_);
  return std::ranges::any_of(expected_, [path](const std::string& expected) {
    return path.starts_with(expected) && (path.size() == expected.size() || path[expected.size()] == '/');
  });
}

}
