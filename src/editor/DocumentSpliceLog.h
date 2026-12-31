#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace microide::editor {

struct DocumentLineSplice {
  std::size_t start_line = 0;
  std::size_t removed_count = 0;
  std::size_t inserted_count = 0;

  struct FollowedLine {
    std::size_t line = 0;
    bool gone = false;
  };

  FollowedLine Follow(FollowedLine followed) const {
    if (followed.line >= start_line + removed_count) {
      return {.line = followed.line - removed_count + inserted_count, .gone = followed.gone};
    }
    const std::size_t last_replaced = start_line + std::max<std::size_t>(1, inserted_count) - 1;
    return {.line = std::min(followed.line, last_replaced), .gone = followed.gone || followed.line > last_replaced};
  }
};

class DocumentSpliceLog {
 public:
  static constexpr std::size_t kCapacity = 32;

  void Note(std::uint64_t revision_after, std::optional<DocumentLineSplice> splice) {
    entries_[next_ % kCapacity] = Entry{.revision_after = revision_after, .splice = splice};
    ++next_;
  }

  std::optional<DocumentLineSplice> Covering(std::uint64_t base_revision, std::uint64_t revision) const {
    if (revision <= base_revision || revision - base_revision > std::min<std::uint64_t>(next_, kCapacity)) {
      return std::nullopt;
    }
    const std::size_t count = static_cast<std::size_t>(revision - base_revision);
    const Entry& newest = entries_[(next_ - 1) % kCapacity];
    if (newest.revision_after != revision) {
      return std::nullopt;
    }
    std::size_t start = 0;
    std::size_t old_end = 0;
    std::size_t new_end = 0;
    for (std::size_t i = 0; i < count; ++i) {
      const Entry& entry = entries_[(next_ - count + i) % kCapacity];
      if (entry.revision_after != base_revision + 1 + i || !entry.splice.has_value()) {
        return std::nullopt;
      }
      const DocumentLineSplice& splice = *entry.splice;
      if (i == 0) {
        start = splice.start_line;
        old_end = splice.start_line + splice.removed_count;
        new_end = splice.start_line + splice.inserted_count;
        continue;
      }
      const std::size_t reached = std::max(new_end, splice.start_line + splice.removed_count);
      old_end += reached - new_end;
      new_end = reached - splice.removed_count + splice.inserted_count;
      start = std::min(start, splice.start_line);
    }
    return DocumentLineSplice{.start_line = start, .removed_count = old_end - start, .inserted_count = new_end - start};
  }

  std::optional<DocumentLineSplice::FollowedLine> LineAfterEdits(std::uint64_t base_revision, std::uint64_t revision,
                                                                 std::size_t line) const {
    if (!Covering(base_revision, revision).has_value()) {
      return std::nullopt;
    }
    DocumentLineSplice::FollowedLine followed{.line = line};
    for (std::uint64_t behind = revision - base_revision; behind > 0; --behind) {
      followed = entries_[(next_ - behind) % kCapacity].splice->Follow(followed);
    }
    return followed;
  }

 private:
  struct Entry {
    std::uint64_t revision_after = 0;
    std::optional<DocumentLineSplice> splice;
  };
  std::array<Entry, kCapacity> entries_{};
  std::uint64_t next_ = 0;
};

}
