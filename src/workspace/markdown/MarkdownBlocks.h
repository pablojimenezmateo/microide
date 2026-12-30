#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "workspace/markdown/MarkdownRuns.h"

namespace microide::workspace {

enum class MarkdownBlockKind : std::uint8_t {
  Paragraph,
  Heading,
  Code,
  FrontMatter,
  Rule,
  Table,
  Image,
};

enum class MarkdownListMarker : std::uint8_t {
  None,
  Bullet,
  Ordered,
  TaskOpen,
  TaskDone,
};

enum class MarkdownAlign : std::uint8_t {
  None,
  Left,
  Center,
  Right,
};

struct MarkdownBlock {
  MarkdownBlockKind kind = MarkdownBlockKind::Paragraph;
  std::uint8_t heading_level = 0;
  std::uint8_t quote_depth = 0;
  std::uint8_t list_depth = 0;
  MarkdownListMarker marker = MarkdownListMarker::None;
  std::uint32_t ordinal = 0;
  std::uint32_t first_line = 0;
  std::uint32_t line_count = 0;
  std::uint32_t source_first = 0;
  std::uint32_t source_last = 0;
  std::uint32_t columns = 0;
  std::uint32_t first_align = 0;
  std::uint32_t image = 0;

  bool operator==(const MarkdownBlock&) const = default;
};

struct MarkdownDocument {
  MarkdownText text;
  std::vector<MarkdownBlock> blocks;
  std::vector<MarkdownAlign> alignments;

  std::string BlockText(const MarkdownBlock& block) const;
  void Clear();
};

class MarkdownBlockParser {
 public:
  void Parse(std::string_view source, MarkdownDocument& out);

 private:
  enum class ContainerKind : std::uint8_t { Quote, Item };
  struct Container {
    ContainerKind kind = ContainerKind::Quote;
    std::size_t content_indent = 0;
    std::uint32_t start_line = 0;
  };
  struct ListRun {
    bool active = false;
    bool ordered = false;
    std::uint32_t next_ordinal = 0;
  };
  enum class Leaf : std::uint8_t { None, Paragraph, Fence, IndentedCode, Table };

  void ParseLine(std::string_view line);
  void ContinueFence(std::string_view rest);
  std::string_view AsTyped(std::string_view rest);
  bool StartsNonParagraphBlock(std::string_view rest) const;
  void OpenContainers(std::string_view& rest);
  void ParseLeaf(std::string_view rest);
  void AddParagraphLine(std::string_view rest);
  void RenderCell(std::string_view cell);
  bool TryOpenTable(std::string_view delimiter_row);
  void AddTableRow(std::string_view row);
  void CloseContainersFrom(std::size_t keep);
  void CloseLeaf();
  void FlushParagraph();
  void ParseFrontMatter(std::string_view source, std::size_t& start);

  MarkdownBlock& BeginBlock(MarkdownBlockKind kind);
  void EndBlock();
  void BeginLine(MarkdownLineKind kind);
  void EndLine();
  void RenderInline(std::string_view text, MarkdownStyle style);

  MarkdownDocument* out_ = nullptr;
  std::uint32_t line_number_ = 0;
  std::vector<Container> containers_;
  std::vector<ListRun> list_runs_;
  MarkdownListMarker pending_marker_ = MarkdownListMarker::None;
  std::uint32_t pending_ordinal_ = 0;
  bool item_fresh_ = false;
  Leaf leaf_ = Leaf::None;
  char fence_marker_ = 0;
  std::size_t fence_length_ = 0;
  std::size_t fence_indent_ = 0;
  std::size_t open_block_ = 0;
  std::size_t pending_code_blanks_ = 0;
  std::string paragraph_;
  std::vector<std::uint32_t> paragraph_breaks_;
  std::uint32_t paragraph_first_ = 0;
  std::uint32_t paragraph_last_ = 0;
  std::string expanded_;
  std::string_view typed_line_;
  std::size_t line_columns_ = 0;
  std::string code_line_;
  std::string cell_;
  std::vector<std::string_view> cells_;
  MarkdownInlineRenderer inline_;
  MarkdownFenceHighlighter fences_;
};

}
