#pragma once

#include <cstddef>
#include <string_view>

namespace microide::project {

template <typename Fold, typename Visit>
bool ForEachFuzzyMatch(std::string_view text, std::string_view query, Fold&& fold, Visit&& visit) {
  if (query.empty()) {
    return true;
  }
  std::size_t forward = 0;
  std::size_t end = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (fold(text[i]) != query[forward]) {
      continue;
    }
    if (++forward == query.size()) {
      end = i;
      break;
    }
  }
  if (forward != query.size()) {
    return false;
  }
  std::size_t backward = query.size();
  std::size_t start = 0;
  for (std::size_t i = end + 1; i-- > 0;) {
    if (fold(text[i]) != query[backward - 1]) {
      continue;
    }
    if (--backward == 0) {
      start = i;
      break;
    }
  }
  std::size_t query_index = 0;
  for (std::size_t i = start; i < text.size() && query_index < query.size(); ++i) {
    if (fold(text[i]) != query[query_index]) {
      continue;
    }
    visit(i);
    ++query_index;
  }
  return true;
}

}
