#pragma once

#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace microide::project::remote {

class LocalChangesUnderway {
 public:
  void Expect(std::vector<std::string> paths);
  void Settle(const std::vector<std::string>& paths);
  [[nodiscard]] bool Covers(std::string_view path) const;

 private:
  mutable std::mutex mutex_;
  std::vector<std::string> expected_;
};

}
