#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace microide::project::remote {

class TrashFailures {
 public:
  void Note(const std::string& path, const std::string& why) {
    std::lock_guard lock(mutex_);
    failures_.try_emplace(path, "cannot move " + path + " to the trash: " + why);
  }

  void Forget(std::string_view path) {
    std::lock_guard lock(mutex_);
    if (const auto failure = failures_.find(path); failure != failures_.end()) {
      failures_.erase(failure);
    }
  }

  [[nodiscard]] std::pair<std::size_t, std::string> CountAndFirst() const {
    std::lock_guard lock(mutex_);
    return {failures_.size(), failures_.empty() ? std::string() : failures_.begin()->second};
  }

 private:
  mutable std::mutex mutex_;
  std::map<std::string, std::string, std::less<>> failures_;
};

}
