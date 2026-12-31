#include "editor/LineRegexSearch.h"

#include <algorithm>

namespace microide::editor {

namespace {

std::optional<util::RegexMatchRange> MatchInTail(std::string_view tail, std::size_t offset, const SlottedRegex& pattern,
                                                 std::uint32_t options, bool* gave_up = nullptr) {
  const int rc = pattern.regex->Match(tail, offset, *pattern.match_data, options);
  if (gave_up != nullptr) {
    *gave_up = rc < 0 && rc != PCRE2_ERROR_NOMATCH;
  }
  util::RegexMatchRange range;
  if (rc < 0 || !pattern.regex->CaptureRange(*pattern.match_data, tail.size(), &range)) {
    return std::nullopt;
  }
  return range;
}

util::RegexMatchRange MovedBy(util::RegexMatchRange range, std::size_t offset) {
  return {range.start + offset, range.end + offset};
}

std::uint32_t OptionsAt(std::size_t from) { return from == 0 ? 0u : PCRE2_NOTBOL; }

}

std::size_t NextCodePointIn(std::string_view text, std::size_t offset) {
  if (offset >= text.size()) {
    return text.size() + 1;
  }
  std::size_t next = offset + 1;
  while (next < text.size() && (static_cast<unsigned char>(text[next]) & 0xc0u) == 0x80u) {
    ++next;
  }
  return next;
}

void AppendNonEmptyMatches(std::string_view text, const SlottedRegex& pattern, bool at_line_start,
                           std::vector<util::RegexMatchRange>& matches) {
  for (std::size_t offset = 0; offset <= text.size() && matches.size() < kMaxRegexMatchesPerLine;) {
    const std::optional<util::RegexMatchRange> range =
        MatchInTail(text, offset, pattern, at_line_start ? 0u : PCRE2_NOTBOL);
    if (!range.has_value()) {
      return;
    }
    if (range->start >= range->end) {
      offset = NextCodePointIn(text, range->end);
      continue;
    }
    matches.push_back(*range);
    offset = range->end;
  }
}

void LineRegexSearch::Begin(std::string_view line) {
  line_ = line;
  skipped_in_use_ = 0;
  ahead_.clear();
  subjects_made_ = 0;
  scans_ = 0;
}

bool LineRegexSearch::StillSkips(const Skipped& skipped, std::size_t from, const SlottedRegex& skip) const {
  if (!skipped.complete || from < skipped.searched_from || skip.regex->depends_on_search_start()) {
    return false;
  }
  auto span = std::ranges::upper_bound(skipped.spans, from, {}, &util::RegexMatchRange::end);
  if (span != skipped.spans.end() && span->start < from) {
    return false;
  }
  const std::string_view tail = line_.substr(from);
  std::size_t at = 0;
  for (std::size_t i = 0; i < skip.regex->lookbehind_characters() && at < tail.size(); ++i) {
    const auto near = MatchInTail(tail, at, skip, OptionsAt(from) | PCRE2_ANCHORED);
    const bool skips_here = near.has_value() && near->start < near->end;
    const bool skipped_here = span != skipped.spans.end() && span->start == from + at;
    if (skips_here != skipped_here || (skips_here && from + near->end != span->end)) {
      return false;
    }
    if (skips_here) {
      ++span;
      at = near->end;
    } else {
      at = NextCodePointIn(tail, at);
    }
  }
  return true;
}

void LineRegexSearch::Mask(Skipped& skipped, std::size_t from, const SlottedRegex& skip) {
  ++scans_;
  skipped.slot = skip.slot;
  skipped.searched_from = from;
  skipped.spans.clear();
  if (from < line_.size()) {
    AppendNonEmptyMatches(line_.substr(from), skip, from == 0, skipped.spans);
  }
  skipped.complete = skipped.spans.size() < kMaxRegexMatchesPerLine;
  skipped.subject_id = 0;
  if (skipped.spans.empty()) {
    return;
  }
  skipped.subject_id = ++subjects_made_;
  skipped.masked.assign(line_);
  for (util::RegexMatchRange& span : skipped.spans) {
    span = MovedBy(span, from);
    std::fill(skipped.masked.begin() + static_cast<std::ptrdiff_t>(span.start),
              skipped.masked.begin() + static_cast<std::ptrdiff_t>(span.end), '\0');
  }
}

LineRegexSearch::Subject LineRegexSearch::SubjectWithout(std::size_t from, const SlottedRegex* skip) {
  if (skip == nullptr) {
    return {.line = line_};
  }
  const auto in_use = std::span(skipped_).first(skipped_in_use_);
  const auto index = static_cast<std::size_t>(std::ranges::find(in_use, skip->slot, &Skipped::slot) - in_use.begin());
  const bool first_use = index == skipped_in_use_;
  if (first_use && ++skipped_in_use_ > skipped_.size()) {
    skipped_.emplace_back();
  }
  Skipped& skipped = skipped_[index];
  if (first_use || !StillSkips(skipped, from, *skip)) {
    Mask(skipped, from, *skip);
  }
  return skipped.subject_id == 0 ? Subject{.line = line_} : Subject{.line = skipped.masked, .id = skipped.subject_id};
}

std::optional<util::RegexMatchRange> LineRegexSearch::Scan(const Subject& subject, std::size_t from,
                                                           const SlottedRegex& pattern) {
  ++scans_;
  bool gave_up = false;
  std::optional<util::RegexMatchRange> match =
      MatchInTail(subject.line.substr(from), 0, pattern, OptionsAt(from), &gave_up);
  if (match.has_value()) {
    match = MovedBy(*match, from);
  }
  const Ahead found{.slot = pattern.slot, .subject_id = subject.id, .searched_from = from, .match = match};
  const auto held = std::ranges::find(ahead_, pattern.slot, &Ahead::slot);
  if (gave_up || pattern.regex->depends_on_search_start()) {
    if (held != ahead_.end()) {
      ahead_.erase(held);
    }
  } else if (held != ahead_.end()) {
    *held = found;
  } else {
    ahead_.push_back(found);
  }
  return match;
}

std::optional<util::RegexMatchRange> LineRegexSearch::FirstInTail(std::size_t from, const SlottedRegex& pattern,
                                                                  const SlottedRegex* skip) {
  const Subject subject = SubjectWithout(from, skip);
  const auto held = std::ranges::find(ahead_, pattern.slot, &Ahead::slot);
  if (held == ahead_.end() || held->subject_id != subject.id || from < held->searched_from) {
    return Scan(subject, from, pattern);
  }
  const std::string_view tail = subject.line.substr(from);
  std::size_t sees_the_cut = 0;
  for (std::size_t i = 0; i < pattern.regex->lookbehind_characters() && sees_the_cut <= tail.size(); ++i) {
    if (const auto near = MatchInTail(tail, sees_the_cut, pattern, OptionsAt(from) | PCRE2_ANCHORED)) {
      return MovedBy(*near, from);
    }
    sees_the_cut = NextCodePointIn(tail, sees_the_cut);
  }
  if (held->match.has_value() && held->match->start < from + sees_the_cut) {
    return Scan(subject, from, pattern);
  }
  return held->match;
}

}
