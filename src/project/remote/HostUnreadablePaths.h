#pragma once

#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace microide::project::remote {

class HostUnreadablePaths {
 public:
  [[nodiscard]] bool Note(std::string path) { return current_.insert(std::move(path)).second; }

  [[nodiscard]] bool Forget(std::string_view path) {
    const bool in_last_listing = Erase(last_listing_, path);
    return Erase(current_, path) || in_last_listing;
  }

  void StartListing() { last_listing_ = std::exchange(current_, {}); }
  void EndListing() { last_listing_.clear(); }

  [[nodiscard]] bool Contains(std::string_view path) const { return current_.contains(path); }

  template <typename Visit>
  void ForEach(Visit&& visit) const {
    for (const std::string& path : current_) {
      visit(path);
    }
  }

 private:
  using Paths = std::set<std::string, std::less<>>;

  static bool Erase(Paths& paths, std::string_view path) {
    const auto it = paths.find(path);
    if (it == paths.end()) {
      return false;
    }
    paths.erase(it);
    return true;
  }

  Paths current_;
  Paths last_listing_;
};

}
