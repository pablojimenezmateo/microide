#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "editor/SyntaxHighlighter.h"

namespace microide::workspace {

enum class MarkdownStyle : std::uint8_t {
  Text,
  Emphasis,
  Strong,
  StrongEmphasis,
  Code,
  CodeBlock,
};

enum class MarkdownLineKind : std::uint8_t {
  Prose,
  Heading,
  Code,
  Break,
};

struct MarkdownRun {
  std::uint32_t begin = 0;
  std::uint32_t end = 0;
  MarkdownStyle style = MarkdownStyle::Text;
  editor::SyntaxTokenKind token = editor::SyntaxTokenKind::Plain;
  bool strike = false;
  std::uint32_t link = 0;

  std::size_t size() const { return end - begin; }
  bool operator==(const MarkdownRun&) const = default;
};

struct MarkdownLine {
  std::uint32_t first_run = 0;
  std::uint32_t run_count = 0;
  MarkdownLineKind kind = MarkdownLineKind::Prose;

  bool operator==(const MarkdownLine&) const = default;
};

struct MarkdownLink {
  std::uint32_t begin = 0;
  std::uint32_t end = 0;
  bool image = false;

  bool operator==(const MarkdownLink&) const = default;
};

struct MarkdownText {
  std::string text;
  std::vector<MarkdownRun> runs;
  std::vector<MarkdownLine> lines;
  std::string destinations;
  std::vector<MarkdownLink> links;

  std::string_view RunText(const MarkdownRun& run) const {
    return std::string_view(text).substr(run.begin, run.size());
  }
  std::string_view Destination(std::uint32_t link) const {
    const MarkdownLink& target = links[link - 1];
    return std::string_view(destinations).substr(target.begin, target.end - target.begin);
  }
  std::string LineText(const MarkdownLine& line) const;
  void Clear();
};

std::string EscapeMarkdown(std::string_view plain);

class MarkdownInlineRenderer {
 public:
  struct Options {
    bool decode_entities = true;
    bool track_links = false;
  };

  void Render(std::string_view text, MarkdownStyle style, MarkdownText& out, Options options);

 private:
  void MatchDelimiters();
  std::size_t MatchIn(std::string_view text, std::size_t at) const;
  std::size_t EmphasisClose(std::string_view text, std::size_t from, char marker, std::size_t length) const;
  void RenderSpan(std::string_view text, MarkdownStyle style, bool strike, std::uint32_t link, int depth);
  std::uint32_t AddLink(std::string_view destination, bool image);
  void Append(std::string_view text, MarkdownStyle style, bool strike, std::uint32_t link);

  MarkdownText* out_ = nullptr;
  Options options_;
  std::string_view source_;
  std::vector<std::uint32_t> matches_;
  std::vector<std::uint32_t> open_brackets_;
  std::vector<std::uint32_t> open_parens_;
};

void AppendMarkdownRun(MarkdownText& out, std::string_view text, MarkdownStyle style,
                       editor::SyntaxTokenKind token = editor::SyntaxTokenKind::Plain, bool strike = false,
                       std::uint32_t link = 0);

class MarkdownFenceHighlighter {
 public:
  void Begin(std::string_view language);
  void Line(std::string_view line, MarkdownText& out);

 private:
  struct FenceLanguage {
    std::string name;
    editor::SyntaxState state;
  };
  editor::SyntaxState FenceState(std::string_view language);

  editor::SyntaxState code_state_;
  std::vector<editor::SyntaxTokenKind> tokens_;
  std::vector<FenceLanguage> fence_languages_;
  std::size_t fence_languages_revision_ = 0;
};

class MarkdownRenderer {
 public:
  void Render(std::string_view markdown, MarkdownText& out);

 private:
  void RenderBlocks(std::string_view markdown);
  void FlushParagraph();
  void BeginLine(MarkdownLineKind kind);
  void EndLine();

  MarkdownText* out_ = nullptr;
  std::string paragraph_;
  MarkdownStyle paragraph_style_ = MarkdownStyle::Text;
  MarkdownLineKind paragraph_kind_ = MarkdownLineKind::Prose;
  bool break_pending_ = false;
  MarkdownInlineRenderer inline_;
  MarkdownFenceHighlighter fences_;
};

}
