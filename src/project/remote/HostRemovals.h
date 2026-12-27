#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace microide::project::remote {

class HostRemovals {
 public:
  void Note(const std::string& path, std::uint64_t manifest_id);
  bool RemovedAsOf(std::string_view path, std::uint64_t manifest_id) const;
  void Clear();
  void ForgetListedBefore(std::uint64_t manifest_id);

 private:
  std::map<std::string, std::uint64_t, std::less<>> newest_removal_;
};

}
