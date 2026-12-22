#include "architecture/SourcePattern.h"

#include <stdexcept>

namespace microide::tests::architecture {

SourcePattern::SourcePattern(const std::string& pattern, Option option)
    : compiled_(pattern, static_cast<std::uint32_t>(option) | PCRE2_DOLLAR_ENDONLY, "architecture pattern: ") {
  if (!compiled_.valid()) {
    throw std::runtime_error(compiled_.error() + " in " + pattern);
  }
}

bool SourceMatch::Find(std::string_view subject, const SourcePattern& pattern, std::size_t from, bool allow_empty) {
  subject_ = subject;
  groups_.clear();
  util::RegexMatchData data = pattern.compiled_.CreateMatchData();
  const std::uint32_t options = allow_empty ? 0U : static_cast<std::uint32_t>(PCRE2_NOTEMPTY_ATSTART);
  const int count = pattern.compiled_.Match(subject, from, data, options);
  if (count == PCRE2_ERROR_NOMATCH) {
    return false;
  }
  if (count <= 0) {
    throw std::runtime_error("architecture pattern: the engine gave up (" + std::to_string(count) + ")");
  }
  const PCRE2_SIZE* offsets = pcre2_get_ovector_pointer(data.get());
  groups_.resize(static_cast<std::size_t>(count));
  for (std::size_t i = 0; i < groups_.size(); ++i) {
    if (offsets[2 * i] != PCRE2_UNSET) {
      groups_[i] = Span{.begin = offsets[2 * i], .end = offsets[2 * i + 1]};
    }
  }
  return true;
}

SourceMatch::Group SourceMatch::operator[](std::size_t group) const {
  if (group >= groups_.size() || groups_[group].begin == std::string_view::npos) {
    return {};
  }
  const Span& span = groups_[group];
  return {.matched = true, .text = subject_.substr(span.begin, span.end - span.begin)};
}

std::ptrdiff_t SourceMatch::position(std::size_t group) const {
  const Group found = (*this)[group];
  return static_cast<std::ptrdiff_t>(found.matched ? groups_[group].begin : subject_.size());
}

SourceMatchIterator& SourceMatchIterator::operator++() {
  const std::size_t end = static_cast<std::size_t>(match_.position() + match_.length());
  (void)match_.Find(subject_, *pattern_, end, match_.length() != 0);
  return *this;
}

bool SourceMatchIterator::operator==(const SourceMatchIterator& other) const {
  if (!match_.found() || !other.match_.found()) {
    return match_.found() == other.match_.found();
  }
  return subject_.data() == other.subject_.data() && match_.position() == other.match_.position();
}

bool Search(std::string_view text, SourceMatch& match, const SourcePattern& pattern) {
  return match.Find(text, pattern, 0);
}

bool Search(std::string_view text, const SourcePattern& pattern) {
  SourceMatch match;
  return Search(text, match, pattern);
}

bool MatchesWhole(std::string_view text, SourceMatch& match, const SourcePattern& pattern) {
  return Search(text, match, pattern) && match.position() == 0 &&
         match.length() == static_cast<std::ptrdiff_t>(text.size());
}

bool MatchesWhole(std::string_view text, const SourcePattern& pattern) {
  SourceMatch match;
  return MatchesWhole(text, match, pattern);
}

std::string EraseMatches(std::string_view text, const SourcePattern& pattern) {
  std::string kept;
  std::size_t from = 0;
  for (SourceMatchIterator it(text.begin(), text.end(), pattern), last; it != last; ++it) {
    const std::size_t begin = static_cast<std::size_t>(it->position());
    kept += text.substr(from, begin - from);
    from = begin + static_cast<std::size_t>(it->length());
  }
  return kept.append(text.substr(from));
}

}
