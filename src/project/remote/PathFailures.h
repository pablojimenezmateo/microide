#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace microide::project::remote {

class PathFailures {
 public:
  PathFailures(std::string_view before_path, std::string_view after_path)
      : before_path_(before_path), after_path_(after_path) {}

  void Note(std::string_view path, std::string_view why) {
    std::lock_guard lock(mutex_);
    if (failures_.find(path) == failures_.end()) {
      failures_.emplace(path, before_path_ + std::string(path) + after_path_ + std::string(why));
    }
  }

  void Forget(std::string_view path) {
    std::lock_guard lock(mutex_);
    if (const auto failure = failures_.find(path); failure != failures_.end()) {
      failures_.erase(failure);
    }
  }

  void Clear() {
    std::lock_guard lock(mutex_);
    failures_.clear();
  }

  [[nodiscard]] std::pair<std::size_t, std::string> CountAndFirst() const {
    std::lock_guard lock(mutex_);
    return {failures_.size(), failures_.empty() ? std::string() : failures_.begin()->second};
  }

 private:
  std::string before_path_;
  std::string after_path_;
  mutable std::mutex mutex_;
  std::map<std::string, std::string, std::less<>> failures_;
};

}
