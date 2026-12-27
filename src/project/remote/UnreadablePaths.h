#pragma once

#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "project/remote/PathFailures.h"

namespace microide::project::remote {

class UnreadablePaths {
 public:
  static constexpr std::string_view kHostCannotRead = "the host cannot read it";

  void NoteOnHost(const std::string& path) {
    current_.insert(path);
    reasons_.Note(path, kHostCannotRead);
  }

  [[nodiscard]] bool ForgetOnHost(std::string_view path) {
    const bool in_last_listing = Erase(last_listing_, path);
    const bool forgotten = Erase(current_, path) || in_last_listing;
    if (forgotten) {
      reasons_.Forget(path);
    }
    return forgotten;
  }

  void NoteFailedPull(std::string_view path, std::string_view why) { reasons_.Note(path, why); }

  void ForgetFailedPull(std::string_view path) {
    if (!OnHost(path)) {
      reasons_.Forget(path);
    }
  }

  void Forget(std::string_view path) { reasons_.Forget(path); }

  void StartListing() {
    last_listing_ = std::exchange(current_, {});
    reasons_.Clear();
  }
  void EndListing() { last_listing_.clear(); }

  [[nodiscard]] bool OnHost(std::string_view path) const { return current_.contains(path); }

  [[nodiscard]] std::pair<std::size_t, std::string> CountAndFirst() const { return reasons_.CountAndFirst(); }

  template <typename Visit>
  void ForEachOnHost(Visit&& visit) const {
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
  PathFailures reasons_{"", ": "};
};

}
