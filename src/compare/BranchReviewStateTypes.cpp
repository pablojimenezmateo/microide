#include "compare/BranchReviewStateTypes.h"

#include <cassert>
#include <chrono>

#include "util/Fnv1a.h"

namespace microide::compare {

namespace {

constexpr std::uint64_t kFnvOffsetBasis = util::kFnv1aOffsetBasis;

void HashBytes(std::uint64_t* hash, std::string_view bytes) {
  *hash = util::Fnv1aBytes(*hash, bytes);
}

void HashInteger(std::uint64_t* hash, std::uint64_t value) {
  *hash = util::Fnv1aValue(*hash, value);
}

int LastLineBefore(const CompareModel& model, const CompareHunk& hunk, int CompareRow::*line_of) {
  const int rows = static_cast<int>(model.rows.size());
  for (int row = std::min(hunk.start_row, rows) - 1; row >= 0; --row) {
    if (const int line = model.rows[static_cast<std::size_t>(row)].*line_of; line > 0) {
      return line;
    }
  }
  return 0;
}

void AccumulateHunkLineRanges(const CompareModel& model,
                              const CompareHunk& hunk,
                              int* old_start,
                              int* old_count,
                              int* new_start,
                              int* new_count) {
  int min_old = 0;
  int max_old = 0;
  int min_new = 0;
  int max_new = 0;
  bool have_old = false;
  bool have_new = false;
  for (int row = hunk.start_row; row <= hunk.end_row; ++row) {
    if (row < 0 || static_cast<std::size_t>(row) >= model.rows.size()) {
      continue;
    }
    const CompareRow& compare_row = model.rows[static_cast<std::size_t>(row)];
    if (compare_row.left_line > 0) {
      if (!have_old) {
        min_old = max_old = compare_row.left_line;
        have_old = true;
      } else {
        min_old = std::min(min_old, compare_row.left_line);
        max_old = std::max(max_old, compare_row.left_line);
      }
    }
    if (compare_row.right_line > 0) {
      if (!have_new) {
        min_new = max_new = compare_row.right_line;
        have_new = true;
      } else {
        min_new = std::min(min_new, compare_row.right_line);
        max_new = std::max(max_new, compare_row.right_line);
      }
    }
  }
  if (have_old) {
    *old_start = min_old;
    *old_count = max_old - min_old + 1;
  } else {
    *old_start = LastLineBefore(model, hunk, &CompareRow::left_line);
  }
  if (have_new) {
    *new_start = min_new;
    *new_count = max_new - min_new + 1;
  } else {
    *new_start = LastLineBefore(model, hunk, &CompareRow::right_line);
  }
}

std::uint64_t HashHunkContent(const CompareModel& model, const CompareHunk& hunk) {
  std::uint64_t hash = kFnvOffsetBasis;
  for (int row = hunk.start_row; row <= hunk.end_row; ++row) {
    if (row < 0 || static_cast<std::size_t>(row) >= model.rows.size()) {
      continue;
    }
    const CompareRow& compare_row = model.rows[static_cast<std::size_t>(row)];
    HashInteger(&hash, static_cast<std::uint64_t>(static_cast<int>(compare_row.kind)));
    HashInteger(&hash, compare_row.left_text.size());
    HashBytes(&hash, compare_row.left_text);
    HashInteger(&hash, compare_row.right_text.size());
    HashBytes(&hash, compare_row.right_text);
  }
  return hash;
}

}

std::filesystem::path NormalizeReviewPath(const std::filesystem::path& repository_root,
                                          const std::filesystem::path& path) {
  std::filesystem::path normal = path.lexically_normal();
  if (!normal.is_absolute() || repository_root.empty()) {
    return normal;
  }
  std::filesystem::path relative = normal.lexically_relative(repository_root.lexically_normal());
  if (relative.empty() || *relative.begin() == "..") {
    return normal;
  }
  return relative;
}

#ifndef NDEBUG
void AssertNormalizedReviewPath(const std::filesystem::path& path) {
  assert(path.native() == path.lexically_normal().native() &&
         "branch-review paths must be normalized on ingress");
  (void)path;
}
#endif

bool BranchReviewHunkIdentity::operator==(const BranchReviewHunkIdentity& other) const {
  return path == other.path && old_start == other.old_start && old_count == other.old_count &&
         new_start == other.new_start && new_count == other.new_count &&
         content_hash == other.content_hash;
}

std::string_view BranchReviewMarkerLabel(const BranchReviewMarkerStatus status) {
  switch (status) {
    case BranchReviewMarkerStatus::Unreviewed:
      return {};
    case BranchReviewMarkerStatus::Reviewed:
      return "reviewed";
  }
  return {};
}

BranchReviewHunkContentKey ComputeBranchReviewHunkContentKey(const CompareModel& model,
                                                             const CompareHunk& hunk) {
  BranchReviewHunkContentKey key;
  AccumulateHunkLineRanges(model, hunk, &key.old_start, &key.old_count, &key.new_start,
                           &key.new_count);
  key.content_hash = HashHunkContent(model, hunk);
  return key;
}

std::uint64_t DiffContentFingerprint(const CompareModel& model) {
  std::uint64_t fingerprint = 0xcbf29ce484222325ULL;
  for (const CompareHunk& hunk : model.hunks) {
    fingerprint ^= HashHunkContent(model, hunk);
    fingerprint *= 0x100000001b3ULL;
  }
  return fingerprint == 0 ? 1 : fingerprint;
}

BranchReviewHunkIdentity ComputeBranchReviewHunkIdentity(const CompareModel& model,
                                                         const CompareHunk& hunk,
                                                         const std::filesystem::path& path) {
  const BranchReviewHunkContentKey key = ComputeBranchReviewHunkContentKey(model, hunk);
  return BranchReviewHunkIdentity{
      .path = path,
      .old_start = key.old_start,
      .old_count = key.old_count,
      .new_start = key.new_start,
      .new_count = key.new_count,
      .content_hash = key.content_hash,
  };
}

BranchReviewHunkIdentity ComputeBranchReviewHunkIdentity(const CompareModel& model,
                                                         const int hunk_index,
                                                         const std::filesystem::path& path) {
  if (hunk_index < 0 || static_cast<std::size_t>(hunk_index) >= model.hunks.size()) {
    return BranchReviewHunkIdentity{.path = path};
  }
  return ComputeBranchReviewHunkIdentity(model, model.hunks[static_cast<std::size_t>(hunk_index)],
                                         path);
}

int BranchReviewNoteFirstLine(const BranchReviewNote& note) {
  if (!note.hunk_identity.has_value()) {
    return 0;
  }
  const BranchReviewHunkIdentity& hunk = *note.hunk_identity;
  if (hunk.ChangeIsGone()) {
    return hunk.new_start;
  }
  if (note.lines.has_value()) {
    const int start = note.lines->side == BranchReviewLineSide::New ? hunk.new_start : hunk.old_start;
    return start + note.lines->first_offset;
  }
  return hunk.new_count > 0 ? hunk.new_start : hunk.old_start;
}

BranchReviewPlaceOfGoneChange PlaceOfGoneChange(const CompareModel& model, const BranchReviewHunkIdentity& stored) {
  BranchReviewPlaceOfGoneChange place;
  int last_new_line = 1;
  for (std::size_t row = 0; row < model.rows.size(); ++row) {
    const CompareRow& compare_row = model.rows[row];
    if (compare_row.left_line > stored.old_start) {
      break;
    }
    if (compare_row.right_line > 0) {
      last_new_line = compare_row.right_line;
    }
    if (compare_row.left_line > 0) {
      place.row = row;
      place.new_line = last_new_line;
    }
  }
  return place;
}

BranchReviewHunkIdentity GoneChangeAt(BranchReviewHunkIdentity stored, int new_line) {
  stored.old_count = 0;
  stored.new_count = 0;
  stored.new_start = new_line;
  return stored;
}

std::string BranchReviewLineRangeText(int first, int count) {
  return count > 1 ? std::to_string(first) + "-" + std::to_string(first + count - 1) : std::to_string(first);
}

namespace {

int SideLineOf(const CompareRow& row, BranchReviewLineSide side) {
  return side == BranchReviewLineSide::New ? row.right_line : row.left_line;
}

std::string_view SideTextOf(const CompareRow& row, BranchReviewLineSide side) {
  return side == BranchReviewLineSide::New ? row.right_text : row.left_text;
}

template <typename Visit>
void ForEachHunkSideRow(const CompareModel& model, const CompareHunk& hunk, BranchReviewLineSide side, Visit&& visit) {
  int offset = 0;
  for (int row = std::max(0, hunk.start_row); row <= hunk.end_row && static_cast<std::size_t>(row) < model.rows.size();
       ++row) {
    const CompareRow& compare_row = model.rows[static_cast<std::size_t>(row)];
    if (SideLineOf(compare_row, side) > 0) {
      if (!visit(offset, static_cast<std::size_t>(row), compare_row)) {
        return;
      }
      ++offset;
    }
  }
}

}

int BranchReviewHunkSideLineCount(const CompareModel& model, const CompareHunk& hunk, BranchReviewLineSide side) {
  int count = 0;
  ForEachHunkSideRow(model, hunk, side, [&count](int, std::size_t, const CompareRow&) {
    ++count;
    return true;
  });
  return count;
}

std::optional<std::size_t> BranchReviewHunkSideRow(const CompareModel& model, const CompareHunk& hunk,
                                                   BranchReviewLineSide side, int offset) {
  std::optional<std::size_t> found;
  ForEachHunkSideRow(model, hunk, side, [&](int at, std::size_t row, const CompareRow&) {
    if (at == offset) {
      found = row;
      return false;
    }
    return true;
  });
  return found;
}

std::uint64_t HashBranchReviewHunkLines(const CompareModel& model, const CompareHunk& hunk, BranchReviewLineSide side,
                                        int first_offset, int line_count) {
  if (first_offset < 0 || line_count <= 0) {
    return 0;
  }
  std::uint64_t hash = kFnvOffsetBasis;
  int taken = 0;
  ForEachHunkSideRow(model, hunk, side, [&](int at, std::size_t, const CompareRow& row) {
    if (at >= first_offset + line_count) {
      return false;
    }
    if (at >= first_offset) {
      const std::string_view text = SideTextOf(row, side);
      HashInteger(&hash, text.size());
      HashBytes(&hash, text);
      ++taken;
    }
    return true;
  });
  return taken == line_count ? (hash | 1u) : 0;
}

}
