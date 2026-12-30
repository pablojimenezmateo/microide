#include "editor/PluginDecorationStore.h"

#include "editor/OwnerPathIndexOps.h"
#include "editor/PathKey.h"
#include "util/Fnv1a.h"
#include "util/PathMatch.h"

#include <ranges>
#include <algorithm>
#include <utility>

namespace microide::editor {

namespace {

inline bool TextStyleLess(const TextStyleDecoration& a, const TextStyleDecoration& b) {
  if (a.line != b.line) return a.line < b.line;
  return a.start_column < b.start_column;
}
inline bool GutterMarkLess(const GutterMarkDecoration& a, const GutterMarkDecoration& b) {
  if (a.line != b.line) return a.line < b.line;
  return a.priority > b.priority;
}
inline bool InlineTextLess(const InlineTextDecoration& a, const InlineTextDecoration& b) {
  if (a.line != b.line) return a.line < b.line;
  return a.anchor_column < b.anchor_column;
}
inline bool CodeLensLess(const CodeLensDecoration& a, const CodeLensDecoration& b) {
  return a.line < b.line;
}

std::uint64_t HashOfInlineTexts(const std::vector<InlineTextDecoration>& inline_texts) {
  std::uint64_t hash = util::kFnv1aOffsetBasis;
  for (const InlineTextDecoration& inline_text : inline_texts) {
    hash = util::Fnv1aValue(hash, inline_text.line);
    hash = util::Fnv1aValue(hash, inline_text.anchor_column);
    hash = util::Fnv1aValue(hash, inline_text.text.size());
    hash = util::Fnv1aBytes(hash, inline_text.text);
  }
  return hash;
}

template <typename Decorations>
void SortDecorations(Decorations& decorations) {
  std::stable_sort(decorations.text_styles.begin(), decorations.text_styles.end(), TextStyleLess);
  std::stable_sort(decorations.gutter_marks.begin(), decorations.gutter_marks.end(), GutterMarkLess);
  std::stable_sort(decorations.inline_texts.begin(), decorations.inline_texts.end(), InlineTextLess);
  std::stable_sort(decorations.code_lenses.begin(), decorations.code_lenses.end(), CodeLensLess);
}

template <typename T, typename Proj, typename Less>
std::vector<T> CappedSortedMerge(const std::vector<const PluginDecorationData*>& contributors,
                                 Proj project, std::size_t cap, Less less) {
  std::vector<T> out;
  if (cap == 0) {
    return out;
  }
  std::size_t total = 0;
  for (const PluginDecorationData* data : contributors) {
    total += project(*data).size();
  }
  out.reserve(std::min(total, cap));

  struct Head {
    std::size_t owner;
    std::size_t index;
  };
  const auto greater = [&](const Head& a, const Head& b) {
    return less(project(*contributors[b.owner])[b.index], project(*contributors[a.owner])[a.index]);
  };
  std::vector<Head> heap;
  heap.reserve(contributors.size());
  for (std::size_t i = 0; i < contributors.size(); ++i) {
    if (!project(*contributors[i]).empty()) {
      heap.push_back({i, 0});
    }
  }
  std::make_heap(heap.begin(), heap.end(), greater);
  while (!heap.empty() && out.size() < cap) {
    std::pop_heap(heap.begin(), heap.end(), greater);
    const Head top = heap.back();
    heap.pop_back();
    const std::vector<T>& src = project(*contributors[top.owner]);
    out.push_back(src[top.index]);
    if (top.index + 1 < src.size()) {
      heap.push_back({top.owner, top.index + 1});
      std::push_heap(heap.begin(), heap.end(), greater);
    }
  }
  return out;
}

template <typename T, typename LineOf>
std::span<const T> SliceForLine(const std::vector<T>& sorted, std::uint32_t line, LineOf line_of) {
  const auto first = std::lower_bound(sorted.begin(), sorted.end(), line,
                                      [&](const T& a, std::uint32_t l) { return line_of(a) < l; });
  const auto last = std::upper_bound(first, sorted.end(), line,
                                     [&](std::uint32_t l, const T& a) { return l < line_of(a); });
  if (first == last) {
    return {};
  }
  return std::span<const T>(&*first, static_cast<std::size_t>(last - first));
}

}

std::span<const TextStyleDecoration> FileDecorations::TextStylesForLine(std::uint32_t line) const {
  return SliceForLine(text_styles, line, [](const TextStyleDecoration& d) { return d.line; });
}

std::span<const GutterMarkDecoration> FileDecorations::GutterMarksForLine(
    std::uint32_t line) const {
  return SliceForLine(gutter_marks, line, [](const GutterMarkDecoration& d) { return d.line; });
}

std::span<const InlineTextDecoration> FileDecorations::InlineTextsForLine(
    std::uint32_t line) const {
  return SliceForLine(inline_texts, line, [](const InlineTextDecoration& d) { return d.line; });
}

std::span<const CodeLensDecoration> FileDecorations::CodeLensesForLine(std::uint32_t line) const {
  return SliceForLine(code_lenses, line, [](const CodeLensDecoration& d) { return d.line; });
}

std::string PluginDecorationStore::PathKey(const std::filesystem::path& path) {
  return NormalizedPathKey(path);
}

void PluginDecorationStore::RebuildPath(std::string_view path_key) {
  if (path_key.empty()) {
    return;
  }

  const OwnerFileDecorations* sole = nullptr;
  std::size_t contributor_count = 0;
  for (const auto& owner_entry : by_owner_) {
    const auto it = owner_entry.second.find(path_key);
    if (it == owner_entry.second.end()) {
      continue;
    }
    ++contributor_count;
    sole = &it->second;
  }

  if (contributor_count == 0) {
    if (const auto it = merged_by_path_.find(path_key); it != merged_by_path_.end()) {
      merged_by_path_.erase(it);
    }
    return;
  }

  FileDecorations merged;
  if (contributor_count == 1) {
    merged.path = sole->path;
    merged.text_styles = sole->data.text_styles;
    merged.gutter_marks = sole->data.gutter_marks;
    merged.inline_texts = sole->data.inline_texts;
    merged.code_lenses = sole->data.code_lenses;
  } else {
    thread_local std::vector<const PluginDecorationData*> contributors;
    contributors.clear();
    contributors.reserve(contributor_count);
    for (const auto& owner_entry : by_owner_) {
      const auto it = owner_entry.second.find(path_key);
      if (it != owner_entry.second.end()) {
        contributors.push_back(&it->second.data);
      }
    }
    merged.path = sole->path;

    constexpr std::size_t kMaxMergedPerKind = 200000;
    merged.text_styles = CappedSortedMerge<TextStyleDecoration>(
        contributors,
        [](const PluginDecorationData& d) -> const std::vector<TextStyleDecoration>& {
          return d.text_styles;
        },
        kMaxMergedPerKind, TextStyleLess);
    merged.gutter_marks = CappedSortedMerge<GutterMarkDecoration>(
        contributors,
        [](const PluginDecorationData& d) -> const std::vector<GutterMarkDecoration>& {
          return d.gutter_marks;
        },
        kMaxMergedPerKind, GutterMarkLess);
    merged.inline_texts = CappedSortedMerge<InlineTextDecoration>(
        contributors,
        [](const PluginDecorationData& d) -> const std::vector<InlineTextDecoration>& {
          return d.inline_texts;
        },
        kMaxMergedPerKind, InlineTextLess);
    merged.code_lenses = CappedSortedMerge<CodeLensDecoration>(
        contributors,
        [](const PluginDecorationData& d) -> const std::vector<CodeLensDecoration>& {
          return d.code_lenses;
        },
        kMaxMergedPerKind, CodeLensLess);
  }
  merged.inline_text_hash = HashOfInlineTexts(merged.inline_texts);

  const auto existing = merged_by_path_.find(path_key);
  if (existing == merged_by_path_.end()) {
    merged_by_path_.emplace(std::string(path_key), std::move(merged));
    return;
  }
  existing->second = std::move(merged);
}

bool PluginDecorationStore::ReplaceForOwnerFile(std::string_view owner,
                                                const std::filesystem::path& path,
                                                PluginDecorationData data) {
  const std::string owner_key(owner);
  const std::filesystem::path normalized_path = path.lexically_normal();
  const std::string path_key = PathKey(normalized_path);
  if (owner_key.empty() || path_key.empty()) {
    return false;
  }

  auto& owner_entries = by_owner_[owner_key];
  if (data.empty()) {
    const bool changed = owner_entries.erase(path_key) > 0;
    if (owner_entries.empty()) {
      by_owner_.erase(owner_key);
    }
    if (changed) {
      RebuildPath(path_key);
    }
    return changed;
  }

  SortDecorations(data);
  OwnerFileDecorations next{.path = normalized_path, .data = std::move(data)};
  const auto existing = owner_entries.find(path_key);
  if (existing != owner_entries.end() && existing->second == next) {
    return false;
  }
  owner_entries[path_key] = std::move(next);
  RebuildPath(path_key);
  return true;
}

std::vector<std::string> PluginDecorationStore::Owners() const {
  const auto owners = std::views::keys(by_owner_);
  return {owners.begin(), owners.end()};
}

bool PluginDecorationStore::ClearOwner(std::string_view owner) {
  return ClearOwnerEntries(by_owner_, owner,
                           [this](const std::string& path_key) { RebuildPath(path_key); });
}

bool PluginDecorationStore::ClearOwnerFile(std::string_view owner,
                                           const std::filesystem::path& path) {
  return ClearOwnerFileEntry(by_owner_, std::string(owner), PathKey(path),
                             [this](const std::string& path_key) { RebuildPath(path_key); });
}

bool PluginDecorationStore::RetargetPathPrefix(const std::filesystem::path& old_prefix,
                                               const std::filesystem::path& new_prefix) {
  return RetargetEntriesUnderPrefix(
      by_owner_, old_prefix, new_prefix,
      [](OwnerFileDecorations&, const std::filesystem::path&, const std::filesystem::path&) {},
      [this](const std::string& path_key) { RebuildPath(path_key); });
}

bool PluginDecorationStore::ClearPathPrefix(const std::filesystem::path& path_prefix) {
  return ClearEntriesUnderPrefix(by_owner_, path_prefix,
                                 [this](const std::string& path_key) { RebuildPath(path_key); });
}

const FileDecorations* PluginDecorationStore::FindByPathKey(std::string_view path_key) const {
  if (merged_by_path_.empty()) {
    return nullptr;
  }
  const auto it = merged_by_path_.find(path_key);
  return it == merged_by_path_.end() ? nullptr : &it->second;
}

const FileDecorations* PluginDecorationStore::FindByPath(const std::filesystem::path& path) const {
  if (merged_by_path_.empty()) {
    return nullptr;
  }
  return FindByPathKey(PathKey(path));
}

}
