#include "editor/ReloadLineMap.h"

#include "compare/CompareModel.h"
#include "editor/TextBuffer.h"

#include <algorithm>
#include <string_view>

namespace microide::editor {

namespace {

constexpr std::size_t kShortestScriptComparisons = 20'000;

std::vector<std::string_view> LineViews(const TextBuffer& buffer, std::size_t first, std::size_t last) {
  std::vector<std::string_view> views;
  views.reserve(last - first);
  for (std::size_t line = first; line < last; ++line) {
    views.push_back(buffer.LineView(line));
  }
  return views;
}

}

ReloadLineMap ReloadLineMap::Between(const TextBuffer& before, const TextBuffer& after) {
  ReloadLineMap map;
  map.before_size_ = before.size();
  map.after_size_ = after.size();
  const std::size_t common = std::min(map.before_size_, map.after_size_);
  std::size_t prefix = 0;
  while (prefix < common && before.LineView(prefix) == after.LineView(prefix)) {
    ++prefix;
  }
  std::size_t suffix = 0;
  while (suffix < common - prefix &&
         before.LineView(map.before_size_ - 1 - suffix) == after.LineView(map.after_size_ - 1 - suffix)) {
    ++suffix;
  }
  map.unchanged_prefix_ = prefix;
  if (prefix > 0) {
    map.runs_.push_back(Run{.before = 0, .after = 0, .length = prefix});
  }
  const std::size_t before_end = map.before_size_ - suffix;
  const std::size_t after_end = map.after_size_ - suffix;
  if (before_end - prefix + after_end - prefix > kMaxDiffedLines) {
    map.diffed_ = false;
  } else if (prefix < before_end && prefix < after_end) {
    const std::vector<std::string_view> before_lines = LineViews(before, prefix, before_end);
    const std::vector<std::string_view> after_lines = LineViews(after, prefix, after_end);
    std::size_t before_line = prefix;
    std::size_t after_line = prefix;
    for (const compare::DiffOp& op : compare::BuildLineDiffOps(
             before_lines, after_lines,
             compare::CompareBuildOptions{.refine_hunks = false,
                                          .shortest_script_comparisons = kShortestScriptComparisons})) {
      if (op.kind == compare::DiffOpKind::Equal) {
        if (!map.runs_.empty() && map.runs_.back().before + map.runs_.back().length == before_line &&
            map.runs_.back().after + map.runs_.back().length == after_line) {
          ++map.runs_.back().length;
        } else {
          map.runs_.push_back(Run{.before = before_line, .after = after_line, .length = 1});
        }
      }
      before_line += op.kind == compare::DiffOpKind::Insert ? 0 : 1;
      after_line += op.kind == compare::DiffOpKind::Delete ? 0 : 1;
    }
  }
  if (suffix > 0) {
    map.runs_.push_back(Run{.before = before_end, .after = after_end, .length = suffix});
  }
  return map;
}

std::optional<std::size_t> ReloadLineMap::Survivor(std::size_t before_line) const {
  const auto next = std::upper_bound(runs_.begin(), runs_.end(), before_line,
                                     [](std::size_t line, const Run& run) { return line < run.before; });
  if (next == runs_.begin()) {
    return std::nullopt;
  }
  const Run& run = *std::prev(next);
  if (before_line >= run.before + run.length) {
    return std::nullopt;
  }
  return run.after + (before_line - run.before);
}

std::size_t ReloadLineMap::Map(std::size_t before_line) const {
  const auto next = std::upper_bound(runs_.begin(), runs_.end(), before_line,
                                     [](std::size_t line, const Run& run) { return line < run.before; });
  const Run* previous = next == runs_.begin() ? nullptr : &*std::prev(next);
  if (previous != nullptr && before_line < previous->before + previous->length) {
    return previous->after + (before_line - previous->before);
  }
  const std::size_t gap_before = previous != nullptr ? previous->before + previous->length : 0;
  const std::size_t gap_after = previous != nullptr ? previous->after + previous->length : 0;
  const std::size_t gap_before_end = next != runs_.end() ? next->before : before_size_;
  const std::size_t gap_after_end = next != runs_.end() ? next->after : after_size_;
  if (gap_after < gap_after_end) {
    return gap_after + std::min(before_line - gap_before, gap_after_end - gap_after - 1);
  }
  const bool follows_previous =
      next == runs_.end() || (previous != nullptr && before_line - gap_before + 1 < gap_before_end - before_line);
  if (follows_previous && previous != nullptr) {
    return gap_after - 1;
  }
  return std::min(gap_after, after_size_ == 0 ? 0 : after_size_ - 1);
}

}
