#include "workspace/markdown/MarkdownRuns.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include "editor/RuntimeSyntaxRegistry.h"
#include "util/StringUtil.h"
#include "workspace/markdown/MarkdownSyntax.h"

namespace microide::workspace {
namespace {

using editor::SyntaxTokenKind;
using namespace markdown_syntax;

constexpr std::size_t kMaxFenceLanguages = 16;
constexpr std::size_t kMaxCodeSpanTicks = 32;
constexpr int kMaxInlineDepth = 16;
constexpr std::uint32_t kNoMatch = std::numeric_limits<std::uint32_t>::max();
constexpr std::uint32_t kStrongMatch = std::uint32_t{1} << 31;

std::size_t RunLength(std::string_view text, std::size_t at) {
  std::size_t length = 0;
  while (at + length < text.size() && text[at + length] == text[at]) {
    ++length;
  }
  return length;
}

std::size_t CodeSpanClose(std::string_view text, std::size_t from, std::size_t ticks) {
  for (std::size_t i = from; i < text.size();) {
    if (text[i] != '`') {
      ++i;
      continue;
    }
    const std::size_t run = RunLength(text, i);
    if (run == ticks) {
      return i;
    }
    i += run;
  }
  return std::string_view::npos;
}

bool EqualsIgnoreAsciiCase(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return util::ToLowerAsciiChar(x) == util::ToLowerAsciiChar(y);
         });
}

std::size_t AppendUtf8(std::uint32_t code_point, std::array<char, 4>& bytes) {
  if (code_point == 0 || code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF)) {
    code_point = 0xFFFD;
  }
  if (code_point < 0x80) {
    bytes[0] = static_cast<char>(code_point);
    return 1;
  }
  if (code_point < 0x800) {
    bytes[0] = static_cast<char>(0xC0 | (code_point >> 6));
    bytes[1] = static_cast<char>(0x80 | (code_point & 0x3F));
    return 2;
  }
  if (code_point < 0x10000) {
    bytes[0] = static_cast<char>(0xE0 | (code_point >> 12));
    bytes[1] = static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
    bytes[2] = static_cast<char>(0x80 | (code_point & 0x3F));
    return 3;
  }
  bytes[0] = static_cast<char>(0xF0 | (code_point >> 18));
  bytes[1] = static_cast<char>(0x80 | ((code_point >> 12) & 0x3F));
  bytes[2] = static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
  bytes[3] = static_cast<char>(0x80 | (code_point & 0x3F));
  return 4;
}

struct DecodedEntity {
  std::size_t consumed = 0;
  std::array<char, 4> bytes{};
  std::size_t size = 0;
};

std::optional<DecodedEntity> DecodeEntity(std::string_view text, std::size_t at) {
  const std::size_t semicolon = text.find(';', at);
  if (semicolon == std::string_view::npos || semicolon - at > 10) {
    return std::nullopt;
  }
  const std::string_view name = text.substr(at + 1, semicolon - at - 1);
  DecodedEntity decoded{.consumed = semicolon - at + 1};
  if (name.size() >= 2 && name[0] == '#') {
    const bool hex = name[1] == 'x' || name[1] == 'X';
    const std::string_view digits = name.substr(hex ? 2 : 1);
    if (digits.empty() || digits.size() > (hex ? 6u : 7u)) {
      return std::nullopt;
    }
    std::uint32_t code_point = 0;
    for (const char c : digits) {
      std::uint32_t digit = 0;
      if (c >= '0' && c <= '9') {
        digit = static_cast<std::uint32_t>(c - '0');
      } else if (hex && c >= 'a' && c <= 'f') {
        digit = static_cast<std::uint32_t>(c - 'a' + 10);
      } else if (hex && c >= 'A' && c <= 'F') {
        digit = static_cast<std::uint32_t>(c - 'A' + 10);
      } else {
        return std::nullopt;
      }
      code_point = code_point * (hex ? 16u : 10u) + digit;
    }
    decoded.size = AppendUtf8(code_point, decoded.bytes);
    return decoded;
  }
  struct Named {
    std::string_view name;
    char value;
  };
  static constexpr std::array<Named, 6> kNamed = {{
      {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", ' '},
  }};
  for (const Named& entity : kNamed) {
    if (entity.name == name) {
      decoded.bytes[0] = entity.value;
      decoded.size = 1;
      return decoded;
    }
  }
  return std::nullopt;
}

MarkdownStyle Combine(MarkdownStyle base, std::size_t delimiters) {
  const bool emphasis = delimiters == 1 || base == MarkdownStyle::Emphasis ||
                        base == MarkdownStyle::StrongEmphasis;
  const bool strong = delimiters == 2 || base == MarkdownStyle::Strong ||
                      base == MarkdownStyle::StrongEmphasis;
  if (emphasis && strong) {
    return MarkdownStyle::StrongEmphasis;
  }
  return strong ? MarkdownStyle::Strong : MarkdownStyle::Emphasis;
}

bool CanOpen(std::string_view text, std::size_t at, std::size_t length) {
  const char marker = text[at];
  const char before = at == 0 ? ' ' : text[at - 1];
  const char after = at + length < text.size() ? text[at + length] : ' ';
  const bool left_flanking =
      !IsSpace(after) && (!IsAsciiPunctuation(after) || IsSpace(before) || IsAsciiPunctuation(before));
  return left_flanking && (marker != '_' || !IsAlnum(before));
}

bool CanClose(std::string_view text, std::size_t at, std::size_t length) {
  const char marker = text[at];
  const char before = at == 0 ? ' ' : text[at - 1];
  const char after = at + length < text.size() ? text[at + length] : ' ';
  const bool right_flanking =
      !IsSpace(before) && (!IsAsciiPunctuation(before) || IsSpace(after) || IsAsciiPunctuation(after));
  return right_flanking && (marker != '_' || !IsAlnum(after));
}

std::string_view LinkDestination(std::string_view inside) {
  inside = TrimRight(TrimLeft(inside));
  if (inside.starts_with('<')) {
    const std::size_t close = inside.find('>');
    return close == std::string_view::npos ? inside.substr(1) : inside.substr(1, close - 1);
  }
  const std::size_t space = inside.find_first_of(" \t\n");
  return space == std::string_view::npos ? inside : inside.substr(0, space);
}

bool StartsWithIgnoreAsciiCase(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() && EqualsIgnoreAsciiCase(text.substr(0, prefix.size()), prefix);
}

std::size_t BareUrlLength(std::string_view text) {
  std::size_t scheme = 0;
  if (StartsWithIgnoreAsciiCase(text, "https://")) {
    scheme = 8;
  } else if (StartsWithIgnoreAsciiCase(text, "http://")) {
    scheme = 7;
  } else {
    return 0;
  }
  std::size_t end = scheme;
  while (end < text.size() && !IsSpace(text[end]) && text[end] != '<') {
    ++end;
  }
  auto unmatched_closes =
      std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(end), ')') -
      std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(end), '(');
  while (end > scheme) {
    const char last = text[end - 1];
    const bool trailing_punctuation = last == '.' || last == ',' || last == ':' || last == ';' || last == '!' ||
                                      last == '?' || last == '"' || last == '\'' || last == '*' || last == '_' ||
                                      last == '~';
    const bool unmatched_paren = last == ')' && unmatched_closes > 0;
    if (!trailing_punctuation && !unmatched_paren) {
      break;
    }
    if (unmatched_paren) {
      --unmatched_closes;
    }
    --end;
  }
  return end > scheme ? end : 0;
}

}

std::string MarkdownText::LineText(const MarkdownLine& line) const {
  std::string joined;
  for (std::uint32_t i = line.first_run; i < line.first_run + line.run_count; ++i) {
    joined.append(RunText(runs[i]));
  }
  return joined;
}

void MarkdownText::Clear() {
  text.clear();
  runs.clear();
  lines.clear();
  destinations.clear();
  links.clear();
}

std::string EscapeMarkdown(std::string_view plain) {
  std::string out;
  out.reserve(plain.size() + plain.size() / 4);
  for (const char c : plain) {
    if (c == '\r') {
      continue;
    }
    if (c == '\n') {
      out += "  \n";
      continue;
    }
    if (IsAsciiPunctuation(c)) {
      out += '\\';
    }
    out += c;
  }
  return out;
}

void AppendMarkdownRun(MarkdownText& out, std::string_view text, MarkdownStyle style, editor::SyntaxTokenKind token,
                       bool strike, std::uint32_t link) {
  if (text.empty()) {
    return;
  }
  const auto begin = static_cast<std::uint32_t>(out.text.size());
  out.text.append(text);
  const auto end = static_cast<std::uint32_t>(out.text.size());
  const MarkdownLine& line = out.lines.back();
  if (out.runs.size() > line.first_run) {
    MarkdownRun& last = out.runs.back();
    if (last.end == begin && last.style == style && last.token == token && last.strike == strike &&
        last.link == link) {
      last.end = end;
      return;
    }
  }
  out.runs.push_back(
      MarkdownRun{.begin = begin, .end = end, .style = style, .token = token, .strike = strike, .link = link});
}

void MarkdownInlineRenderer::Render(std::string_view text, MarkdownStyle style, MarkdownText& out,
                                    Options options) {
  out_ = &out;
  options_ = options;
  source_ = text;
  MatchDelimiters();
  MatchEmphasis();
  RenderSpan(text, style, false, 0, 0);
  out_ = nullptr;
  source_ = {};
}

void MarkdownInlineRenderer::MatchDelimiters() {
  const std::string_view text = source_;
  matches_.assign(text.size(), kNoMatch);
  open_brackets_.clear();
  open_parens_.clear();
  std::array<bool, kMaxCodeSpanTicks + 1> unclosed_ticks{};
  for (std::size_t i = 0; i < text.size();) {
    const char c = text[i];
    if (c == '\\' && i + 1 < text.size()) {
      i += 2;
      continue;
    }
    if (c == '`') {
      const std::size_t ticks = RunLength(text, i);
      if (ticks <= kMaxCodeSpanTicks && !unclosed_ticks[ticks]) {
        const std::size_t close = CodeSpanClose(text, i + ticks, ticks);
        if (close != std::string_view::npos) {
          matches_[i] = static_cast<std::uint32_t>(close);
          i = close + ticks;
          continue;
        }
        unclosed_ticks[ticks] = true;
      }
      i += ticks;
      continue;
    }
    if (c == '[') {
      open_brackets_.push_back(static_cast<std::uint32_t>(i));
    } else if (c == '(') {
      open_parens_.push_back(static_cast<std::uint32_t>(i));
    } else if (c == ']' && !open_brackets_.empty()) {
      matches_[open_brackets_.back()] = static_cast<std::uint32_t>(i);
      open_brackets_.pop_back();
    } else if (c == ')' && !open_parens_.empty()) {
      matches_[open_parens_.back()] = static_cast<std::uint32_t>(i);
      open_parens_.pop_back();
    }
    ++i;
  }
}

std::size_t MarkdownInlineRenderer::MatchIn(std::string_view text, std::size_t at) const {
  const auto base = static_cast<std::size_t>(text.data() - source_.data());
  if (matches_[base + at] == kNoMatch) {
    return std::string_view::npos;
  }
  const std::uint32_t close = matches_[base + at] & ~kStrongMatch;
  if (close <= base + at || close - base >= text.size()) {
    return std::string_view::npos;
  }
  return close - base;
}

bool MarkdownInlineRenderer::IsStrong(std::string_view text, std::size_t at) const {
  return (matches_[static_cast<std::size_t>(text.data() - source_.data()) + at] & kStrongMatch) != 0;
}

std::size_t MarkdownInlineRenderer::LinkTargetClose(std::size_t text_close) const {
  const std::size_t target = text_close + 1;
  if (target >= source_.size() || (source_[target] != '(' && source_[target] != '[') || matches_[target] == kNoMatch) {
    return std::string_view::npos;
  }
  return matches_[target];
}

std::uint32_t MarkdownInlineRenderer::CloseEmphasis(std::size_t at, std::uint32_t length, bool can_open,
                                                    std::size_t first_opener) {
  std::uint32_t remaining = length;
  std::uint32_t& searched =
      searched_before_[(source_[at] == '*' ? 0U : 6U) + (can_open ? 3U : 0U) + length % 3U];
  while (remaining > 0) {
    std::size_t found = openers_.size();
    while (found > first_opener && openers_[found - 1].at >= searched) {
      const EmphasisOpener& opener = openers_[found - 1];
      const bool ambiguous = (can_open || opener.can_close) && (opener.length + length) % 3 == 0 &&
                             (opener.length % 3 != 0 || length % 3 != 0);
      if (source_[opener.at] == source_[at] && !ambiguous) {
        break;
      }
      --found;
    }
    if (found == first_opener || openers_[found - 1].at < searched) {
      searched = static_cast<std::uint32_t>(at);
      break;
    }
    openers_.resize(found);
    EmphasisOpener& opener = openers_.back();
    const std::uint32_t used = opener.remaining >= 2 && remaining >= 2 ? 2 : 1;
    opener.remaining -= used;
    const auto close = static_cast<std::uint32_t>(at + length - remaining);
    matches_[opener.at + opener.remaining] = used == 2 ? close | kStrongMatch : close;
    remaining -= used;
    if (opener.remaining == 0) {
      openers_.pop_back();
    }
  }
  return remaining;
}

void MarkdownInlineRenderer::MatchEmphasis() {
  const std::string_view text = source_;
  openers_.clear();
  link_scopes_.clear();
  searched_before_.fill(0);
  for (std::size_t i = 0; i < text.size();) {
    const char c = text[i];
    if (!link_scopes_.empty() && i == link_scopes_.back().text_end) {
      openers_.resize(link_scopes_.back().outer_openers);
      searched_before_ = link_scopes_.back().outer_searched;
      i = link_scopes_.back().resume;
      link_scopes_.pop_back();
      continue;
    }
    if (c == '\\' && i + 1 < text.size()) {
      i += 2;
      continue;
    }
    if (c == '`') {
      const std::size_t close = MatchIn(text, i);
      i = close == std::string_view::npos ? i + RunLength(text, i) : close + RunLength(text, close);
      continue;
    }
    if (c == '[') {
      const std::size_t close = MatchIn(text, i);
      const std::size_t target_close = close == std::string_view::npos ? close : LinkTargetClose(close);
      if (target_close != std::string_view::npos) {
        link_scopes_.push_back(LinkScope{.text_end = close,
                                         .resume = target_close + 1,
                                         .outer_openers = openers_.size(),
                                         .outer_searched = searched_before_});
      }
      ++i;
      continue;
    }
    if (c != '*' && c != '_') {
      ++i;
      continue;
    }
    const auto length = static_cast<std::uint32_t>(RunLength(text, i));
    const bool can_open = CanOpen(text, i, length);
    const bool can_close = CanClose(text, i, length);
    const std::size_t first_opener = link_scopes_.empty() ? 0 : link_scopes_.back().outer_openers;
    const std::uint32_t left = can_close ? CloseEmphasis(i, length, can_open, first_opener) : length;
    if (can_open && left > 0) {
      openers_.push_back(EmphasisOpener{.at = static_cast<std::uint32_t>(i) + length - left,
                                        .length = length,
                                        .remaining = left,
                                        .can_close = can_close});
    }
    i += length;
  }
}

std::size_t MarkdownInlineRenderer::StrikeClose(std::string_view text, std::size_t from, std::size_t length) const {
  for (std::size_t i = from; i < text.size();) {
    const char c = text[i];
    if (c == '\\' && i + 1 < text.size()) {
      i += 2;
      continue;
    }
    if (c == '`') {
      const std::size_t close = MatchIn(text, i);
      i = close == std::string_view::npos ? i + RunLength(text, i) : close + RunLength(text, close);
      continue;
    }
    if (c != '~') {
      ++i;
      continue;
    }
    const std::size_t run = RunLength(text, i);
    if (run == length && CanClose(text, i, run)) {
      return i;
    }
    i += run;
  }
  return std::string_view::npos;
}

std::uint32_t MarkdownInlineRenderer::AddLink(std::string_view destination, bool image) {
  if (!options_.track_links) {
    return 0;
  }
  const auto begin = static_cast<std::uint32_t>(out_->destinations.size());
  out_->destinations.append(destination);
  out_->links.push_back(
      MarkdownLink{.begin = begin, .end = static_cast<std::uint32_t>(out_->destinations.size()), .image = image});
  return static_cast<std::uint32_t>(out_->links.size());
}

void MarkdownInlineRenderer::Append(std::string_view text, MarkdownStyle style, bool strike, std::uint32_t link) {
  AppendMarkdownRun(*out_, text, style, editor::SyntaxTokenKind::Plain, strike, link);
}

void MarkdownInlineRenderer::RenderSpan(std::string_view text, MarkdownStyle style, bool strike, std::uint32_t link,
                                        int depth) {
  if (depth > kMaxInlineDepth) {
    Append(text, style, strike, link);
    return;
  }
  std::array<bool, 2> unclosed_strike{};
  bool closing_angle_ahead = true;
  std::size_t literal_begin = 0;
  const auto flush_literal = [&](std::size_t until) {
    Append(text.substr(literal_begin, until - literal_begin), style, strike, link);
  };
  std::size_t i = 0;
  while (i < text.size()) {
    const char c = text[i];
    if (c == '\\' && i + 1 < text.size() && IsAsciiPunctuation(text[i + 1])) {
      flush_literal(i);
      Append(text.substr(i + 1, 1), style, strike, link);
      i += 2;
      literal_begin = i;
      continue;
    }
    if (c == '`') {
      const std::size_t ticks = RunLength(text, i);
      const std::size_t close = MatchIn(text, i);
      if (close == std::string_view::npos) {
        i += ticks;
        continue;
      }
      flush_literal(i);
      std::string_view code = text.substr(i + ticks, close - i - ticks);
      if (code.size() >= 2 && code.front() == ' ' && code.back() == ' ' &&
          code.find_first_not_of(' ') != std::string_view::npos) {
        code = code.substr(1, code.size() - 2);
      }
      Append(code, MarkdownStyle::Code, strike, link);
      i = close + ticks;
      literal_begin = i;
      continue;
    }
    if (c == '&' && options_.decode_entities) {
      if (const std::optional<DecodedEntity> entity = DecodeEntity(text, i)) {
        flush_literal(i);
        Append(std::string_view(entity->bytes.data(), entity->size), style, strike, link);
        i += entity->consumed;
        literal_begin = i;
        continue;
      }
    }
    if (c == '<' && closing_angle_ahead) {
      const std::size_t close = text.find('>', i + 1);
      closing_angle_ahead = close != std::string_view::npos;
      const std::string_view inner = closing_angle_ahead ? text.substr(i + 1, close - i - 1) : std::string_view{};
      if (const std::optional<std::string> destination = AutolinkDestination(inner)) {
        flush_literal(i);
        const std::uint32_t target = link != 0 ? link : AddLink(*destination, false);
        Append(inner, style, strike, target);
        i = close + 1;
        literal_begin = i;
        continue;
      }
    }
    if (link == 0 && (c == 'h' || c == 'H') && (i == 0 || !IsAlnum(text[i - 1]))) {
      const std::size_t length = BareUrlLength(text.substr(i));
      if (length > 0) {
        flush_literal(i);
        const std::string_view url = text.substr(i, length);
        Append(url, style, strike, AddLink(url, false));
        i += length;
        literal_begin = i;
        continue;
      }
    }
    const bool image = c == '!' && i + 1 < text.size() && text[i + 1] == '[';
    if (c == '[' || image) {
      const std::size_t open = image ? i + 1 : i;
      const std::size_t close = MatchIn(text, open);
      if (close != std::string_view::npos && close + 1 < text.size() &&
          (text[close + 1] == '(' || text[close + 1] == '[')) {
        const std::size_t target_close = MatchIn(text, close + 1);
        if (target_close != std::string_view::npos) {
          flush_literal(i);
          std::uint32_t target = link;
          if (target == 0 && text[close + 1] == '(') {
            target = AddLink(LinkDestination(text.substr(close + 2, target_close - close - 2)), image);
          }
          RenderSpan(text.substr(open + 1, close - open - 1), style, strike, target, depth + 1);
          i = target_close + 1;
          literal_begin = i;
          continue;
        }
      }
    }
    if (c == '~') {
      const std::size_t length = RunLength(text, i);
      if (length <= 2 && !unclosed_strike[length - 1] && CanOpen(text, i, length)) {
        const std::size_t close = StrikeClose(text, i + length, length);
        if (close != std::string_view::npos) {
          flush_literal(i);
          RenderSpan(text.substr(i + length, close - i - length), style, true, link, depth + 1);
          i = close + length;
          literal_begin = i;
          continue;
        }
        unclosed_strike[length - 1] = true;
      }
      i += length;
      continue;
    }
    if (c == '*' || c == '_') {
      const std::size_t close = MatchIn(text, i);
      if (close == std::string_view::npos) {
        ++i;
        continue;
      }
      const std::size_t length = IsStrong(text, i) ? 2 : 1;
      flush_literal(i);
      RenderSpan(text.substr(i + length, close - i - length), Combine(style, length), strike, link, depth + 1);
      i = close + length;
      literal_begin = i;
      continue;
    }
    ++i;
  }
  flush_literal(text.size());
}

void MarkdownFenceHighlighter::Begin(std::string_view language) { code_state_ = FenceState(language); }

void MarkdownFenceHighlighter::Line(std::string_view line, MarkdownText& out) {
  code_state_ = editor::SyntaxHighlighter::HighlightLineInto(line, {}, code_state_, &tokens_);
  if (tokens_.size() != line.size()) {
    AppendMarkdownRun(out, line, MarkdownStyle::CodeBlock);
    return;
  }
  std::size_t run_begin = 0;
  for (std::size_t i = 1; i <= line.size(); ++i) {
    if (i == line.size() || tokens_[i] != tokens_[run_begin]) {
      AppendMarkdownRun(out, line.substr(run_begin, i - run_begin), MarkdownStyle::CodeBlock, tokens_[run_begin]);
      run_begin = i;
    }
  }
}

editor::SyntaxState MarkdownFenceHighlighter::FenceState(std::string_view language) {
  const std::size_t revision = editor::runtime_syntax::RegistryRevision();
  if (revision != fence_languages_revision_) {
    fence_languages_.clear();
    fence_languages_revision_ = revision;
  }
  for (const FenceLanguage& known : fence_languages_) {
    if (EqualsIgnoreAsciiCase(known.name, language)) {
      return known.state;
    }
  }
  std::string name = util::ToLowerAscii(language);
  editor::SyntaxState state = editor::runtime_syntax::StateForFiletype(name);
  if (state.definition_id == editor::runtime_syntax::kPlainTextDefinitionId && !name.empty()) {
    state = editor::SyntaxHighlighter::AdvanceState({}, std::filesystem::path("fence." + name), editor::SyntaxState{});
  }
  if (state.definition_id == 0) {
    state.definition_id = editor::runtime_syntax::kPlainTextDefinitionId;
  }
  if (fence_languages_.size() < kMaxFenceLanguages) {
    fence_languages_.push_back(FenceLanguage{.name = std::move(name), .state = state});
  }
  return state;
}

void MarkdownRenderer::Render(std::string_view markdown, MarkdownText& out) {
  out.Clear();
  if (out.text.capacity() < markdown.size()) {
    out.text.reserve(markdown.size());
  }
  out_ = &out;
  paragraph_.clear();
  paragraph_style_ = MarkdownStyle::Text;
  break_pending_ = false;
  RenderBlocks(markdown);
  out_ = nullptr;
}

void MarkdownRenderer::RenderBlocks(std::string_view markdown) {
  std::optional<Fence> open_fence;
  std::size_t start = 0;
  while (start < markdown.size()) {
    const std::string_view line = NextLine(markdown, start);

    if (open_fence.has_value()) {
      if (ClosesFence(line, *open_fence)) {
        open_fence.reset();
        continue;
      }
      const std::size_t strip = std::min(open_fence->indent, LeadingSpaces(line));
      BeginLine(MarkdownLineKind::Code);
      fences_.Line(line.substr(strip), *out_);
      EndLine();
      continue;
    }
    if (const std::optional<Fence> fence = ParseFence(line)) {
      FlushParagraph();
      open_fence = fence;
      fences_.Begin(FenceLanguageOf(fence->info));
      continue;
    }
    if (TrimRight(line).empty()) {
      FlushParagraph();
      break_pending_ = !out_->lines.empty();
      continue;
    }
    if (!paragraph_.empty() && paragraph_style_ == MarkdownStyle::Text && !StartsListItem(paragraph_) &&
        IsSetextUnderline(line)) {
      paragraph_style_ = MarkdownStyle::Strong;
      paragraph_kind_ = MarkdownLineKind::Heading;
      FlushParagraph();
      continue;
    }
    if (IsThematicBreak(line)) {
      FlushParagraph();
      break_pending_ = !out_->lines.empty();
      continue;
    }
    if (const std::optional<AtxHeading> heading = ParseAtxHeading(line)) {
      FlushParagraph();
      paragraph_.assign(heading->title);
      paragraph_style_ = MarkdownStyle::Strong;
      paragraph_kind_ = MarkdownLineKind::Heading;
      FlushParagraph();
      continue;
    }
    if (StartsListItem(line)) {
      FlushParagraph();
    }
    std::string_view body = TrimLeft(line);
    const bool hard_break = body.ends_with("  ") || body.ends_with('\\');
    if (body.ends_with('\\')) {
      body.remove_suffix(1);
    }
    body = TrimRight(body);
    if (!paragraph_.empty() && !body.empty()) {
      paragraph_.push_back(' ');
    }
    paragraph_.append(body);
    if (hard_break) {
      FlushParagraph();
    }
  }
  FlushParagraph();
}

void MarkdownRenderer::FlushParagraph() {
  const MarkdownLineKind kind = std::exchange(paragraph_kind_, MarkdownLineKind::Prose);
  if (paragraph_.empty()) {
    paragraph_style_ = MarkdownStyle::Text;
    return;
  }
  BeginLine(kind);
  inline_.Render(paragraph_, paragraph_style_, *out_, MarkdownInlineRenderer::Options{});
  EndLine();
  paragraph_.clear();
  paragraph_style_ = MarkdownStyle::Text;
}

void MarkdownRenderer::BeginLine(MarkdownLineKind kind) {
  if (break_pending_) {
    out_->lines.push_back(MarkdownLine{.first_run = static_cast<std::uint32_t>(out_->runs.size()),
                                       .kind = MarkdownLineKind::Break});
    break_pending_ = false;
  }
  out_->lines.push_back(MarkdownLine{.first_run = static_cast<std::uint32_t>(out_->runs.size()), .kind = kind});
}

void MarkdownRenderer::EndLine() {
  MarkdownLine& line = out_->lines.back();
  line.run_count = static_cast<std::uint32_t>(out_->runs.size()) - line.first_run;
}

}
