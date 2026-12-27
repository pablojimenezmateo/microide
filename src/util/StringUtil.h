#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "util/SaturatingMath.h"

namespace microide::util {

inline constexpr std::string_view kUtf8ReplacementChar = "\xEF\xBF\xBD";

inline constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";

[[nodiscard]] inline bool HasUtf8Bom(std::string_view text) {
  return text.starts_with(kUtf8Bom);
}

[[nodiscard]] inline std::string_view WithoutUtf8Bom(std::string_view text) {
  return HasUtf8Bom(text) ? text.substr(kUtf8Bom.size()) : text;
}

enum class LineEnding {
  LF,
  CRLF,
  CR,
};

struct DecodedText {
  std::vector<std::string> lines;
  LineEnding line_ending = LineEnding::LF;
  bool mixed_line_endings = false;
};

std::size_t Utf8SequenceLength(unsigned char lead_byte);
std::size_t Utf8SequenceLength(std::string_view text, std::size_t offset);

std::size_t FirstNonAsciiOrByte(std::string_view text, char also_match);

[[nodiscard]] bool IsAllAscii(std::string_view text);

std::size_t LeadingByteRun(std::string_view text, char byte);
char32_t DecodeUtf8Codepoint(std::string_view glyph);
void AppendUtf8(std::string& out, char32_t codepoint);

inline void AppendUnsigned(std::string& out, std::size_t value) {
  char buffer[24];
  char* const end = buffer + sizeof(buffer);
  char* cursor = end;
  do {
    *--cursor = static_cast<char>('0' + (value % 10));
    value /= 10;
  } while (value != 0);
  out.append(cursor, static_cast<std::size_t>(end - cursor));
}

[[nodiscard]] inline constexpr bool IsAsciiSpace(unsigned char c) {
  return c == ' ' || (c >= 0x09 && c <= 0x0D);
}
[[nodiscard]] inline constexpr bool IsAsciiDigit(unsigned char c) {
  return c >= '0' && c <= '9';
}
[[nodiscard]] inline constexpr bool IsAsciiUpper(unsigned char c) {
  return c >= 'A' && c <= 'Z';
}
[[nodiscard]] inline constexpr bool IsAsciiLower(unsigned char c) {
  return c >= 'a' && c <= 'z';
}
[[nodiscard]] inline constexpr bool IsAsciiAlpha(unsigned char c) {
  return IsAsciiUpper(c) || IsAsciiLower(c);
}
[[nodiscard]] inline constexpr bool IsAsciiAlnum(unsigned char c) {
  return IsAsciiAlpha(c) || IsAsciiDigit(c);
}
[[nodiscard]] inline constexpr bool IsAsciiHexDigit(unsigned char c) {
  return IsAsciiDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
[[nodiscard]] inline constexpr char ToLowerAsciiChar(char c) {
  return IsAsciiUpper(static_cast<unsigned char>(c)) ? static_cast<char>(c + ('a' - 'A')) : c;
}
[[nodiscard]] inline constexpr char ToUpperAsciiChar(char c) {
  return IsAsciiLower(static_cast<unsigned char>(c)) ? static_cast<char>(c - ('a' - 'A')) : c;
}

[[nodiscard]] inline bool EqualsAsciiCaseInsensitive(std::string_view text,
                                                     std::string_view lowercase_token) {
  if (text.size() != lowercase_token.size()) {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (ToLowerAsciiChar(text[i]) != lowercase_token[i]) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline bool IsFalseyToken(std::string_view text) {
  if (text.size() > 5) {
    return false;
  }
  return EqualsAsciiCaseInsensitive(text, "0") ||
         EqualsAsciiCaseInsensitive(text, "false") ||
         EqualsAsciiCaseInsensitive(text, "no") ||
         EqualsAsciiCaseInsensitive(text, "off");
}

[[nodiscard]] inline bool IsTruthyToken(std::string_view text) {
  if (text.size() > 4) {
    return false;
  }
  return EqualsAsciiCaseInsensitive(text, "1") ||
         EqualsAsciiCaseInsensitive(text, "true") ||
         EqualsAsciiCaseInsensitive(text, "yes") ||
         EqualsAsciiCaseInsensitive(text, "on");
}
[[nodiscard]] inline std::optional<bool> ParseBoolToken(std::string_view text) {
  if (IsTruthyToken(text)) {
    return true;
  }
  if (IsFalseyToken(text)) {
    return false;
  }
  return std::nullopt;
}
int CodepointDisplayWidth(char32_t codepoint);
[[nodiscard]] inline std::size_t GridCellWidth(char32_t codepoint) {
  if (codepoint < 0x300 || codepoint == 0xFFFD) {
    return 1;
  }
  const int width = CodepointDisplayWidth(codepoint);
  return width <= 0 ? 0 : static_cast<std::size_t>(width);
}
std::size_t GridCellCount(std::string_view text);
std::size_t Utf8PastMarks(std::string_view text, std::size_t offset);
std::size_t Utf8LetterOfMarks(std::string_view text, std::size_t offset);
inline constexpr std::string_view kEllipsis = "\xE2\x80\xA6";

bool IsUtf8ContinuationByte(unsigned char byte);
std::size_t PreviousUtf8Boundary(std::string_view text, std::size_t offset);
std::size_t NextUtf8Boundary(std::string_view text, std::size_t offset);
std::size_t Utf8ByteBudgetPrefixLength(std::string_view text, std::size_t max_bytes);
bool TruncateUtf8ToByteBudget(std::string& text, std::size_t max_bytes);
[[nodiscard]] std::string SingleQuotedForShell(std::string_view text);
std::string FileNameWithin(std::string_view stem, std::string_view ending, std::size_t max_bytes);
bool RemoveLastUtf8Codepoint(std::string* text);
std::size_t Utf8ByteOffsetForCodepointCount(std::string_view text, std::size_t codepoint_count);
std::size_t Utf8CodepointCount(std::string_view text);

std::size_t CommonPrefixBytes(std::string_view a, std::string_view b);
std::size_t CommonSuffixBytes(std::string_view a, std::string_view b);
bool IsValidUtf8(std::string_view content);
bool ReplaceInvalidUtf8Bytes(std::string& text, char replacement = '?');
bool ReplaceInvalidUtf8WithReplacementCharacter(std::string& text);
std::string NormalizeLineEndings(std::string_view text);
void TrimTrailingLineEndings(std::string* text);
std::string_view TrimAsciiWhitespaceView(std::string_view text);
std::string TrimAsciiWhitespace(std::string_view text);
std::string ToLowerAscii(std::string_view text);
void ToLowerAsciiInto(std::string_view text, std::string& out);
bool QueryHasUppercaseAscii(std::string_view text);

char32_t SimpleFoldCodepoint(char32_t cp);
void Utf8CaseFoldInto(std::string_view text, std::string& out);
void Utf8CaseFoldAppend(std::string_view text, std::string& out);
std::string Utf8CaseFold(std::string_view text);
bool Utf8QueryHasCaseVariation(std::string_view text);

inline constexpr std::size_t kLiteralCandidateWindow = 256;
inline constexpr std::size_t kLiteralInlineNeedle = 64;

void BuildLiteralBorder(std::string_view needle, std::span<std::uint32_t> border);

template <bool kFoldsAsciiLetters, typename OnMatch>
void ScanLiteralFolding(std::string_view text, std::size_t from, std::string_view needle,
                        std::span<const std::uint32_t> border, OnMatch&& on_match) {
  constexpr std::size_t kNone = std::string_view::npos;
  const std::size_t length = needle.size();
  if (length == 0 || from > text.size() || border.size() < length) {
    return;
  }
  const auto same = [](char text_byte, char needle_byte) {
    if constexpr (kFoldsAsciiLetters) {
      return ToLowerAsciiChar(text_byte) == needle_byte;
    } else {
      return text_byte == needle_byte;
    }
  };
  struct FirstByte {
    char byte;
    std::size_t found = kNone;
    std::size_t clear_until = 0;
  };
  FirstByte lower{.byte = needle.front()};
  FirstByte upper{.byte = kFoldsAsciiLetters ? ToUpperAsciiChar(needle.front()) : needle.front()};
  const bool two_cases = upper.byte != lower.byte;
  const auto next_in = [text](FirstByte& first, std::size_t at, std::size_t end) {
    if (first.found != std::string_view::npos && first.found >= at) {
      return first.found < end ? first.found : std::string_view::npos;
    }
    const std::size_t begin = std::max(at, first.clear_until);
    if (begin >= end) {
      return std::string_view::npos;
    }
    first.found = text.substr(0, end).find(first.byte, begin);
    if (first.found == std::string_view::npos) {
      first.clear_until = end;
    }
    return first.found;
  };
  const auto next_candidate = [&](std::size_t at) {
    for (std::size_t begin = at; begin < text.size();) {
      const std::size_t end = std::min(text.size(), begin + kLiteralCandidateWindow);
      const std::size_t found = std::min(next_in(lower, begin, end), two_cases ? next_in(upper, begin, end) : kNone);
      if (found != kNone) {
        return found;
      }
      begin = end;
    }
    return kNone;
  };
  std::size_t min_start = from;
  std::size_t matched = 0;
  std::size_t at = from;
  while (at < text.size()) {
    if (matched == 0) {
      at = next_candidate(at);
      if (at == kNone || text.size() - at < length) {
        return;
      }
    }
    while (matched > 0 && !same(text[at], needle[matched])) {
      matched = border[matched - 1];
    }
    if (same(text[at], needle[matched])) {
      ++matched;
    }
    ++at;
    if (matched == length) {
      matched = border[length - 1];
      if (const std::size_t start = at - length; start >= min_start) {
        min_start = on_match(start);
        if (min_start == kNone) {
          return;
        }
      }
    }
  }
}

template <typename OnMatch>
void ScanLiteral(std::string_view text, std::size_t from, std::string_view needle,
                 std::span<const std::uint32_t> border, bool folds_ascii_letters, OnMatch&& on_match) {
  if (folds_ascii_letters) {
    ScanLiteralFolding<true>(text, from, needle, border, std::forward<OnMatch>(on_match));
  } else {
    ScanLiteralFolding<false>(text, from, needle, border, std::forward<OnMatch>(on_match));
  }
}

class LiteralNeedle {
 public:
  LiteralNeedle(std::string_view needle, bool case_sensitive);
  [[nodiscard]] std::size_t size() const { return needle_.size(); }
  [[nodiscard]] std::string_view text() const { return needle_; }
  [[nodiscard]] std::string_view Prepare(std::string_view text);
  [[nodiscard]] std::size_t Find(std::string_view prepared, std::size_t from) const;
  [[nodiscard]] bool MatchesAt(std::string_view text, std::size_t at);

  template <typename OnMatch>
  void ForEachMatch(std::string_view prepared, std::size_t from, OnMatch&& on_match) const {
    ScanLiteral(prepared, from, needle_, border(), ascii_letters_fold_, std::forward<OnMatch>(on_match));
  }

 private:
  [[nodiscard]] std::span<const std::uint32_t> border() const {
    return needle_.size() <= kLiteralInlineNeedle
               ? std::span<const std::uint32_t>(inline_border_.data(), needle_.size())
               : std::span<const std::uint32_t>(heap_border_);
  }

  std::string needle_;
  std::array<std::uint32_t, kLiteralInlineNeedle> inline_border_{};
  std::vector<std::uint32_t> heap_border_;
  bool ascii_letters_fold_ = false;
  bool folds_text_ = false;
  std::string folded_text_;
};

bool Utf8IsIdentifierCodepoint(char32_t cp);
bool Utf8IsSpaceSeparatorCodepoint(char32_t cp);
std::size_t Utf8CodepointStartAt(std::string_view text, std::size_t index);
bool Utf8IdentifierCodepointAt(std::string_view text, std::size_t start, std::size_t* length);
std::size_t Utf8IdentifierRunStart(std::string_view text, std::size_t end);
std::size_t Utf8IdentifierRunEnd(std::string_view text, std::size_t start);
bool IsSearchWordByte(char c);
bool SearchMatchStandsAlone(std::string_view text, std::size_t start, std::size_t end);
std::size_t FindCaseInsensitiveAscii(std::string_view haystack, std::string_view needle, std::size_t from = 0);
bool IsAllAsciiDigits(std::string_view text);
std::vector<std::string_view> SplitAsciiWhitespace(std::string_view text);
std::vector<std::string_view> SplitOnByte(std::string_view text, char delimiter,
                                          std::size_t max_records = static_cast<std::size_t>(-1));
std::vector<std::string_view> SplitNulDelimited(std::string_view text);
std::vector<std::string_view> SplitNulDelimited(std::string_view text, std::size_t max_records);
std::string CollapseAsciiWhitespace(std::string_view text);
std::string CollapseAsciiWhitespaceTrackingMatch(std::string_view text,
                                                 std::size_t match_start,
                                                 std::size_t match_end,
                                                 std::size_t* out_match_start,
                                                 std::size_t* out_match_length);
LineEnding DetectLineEnding(std::string_view text);
DecodedText DecodeLines(std::string_view content);
std::string_view LineEndingSeparator(LineEnding line_ending);
void AppendWithNewlinesAs(std::string_view newline_joined, std::string_view separator, std::string& out);
std::string LineEndingLabel(LineEnding line_ending);
LineEnding ParseLineEndingLabel(std::string_view text);
std::vector<std::string> SplitLines(std::string_view content);
template <typename Visit>
void ForEachLine(std::string_view text, Visit&& visit) {
  for (;;) {
    const std::size_t end = text.find('\n');
    visit(text.substr(0, end));
    if (end == std::string_view::npos) {
      return;
    }
    text.remove_prefix(end + 1);
  }
}
struct LineShape {
  std::size_t count = 1;
  std::size_t last_line_size = 0;
};
LineShape MeasureLines(std::string_view content);
std::vector<std::string_view> SplitLineViews(std::string_view content);
template <typename Lines>
void SplitLineViewsInto(std::string_view content, Lines& lines) {
  lines.clear();
  std::size_t line_start = 0;
  for (std::size_t i = 0; i < content.size(); ++i) {
    if (content[i] != '\r' && content[i] != '\n') {
      continue;
    }
    lines.push_back(content.substr(line_start, i - line_start));
    if (content[i] == '\r' && i + 1 < content.size() && content[i + 1] == '\n') {
      ++i;
    }
    line_start = i + 1;
  }
  if (line_start <= content.size()) {
    lines.push_back(content.substr(line_start));
  }
  if (lines.empty()) {
    lines.emplace_back();
  }
}
std::vector<std::string_view> SplitLineViews(std::string_view content, std::size_t max_lines);
std::string JoinLines(std::span<const std::string> lines, std::string_view separator);
std::string SerializeLines(std::span<const std::string> lines, LineEnding line_ending);

template <typename LinesLike>
std::string SerializeLinesStreaming(const LinesLike& lines, LineEnding line_ending) {
  const std::string_view separator = LineEndingSeparator(line_ending);
  const std::size_t count = lines.size();
  if (count == 0) {
    return {};
  }
  std::size_t total = 0;
  for (std::size_t i = 0; i < count; ++i) {
    total = SaturatingAdd(total, std::string_view(lines[i]).size());
  }
  for (std::size_t i = 1; i < count; ++i) {
    total = SaturatingAdd(total, separator.size());
  }
  std::string out;
  if (total != std::numeric_limits<std::size_t>::max()) {
    out.reserve(total);
  }
  for (std::size_t i = 0; i < count; ++i) {
    if (i != 0) {
      out += separator;
    }
    out += std::string_view(lines[i]);
  }
  return out;
}

int NaturalCompareIgnoreCase(std::string_view a, std::string_view b);

}
