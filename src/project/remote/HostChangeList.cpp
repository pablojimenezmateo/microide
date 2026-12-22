#include "project/remote/HostChangeList.h"

#include <algorithm>

namespace microide::project::remote {

void HostChangeList::Record(const std::string& path, HostChange::Kind kind,
                            std::optional<util::ContentHash> previous) {
  using Kind = HostChange::Kind;
  ++recorded_;
  const auto [it, inserted] = changes_.try_emplace(path);
  HostChange& change = it->second;
  if (inserted) {
    change = HostChange{.path = path, .kind = kind, .previous = previous};
  } else if (change.kind == Kind::Added && kind == Kind::Deleted) {
    changes_.erase(it);
    return;
  } else if (change.kind == Kind::Deleted && kind == Kind::Added) {
    change.kind = Kind::Modified;
  } else if (change.kind != Kind::Added) {
    change.kind = kind;
  }
  change.sequence = ++sequence_;
  if (changes_.size() > kMaxFiles) {
    EvictOldest();
  }
}

void HostChangeList::EvictOldest() {
  const auto oldest = std::ranges::min_element(
      changes_, {}, [](const auto& path_and_change) { return path_and_change.second.sequence; });
  evicted_through_ = std::max(evicted_through_, oldest->second.sequence);
  changes_.erase(oldest);
}

void HostChangeList::Clear() {
  changes_.clear();
  recorded_ = 0;
}

HostChangeList::Tally HostChangeList::Since(std::uint64_t sequence) const {
  return Tally{.files = static_cast<std::size_t>(std::ranges::count_if(
                   changes_, [&](const auto& path_and_change) { return path_and_change.second.sequence > sequence; })),
               .more = evicted_through_ > sequence,
               .through = sequence_};
}

std::vector<HostChange> HostChangeList::NewestFirst() const {
  std::vector<HostChange> changes;
  changes.reserve(changes_.size());
  for (const auto& [path, change] : changes_) {
    changes.push_back(change);
  }
  std::ranges::sort(changes, std::ranges::greater{}, &HostChange::sequence);
  return changes;
}

std::optional<util::ContentHash> HostChangeList::PreviousOf(const std::string& path) const {
  const auto it = changes_.find(path);
  return it != changes_.end() ? it->second.previous : std::nullopt;
}

}
