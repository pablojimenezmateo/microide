#include "workspace/PickerMatchSpans.h"

#include <algorithm>
#include <cstddef>
#include <iterator>

#include "editor/CompletionFilter.h"
#include "project/FuzzyMatch.h"
#include "util/StringUtil.h"

namespace microide::workspace {

namespace {

char FoldAscii(char c) { return util::ToLowerAsciiChar(c); }

void AppendIndex(std::size_t index, std::vector<PickerMatchSpan>& out, std::size_t first) {
  const auto at = static_cast<std::uint32_t>(index);
  if (out.size() > first && out.back().start + out.back().length == at) {
    ++out.back().length;
    return;
  }
  out.push_back(PickerMatchSpan{.start = at, .length = 1});
}

std::size_t FindFolded(std::string_view label, std::string_view folded_word) {
  if (folded_word.empty() || folded_word.size() > label.size()) {
    return std::string_view::npos;
  }
  for (std::size_t at = 0; at + folded_word.size() <= label.size(); ++at) {
    std::size_t i = 0;
    while (i < folded_word.size() && FoldAscii(label[at + i]) == folded_word[i]) {
      ++i;
    }
    if (i == folded_word.size()) {
      return at;
    }
  }
  return std::string_view::npos;
}

void AppendSubstring(std::string_view label, std::string_view folded_word, std::vector<PickerMatchSpan>& out) {
  if (const std::size_t at = FindFolded(label, folded_word); at != std::string_view::npos) {
    out.push_back(PickerMatchSpan{.start = static_cast<std::uint32_t>(at),
                                  .length = static_cast<std::uint32_t>(folded_word.size())});
  }
}

void SortAndMerge(std::vector<PickerMatchSpan>& out, std::size_t first) {
  if (out.size() <= first) {
    return;
  }
  const auto begin = out.begin() + static_cast<std::ptrdiff_t>(first);
  std::sort(begin, out.end(), [](const PickerMatchSpan& a, const PickerMatchSpan& b) { return a.start < b.start; });
  auto kept = begin;
  for (auto it = std::next(begin); it != out.end(); ++it) {
    if (it->start <= kept->start + kept->length) {
      kept->length = std::max(kept->length, it->start + it->length - kept->start);
    } else {
      *++kept = *it;
    }
  }
  out.erase(std::next(kept), out.end());
}
}

void AppendPickerMatchSpans(std::string_view label, std::string_view folded_query, PickerMatchRule rule,
                            std::vector<PickerMatchSpan>& out) {
  const std::size_t first = out.size();
  switch (rule) {
    case PickerMatchRule::None:
      return;
    case PickerMatchRule::Fuzzy:
      (void)project::ForEachFuzzyMatch(label, folded_query, FoldAscii,
                                       [&](std::size_t i) { AppendIndex(i, out, first); });
      return;
    case PickerMatchRule::Substring:
      AppendSubstring(label, folded_query, out);
      return;
    case PickerMatchRule::Completion:
      editor::ForEachCompletionMatch(label, folded_query, [&](std::size_t i) { AppendIndex(i, out, first); });
      return;
    case PickerMatchRule::EveryWord:
      for (std::size_t at = 0; at < folded_query.size();) {
        const std::size_t end = std::min(folded_query.find(' ', at), folded_query.size());
        AppendSubstring(label, folded_query.substr(at, end - at), out);
        at = end + 1;
      }
      SortAndMerge(out, first);
      return;
  }
}

}
