#include "render/RasterSources.h"

#include <utility>

namespace microide::render {

void RasterSources::Keep(std::uint64_t hash, RasterSource source) {
  if (source.bytes->size() > budget_bytes_ || kept_.contains(hash)) {
    return;
  }
  bytes_ += source.bytes->size();
  shown_last_first_.push_front(hash);
  kept_.emplace(hash, Kept{.source = std::move(source), .place = shown_last_first_.begin()});
  while (bytes_ > budget_bytes_) {
    Drop(shown_last_first_.back());
  }
}

void RasterSources::NoteShown(std::uint64_t hash) {
  if (const auto it = kept_.find(hash); it != kept_.end()) {
    shown_last_first_.splice(shown_last_first_.begin(), shown_last_first_, it->second.place);
  }
}

const RasterSource* RasterSources::Find(std::uint64_t hash) const {
  const auto it = kept_.find(hash);
  return it != kept_.end() ? &it->second.source : nullptr;
}

void RasterSources::Drop(std::uint64_t hash) {
  if (const auto it = kept_.find(hash); it != kept_.end()) {
    bytes_ -= it->second.source.bytes->size();
    shown_last_first_.erase(it->second.place);
    kept_.erase(it);
  }
}

void RasterSources::Clear() {
  kept_.clear();
  shown_last_first_.clear();
  bytes_ = 0;
}

}
