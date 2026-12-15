#pragma once

#include <cstddef>
#include <vector>

namespace microide::editor {

class TextBuffer;

class ReloadLineMap {
 public:
  static constexpr std::size_t kMaxDiffedLines = 20'000;

  static ReloadLineMap Between(const TextBuffer& before, const TextBuffer& after);

  std::size_t Map(std::size_t before_line) const;
  bool diffed() const { return diffed_; }
  std::size_t unchanged_prefix() const { return unchanged_prefix_; }

 private:
  struct Run {
    std::size_t before = 0;
    std::size_t after = 0;
    std::size_t length = 0;
  };

  std::vector<Run> runs_;
  std::size_t unchanged_prefix_ = 0;
  std::size_t before_size_ = 0;
  std::size_t after_size_ = 0;
  bool diffed_ = true;
};

}
