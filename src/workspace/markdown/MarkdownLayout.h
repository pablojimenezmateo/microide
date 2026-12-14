#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "workspace/markdown/MarkdownBlocks.h"

namespace microide::workspace {

enum class MarkdownFace : std::uint8_t {
  Ui,
  Code,
  Heading1,
  Heading2,
};

struct MarkdownFaceMetrics {
  float cell = 0.0f;
  float line = 0.0f;
  float bold_cell = 0.0f;
  float italic_cell = 0.0f;
  float bold_italic_cell = 0.0f;

  float Cell(bool bold, bool italic) const;

  bool operator==(const MarkdownFaceMetrics&) const = default;
};

struct MarkdownLayoutMetrics {
  float width = 0.0f;
  MarkdownFaceMetrics ui;
  MarkdownFaceMetrics code;
  MarkdownFaceMetrics heading1;
  MarkdownFaceMetrics heading2;
  float block_gap = 0.0f;
  float item_gap = 0.0f;
  float list_indent = 0.0f;
  float quote_indent = 0.0f;
  float cell_pad = 0.0f;
  float code_pad = 0.0f;
  float edge = 0.0f;

  const MarkdownFaceMetrics& Face(MarkdownFace face) const;
  bool SameFacesAs(const MarkdownLayoutMetrics& other) const;
  bool operator==(const MarkdownLayoutMetrics&) const = default;
};

enum class MarkdownImageState : std::uint8_t {
  Ready,
  Link,
};

struct MarkdownImageSlot {
  std::uint32_t link = 0;
  MarkdownImageState state = MarkdownImageState::Link;
  std::string path;
  std::uint64_t key = 0;
  int width = 0;
  int height = 0;

  bool operator==(const MarkdownImageSlot&) const = default;
};

struct MarkdownSpan {
  std::string_view text;
  float x = 0.0f;
  float width = 0.0f;
  MarkdownFace face = MarkdownFace::Ui;
  MarkdownStyle style = MarkdownStyle::Text;
  editor::SyntaxTokenKind token = editor::SyntaxTokenKind::Plain;
  bool strike = false;
  bool blank = false;
  bool bold = false;
  bool italic = false;
  std::uint32_t link = 0;
};

enum class MarkdownRowKind : std::uint8_t {
  Text,
  CodeActions,
  Code,
  Rule,
  Image,
  TooLarge,
};

struct MarkdownRow {
  float y = 0.0f;
  float height = 0.0f;
  MarkdownRowKind kind = MarkdownRowKind::Text;
  MarkdownFace face = MarkdownFace::Ui;
  std::uint32_t block = 0;
  std::uint32_t first_span = 0;
  std::uint32_t span_count = 0;
  float left = 0.0f;
  float right = 0.0f;
  std::uint8_t quote_depth = 0;
  MarkdownListMarker marker = MarkdownListMarker::None;
  float marker_x = 0.0f;
  std::uint32_t marker_begin = 0;
  std::uint32_t marker_end = 0;
  bool dim = false;
  bool table_header = false;
  bool rule_above = false;
  bool rule_below = false;
  std::uint32_t first_edge = 0;
  std::uint32_t edge_count = 0;
  std::uint32_t image_slot = 0;
  float image_width = 0.0f;
  float image_height = 0.0f;
};

enum class MarkdownCodeActionKind : std::uint8_t {
  None,
  Copy,
  PasteToTerminal,
};

inline constexpr std::string_view kMarkdownCopyCodeLabel = "Copy";
inline constexpr std::string_view kMarkdownPasteCodeLabel = "Paste to terminal";

struct MarkdownCodeAction {
  std::uint32_t block = 0;
  MarkdownCodeActionKind kind = MarkdownCodeActionKind::None;

  bool operator==(const MarkdownCodeAction&) const = default;
};

struct MarkdownLayout {
  std::shared_ptr<const MarkdownDocument> document;
  MarkdownLayoutMetrics metrics;
  std::vector<MarkdownRow> rows;
  std::vector<MarkdownSpan> spans;
  std::vector<float> edges;
  std::vector<std::uint32_t> block_first_row;
  std::vector<MarkdownImageSlot> images;
  std::string marker_text;
  float height = 0.0f;

  std::string_view MarkerText(const MarkdownRow& row) const {
    return std::string_view(marker_text).substr(row.marker_begin, row.marker_end - row.marker_begin);
  }
  std::size_t FirstRowAtOrBelow(float y) const;
  std::optional<float> TopOfSourceLine(std::uint32_t line) const;
  std::optional<float> TopOfBlock(std::uint32_t block) const;
  std::uint32_t LinkAt(float x, float y) const;
};

std::shared_ptr<const MarkdownLayout> LayOutMarkdown(std::shared_ptr<const MarkdownDocument> document,
                                                     const MarkdownLayoutMetrics& metrics,
                                                     std::vector<MarkdownImageSlot> images);

std::shared_ptr<const MarkdownLayout> LayOutTooLargeMarkdown(const MarkdownLayoutMetrics& metrics);

std::string MarkdownHeadingSlug(std::string_view heading);

}
