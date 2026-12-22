#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "util/ContentHash.h"

namespace microide::project::remote {

struct HostChange {
  enum class Kind { Added, Modified, Deleted };
  std::string path;
  Kind kind = Kind::Modified;
  std::optional<util::ContentHash> previous;
  std::uint64_t sequence = 0;
};

class HostChangeList {
 public:
  static constexpr std::size_t kMaxFiles = 2000;

  struct Tally {
    std::size_t files = 0;
    bool more = false;
    std::uint64_t through = 0;
  };

  void Record(const std::string& path, HostChange::Kind kind, std::optional<util::ContentHash> previous);
  void Clear();

  std::size_t files() const { return changes_.size(); }
  std::size_t recorded() const { return recorded_; }
  Tally Since(std::uint64_t sequence) const;
  std::vector<HostChange> NewestFirst() const;
  std::optional<util::ContentHash> PreviousOf(const std::string& path) const;
  const std::unordered_map<std::string, HostChange>& by_path() const { return changes_; }

 private:
  void EvictOldest();

  std::unordered_map<std::string, HostChange> changes_;
  std::size_t recorded_ = 0;
  std::uint64_t sequence_ = 0;
  std::uint64_t evicted_through_ = 0;
};

}
