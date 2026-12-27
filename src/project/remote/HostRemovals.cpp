#include "project/remote/HostRemovals.h"

#include <algorithm>
#include <cstddef>

namespace microide::project::remote {

void HostRemovals::Note(const std::string& path, std::uint64_t manifest_id) {
  std::uint64_t& newest = newest_removal_[path];
  newest = std::max(newest, manifest_id);
}

bool HostRemovals::RemovedAsOf(std::string_view path, std::uint64_t manifest_id) const {
  for (std::string_view prefix = path; !newest_removal_.empty();) {
    if (const auto found = newest_removal_.find(prefix);
        found != newest_removal_.end() && manifest_id <= found->second) {
      return true;
    }
    const std::size_t slash = prefix.rfind('/');
    if (slash == std::string_view::npos) {
      return false;
    }
    prefix = prefix.substr(0, slash);
  }
  return false;
}

void HostRemovals::Clear() { newest_removal_.clear(); }

void HostRemovals::ForgetListedBefore(std::uint64_t manifest_id) {
  std::erase_if(newest_removal_, [manifest_id](const auto& removal) { return removal.second < manifest_id; });
}

}
