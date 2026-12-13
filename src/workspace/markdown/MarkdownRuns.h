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

  std::size_t size() const { return end - begin; }
  bool operator==(const MarkdownRun&) const = default;
};

struct MarkdownLine {
  std::uint32_t first_run = 0;
  std::uint32_t run_count = 0;
  MarkdownLineKind kind = MarkdownLineKind::Prose;

  bool operator==(const MarkdownLine&) const = default;
};

struct MarkdownText {
  std::string text;
  std::vector<MarkdownRun> runs;
  std::vector<MarkdownLine> lines;

  std::string_view RunText(const MarkdownRun& run) const {
    return std::string_view(text).substr(run.begin, run.size());
  }
  std::string LineText(const MarkdownLine& line) const;
  void Clear();
};

std::string EscapeMarkdown(std::string_view plain);

class MarkdownRenderer {
 public:
  void Render(std::string_view markdown, MarkdownText& out);

 private:
  struct FenceLanguage {
    std::string name;
    editor::SyntaxState state;
  };

  void RenderBlocks(std::string_view markdown);
  void FlushParagraph();
  void BeginLine(MarkdownLineKind kind);
  void EndLine();
  void AppendText(std::string_view text, MarkdownStyle style,
                  editor::SyntaxTokenKind token = editor::SyntaxTokenKind::Plain);
  void MatchDelimiters();
  std::size_t MatchIn(std::string_view text, std::size_t at) const;
  std::size_t EmphasisClose(std::string_view text, std::size_t from, char marker,
                            std::size_t length) const;
  void RenderInline(std::string_view text, MarkdownStyle style, int depth);
  void RenderCodeLine(std::string_view line);
  editor::SyntaxState FenceState(std::string_view language);

  MarkdownText* out_ = nullptr;
  std::string paragraph_;
  MarkdownStyle paragraph_style_ = MarkdownStyle::Text;
  MarkdownLineKind paragraph_kind_ = MarkdownLineKind::Prose;
  bool break_pending_ = false;
  std::vector<std::uint32_t> matches_;
  std::vector<std::uint32_t> open_brackets_;
  std::vector<std::uint32_t> open_parens_;
  editor::SyntaxState code_state_;
  std::vector<editor::SyntaxTokenKind> tokens_;
  std::vector<FenceLanguage> fence_languages_;
  std::size_t fence_languages_revision_ = 0;
};

}
