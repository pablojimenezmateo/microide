#include "editor/CompletionFilter.h"

namespace microide::editor {

namespace {

bool IsAsciiAlnum(unsigned char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool IsAsciiUpper(unsigned char c) { return c >= 'A' && c <= 'Z'; }
bool IsAsciiLower(unsigned char c) { return c >= 'a' && c <= 'z'; }
unsigned char FoldAscii(unsigned char c) {
  return IsAsciiUpper(c) ? static_cast<unsigned char>(c - 'A' + 'a') : c;
}

bool IsWordStart(std::string_view text, std::size_t i) {
  if (i == 0) {
    return true;
  }
  const auto prev = static_cast<unsigned char>(text[i - 1]);
  const auto cur = static_cast<unsigned char>(text[i]);
  if (prev < 0x80 && !IsAsciiAlnum(prev)) {
    return true;
  }
  return IsAsciiUpper(cur) && (IsAsciiLower(prev) || (prev >= '0' && prev <= '9'));
}

template <typename OnMatch>
int ScoreFrom(std::string_view candidate, std::string_view query, std::size_t start, OnMatch&& on_match) {
  int score = start == 0 ? 8 : 6;
  if (candidate[start] == query[0]) {
    score += 1;
  }
  on_match(start);
  std::size_t c = start + 1;
  std::size_t q = 1;
  bool previous_matched = true;
  for (; q < query.size() && c < candidate.size(); ++c) {
    const auto cb = static_cast<unsigned char>(candidate[c]);
    const auto qb = static_cast<unsigned char>(query[q]);
    if (FoldAscii(cb) == FoldAscii(qb)) {
      if (previous_matched) {
        score += 5;
      } else if (IsWordStart(candidate, c)) {
        score += 4;
      }
      if (cb == qb) {
        score += 1;
      }
      on_match(c);
      previous_matched = true;
      ++q;
    } else {
      score -= 1;
      previous_matched = false;
    }
  }
  if (q < query.size()) {
    return kNoCompletionMatch;
  }
  if (start == 0 && c == query.size()) {
    score += 10;
  }
  return score;
}

struct BestStart {
  int score = kNoCompletionMatch;
  std::size_t start = 0;
};

BestStart FindBestStart(std::string_view candidate, std::string_view query) {
  BestStart best;
  if (query.size() > candidate.size()) {
    return best;
  }
  const unsigned char first = FoldAscii(static_cast<unsigned char>(query[0]));
  for (std::size_t start = 0; start + query.size() <= candidate.size(); ++start) {
    if (FoldAscii(static_cast<unsigned char>(candidate[start])) != first ||
        !IsWordStart(candidate, start)) {
      continue;
    }
    const int score = ScoreFrom(candidate, query, start, [](std::size_t) {});
    if (score == kNoCompletionMatch) {
      break;
    }
    if (score > best.score) {
      best = BestStart{.score = score, .start = start};
    }
  }
  return best;
}

}

int CompletionMatchScore(std::string_view candidate, std::string_view query) {
  if (query.empty()) {
    return 0;
  }
  return FindBestStart(candidate, query).score;
}

void ForEachCompletionMatch(std::string_view candidate, std::string_view query,
                            const std::function<void(std::size_t)>& on_match) {
  if (query.empty()) {
    return;
  }
  const BestStart best = FindBestStart(candidate, query);
  if (best.score != kNoCompletionMatch) {
    (void)ScoreFrom(candidate, query, best.start, on_match);
  }
}

}
