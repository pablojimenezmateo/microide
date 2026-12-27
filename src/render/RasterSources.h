#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <unordered_map>
#include <vector>

namespace microide::render {

enum class RasterFormat { Png, Rgba8 };

struct RasterSource {
  RasterFormat format = RasterFormat::Png;
  std::shared_ptr<const std::vector<std::byte>> bytes;
  int declared_w = 0;
  int declared_h = 0;
};

class RasterSources {
 public:
  explicit RasterSources(std::size_t budget_bytes) : budget_bytes_(budget_bytes) {}

  void Keep(std::uint64_t hash, RasterSource source);
  void NoteShown(std::uint64_t hash);
  const RasterSource* Find(std::uint64_t hash) const;
  void Drop(std::uint64_t hash);
  void Clear();

  std::size_t bytes() const { return bytes_; }

 private:
  struct Kept {
    RasterSource source;
    std::list<std::uint64_t>::iterator place;
  };

  std::size_t budget_bytes_;
  std::size_t bytes_ = 0;
  std::list<std::uint64_t> shown_last_first_;
  std::unordered_map<std::uint64_t, Kept> kept_;
};

}
