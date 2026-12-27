#include "compare/BranchReviewStateService.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string_view>
#include <unordered_map>

#include "util/PathMatch.h"

namespace microide::compare {

struct BranchReviewNoteKey {
  BranchReviewNoteScope scope;
  std::filesystem::path path;
  std::optional<BranchReviewHunkIdentity> hunk_identity;
  std::optional<BranchReviewLineSpan> lines;

  bool Matches(const BranchReviewNote& note) const;
};

namespace {

using NoteKey = BranchReviewNoteKey;

bool PathsEqual(const std::filesystem::path& left, const std::filesystem::path& right) {
  MICROIDE_ASSERT_NORMALIZED_REVIEW_PATH(left);
  MICROIDE_ASSERT_NORMALIZED_REVIEW_PATH(right);
  return left.native() == right.native();
}

bool HunkIdentitiesEqual(const BranchReviewHunkIdentity& left,
                         const BranchReviewHunkIdentity& right) {
  return PathsEqual(left.path, right.path) && left.old_start == right.old_start &&
         left.old_count == right.old_count && left.new_start == right.new_start &&
         left.new_count == right.new_count && left.content_hash == right.content_hash;
}

std::uint64_t HunkPositionKey(const int old_start, const int new_start) {
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(old_start)) << 32) |
         static_cast<std::uint64_t>(static_cast<std::uint32_t>(new_start));
}

bool ContentKeysEqual(const BranchReviewHunkContentKey& key,
                      const BranchReviewHunkIdentity& identity) {
  return key.old_start == identity.old_start && key.old_count == identity.old_count &&
         key.new_start == identity.new_start && key.new_count == identity.new_count &&
         key.content_hash == identity.content_hash;
}

bool SameContent(const BranchReviewHunkContentKey& key, const BranchReviewHunkIdentity& identity) {
  return key.content_hash == identity.content_hash && key.old_count == identity.old_count &&
         key.new_count == identity.new_count;
}

struct ModelHunkIndex {
  std::vector<BranchReviewHunkContentKey> keys;
  std::unordered_map<std::uint64_t, std::size_t> by_position;
};

ModelHunkIndex BuildModelHunkIndex(const CompareModel& model) {
  ModelHunkIndex index;
  index.keys.reserve(model.hunks.size());
  index.by_position.reserve(model.hunks.size());
  for (std::size_t hunk_index = 0; hunk_index < model.hunks.size(); ++hunk_index) {
    index.keys.push_back(ComputeBranchReviewHunkContentKey(model, model.hunks[hunk_index]));
    index.by_position.emplace(HunkPositionKey(index.keys.back().old_start,
                                              index.keys.back().new_start),
                              hunk_index);
  }
  return index;
}

template <typename Accepts>
std::optional<std::size_t> NearestHunkOfTheSameContent(const ModelHunkIndex& index,
                                                       const BranchReviewHunkIdentity& identity,
                                                       const Accepts& accepts) {
  std::optional<std::size_t> nearest;
  int nearest_distance = 0;
  for (std::size_t hunk = 0; hunk < index.keys.size(); ++hunk) {
    const BranchReviewHunkContentKey& key = index.keys[hunk];
    if (!SameContent(key, identity) || !accepts(hunk)) {
      continue;
    }
    const int distance =
        std::min(std::abs(key.old_start - identity.old_start), std::abs(key.new_start - identity.new_start));
    if (!nearest.has_value() || distance < nearest_distance) {
      nearest = hunk;
      nearest_distance = distance;
    }
  }
  return nearest;
}

struct NotePlacement {
  std::size_t hunk = 0;
  bool outdated = false;
};

struct BaseLines {
  int first = 0;
  int end = 0;
};

template <typename Hunk>
BaseLines BaseLinesOf(const Hunk& hunk) {
  constexpr int kLinesAroundAnInsertion = 2;
  return BaseLines{.first = hunk.old_start,
                   .end = hunk.old_start + (hunk.old_count > 0 ? hunk.old_count : kLinesAroundAnInsertion)};
}

int SharedBaseLines(const BaseLines& left, const BaseLines& right) {
  return std::min(left.end, right.end) - std::max(left.first, right.first);
}

std::optional<NotePlacement> PlaceNote(const ModelHunkIndex& index, const BranchReviewHunkIdentity& identity) {
  if (const auto it = index.by_position.find(HunkPositionKey(identity.old_start, identity.new_start));
      it != index.by_position.end()) {
    return NotePlacement{.hunk = it->second, .outdated = !ContentKeysEqual(index.keys[it->second], identity)};
  }
  if (const auto same = NearestHunkOfTheSameContent(index, identity, [](std::size_t) { return true; });
      same.has_value()) {
    return NotePlacement{.hunk = *same, .outdated = false};
  }
  std::optional<NotePlacement> nearest;
  int most_shared = 0;
  for (std::size_t hunk = 0; hunk < index.keys.size(); ++hunk) {
    const int shared = SharedBaseLines(BaseLinesOf(identity), BaseLinesOf(index.keys[hunk]));
    if (shared > most_shared) {
      most_shared = shared;
      nearest = NotePlacement{.hunk = hunk, .outdated = true};
    }
  }
  return nearest;
}

const BranchReviewHunkIdentity* HunkIdentityOf(const BranchReviewNote& note,
                                               const std::filesystem::path& normalized_path) {
  if (note.scope != BranchReviewNoteScope::Hunk || !note.hunk_identity.has_value()) {
    return nullptr;
  }
  const BranchReviewHunkIdentity& identity = *note.hunk_identity;
  return PathsEqual(note.path, normalized_path) && PathsEqual(identity.path, normalized_path) ? &identity : nullptr;
}

const BranchReviewFileReviewEntry* FileEntryOf(const BranchReviewTargetState& target_state,
                                               const std::filesystem::path& normalized_path) {
  const auto found = std::ranges::find_if(target_state.reviewed_files, [&](const BranchReviewFileReviewEntry& entry) {
    return PathsEqual(entry.path, normalized_path);
  });
  return found == target_state.reviewed_files.end() ? nullptr : &*found;
}

struct HunkMarkMatch {
  static constexpr std::size_t kNoEntry = static_cast<std::size_t>(-1);
  std::vector<std::size_t> entry_of_hunk;
  std::vector<bool> moved;
  bool whole_file = false;

  [[nodiscard]] bool Marked(std::size_t hunk) const { return whole_file || entry_of_hunk[hunk] != kNoEntry; }
  [[nodiscard]] bool AllMarked() const {
    return whole_file || std::ranges::none_of(entry_of_hunk, [](std::size_t entry) { return entry == kNoEntry; });
  }
};

HunkMarkMatch MatchHunkMarks(const BranchReviewTargetState& target_state, const std::filesystem::path& normalized_path,
                             const ModelHunkIndex& index, const CompareModel& model) {
  HunkMarkMatch match;
  match.entry_of_hunk.assign(index.keys.size(), HunkMarkMatch::kNoEntry);
  match.moved.assign(index.keys.size(), false);
  if (const BranchReviewFileReviewEntry* file_entry = FileEntryOf(target_state, normalized_path);
      file_entry != nullptr) {
    match.whole_file = file_entry->reviewed_diff_fingerprint == 0 ||
                       file_entry->reviewed_diff_fingerprint == DiffContentFingerprint(model);
  }
  std::vector<std::size_t> elsewhere;
  for (std::size_t entry = 0; entry < target_state.reviewed_hunks.size(); ++entry) {
    const BranchReviewHunkIdentity& identity = target_state.reviewed_hunks[entry].identity;
    if (!PathsEqual(identity.path, normalized_path)) {
      continue;
    }
    const auto at = index.by_position.find(HunkPositionKey(identity.old_start, identity.new_start));
    if (at != index.by_position.end() && match.entry_of_hunk[at->second] == HunkMarkMatch::kNoEntry &&
        ContentKeysEqual(index.keys[at->second], identity)) {
      match.entry_of_hunk[at->second] = entry;
    } else {
      elsewhere.push_back(entry);
    }
  }
  for (const std::size_t entry : elsewhere) {
    const BranchReviewHunkIdentity& identity = target_state.reviewed_hunks[entry].identity;
    const auto free = [&match](std::size_t hunk) { return match.entry_of_hunk[hunk] == HunkMarkMatch::kNoEntry; };
    if (const auto hunk = NearestHunkOfTheSameContent(index, identity, free); hunk.has_value()) {
      match.entry_of_hunk[*hunk] = entry;
      match.moved[*hunk] = true;
    }
  }
  return match;
}

BranchReviewHunkIdentity WithNormalizedPath(const std::filesystem::path& repository_root,
                                            const BranchReviewHunkIdentity& identity) {
  return BranchReviewHunkIdentity{
      .path = NormalizeReviewPath(repository_root, identity.path),
      .old_start = identity.old_start,
      .old_count = identity.old_count,
      .new_start = identity.new_start,
      .new_count = identity.new_count,
      .content_hash = identity.content_hash,
  };
}


NoteKey MakeNoteKey(const BranchReviewTargetIdentity& target,
                    const BranchReviewNoteScope scope,
                    const std::filesystem::path& path,
                    const std::optional<BranchReviewHunkIdentity>& hunk_identity) {
  NoteKey key{.scope = scope, .path = NormalizeReviewPath(target.repository_root, path)};
  if (hunk_identity.has_value()) {
    key.hunk_identity = WithNormalizedPath(target.repository_root, *hunk_identity);
  }
  return key;
}

}

bool BranchReviewNoteKey::Matches(const BranchReviewNote& note) const {
  const bool same_hunk =
      note.hunk_identity.has_value() == hunk_identity.has_value() &&
      (!hunk_identity.has_value() || HunkIdentitiesEqual(*note.hunk_identity, *hunk_identity));
  const bool same_lines = note.lines.has_value() == lines.has_value() &&
                          (!lines.has_value() || note.lines->SamePlace(*lines));
  return note.scope == scope && PathsEqual(note.path, path) && same_hunk && same_lines;
}

std::uint64_t BranchReviewStateService::NowUnixMs() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

BranchReviewTargetState* BranchReviewStateService::FindOrCreateTarget(
    const BranchReviewTargetIdentity& target) {
  ++revision_;
  for (BranchReviewTargetState& existing : targets_) {
    if (existing.target == target) {
      TouchTarget(existing);
      return &existing;
    }
  }
  targets_.push_back(BranchReviewTargetState{
      .target = target,
      .reviewed_files = {},
      .reviewed_hunks = {},
      .notes = {},
      .last_accessed_unix_ms = NowUnixMs(),
  });
  return &targets_.back();
}

const BranchReviewTargetState* BranchReviewStateService::FindTarget(
    const BranchReviewTargetIdentity& target) const {
  for (const BranchReviewTargetState& existing : targets_) {
    if (existing.target == target) {
      return &existing;
    }
  }
  return nullptr;
}

BranchReviewTargetState* BranchReviewStateService::FindMutableTarget(
    const BranchReviewTargetIdentity& target) {
  for (BranchReviewTargetState& existing : targets_) {
    if (existing.target == target) {
      return &existing;
    }
  }
  return nullptr;
}

void BranchReviewStateService::TouchTarget(BranchReviewTargetState& target_state) {
  target_state.last_accessed_unix_ms = NowUnixMs();
}

void BranchReviewStateService::PruneTarget(BranchReviewTargetState& target_state,
                                           const std::filesystem::path* path_being_marked) {
  const auto prune = [](auto& entries, std::size_t cap, auto timestamp_of) {
    if (entries.size() <= cap) {
      return;
    }
    std::stable_sort(entries.begin(), entries.end(),
                     [&](const auto& a, const auto& b) { return timestamp_of(a) > timestamp_of(b); });
    entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(cap), entries.end());
  };
  prune(target_state.reviewed_files, kMaxFileEntriesPerTarget,
        [](const BranchReviewFileReviewEntry& e) { return e.reviewed_at_unix_ms; });
  prune(target_state.notes, kMaxNotesPerTarget,
        [](const BranchReviewNote& e) { return e.updated_at_unix_ms; });

  auto& hunks = target_state.reviewed_hunks;
  if (hunks.size() <= kMaxHunkEntriesPerTarget) {
    return;
  }
  std::vector<std::string_view> whole_files;
  whole_files.reserve(target_state.reviewed_files.size());
  for (const BranchReviewFileReviewEntry& file : target_state.reviewed_files) {
    whole_files.push_back(file.path.native());
  }
  std::ranges::sort(whole_files);
  const auto covered = [&](const BranchReviewHunkReviewEntry& entry) {
    return std::ranges::binary_search(whole_files, std::string_view(entry.identity.path.native()));
  };
  std::stable_sort(hunks.begin(), hunks.end(), [](const auto& a, const auto& b) {
    return a.reviewed_at_unix_ms > b.reviewed_at_unix_ms;
  });
  std::stable_partition(hunks.begin(), hunks.end(), [&](const auto& entry) { return !covered(entry); });
  const auto first_dropped = std::stable_partition(hunks.begin(), hunks.end(), [&](const auto& entry) {
    return path_being_marked != nullptr && PathsEqual(entry.identity.path, *path_being_marked);
  });
  hunks.erase(std::max(first_dropped, hunks.begin() + static_cast<std::ptrdiff_t>(kMaxHunkEntriesPerTarget)),
              hunks.end());
}

void BranchReviewStateService::MarkFileReviewed(const BranchReviewTargetIdentity& target,
                                                const std::filesystem::path& path,
                                                const std::uint64_t diff_fingerprint) {
  BranchReviewTargetState* target_state = FindOrCreateTarget(target);
  if (target_state == nullptr) {
    return;
  }
  const std::filesystem::path normalized = NormalizeReviewPath(target.repository_root, path);
  for (BranchReviewFileReviewEntry& entry : target_state->reviewed_files) {
    if (PathsEqual(entry.path, normalized)) {
      entry.reviewed_diff_fingerprint = diff_fingerprint;
      entry.reviewed_at_unix_ms = NowUnixMs();
      PruneTarget(*target_state);
      return;
    }
  }
  target_state->reviewed_files.push_back(BranchReviewFileReviewEntry{
      .path = normalized,
      .reviewed_diff_fingerprint = diff_fingerprint,
      .reviewed_at_unix_ms = NowUnixMs(),
  });
  PruneTarget(*target_state);
}

void BranchReviewStateService::MarkFileUnreviewed(const BranchReviewTargetIdentity& target,
                                                  const std::filesystem::path& path) {
  BranchReviewTargetState* target_state = FindMutableTarget(target);
  if (target_state == nullptr) {
    return;
  }
  const std::filesystem::path normalized = NormalizeReviewPath(target.repository_root, path);
  auto& files = target_state->reviewed_files;
  const std::size_t before = files.size();
  files.erase(std::remove_if(files.begin(), files.end(),
                             [&](const BranchReviewFileReviewEntry& entry) {
                               return PathsEqual(entry.path, normalized);
                             }),
              files.end());
  if (files.size() != before) {
    ++revision_;
  }
}

void BranchReviewStateService::MarkHunkReviewed(const BranchReviewTargetIdentity& target,
                                                const BranchReviewHunkIdentity& identity) {
  BranchReviewTargetState* target_state = FindOrCreateTarget(target);
  if (target_state == nullptr) {
    return;
  }
  const BranchReviewHunkIdentity normalized =
      WithNormalizedPath(target.repository_root, identity);
  for (BranchReviewHunkReviewEntry& entry : target_state->reviewed_hunks) {
    if (HunkIdentitiesEqual(entry.identity, normalized)) {
      entry.reviewed_at_unix_ms = NowUnixMs();
      PruneTarget(*target_state, &normalized.path);
      return;
    }
  }
  target_state->reviewed_hunks.push_back(BranchReviewHunkReviewEntry{
      .identity = normalized,
      .reviewed_at_unix_ms = NowUnixMs(),
  });
  PruneTarget(*target_state, &normalized.path);
}

void BranchReviewStateService::UnmarkHunk(const BranchReviewTargetIdentity& target,
                                          const std::filesystem::path& path, const CompareModel& model,
                                          const std::size_t unmarked) {
  BranchReviewTargetState* target_state = FindMutableTarget(target);
  if (target_state == nullptr) {
    return;
  }
  const std::filesystem::path normalized = NormalizeReviewPath(target.repository_root, path);
  const ModelHunkIndex index = BuildModelHunkIndex(model);
  const HunkMarkMatch match = MatchHunkMarks(*target_state, normalized, index, model);
  if (!match.Marked(unmarked)) {
    return;
  }
  auto& hunks = target_state->reviewed_hunks;
  const auto marks_only_the_unmarked = [&](std::size_t entry) {
    const BranchReviewHunkIdentity& identity = hunks[entry].identity;
    return entry == match.entry_of_hunk[unmarked] ||
           (PathsEqual(identity.path, normalized) && SameContent(index.keys[unmarked], identity) &&
            std::ranges::find(match.entry_of_hunk, entry) == match.entry_of_hunk.end());
  };
  for (std::size_t entry = hunks.size(); entry-- > 0;) {
    if (marks_only_the_unmarked(entry)) {
      hunks.erase(hunks.begin() + static_cast<std::ptrdiff_t>(entry));
    }
  }
  if (const BranchReviewFileReviewEntry* file_entry = FileEntryOf(*target_state, normalized);
      match.whole_file && file_entry != nullptr) {
    for (std::size_t hunk = 0; hunk < match.entry_of_hunk.size(); ++hunk) {
      if (hunk != unmarked && match.entry_of_hunk[hunk] == HunkMarkMatch::kNoEntry) {
        hunks.push_back(BranchReviewHunkReviewEntry{
            .identity = ComputeBranchReviewHunkIdentity(model, model.hunks[hunk], normalized),
            .reviewed_at_unix_ms = file_entry->reviewed_at_unix_ms,
        });
      }
    }
  }
  std::erase_if(target_state->reviewed_files,
                [&](const BranchReviewFileReviewEntry& entry) { return PathsEqual(entry.path, normalized); });
  PruneTarget(*target_state, &normalized);
  ++revision_;
}

void BranchReviewStateService::SetNote(const BranchReviewTargetIdentity& target,
                                       const BranchReviewNoteScope scope,
                                       const std::filesystem::path& path,
                                       const std::optional<BranchReviewHunkIdentity>& hunk_identity,
                                       const std::string_view text) {
  PutNote(target, MakeNoteKey(target, scope, path, hunk_identity), text);
}

void BranchReviewStateService::SetLineNote(const BranchReviewTargetIdentity& target, const std::filesystem::path& path,
                                           const BranchReviewHunkIdentity& hunk_identity,
                                           const BranchReviewLineSpan& lines, std::string_view text) {
  NoteKey key = MakeNoteKey(target, BranchReviewNoteScope::Line, path, hunk_identity);
  key.lines = lines;
  PutNote(target, key, text);
}

void BranchReviewStateService::DeleteLineNote(const BranchReviewTargetIdentity& target,
                                              const std::filesystem::path& path,
                                              const BranchReviewHunkIdentity& hunk_identity,
                                              const BranchReviewLineSpan& lines) {
  NoteKey key = MakeNoteKey(target, BranchReviewNoteScope::Line, path, hunk_identity);
  key.lines = lines;
  EraseNote(target, key);
}

void BranchReviewStateService::PutNote(const BranchReviewTargetIdentity& target, const BranchReviewNoteKey& key,
                                       std::string_view text) {
  BranchReviewTargetState* target_state = FindOrCreateTarget(target);
  if (target_state == nullptr) {
    return;
  }
  for (BranchReviewNote& note : target_state->notes) {
    if (key.Matches(note)) {
      if (note.text != text) {
        note.text = std::string(text);
        note.sent_at_unix_ms = 0;
      }
      note.updated_at_unix_ms = NowUnixMs();
      PruneTarget(*target_state);
      return;
    }
  }
  target_state->notes.push_back(BranchReviewNote{
      .scope = key.scope,
      .path = key.path,
      .hunk_identity = key.hunk_identity,
      .lines = key.lines,
      .text = std::string(text),
      .updated_at_unix_ms = NowUnixMs(),
  });
  PruneTarget(*target_state);
}

void BranchReviewStateService::DeleteNote(const BranchReviewTargetIdentity& target,
                                          const BranchReviewNoteScope scope,
                                          const std::filesystem::path& path,
                                          const std::optional<BranchReviewHunkIdentity>& hunk_identity) {
  EraseNote(target, MakeNoteKey(target, scope, path, hunk_identity));
}

void BranchReviewStateService::EraseNote(const BranchReviewTargetIdentity& target, const BranchReviewNoteKey& key) {
  BranchReviewTargetState* target_state = FindMutableTarget(target);
  if (target_state == nullptr) {
    return;
  }
  auto& notes = target_state->notes;
  const std::size_t before = notes.size();
  notes.erase(std::remove_if(notes.begin(), notes.end(),
                             [&](const BranchReviewNote& note) { return key.Matches(note); }),
              notes.end());
  if (notes.size() != before) {
    ++revision_;
  }
}

void BranchReviewStateService::ClearTarget(const BranchReviewTargetIdentity& target) {
  ++revision_;
  if (BranchReviewTargetState* existing = FindMutableTarget(target)) {
    existing->reviewed_files.clear();
    existing->reviewed_hunks.clear();
    existing->notes.clear();
    TouchTarget(*existing);
  }
}

void BranchReviewStateService::PruneForRepository(
    const std::filesystem::path& repository_root,
    const BranchReviewTargetIdentity* active_target) {
  ++revision_;
  std::filesystem::path normalized_storage;
  const std::filesystem::path& normalized_root = util::NormalizedPathView(repository_root, normalized_storage);
  const auto matches_root = [&normalized_root](const BranchReviewTargetState& state) {
    return util::SameAsNormalizedPath(state.target.repository_root, normalized_root);
  };
  std::vector<BranchReviewTargetState> matching;
  matching.reserve(targets_.size());
  for (const BranchReviewTargetState& target_state : targets_) {
    if (matches_root(target_state)) {
      matching.push_back(target_state);
    }
  }
  targets_.erase(std::remove_if(targets_.begin(), targets_.end(), matches_root), targets_.end());

  std::sort(matching.begin(), matching.end(),
            [](const BranchReviewTargetState& left, const BranchReviewTargetState& right) {
              return left.last_accessed_unix_ms > right.last_accessed_unix_ms;
            });

  if (active_target != nullptr) {
    const auto preserved_it = std::find_if(
        matching.begin(), matching.end(),
        [&](const BranchReviewTargetState& target_state) { return target_state.target == *active_target; });
    if (preserved_it == matching.end()) {
      matching.insert(matching.begin(), BranchReviewTargetState{
                                            .target = *active_target,
                                            .reviewed_files = {},
                                            .reviewed_hunks = {},
                                            .notes = {},
                                            .last_accessed_unix_ms = NowUnixMs(),
                                        });
    } else if (preserved_it != matching.begin()) {
      std::rotate(matching.begin(), preserved_it, preserved_it + 1);
    }
  }
  if (matching.size() > kMaxTargetsPerRepository) {
    matching.resize(kMaxTargetsPerRepository);
  }
  for (BranchReviewTargetState& target_state : matching) {
    PruneTarget(target_state);
    targets_.push_back(std::move(target_state));
  }
}

void BranchReviewStateService::SetHunkReviewed(const BranchReviewTargetIdentity& target,
                                               const std::filesystem::path& path,
                                               const CompareModel& model,
                                               int hunk_index,
                                               bool reviewed) {
  if (hunk_index < 0 || static_cast<std::size_t>(hunk_index) >= model.hunks.size()) {
    return;
  }
  ReconcileFileMark(target, path, model);
  if (reviewed) {
    MarkHunkReviewed(target, ComputeBranchReviewHunkIdentity(model, hunk_index, path));
  } else {
    UnmarkHunk(target, path, model, static_cast<std::size_t>(hunk_index));
  }
  ReconcileFileMark(target, path, model);
}

void BranchReviewStateService::SetFileReviewed(const BranchReviewTargetIdentity& target,
                                               const std::filesystem::path& path,
                                               const CompareModel& model,
                                               bool reviewed) {
  BranchReviewTargetState* target_state = reviewed ? FindOrCreateTarget(target) : FindMutableTarget(target);
  if (target_state == nullptr) {
    return;
  }
  const std::filesystem::path normalized = NormalizeReviewPath(target.repository_root, path);
  const std::size_t removed = std::erase_if(target_state->reviewed_hunks, [&](const BranchReviewHunkReviewEntry& entry) {
    return PathsEqual(entry.identity.path, normalized);
  });
  if (!reviewed) {
    if (removed != 0) {
      ++revision_;
    }
    MarkFileUnreviewed(target, path);
    return;
  }
  const std::uint64_t now = NowUnixMs();
  target_state->reviewed_hunks.reserve(target_state->reviewed_hunks.size() + model.hunks.size());
  for (const CompareHunk& hunk : model.hunks) {
    target_state->reviewed_hunks.push_back(BranchReviewHunkReviewEntry{
        .identity = ComputeBranchReviewHunkIdentity(model, hunk, normalized),
        .reviewed_at_unix_ms = now,
    });
  }
  MarkFileReviewed(target, path, DiffContentFingerprint(model));
}

bool BranchReviewStateService::ReconcileFileMark(const BranchReviewTargetIdentity& target,
                                                 const std::filesystem::path& path, const CompareModel& model) {
  BranchReviewTargetState* target_state = FindMutableTarget(target);
  if (target_state == nullptr || model.hunks.empty()) {
    return false;
  }
  const std::filesystem::path normalized = NormalizeReviewPath(target.repository_root, path);
  const ModelHunkIndex index = BuildModelHunkIndex(model);
  const HunkMarkMatch match = MatchHunkMarks(*target_state, normalized, index, model);
  bool changed = false;
  for (std::size_t hunk = 0; hunk < match.moved.size(); ++hunk) {
    if (match.moved[hunk]) {
      target_state->reviewed_hunks[match.entry_of_hunk[hunk]].identity =
          ComputeBranchReviewHunkIdentity(model, model.hunks[hunk], normalized);
      changed = true;
    }
  }
  auto& files = target_state->reviewed_files;
  const auto file_entry =
      std::ranges::find_if(files, [&](const BranchReviewFileReviewEntry& entry) { return PathsEqual(entry.path, normalized); });
  if (match.AllMarked()) {
    const std::uint64_t fingerprint = DiffContentFingerprint(model);
    if (file_entry == files.end()) {
      files.push_back(BranchReviewFileReviewEntry{
          .path = normalized, .reviewed_diff_fingerprint = fingerprint, .reviewed_at_unix_ms = NowUnixMs()});
      changed = true;
    } else if (file_entry->reviewed_diff_fingerprint != fingerprint) {
      file_entry->reviewed_diff_fingerprint = fingerprint;
      changed = true;
    }
  } else if (file_entry != files.end()) {
    files.erase(file_entry);
    changed = true;
  }
  if (changed) {
    ++revision_;
  }
  return changed;
}

BranchReviewMarkerStatus BranchReviewStateService::FileStatus(
    const BranchReviewStateQueryInput& input) const {
  const BranchReviewTargetState* target_state = FindTarget(input.target);
  if (target_state == nullptr) {
    return BranchReviewMarkerStatus::Unreviewed;
  }
  const std::filesystem::path normalized = NormalizeReviewPath(input.target.repository_root, input.path);
  if (input.model == nullptr || input.model->hunks.empty()) {
    return FileEntryOf(*target_state, normalized) != nullptr ? BranchReviewMarkerStatus::Reviewed
                                                              : BranchReviewMarkerStatus::Unreviewed;
  }
  return MatchHunkMarks(*target_state, normalized, BuildModelHunkIndex(*input.model), *input.model).AllMarked()
             ? BranchReviewMarkerStatus::Reviewed
             : BranchReviewMarkerStatus::Unreviewed;
}

bool BranchReviewStateService::FileMarkedReviewed(const BranchReviewTargetIdentity& target,
                                                  const std::string_view normalized_relative_path) const {
  const BranchReviewTargetState* target_state = FindTarget(target);
  return target_state != nullptr &&
         std::ranges::any_of(target_state->reviewed_files, [&](const BranchReviewFileReviewEntry& entry) {
           return entry.path.native() == normalized_relative_path;
         });
}

void BranchReviewStateService::ResolveHunkMarkers(
    const BranchReviewStateQueryInput& input,
    std::vector<BranchReviewHunkMarker>* out,
    std::vector<BranchReviewNote>* detached) const {
  if (detached != nullptr) {
    detached->clear();
  }
  if (out == nullptr) {
    return;
  }
  out->assign(input.model == nullptr ? 0 : input.model->hunks.size(), BranchReviewHunkMarker{});
  if (input.model == nullptr) {
    return;
  }
  const BranchReviewTargetState* target_state = FindTarget(input.target);
  if (target_state == nullptr) {
    return;
  }
  const std::filesystem::path normalized = NormalizeReviewPath(input.target.repository_root, input.path);
  const ModelHunkIndex index = BuildModelHunkIndex(*input.model);

  const HunkMarkMatch match = MatchHunkMarks(*target_state, normalized, index, *input.model);
  for (std::size_t hunk = 0; hunk < out->size(); ++hunk) {
    if (match.Marked(hunk)) {
      (*out)[hunk].status = BranchReviewMarkerStatus::Reviewed;
    }
  }

  for (const BranchReviewNote& note : target_state->notes) {
    const BranchReviewHunkIdentity* identity = HunkIdentityOf(note, normalized);
    if (identity == nullptr) {
      continue;
    }
    const std::optional<NotePlacement> placement = PlaceNote(index, *identity);
    if (placement.has_value() && !(*out)[placement->hunk].has_note) {
      BranchReviewHunkMarker& marker = (*out)[placement->hunk];
      marker.has_note = true;
      marker.note_outdated = placement->outdated;
      marker.note_text = note.text;
      marker.note_sent = note.sent_at_unix_ms != 0;
    } else if (detached != nullptr) {
      detached->push_back(note);
    }
  }
}

const BranchReviewNote* BranchReviewStateService::NoteOnHunk(const BranchReviewStateQueryInput& input) const {
  const BranchReviewTargetState* target_state = FindTarget(input.target);
  if (target_state == nullptr || input.model == nullptr || input.selected_hunk_index < 0 ||
      static_cast<std::size_t>(input.selected_hunk_index) >= input.model->hunks.size()) {
    return nullptr;
  }
  const std::filesystem::path normalized = NormalizeReviewPath(input.target.repository_root, input.path);
  const ModelHunkIndex index = BuildModelHunkIndex(*input.model);
  for (const BranchReviewNote& note : target_state->notes) {
    const BranchReviewHunkIdentity* identity = HunkIdentityOf(note, normalized);
    if (identity == nullptr) {
      continue;
    }
    if (const std::optional<NotePlacement> placement = PlaceNote(index, *identity);
        placement.has_value() && placement->hunk == static_cast<std::size_t>(input.selected_hunk_index)) {
      return &note;
    }
  }
  return nullptr;
}

namespace {

struct LineNotePlace {
  std::size_t hunk = 0;
  BranchReviewLineSpan span;
  bool outdated = false;
};

std::optional<LineNotePlace> PlaceLineNote(const CompareModel& model, const ModelHunkIndex& index,
                                           const BranchReviewNote& note) {
  const std::optional<NotePlacement> hunk_place = PlaceNote(index, *note.hunk_identity);
  if (!hunk_place.has_value()) {
    return std::nullopt;
  }
  const CompareHunk& hunk = model.hunks[hunk_place->hunk];
  const BranchReviewLineSpan& stored = *note.lines;
  const int side_lines = BranchReviewHunkSideLineCount(model, hunk, stored.side);
  const auto matches_at = [&](int offset) {
    return HashBranchReviewHunkLines(model, hunk, stored.side, offset, stored.line_count) == stored.lines_hash;
  };
  LineNotePlace place{.hunk = hunk_place->hunk, .span = stored, .outdated = false};
  if (matches_at(stored.first_offset)) {
    return place;
  }
  for (int offset = 0; offset + stored.line_count <= side_lines; ++offset) {
    if (matches_at(offset)) {
      place.span.first_offset = offset;
      return place;
    }
  }
  place.outdated = true;
  const BranchReviewLineSide other =
      stored.side == BranchReviewLineSide::New ? BranchReviewLineSide::Old : BranchReviewLineSide::New;
  const int other_lines = BranchReviewHunkSideLineCount(model, hunk, other);
  const bool lines_gone = side_lines == 0 && other_lines > 0;
  place.span.side = lines_gone ? other : stored.side;
  const int shown_lines = lines_gone ? other_lines : side_lines;
  place.span.first_offset = std::clamp(stored.first_offset, 0, std::max(0, shown_lines - 1));
  place.span.line_count = std::clamp(stored.line_count, 1, std::max(1, shown_lines - place.span.first_offset));
  return place;
}

bool IsLineNoteOf(const BranchReviewNote& note, const std::filesystem::path& normalized_path) {
  return note.scope == BranchReviewNoteScope::Line && note.hunk_identity.has_value() && note.lines.has_value() &&
         PathsEqual(note.path, normalized_path);
}

bool MoveToHunk(BranchReviewHunkIdentity& stored, const BranchReviewHunkContentKey& now) {
  const bool moved = stored.old_start != now.old_start || stored.old_count != now.old_count ||
                     stored.new_start != now.new_start || stored.new_count != now.new_count;
  stored.old_start = now.old_start;
  stored.old_count = now.old_count;
  stored.new_start = now.new_start;
  stored.new_count = now.new_count;
  return moved;
}

}

void BranchReviewStateService::ResolveLineNotes(const BranchReviewStateQueryInput& input,
                                                std::vector<BranchReviewLineNotePlacement>* placed,
                                                std::vector<BranchReviewNote>* detached) const {
  placed->clear();
  const BranchReviewTargetState* target_state = FindTarget(input.target);
  if (target_state == nullptr || input.model == nullptr) {
    return;
  }
  const std::filesystem::path normalized = NormalizeReviewPath(input.target.repository_root, input.path);
  std::optional<ModelHunkIndex> index;
  for (const BranchReviewNote& note : target_state->notes) {
    if (!IsLineNoteOf(note, normalized)) {
      continue;
    }
    if (!index.has_value()) {
      index = BuildModelHunkIndex(*input.model);
    }
    const std::optional<LineNotePlace> place = PlaceLineNote(*input.model, *index, note);
    if (!place.has_value()) {
      if (detached != nullptr) {
        detached->push_back(note);
      }
      continue;
    }
    placed->push_back(BranchReviewLineNotePlacement{
        .hunk = place->hunk,
        .span = place->span,
        .outdated = place->outdated,
        .text = note.text,
        .sent = note.sent_at_unix_ms != 0,
        .stored_hunk = *note.hunk_identity,
        .stored_span = *note.lines,
    });
  }
}

void BranchReviewStateService::PlaceNotes(const BranchReviewStateQueryInput& input) {
  BranchReviewTargetState* target_state = FindMutableTarget(input.target);
  if (target_state == nullptr || input.model == nullptr) {
    return;
  }
  const CompareModel& model = *input.model;
  const std::filesystem::path normalized = NormalizeReviewPath(input.target.repository_root, input.path);
  std::optional<ModelHunkIndex> index;
  std::vector<bool> hunk_has_note(model.hunks.size(), false);
  bool moved = false;
  for (BranchReviewNote& note : target_state->notes) {
    const bool line_note = IsLineNoteOf(note, normalized);
    if (!line_note && HunkIdentityOf(note, normalized) == nullptr) {
      continue;
    }
    if (!index.has_value()) {
      index = BuildModelHunkIndex(model);
    }
    BranchReviewHunkIdentity& stored = *note.hunk_identity;
    if (const std::optional<LineNotePlace> line = line_note ? PlaceLineNote(model, *index, note) : std::nullopt) {
      BranchReviewHunkIdentity now = ComputeBranchReviewHunkIdentity(model, model.hunks[line->hunk], normalized);
      if (!(now == stored) || !(line->span == *note.lines)) {
        stored = std::move(now);
        note.lines = line->span;
        moved = true;
      }
    } else if (const std::optional<NotePlacement> hunk = line_note ? std::nullopt : PlaceNote(*index, stored)) {
      if (!hunk_has_note[hunk->hunk]) {
        hunk_has_note[hunk->hunk] = true;
        moved = MoveToHunk(stored, index->keys[hunk->hunk]) || moved;
      }
    } else {
      BranchReviewHunkIdentity gone = GoneChangeAt(stored, PlaceOfGoneChange(model, stored).new_line);
      if (!(gone == stored)) {
        stored = std::move(gone);
        moved = true;
      }
    }
  }
  if (moved) {
    ++revision_;
  }
}

bool BranchReviewStateService::HasNote(const BranchReviewStateQueryInput& input,
                                       const BranchReviewNoteScope scope) const {
  return NoteText(input, scope).has_value();
}

namespace {

bool NoteInScope(const std::filesystem::path& path, const std::filesystem::path& scope) {
  if (scope.empty() || scope == ".") {
    return true;
  }
  const std::string_view note = path.native();
  std::string_view prefix = scope.native();
  while (!prefix.empty() && prefix.back() == '/') {
    prefix.remove_suffix(1);
  }
  return note.starts_with(prefix) && (note.size() == prefix.size() || note[prefix.size()] == '/');
}

}

std::vector<std::filesystem::path> BranchReviewStateService::PathsOfNotesToPlace(
    const BranchReviewTargetIdentity& target, const std::filesystem::path& scope) const {
  std::vector<std::filesystem::path> paths;
  const BranchReviewTargetState* target_state = FindTarget(target);
  if (target_state == nullptr) {
    return paths;
  }
  const std::filesystem::path normalized_scope = NormalizeReviewPath(target.repository_root, scope);
  for (const BranchReviewNote& note : target_state->notes) {
    if (note.sent_at_unix_ms == 0 && note.scope != BranchReviewNoteScope::File && note.hunk_identity.has_value() &&
        NoteInScope(note.path, normalized_scope) && std::ranges::find(paths, note.path) == paths.end()) {
      paths.push_back(note.path);
    }
  }
  return paths;
}

std::size_t BranchReviewStateService::NoteCount(const BranchReviewTargetIdentity& target,
                                                const std::filesystem::path& scope) const {
  const BranchReviewTargetState* target_state = FindTarget(target);
  if (target_state == nullptr) {
    return 0;
  }
  const std::filesystem::path normalized_scope = NormalizeReviewPath(target.repository_root, scope);
  return static_cast<std::size_t>(std::ranges::count_if(target_state->notes, [&](const BranchReviewNote& note) {
    return note.sent_at_unix_ms == 0 && NoteInScope(note.path, normalized_scope);
  }));
}

std::size_t BranchReviewStateService::MarkNotesSent(const BranchReviewTargetIdentity& target,
                                                    const std::filesystem::path& scope) {
  BranchReviewTargetState* target_state = FindMutableTarget(target);
  if (target_state == nullptr) {
    return 0;
  }
  const std::filesystem::path normalized_scope = NormalizeReviewPath(target.repository_root, scope);
  const std::uint64_t now = NowUnixMs();
  std::size_t stamped = 0;
  for (BranchReviewNote& note : target_state->notes) {
    if (note.sent_at_unix_ms == 0 && NoteInScope(note.path, normalized_scope)) {
      note.sent_at_unix_ms = now;
      ++stamped;
    }
  }
  if (stamped > 0) {
    ++revision_;
  }
  return stamped;
}

const BranchReviewTargetState* BranchReviewStateService::MostRecentTarget(
    const std::filesystem::path& repository_root) const {
  const BranchReviewTargetState* best = nullptr;
  std::filesystem::path normalized_storage;
  const std::filesystem::path& root = util::NormalizedPathView(repository_root, normalized_storage);
  for (const BranchReviewTargetState& state : targets_) {
    if (!util::SameAsNormalizedPath(state.target.repository_root, root)) {
      continue;
    }
    if (best == nullptr || state.last_accessed_unix_ms > best->last_accessed_unix_ms) {
      best = &state;
    }
  }
  return best;
}

std::string BranchReviewStateService::NotesAsReferences(const BranchReviewTargetIdentity& target,
                                                        const std::filesystem::path& scope) const {
  const BranchReviewTargetState* target_state = FindTarget(target);
  if (target_state == nullptr || target_state->notes.empty()) {
    return {};
  }
  const std::filesystem::path normalized_scope = NormalizeReviewPath(target.repository_root, scope);
  const auto line_of = [](const BranchReviewNote& note) {
    return note.scope == BranchReviewNoteScope::File ? 0 : BranchReviewNoteFirstLine(note);
  };
  std::vector<const BranchReviewNote*> notes;
  notes.reserve(target_state->notes.size());
  for (const BranchReviewNote& note : target_state->notes) {
    if (note.sent_at_unix_ms == 0 && NoteInScope(note.path, normalized_scope)) {
      notes.push_back(&note);
    }
  }
  std::ranges::stable_sort(notes, [&](const BranchReviewNote* left, const BranchReviewNote* right) {
    if (left->path != right->path) {
      return left->path.native() < right->path.native();
    }
    if (line_of(*left) != line_of(*right)) {
      return line_of(*left) < line_of(*right);
    }
    return left->scope < right->scope;
  });
  std::string text;
  for (const BranchReviewNote* note : notes) {
    if (!text.empty()) {
      text.push_back('\n');
    }
    text += note->path.generic_string();
    if (note->scope != BranchReviewNoteScope::File && note->hunk_identity.has_value() &&
        note->hunk_identity->ChangeIsGone()) {
      text += ":" + std::to_string(note->hunk_identity->new_start);
    } else if (note->scope == BranchReviewNoteScope::Line && note->hunk_identity.has_value() &&
               note->lines.has_value()) {
      const int first = BranchReviewNoteFirstLine(*note);
      if (note->lines->side == BranchReviewLineSide::New) {
        text += ":" + BranchReviewLineRangeText(first, note->lines->line_count);
      } else {
        text += " (removed " + std::string(note->lines->line_count > 1 ? "lines " : "line ") +
                BranchReviewLineRangeText(first, note->lines->line_count) + ")";
      }
    } else if (note->scope == BranchReviewNoteScope::Hunk && note->hunk_identity.has_value()) {
      const BranchReviewHunkIdentity& hunk = *note->hunk_identity;
      if (hunk.new_count > 0) {
        text += ":" + BranchReviewLineRangeText(hunk.new_start, hunk.new_count);
      } else if (hunk.old_count > 0) {
        text += " (removed " + std::string(hunk.old_count > 1 ? "lines " : "line ") +
                BranchReviewLineRangeText(hunk.old_start, hunk.old_count) + ")";
      }
    }
    text += ": ";
    for (const char c : note->text) {
      text.push_back(c == '\n' || c == '\r' ? ' ' : c);
    }
  }
  return text;
}

const BranchReviewNote* BranchReviewStateService::Note(
    const BranchReviewStateQueryInput& input,
    const BranchReviewNoteScope scope) const {
  const BranchReviewTargetState* target_state = FindTarget(input.target);
  if (target_state == nullptr) {
    return nullptr;
  }
  const std::filesystem::path normalized = NormalizeReviewPath(input.target.repository_root, input.path);
  std::optional<BranchReviewHunkIdentity> current_hunk;
  if (scope == BranchReviewNoteScope::Hunk && input.model != nullptr &&
      input.selected_hunk_index >= 0) {
    current_hunk =
        ComputeBranchReviewHunkIdentity(*input.model, input.selected_hunk_index, normalized);
  }
  for (const BranchReviewNote& note : target_state->notes) {
    if (note.scope != scope || !PathsEqual(note.path, normalized)) {
      continue;
    }
    if (scope == BranchReviewNoteScope::File && !note.hunk_identity.has_value()) {
      return &note;
    }
    if (scope == BranchReviewNoteScope::Hunk && note.hunk_identity.has_value() &&
        current_hunk.has_value() && HunkIdentitiesEqual(*note.hunk_identity, *current_hunk)) {
      return &note;
    }
  }
  return nullptr;
}

std::optional<std::string> BranchReviewStateService::NoteText(const BranchReviewStateQueryInput& input,
                                                              const BranchReviewNoteScope scope) const {
  const BranchReviewNote* note = Note(input, scope);
  return note != nullptr ? std::optional<std::string>(note->text) : std::nullopt;
}

}
