#include "TestSupport.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "editor/LineRegexSearch.h"

namespace microide::tests {
namespace {

using microide::editor::LineRegexSearch;
using microide::editor::SlottedRegex;
using microide::util::CompiledRegex;
using microide::util::RegexMatchData;
using microide::util::RegexMatchRange;

struct Pattern {
  Pattern(std::string_view source, std::uint32_t options, std::size_t slot_number)
      : text(source), regex(source, options), match_data(regex.CreateMatchData()), slot(slot_number) {}

  SlottedRegex Slotted() { return {.regex = &regex, .slot = slot, .match_data = &match_data}; }

  std::string text;
  CompiledRegex regex;
  RegexMatchData match_data;
  std::size_t slot;
};

std::optional<RegexMatchRange> SearchedAfresh(std::string_view line, std::size_t from, Pattern& pattern,
                                              Pattern* skip) {
  std::string tail(line.substr(from));
  if (skip != nullptr) {
    std::vector<RegexMatchRange> skipped;
    editor::AppendNonEmptyMatches(line.substr(from), skip->Slotted(), from == 0, skipped);
    for (const RegexMatchRange& range : skipped) {
      std::fill(tail.begin() + static_cast<std::ptrdiff_t>(range.start),
                tail.begin() + static_cast<std::ptrdiff_t>(range.end), '\0');
    }
  }
  RegexMatchRange found;
  if (pattern.regex.Match(tail, 0, pattern.match_data, from == 0 ? 0u : PCRE2_NOTBOL) < 0 ||
      !pattern.regex.CaptureRange(pattern.match_data, tail.size(), &found)) {
    return std::nullopt;
  }
  return RegexMatchRange{found.start + from, found.end + from};
}

std::string Described(const std::optional<RegexMatchRange>& range) {
  return range.has_value() ? std::to_string(range->start) + "-" + std::to_string(range->end) : "nothing";
}

void TestWhatIsRememberedIsWhatASearchWouldFind() {
  static constexpr std::array<std::string_view, 17> kPatterns = {
      "\"",        "'",         "\\bab\\b", "(?<!a)b",   "(?<=\\\\)\"", "^a",          "a$",        "x*",         "/\\*",
      "a\\Kb",     "\\Gb",      "\\Bb",     "(?=b)",     "(?<!ab)[ab]", "never-there", "\\Aa",      "\\S+\\s"};
  static constexpr std::array<std::string_view, 5> kSkips = {"\\\\.", "^\\\\", "(?<!a)b", "\\bb", "never-there"};
  static constexpr std::array<std::string_view, 12> kAtoms = {"a", "b", " ", "\"", "'", "\\", "/*", "x", "é", "中", "ab", "\\\""};
  static constexpr std::uint32_t kUnicode = PCRE2_UTF | PCRE2_UCP | util::kMatchInvalidUtf;
  std::uint64_t state = 0x5DEECE66Dull;
  const auto next = [&state](std::uint64_t bound) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<std::size_t>(state % bound);
  };
  for (const std::uint32_t options : {0u, kUnicode}) {
    std::vector<Pattern> patterns;
    std::vector<Pattern> skips;
    for (const std::string_view source : kPatterns) {
      patterns.emplace_back(source, options, patterns.size());
      Expect(patterns.back().regex.valid(), "the pattern compiles: " + std::string(source));
    }
    for (const std::string_view source : kSkips) {
      skips.emplace_back(source, options, 100 + skips.size());
    }
    LineRegexSearch search;
    for (int round = 0; round < 400; ++round) {
      std::string line;
      for (std::size_t atoms = 1 + next(40); atoms > 0; --atoms) {
        line += kAtoms[next(options == 0 ? 8 : std::size(kAtoms))];
      }
      search.Begin(line);
      for (std::size_t from = 0; from <= line.size();
           from = next(3) == 0 ? editor::NextCodePointIn(line, from) : from) {
        Pattern& pattern = patterns[next(patterns.size())];
        const std::size_t skip_index = next(skips.size() + 1);
        Pattern* const skip = skip_index == skips.size() ? nullptr : &skips[skip_index];
        const std::optional<SlottedRegex> skip_slot = skip != nullptr ? std::optional(skip->Slotted()) : std::nullopt;
        const auto remembered =
            search.FirstInTail(from, pattern.Slotted(), skip_slot.has_value() ? &*skip_slot : nullptr);
        const auto afresh = SearchedAfresh(line, from, pattern, skip);
        Expect(Described(remembered) == Described(afresh), [&] {
          return pattern.text + (skip != nullptr ? " skipping " + skip->text : "") + " from " + std::to_string(from) +
                 " of [" + line + "]: " + Described(remembered) + " and not " + Described(afresh);
        });
      }
    }
  }
}

void TestALineFullOfStringsIsReadOncePerPattern() {
  std::string line;
  for (int i = 0; i < 500; ++i) {
    line += "\"a\\\"b\",";
  }
  Pattern quote("\"", 0, 0);
  Pattern comment("/\\*", 0, 1);
  Pattern word("\\bnever\\b", 0, 2);
  Pattern escaped("\\\\.|\\b[0-9]+\\b", 0, 3);
  const SlottedRegex skip = escaped.Slotted();
  LineRegexSearch search;
  search.Begin(line);
  std::size_t quotes = 0;
  for (std::size_t from = 0; from <= line.size(); ++quotes) {
    Expect(!search.FirstInTail(from, comment.Slotted(), nullptr).has_value() &&
               !search.FirstInTail(from, word.Slotted(), nullptr).has_value(),
           "neither is in the line");
    const auto found = search.FirstInTail(from, quote.Slotted(), &skip);
    if (!found.has_value()) {
      break;
    }
    from = found->end;
  }
  Expect(quotes == 1000, "two ends for every string, " + std::to_string(quotes));
  Expect(search.scans() <= quotes + 5,
         "what is not there is looked for once, not after every string: " + std::to_string(search.scans()));
}

}

void RegisterLineRegexSearchTests(std::vector<TestCase>& tests) {
  AddTest(tests, "LineRegexSearch/WhatIsRememberedIsWhatASearchWouldFind", TestWhatIsRememberedIsWhatASearchWouldFind);
  AddTest(tests, "LineRegexSearch/ALineFullOfStringsIsReadOncePerPattern", TestALineFullOfStringsIsReadOncePerPattern);
}

}
