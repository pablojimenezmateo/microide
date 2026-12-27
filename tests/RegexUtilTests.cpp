#include "TestSupport.h"

#include "util/RegexUtil.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

void TestRegexUtilCompilesAndCapturesMatchRanges() {
  microide::util::CompiledRegex regex("alp.a", PCRE2_CASELESS);
  Expect(regex.valid(), "regex util should compile valid patterns");

  auto match_data = regex.CreateMatchData();
  Expect(match_data.valid(), "regex util should create match data for compiled patterns");

  const int rc = regex.Match("Alpha alpha", 0, match_data);
  Expect(rc >= 0, "regex util should match valid input");

  microide::util::RegexMatchRange range;
  Expect(regex.CaptureRange(match_data, std::string_view("Alpha alpha").size(), &range),
         "regex util should expose capture ranges");
  Expect(range.start == 0 && range.end == 5,
         "regex util should report the first capture range correctly");
}

void TestRegexUtilBuildsPrefixedErrorMessages() {
  microide::util::CompiledRegex regex("[alpha", 0, "Invalid project search pattern");
  Expect(!regex.valid(), "regex util should reject invalid patterns");
  Expect(regex.error().find("Invalid project search pattern at offset ") == 0,
         "regex util should preserve the caller-supplied error prefix");
}

void TestRegexUtilCopiesCompiledPatterns() {
  microide::util::CompiledRegex regex("beta", 0);
  Expect(regex.valid(), "copy fixture should compile a valid regex");

  microide::util::CompiledRegex copy = regex;
  auto match_data = copy.CreateMatchData();
  Expect(match_data.valid(), "copied compiled regexes should create match data");

  const int rc = copy.Match("alpha beta gamma", 0, match_data);
  Expect(rc >= 0, "copied compiled regexes should match input");

  microide::util::RegexMatchRange range;
  Expect(copy.CaptureRange(match_data, std::string_view("alpha beta gamma").size(), &range),
         "copied compiled regexes should expose capture ranges");
  Expect(range.start == 6 && range.end == 10,
         "copied compiled regexes should preserve the compiled pattern");
}

void TestRegexUtilBoundsCatastrophicBacktracking() {
  microide::util::CompiledRegex regex("(a+)+$", 0);
  Expect(regex.valid(), "the backtracking pattern should compile");

  auto match_data = regex.CreateMatchData();
  Expect(match_data.valid(), "match data should be created");

  const std::string evil(60, 'a');
  const std::string text = evil + "!";

  const int rc = regex.Match(text, 0, match_data);
  Expect(rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_DEPTHLIMIT,
         "catastrophic backtracking should hit the match/depth limit, not hang");
}

void TestRegexUtilNormalMatchWithinLimits() {
  microide::util::CompiledRegex regex("(foo|bar)+baz", 0);
  Expect(regex.valid(), "a normal alternation pattern should compile");

  auto match_data = regex.CreateMatchData();
  const std::string text = "foobarfoobaz";
  const int rc = regex.Match(text, 0, match_data);
  Expect(rc >= 0, "a legitimate pattern should still match under the limits");
}

void TestRegexUtilSubstituteIntoCaptureGroups() {
  microide::util::CompiledRegex regex("(\\w+)=(\\w+)", 0);
  Expect(regex.valid(), "substitute fixture should compile");

  std::string out = "prefix ";
  const int rc = regex.SubstituteInto("a=1 b=2", "$2=$1", out);
  Expect(rc == 2, "SubstituteInto should report the global substitution count");
  Expect(out == "prefix 1=a 2=b", "SubstituteInto should expand $1/$2 and append to `out`");
}

void TestRegexUtilSubstituteIntoCaselessAndEscapes() {
  microide::util::CompiledRegex regex("foo", PCRE2_CASELESS);
  Expect(regex.valid(), "caseless substitute fixture should compile");
  std::string out;
  const int rc = regex.SubstituteInto("FOO Foo foo", "x", out);
  Expect(rc == 3 && out == "x x x", "PCRE2_CASELESS should fold every case variant");

  microide::util::CompiledRegex tab("X", 0);
  std::string escaped;
  Expect(tab.SubstituteInto("aXb", "\\t", escaped) == 1 && escaped == "a\tb",
         "extended replacement escapes should be interpreted");
}

void TestRegexUtilSubstituteIntoNoMatchAndBadEscape() {
  microide::util::CompiledRegex regex("zzz", 0);
  std::string out = "keep";
  Expect(regex.SubstituteInto("abc", "X", out) == 0 && out == "keepabc",
         "a no-match subject is copied through unchanged with a count of 0");

  microide::util::CompiledRegex any("a", 0);
  std::string bad = "seed";
  const int rc = any.SubstituteInto("a", "\\q", bad);
  Expect(rc < 0 && bad == "seed",
         "an invalid replacement escape should return a negative rc and not mutate `out`");
}

void TestRegexUtilExpandMatchAt() {
  microide::util::CompiledRegex regex("(\\d+)", 0);
  Expect(regex.valid(), "expand fixture should compile");

  const auto expanded = regex.ExpandMatchAt("a12b34", 1, "<$1>");
  Expect(expanded.has_value() && *expanded == "<12>",
         "ExpandMatchAt should expand the single match anchored at the offset");

  Expect(!regex.ExpandMatchAt("a12", 0, "$1").has_value(),
         "ExpandMatchAt should return nullopt when nothing matches anchored at the offset");
}

void TestRegexUtilFindNextRegexMatchInLine() {
  microide::util::CompiledRegex regex("a", 0);
  auto match_data = regex.CreateMatchData();
  const std::string_view line = "aXa";
  std::size_t from = 0, start = 0, end = 0;
  Expect(microide::util::FindNextRegexMatchInLine(regex, line, &from, &match_data, &start, &end) &&
             start == 0 && end == 1,
         "first match should be at [0,1)");
  Expect(microide::util::FindNextRegexMatchInLine(regex, line, &from, &match_data, &start, &end) &&
             start == 2 && end == 3,
         "second match should be at [2,3)");
  Expect(!microide::util::FindNextRegexMatchInLine(regex, line, &from, &match_data, &start, &end),
         "the line should be exhausted after both matches");

  microide::util::CompiledRegex alt("x?|foo", 0);
  auto alt_data = alt.CreateMatchData();
  std::size_t af = 0, as = 0, ae = 0;
  Expect(microide::util::FindNextRegexMatchInLine(alt, "foo", &af, &alt_data, &as, &ae) &&
             as == 0 && ae == 3,
         "the anchored-alternative recovery should surface the non-empty `foo` match");
}

std::vector<std::pair<std::size_t, std::size_t>> FindAll(const microide::util::CompiledRegex& regex,
                                                         std::string_view text) {
  std::vector<std::pair<std::size_t, std::size_t>> found;
  auto match_data = regex.CreateMatchData();
  std::size_t from = 0, start = 0, end = 0;
  while (microide::util::FindNextRegexMatchInLine(regex, text, &from, &match_data, &start, &end)) {
    found.emplace_back(start, end);
  }
  return found;
}

microide::util::CompiledRegex SearchRegex(std::string_view pattern) {
  return {pattern, microide::util::SearchRegexCompileOptions(pattern, true), {},
          microide::util::AsciiTwin::Build};
}

void TestAnEmptyMatchHidesNoMatchAfterIt() {
#ifndef PCRE2_MATCH_INVALID_UTF
  return;
#endif
  const std::string text = "foo\xFF a\xFF" "a";
  Expect(FindAll(SearchRegex("a|"), text) == std::vector<std::pair<std::size_t, std::size_t>>{{5, 6}, {7, 8}},
         "each `a` is found, beside a byte that is no character too");
}

void TestReplacingEmptyMatchesReplacesEachPlaceOnce() {
  const auto replaced = [](std::string_view pattern, std::string_view text, std::string_view replacement) {
    std::string out;
    const int count = SearchRegex(pattern).SubstituteInto(text, replacement, out);
    return std::to_string(count) + ":" + out;
  };
  Expect(replaced("x*", "axb", "-") == "4:-a--b-", "before a, x, after x, after b: " + replaced("x*", "axb", "-"));
  Expect(replaced("x*", "\u00e9x", "-") == "3:-\u00e9--", "a character of two bytes is not cut");
  Expect(replaced("(?m)^", "a\n\nb", "> ") == "3:> a\n> \n> b", "the start of every line");
}

void TestAPatternThatMatchesNothingWalksALargeFileOnce() {
  std::string text = "\U0001F600";
  while (text.size() < 1'000'000) {
    text += "plain words here\n";
  }
  const microide::util::CompiledRegex regex = SearchRegex("x*");
  const CpuTimingWindow timing;
  Expect(FindAll(regex, text).empty(), "fixture: no x in the text");
  std::string out;
  Expect(regex.SubstituteInto(text, "", out) > 900'000 && out == text, "fixture: an empty match at every character");
  Expect(timing.Within(timing.Elapsed(), std::chrono::seconds(20)), "no empty match reads the rest of the file again");
}

void TestRegexUtilSearchMatchesWholeCharacters() {
  using microide::util::AsciiTwin;
  using microide::util::CompiledRegex;
  using microide::util::SearchRegexCompileOptions;
#ifndef PCRE2_MATCH_INVALID_UTF
  return;
#endif
  const std::string line = "caf\xC3\xA9 latte";
  for (const bool case_sensitive : {true, false}) {
    const CompiledRegex regex("caf.", SearchRegexCompileOptions("caf.", case_sensitive), {},
                              AsciiTwin::Build);
    auto match_data = regex.CreateMatchData();
    std::size_t from = 0, start = 0, end = 0;
    Expect(microide::util::FindNextRegexMatchInLine(regex, line, &from, &match_data, &start,
                                                    &end) &&
               start == 0 && end == 5,
           "`caf.` should match all of `café`, not its first byte");
    std::string replaced;
    Expect(regex.SubstituteInto(line, "X", replaced) == 1 && replaced == "X latte",
           "replacing `caf.` should replace the whole character");
  }
  const CompiledRegex word("\\w+", SearchRegexCompileOptions("\\w+", true), {}, AsciiTwin::Build);
  auto word_data = word.CreateMatchData();
  std::size_t from = 0, start = 0, end = 0;
  Expect(microide::util::FindNextRegexMatchInLine(word, line, &from, &word_data, &start, &end) &&
             start == 0 && end == 5,
         "`\\w+` should take `café` whole");
}

void TestRegexUtilAsciiTwinAgreesOnAsciiLines() {
  using microide::util::AsciiTwin;
  using microide::util::CompiledRegex;
  using microide::util::RegexSubject;
  const std::vector<std::string> patterns = {
      "\\w+",        "\\bfoo\\b",     "caf.",          "[^a-z ]+",   "\\d{2,}",
      "x?|foo",      "(?i)K",         "s+",            "\\s*;$",     "[[:alpha:]]+",
      "\\W",         "(?<=a)b",       "\\x{e9}|e",     ".",           "^\\S+",
      "\u04e5?|foo",  "\u00e9*x",      "(?:\u00fc)?a",
  };
  const std::vector<std::string> lines = {
      "foo bar_baz 42 KS ks;", "  int x = a_b(12);  ", "", "ab ab aab", "e E foo-foo  ;",
  };
  for (const bool caseless : {false, true}) {
    for (const std::string& pattern : patterns) {
      const std::uint32_t options = (caseless ? PCRE2_CASELESS : 0u) | PCRE2_UTF | PCRE2_UCP |
                                    microide::util::kMatchInvalidUtf;
      const CompiledRegex regex(pattern, options, {}, AsciiTwin::Build);
      Expect(regex.valid(), "fixture pattern should compile: " + pattern);
      if (!regex.has_ascii_twin()) {
        continue;
      }
      for (const std::string& line : lines) {
        const auto collect = [&](RegexSubject subject) {
          auto match_data = regex.CreateMatchData();
          std::vector<std::pair<std::size_t, std::size_t>> found;
          std::size_t from = 0, start = 0, end = 0;
          while (microide::util::FindNextRegexMatchInLine(regex, line, &from, &match_data, &start,
                                                          &end, nullptr, subject) &&
                 found.size() < 64) {
            found.emplace_back(start, end);
          }
          return found;
        };
        Expect(collect(RegexSubject::Ascii) == collect(RegexSubject::Unknown),
               "the ASCII twin must agree with `" + pattern + "` on `" + line + "`");
      }
    }
  }
}

}

void TestRegexUtilEmptyMatchAdvanceStepsWholeCharacters() {
  using microide::util::CompiledRegex;
  using microide::util::FindNextRegexMatchInLine;

  const std::string line = "\xE6\x97\xA5" "aa" "\xE6\x9C\xAC" "aa" "\xE8\xAA\x9E" "aa";
  const std::vector<std::pair<std::size_t, std::size_t>> expected = {{3, 5}, {8, 10}, {13, 15}};

  const auto collect = [&](const std::string& pattern, std::uint32_t options) {
    CompiledRegex regex(pattern, options, "bad pattern");
    Expect(regex.valid(), "fixture pattern should compile");
    Expect(regex.utf_mode() == ((options & PCRE2_UTF) != 0),
           "utf_mode() must report whether PCRE2_UTF was requested");
    auto match_data = regex.CreateMatchData();
    std::vector<std::pair<std::size_t, std::size_t>> found;
    std::size_t from = 0;
    std::size_t start = 0;
    std::size_t end = 0;
    while (FindNextRegexMatchInLine(regex, line, &from, &match_data, &start, &end)) {
      found.emplace_back(start, end);
      if (found.size() > 8) {
        break;
      }
    }
    return found;
  };

  const std::string pattern = "\xC3\xA9?|aa";

  std::uint32_t with_invalid_utf = PCRE2_CASELESS | PCRE2_UTF | PCRE2_UCP;
#ifdef PCRE2_MATCH_INVALID_UTF
  with_invalid_utf |= PCRE2_MATCH_INVALID_UTF;
#endif
  Expect(collect(pattern, with_invalid_utf) == expected,
         "every match must be found under the current PCRE2 option set");

  Expect(collect(pattern, PCRE2_CASELESS | PCRE2_UTF | PCRE2_UCP) == expected,
         "every match must be found without PCRE2_MATCH_INVALID_UTF too — a byte-wise "
         "advance yields BADUTFOFFSET there and drops the rest of the line");

  Expect(collect("x?|aa", PCRE2_CASELESS) == expected,
         "byte-oriented matching must still find every match");

  {
    const std::string binary_line = "\xE6\x97\xA5" "aa";
    CompiledRegex regex("x?|\xA5" "a", PCRE2_CASELESS, "bad pattern");
    Expect(regex.valid(), "byte-oriented fixture pattern should compile");
    Expect(!regex.utf_mode(), "the byte-oriented fixture must not be in UTF mode");
    auto match_data = regex.CreateMatchData();
    std::size_t from = 0;
    std::size_t start = 0;
    std::size_t end = 0;
    Expect(FindNextRegexMatchInLine(regex, binary_line, &from, &match_data, &start, &end),
           "a byte-oriented match starting mid-sequence must be found");
    Expect(start == 2 && end == 4,
           "byte-oriented advance must not skip a match that begins on a continuation byte");
  }

  CompiledRegex empty_only("\xC3\xA9*", with_invalid_utf, "bad");
  Expect(empty_only.valid(), "empty-only pattern should compile");
  auto empty_data = empty_only.CreateMatchData();
  std::size_t from = 0;
  std::size_t s0 = 0;
  std::size_t e0 = 0;
  Expect(!FindNextRegexMatchInLine(empty_only, line, &from, &empty_data, &s0, &e0),
         "a pattern matching only empty should report no matches");
  Expect(from > line.size(), "the scan must run to completion rather than stalling");
}

void RegisterRegexUtilTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RegexUtil/EmptyMatchAdvanceStepsWholeCharacters",
          TestRegexUtilEmptyMatchAdvanceStepsWholeCharacters);
  AddTest(tests, "RegexUtil/AnEmptyMatchHidesNoMatchAfterIt", TestAnEmptyMatchHidesNoMatchAfterIt);
  AddTest(tests, "RegexUtil/ReplacingEmptyMatchesReplacesEachPlaceOnce",
          TestReplacingEmptyMatchesReplacesEachPlaceOnce);
  AddTest(tests, "RegexUtil/APatternThatMatchesNothingWalksALargeFileOnce",
          TestAPatternThatMatchesNothingWalksALargeFileOnce);
  AddTest(tests, "RegexUtil/SubstituteIntoCaptureGroups",
          TestRegexUtilSubstituteIntoCaptureGroups);
  AddTest(tests, "RegexUtil/SubstituteIntoCaselessAndEscapes",
          TestRegexUtilSubstituteIntoCaselessAndEscapes);
  AddTest(tests, "RegexUtil/SubstituteIntoNoMatchAndBadEscape",
          TestRegexUtilSubstituteIntoNoMatchAndBadEscape);
  AddTest(tests, "RegexUtil/ExpandMatchAt", TestRegexUtilExpandMatchAt);
  AddTest(tests, "RegexUtil/SearchMatchesWholeCharacters", TestRegexUtilSearchMatchesWholeCharacters);
  AddTest(tests, "RegexUtil/AsciiTwinAgreesOnAsciiLines", TestRegexUtilAsciiTwinAgreesOnAsciiLines);
  AddTest(tests, "RegexUtil/FindNextRegexMatchInLine", TestRegexUtilFindNextRegexMatchInLine);
  AddTest(tests, "RegexUtil/BoundsCatastrophicBacktracking",
          TestRegexUtilBoundsCatastrophicBacktracking);
  AddTest(tests, "RegexUtil/NormalMatchWithinLimits", TestRegexUtilNormalMatchWithinLimits);
  AddTest(tests, "RegexUtil/CompilesAndCapturesMatchRanges",
          TestRegexUtilCompilesAndCapturesMatchRanges);
  AddTest(tests, "RegexUtil/BuildsPrefixedErrorMessages",
          TestRegexUtilBuildsPrefixedErrorMessages);
  AddTest(tests, "RegexUtil/CopiesCompiledPatterns",
          TestRegexUtilCopiesCompiledPatterns);
}

}
