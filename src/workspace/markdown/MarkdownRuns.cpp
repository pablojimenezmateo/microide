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

namespace microide::workspace {
namespace {

using editor::SyntaxTokenKind;

constexpr std::size_t kMaxFenceLanguages = 16;
constexpr std::size_t kMaxCodeSpanTicks = 32;
constexpr int kMaxInlineDepth = 16;
constexpr std::uint32_t kNoMatch = std::numeric_limits<std::uint32_t>::max();

bool IsAsciiPunctuation(char c) {
  return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') ||
         (c >= '{' && c <= '~');
}


bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

bool IsAlnum(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         static_cast<unsigned char>(c) >= 0x80;
}

std::string_view TrimLeft(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  return text;
}

std::string_view TrimRight(std::string_view text) {
  while (!text.empty() && IsSpace(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

std::size_t LeadingSpaces(std::string_view line) {
  std::size_t count = 0;
  while (count < line.size() && line[count] == ' ') {
    ++count;
  }
  return count;
}

struct Fence {
  char marker = 0;
  std::size_t length = 0;
  std::size_t indent = 0;
  std::string_view info;
};

std::optional<Fence> ParseFence(std::string_view line) {
  const std::size_t indent = LeadingSpaces(line);
  if (indent > 3 || indent >= line.size()) {
    return std::nullopt;
  }
  const char marker = line[indent];
  if (marker != '`' && marker != '~') {
    return std::nullopt;
  }
  std::size_t length = 0;
  while (indent + length < line.size() && line[indent + length] == marker) {
    ++length;
  }
  if (length < 3) {
    return std::nullopt;
  }
  const std::string_view info = TrimRight(TrimLeft(line.substr(indent + length)));
  if (marker == '`' && info.find('`') != std::string_view::npos) {
    return std::nullopt;
  }
  return Fence{.marker = marker, .length = length, .indent = indent, .info = info};
}

bool ClosesFence(std::string_view line, const Fence& open) {
  const std::optional<Fence> fence = ParseFence(line);
  return fence.has_value() && fence->marker == open.marker && fence->length >= open.length &&
         fence->info.empty();
}

std::string_view FenceLanguageOf(std::string_view info) {
  const std::size_t end = info.find_first_of(" \t{,");
  std::string_view language = info.substr(0, end);
  if (language.starts_with('.')) {
    language.remove_prefix(1);
  }
  return language;
}

bool IsThematicBreak(std::string_view line) {
  const std::string_view body = TrimRight(TrimLeft(line));
  if (body.empty() || (body.front() != '-' && body.front() != '*' && body.front() != '_')) {
    return false;
  }
  std::size_t marks = 0;
  for (const char c : body) {
    if (c == body.front()) {
      ++marks;
    } else if (c != ' ' && c != '\t') {
      return false;
    }
  }
  return marks >= 3;
}

bool IsSetextUnderline(std::string_view line) {
  const std::string_view body = TrimRight(TrimLeft(line));
  return !body.empty() && (body.front() == '=' || body.front() == '-') &&
         body.find_first_not_of(body.front()) == std::string_view::npos;
}

std::optional<std::string_view> AtxHeading(std::string_view line) {
  const std::string_view body = TrimLeft(line);
  std::size_t hashes = 0;
  while (hashes < body.size() && body[hashes] == '#') {
    ++hashes;
  }
  if (hashes == 0 || hashes > 6 || (hashes < body.size() && body[hashes] != ' ' &&
                                    body[hashes] != '\t')) {
    return std::nullopt;
  }
  std::string_view title = TrimRight(TrimLeft(body.substr(hashes)));
  const std::size_t closing = title.find_last_not_of('#');
  if (closing == std::string_view::npos) {
    return std::string_view{};
  }
  if (closing + 1 < title.size() && (title[closing] == ' ' || title[closing] == '\t')) {
    title = TrimRight(title.substr(0, closing + 1));
  }
  return title;
}

bool StartsListItem(std::string_view line) {
  const std::string_view body = TrimLeft(line);
  if (body.size() >= 2 && (body[0] == '-' || body[0] == '*' || body[0] == '+') &&
      (body[1] == ' ' || body[1] == '\t')) {
    return true;
  }
  std::size_t digits = 0;
  while (digits < body.size() && digits < 9 && body[digits] >= '0' && body[digits] <= '9') {
    ++digits;
  }
  return digits > 0 && digits + 1 < body.size() && (body[digits] == '.' || body[digits] == ')') &&
         (body[digits + 1] == ' ' || body[digits + 1] == '\t');
}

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

bool IsAutolink(std::string_view inner) {
  if (inner.empty() || std::any_of(inner.begin(), inner.end(), [](char c) {
        return IsSpace(c) || c == '<' || c == '>';
      })) {
    return false;
  }
  const std::size_t colon = inner.find(':');
  if (colon != std::string_view::npos && colon >= 2 && colon <= 32) {
    return std::all_of(inner.begin(), inner.begin() + static_cast<std::ptrdiff_t>(colon),
                       [](char c) { return IsAlnum(c) || c == '+' || c == '.' || c == '-'; });
  }
  const std::size_t at = inner.find('@');
  return at != std::string_view::npos && at > 0 && at + 1 < inner.size();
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
  const bool emphasis = delimiters != 2 || base == MarkdownStyle::Emphasis ||
                        base == MarkdownStyle::StrongEmphasis;
  const bool strong = delimiters >= 2 || base == MarkdownStyle::Strong ||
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
  return left_flanking && (marker == '*' || !IsAlnum(before));
}

bool CanClose(std::string_view text, std::size_t at, std::size_t length) {
  const char marker = text[at];
  const char before = at == 0 ? ' ' : text[at - 1];
  const char after = at + length < text.size() ? text[at + length] : ' ';
  const bool right_flanking =
      !IsSpace(before) && (!IsAsciiPunctuation(before) || IsSpace(after) || IsAsciiPunctuation(after));
  return right_flanking && (marker == '*' || !IsAlnum(after));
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
    const std::size_t newline = markdown.find('\n', start);
    const std::size_t stop = newline == std::string_view::npos ? markdown.size() : newline;
    std::string_view line = markdown.substr(start, stop - start);
    start = stop + 1;
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }

    if (open_fence.has_value()) {
      if (ClosesFence(line, *open_fence)) {
        open_fence.reset();
        continue;
      }
      const std::size_t strip = std::min(open_fence->indent, LeadingSpaces(line));
      RenderCodeLine(line.substr(strip));
      continue;
    }
    if (const std::optional<Fence> fence = ParseFence(line)) {
      FlushParagraph();
      open_fence = fence;
      code_state_ = FenceState(FenceLanguageOf(fence->info));
      continue;
    }
    if (TrimRight(line).empty()) {
      FlushParagraph();
      break_pending_ = !out_->lines.empty();
      continue;
    }
    if (!paragraph_.empty() && paragraph_style_ == MarkdownStyle::Text &&
        !StartsListItem(paragraph_) && IsSetextUnderline(line)) {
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
    if (const std::optional<std::string_view> heading = AtxHeading(line)) {
      FlushParagraph();
      paragraph_.assign(*heading);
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
  MatchDelimiters();
  BeginLine(kind);
  RenderInline(paragraph_, paragraph_style_, 0);
  EndLine();
  paragraph_.clear();
  paragraph_style_ = MarkdownStyle::Text;
}

void MarkdownRenderer::MatchDelimiters() {
  const std::string_view text = paragraph_;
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

std::size_t MarkdownRenderer::MatchIn(std::string_view text, std::size_t at) const {
  const auto base = static_cast<std::size_t>(text.data() - paragraph_.data());
  const std::uint32_t close = matches_[base + at];
  if (close == kNoMatch || close <= base + at || close - base >= text.size()) {
    return std::string_view::npos;
  }
  return close - base;
}

std::size_t MarkdownRenderer::EmphasisClose(std::string_view text, std::size_t from, char marker,
                                            std::size_t length) const {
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
    if (c != marker) {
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

void MarkdownRenderer::BeginLine(MarkdownLineKind kind) {
  if (break_pending_) {
    out_->lines.push_back(MarkdownLine{.first_run = static_cast<std::uint32_t>(out_->runs.size()),
                                       .kind = MarkdownLineKind::Break});
    break_pending_ = false;
  }
  out_->lines.push_back(
      MarkdownLine{.first_run = static_cast<std::uint32_t>(out_->runs.size()), .kind = kind});
}

void MarkdownRenderer::EndLine() {
  MarkdownLine& line = out_->lines.back();
  line.run_count = static_cast<std::uint32_t>(out_->runs.size()) - line.first_run;
}

void MarkdownRenderer::AppendText(std::string_view text, MarkdownStyle style,
                                  editor::SyntaxTokenKind token) {
  if (text.empty()) {
    return;
  }
  const auto begin = static_cast<std::uint32_t>(out_->text.size());
  out_->text.append(text);
  const auto end = static_cast<std::uint32_t>(out_->text.size());
  const MarkdownLine& line = out_->lines.back();
  if (out_->runs.size() > line.first_run) {
    MarkdownRun& last = out_->runs.back();
    if (last.end == begin && last.style == style && last.token == token) {
      last.end = end;
      return;
    }
  }
  out_->runs.push_back(MarkdownRun{.begin = begin, .end = end, .style = style, .token = token});
}

void MarkdownRenderer::RenderInline(std::string_view text, MarkdownStyle style, int depth) {
  if (depth > kMaxInlineDepth) {
    AppendText(text, style);
    return;
  }
  std::array<bool, 6> unclosed_emphasis{};
  std::size_t literal_begin = 0;
  const auto flush_literal = [&](std::size_t until) {
    AppendText(text.substr(literal_begin, until - literal_begin), style);
  };
  std::size_t i = 0;
  while (i < text.size()) {
    const char c = text[i];
    if (c == '\\' && i + 1 < text.size() && IsAsciiPunctuation(text[i + 1])) {
      flush_literal(i);
      AppendText(text.substr(i + 1, 1), style);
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
      AppendText(code, MarkdownStyle::Code);
      i = close + ticks;
      literal_begin = i;
      continue;
    }
    if (c == '&') {
      if (const std::optional<DecodedEntity> entity = DecodeEntity(text, i)) {
        flush_literal(i);
        AppendText(std::string_view(entity->bytes.data(), entity->size), style);
        i += entity->consumed;
        literal_begin = i;
        continue;
      }
    }
    if (c == '<') {
      const std::size_t close = text.find('>', i + 1);
      if (close != std::string_view::npos && IsAutolink(text.substr(i + 1, close - i - 1))) {
        flush_literal(i);
        AppendText(text.substr(i + 1, close - i - 1), style);
        i = close + 1;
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
          RenderInline(text.substr(open + 1, close - open - 1), style, depth + 1);
          i = target_close + 1;
          literal_begin = i;
          continue;
        }
      }
    }
    if (c == '*' || c == '_') {
      const std::size_t length = RunLength(text, i);
      const std::size_t slot = (c == '*' ? 0 : 3) + length - 1;
      if (length <= 3 && !unclosed_emphasis[slot] && CanOpen(text, i, length)) {
        const std::size_t close = EmphasisClose(text, i + length, c, length);
        if (close != std::string_view::npos) {
          flush_literal(i);
          RenderInline(text.substr(i + length, close - i - length), Combine(style, length),
                       depth + 1);
          i = close + length;
          literal_begin = i;
          continue;
        }
        unclosed_emphasis[slot] = true;
      }
      i += length;
      continue;
    }
    ++i;
  }
  flush_literal(text.size());
}

void MarkdownRenderer::RenderCodeLine(std::string_view line) {
  BeginLine(MarkdownLineKind::Code);
  code_state_ = editor::SyntaxHighlighter::HighlightLineInto(line, {}, code_state_, &tokens_);
  if (tokens_.size() != line.size()) {
    AppendText(line, MarkdownStyle::CodeBlock);
  } else {
    std::size_t run_begin = 0;
    for (std::size_t i = 1; i <= line.size(); ++i) {
      if (i == line.size() || tokens_[i] != tokens_[run_begin]) {
        AppendText(line.substr(run_begin, i - run_begin), MarkdownStyle::CodeBlock,
                   tokens_[run_begin]);
        run_begin = i;
      }
    }
  }
  EndLine();
}

editor::SyntaxState MarkdownRenderer::FenceState(std::string_view language) {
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
    state = editor::SyntaxHighlighter::AdvanceState({}, std::filesystem::path("fence." + name),
                                                    editor::SyntaxState{});
  }
  if (state.definition_id == 0) {
    state.definition_id = editor::runtime_syntax::kPlainTextDefinitionId;
  }
  if (fence_languages_.size() < kMaxFenceLanguages) {
    fence_languages_.push_back(FenceLanguage{.name = std::move(name), .state = state});
  }
  return state;
}

}
