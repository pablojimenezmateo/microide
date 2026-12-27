#include "workspace/markdown/MarkdownLayout.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <utility>

#include "util/StringUtil.h"

namespace microide::workspace {
namespace {

constexpr std::size_t kTabCells = 4;

std::size_t CellsAt(std::string_view text, std::size_t at, std::size_t* next) {
  if (text[at] == '\t') {
    *next = at + 1;
    return kTabCells;
  }
  const std::size_t length = std::max<std::size_t>(1, util::Utf8SequenceLength(text, at));
  *next = std::min(text.size(), at + length);
  return util::GridCellWidth(util::DecodeUtf8Codepoint(text.substr(at, *next - at)));
}

std::size_t CellCount(std::string_view text) {
  std::size_t cells = 0;
  for (std::size_t at = 0; at < text.size();) {
    cells += CellsAt(text, at, &at);
  }
  return cells;
}

std::size_t FirstCodepointBytes(std::string_view text) {
  std::size_t next = 0;
  (void)CellsAt(text, 0, &next);
  return next;
}

std::size_t PrefixBytesForCells(std::string_view text, std::size_t cells) {
  std::size_t taken = 0;
  std::size_t at = 0;
  while (at < text.size()) {
    std::size_t next = at;
    const std::size_t width = CellsAt(text, at, &next);
    if (taken + width > cells) {
      return at;
    }
    taken += width;
    at = next;
  }
  return at;
}

bool IsBlankChar(char c) { return c == ' ' || c == '\t'; }

bool IsBold(MarkdownStyle style, bool heading) {
  return heading || style == MarkdownStyle::Strong || style == MarkdownStyle::StrongEmphasis;
}

bool IsItalic(MarkdownStyle style) {
  return style == MarkdownStyle::Emphasis || style == MarkdownStyle::StrongEmphasis;
}

MarkdownFace RunFace(MarkdownStyle style, MarkdownFace base) {
  return style == MarkdownStyle::Code || style == MarkdownStyle::CodeBlock ? MarkdownFace::Code : base;
}

struct Wrapped {
  std::vector<MarkdownSpan> spans;
  std::vector<std::uint32_t> row_ends;
  std::vector<float> row_heights;

  void Clear() {
    spans.clear();
    row_ends.clear();
    row_heights.clear();
  }
  std::size_t RowCount() const { return row_ends.size(); }
  std::uint32_t RowBegin(std::size_t row) const { return row == 0 ? 0 : row_ends[row - 1]; }
};

class LineWrapper {
 public:
  explicit LineWrapper(const MarkdownLayoutMetrics& metrics) : metrics_(metrics) {}

  void Pieces(const MarkdownText& text, const MarkdownLine& line, MarkdownFace base, bool heading) {
    pieces_.clear();
    base_ = base;
    heading_ = heading;
    for (std::uint32_t r = line.first_run; r < line.first_run + line.run_count; ++r) {
      const MarkdownRun& run = text.runs[r];
      AddPieces(text.RunText(run), run.style, run.token, run.strike, run.link);
    }
  }

  void PiecesOfText(std::string_view text, MarkdownFace base, std::uint32_t link) {
    pieces_.clear();
    base_ = base;
    heading_ = false;
    AddPieces(text, MarkdownStyle::Text, editor::SyntaxTokenKind::Plain, false, link);
  }

  float NaturalWidth() const {
    float width = 0.0f;
    for (const MarkdownSpan& piece : pieces_) {
      width += piece.width;
    }
    return width;
  }

  void Wrap(float width, Wrapped& out) {
    out.Clear();
    width = std::max(width, metrics_.Face(base_).cell);
    x_ = 0.0f;
    height_ = 0.0f;
    out_ = &out;
    for (std::size_t i = 0; i < pieces_.size();) {
      if (pieces_[i].blank) {
        const MarkdownSpan& blank = pieces_[i];
        ++i;
        if (x_ == 0.0f && !out.row_ends.empty()) {
          continue;
        }
        if (x_ + blank.width > width) {
          NewRow();
          continue;
        }
        Place(blank);
        continue;
      }
      std::size_t end = i;
      float word = 0.0f;
      while (end < pieces_.size() && !pieces_[end].blank) {
        word += pieces_[end].width;
        ++end;
      }
      if (x_ > 0.0f && x_ + word > width) {
        NewRow();
      }
      for (; i < end; ++i) {
        if (word <= width) {
          Place(pieces_[i]);
        } else {
          PlaceBroken(pieces_[i], width);
        }
      }
    }
    NewRow();
    out_ = nullptr;
  }

 private:
  void AddPieces(std::string_view text, MarkdownStyle style, editor::SyntaxTokenKind token, bool strike,
                 std::uint32_t link) {
    const MarkdownFace face = RunFace(style, base_);
    const bool bold = IsBold(style, heading_);
    const bool italic = IsItalic(style);
    const float cell = metrics_.Face(face).Cell(bold, italic);
    std::size_t at = 0;
    while (at < text.size()) {
      const bool blank = IsBlankChar(text[at]);
      std::size_t end = at;
      while (end < text.size() && IsBlankChar(text[end]) == blank) {
        ++end;
      }
      const std::string_view segment = text.substr(at, end - at);
      pieces_.push_back(MarkdownSpan{.text = segment,
                                     .width = static_cast<float>(CellCount(segment)) * cell,
                                     .face = face,
                                     .style = style,
                                     .token = token,
                                     .strike = strike,
                                     .blank = blank,
                                     .bold = bold,
                                     .italic = italic,
                                     .link = link});
      at = end;
    }
  }

  void Place(const MarkdownSpan& piece) {
    MarkdownSpan placed = piece;
    placed.x = x_;
    out_->spans.push_back(placed);
    x_ += piece.width;
    height_ = std::max(height_, metrics_.Face(piece.face).line);
  }

  void PlaceBroken(const MarkdownSpan& piece, float width) {
    const float cell = metrics_.Face(piece.face).Cell(piece.bold, piece.italic);
    std::string_view rest = piece.text;
    while (!rest.empty()) {
      const float room = std::max(0.0f, width - x_);
      auto fit = static_cast<std::size_t>(std::floor(room / cell + 1e-4f));
      if (fit == 0) {
        if (x_ > 0.0f) {
          NewRow();
          continue;
        }
        fit = 1;
      }
      std::size_t bytes = PrefixBytesForCells(rest, fit);
      if (bytes == 0) {
        if (x_ > 0.0f) {
          NewRow();
          continue;
        }
        bytes = FirstCodepointBytes(rest);
      }
      MarkdownSpan part = piece;
      part.text = rest.substr(0, bytes);
      part.width = static_cast<float>(CellCount(part.text)) * cell;
      Place(part);
      rest.remove_prefix(bytes);
      if (!rest.empty()) {
        NewRow();
      }
    }
  }

  void NewRow() {
    out_->row_ends.push_back(static_cast<std::uint32_t>(out_->spans.size()));
    out_->row_heights.push_back(height_ > 0.0f ? height_ : metrics_.Face(base_).line);
    x_ = 0.0f;
    height_ = 0.0f;
  }

  const MarkdownLayoutMetrics& metrics_;
  std::vector<MarkdownSpan> pieces_;
  bool heading_ = false;
  MarkdownFace base_ = MarkdownFace::Ui;
  Wrapped* out_ = nullptr;
  float x_ = 0.0f;
  float height_ = 0.0f;
};

std::vector<float> ShareColumns(const std::vector<float>& natural, float available, float minimum) {
  float total = 0.0f;
  for (const float width : natural) {
    total += width;
  }
  if (total <= available) {
    return natural;
  }
  std::vector<float> sorted = natural;
  std::sort(sorted.begin(), sorted.end());
  float cap = available / static_cast<float>(natural.size());
  float remaining = available;
  std::size_t left = sorted.size();
  for (const float width : sorted) {
    const float share = remaining / static_cast<float>(left);
    if (width > share) {
      cap = share;
      break;
    }
    remaining -= width;
    --left;
  }
  std::vector<float> widths;
  widths.reserve(natural.size());
  for (const float width : natural) {
    widths.push_back(std::max(minimum, std::floor(std::min(width, cap) / minimum) * minimum));
  }
  return widths;
}

class Builder {
 public:
  explicit Builder(MarkdownLayout& layout) : layout_(layout), doc_(*layout.document), metrics_(layout.metrics), wrapper_(metrics_) {}

  void Build() {
    layout_.block_first_row.assign(doc_.blocks.size(), 0);
    for (std::uint32_t b = 0; b < doc_.blocks.size(); ++b) {
      const MarkdownBlock& block = doc_.blocks[b];
      if (b > 0) {
        const MarkdownBlock& previous = doc_.blocks[b - 1];
        const bool in_list = block.list_depth > 0 && previous.list_depth > 0;
        y_ += in_list ? metrics_.item_gap : metrics_.block_gap;
      }
      layout_.block_first_row[b] = static_cast<std::uint32_t>(layout_.rows.size());
      block_ = b;
      marker_pending_ = block.marker != MarkdownListMarker::None;
      left_ = static_cast<float>(block.quote_depth) * metrics_.quote_indent +
              static_cast<float>(block.list_depth) * metrics_.list_indent;
      LayOutBlock(block);
    }
    layout_.height = y_;
  }

 private:
  float ContentWidth() const { return std::max(0.0f, metrics_.width - left_); }

  MarkdownRow& PushRow(MarkdownRowKind kind, MarkdownFace face, float height) {
    MarkdownRow row{.y = y_,
                    .height = height,
                    .kind = kind,
                    .face = face,
                    .block = block_,
                    .first_span = static_cast<std::uint32_t>(layout_.spans.size()),
                    .left = left_,
                    .right = metrics_.width,
                    .quote_depth = doc_.blocks[block_].quote_depth};
    if (marker_pending_) {
      const MarkdownBlock& block = doc_.blocks[block_];
      row.marker = block.marker;
      row.marker_x = left_ - metrics_.list_indent;
      if (block.marker == MarkdownListMarker::Ordered) {
        row.marker_begin = static_cast<std::uint32_t>(layout_.marker_text.size());
        layout_.marker_text.append(std::to_string(block.ordinal)).push_back('.');
        row.marker_end = static_cast<std::uint32_t>(layout_.marker_text.size());
      }
      marker_pending_ = false;
    }
    y_ += height;
    layout_.rows.push_back(row);
    return layout_.rows.back();
  }

  void EmitWrapped(const Wrapped& wrapped, MarkdownRowKind kind, MarkdownFace face, float x_offset) {
    for (std::size_t r = 0; r < wrapped.RowCount(); ++r) {
      MarkdownRow& row = PushRow(kind, face, wrapped.row_heights[r]);
      for (std::uint32_t s = wrapped.RowBegin(r); s < wrapped.row_ends[r]; ++s) {
        MarkdownSpan span = wrapped.spans[s];
        span.x += left_ + x_offset;
        layout_.spans.push_back(span);
      }
      row.span_count = static_cast<std::uint32_t>(layout_.spans.size()) - row.first_span;
    }
  }

  void LayOutLines(const MarkdownBlock& block, MarkdownFace face) {
    for (std::uint32_t l = 0; l < block.line_count; ++l) {
      wrapper_.Pieces(doc_.text, doc_.text.lines[block.first_line + l], face,
                      block.kind == MarkdownBlockKind::Heading);
      wrapper_.Wrap(ContentWidth(), wrapped_);
      EmitWrapped(wrapped_, MarkdownRowKind::Text, face, 0.0f);
    }
    if (block.line_count == 0) {
      PushRow(MarkdownRowKind::Text, face, metrics_.Face(face).line);
    }
  }

  void LayOutCode(const MarkdownBlock& block) {
    const float inner = std::max(0.0f, ContentWidth() - 2.0f * metrics_.code_pad);
    const std::size_t first = layout_.rows.size();
    if (block.kind == MarkdownBlockKind::Code) {
      PushRow(MarkdownRowKind::CodeActions, MarkdownFace::Ui, metrics_.ui.line);
    }
    for (std::uint32_t l = 0; l < block.line_count; ++l) {
      wrapper_.Pieces(doc_.text, doc_.text.lines[block.first_line + l], MarkdownFace::Code, false);
      wrapper_.Wrap(inner, wrapped_);
      EmitWrapped(wrapped_, MarkdownRowKind::Code, MarkdownFace::Code, metrics_.code_pad);
    }
    if (block.line_count == 0) {
      PushRow(MarkdownRowKind::Code, MarkdownFace::Code, metrics_.code.line);
    }
    for (std::size_t r = first; r < layout_.rows.size(); ++r) {
      layout_.rows[r].dim = block.kind == MarkdownBlockKind::FrontMatter;
    }
  }

  void LayOutTable(const MarkdownBlock& block) {
    const std::uint32_t columns = block.columns;
    const std::uint32_t table_rows = block.line_count / columns;
    const float minimum = metrics_.ui.cell;
    std::vector<float> natural(columns, minimum);
    for (std::uint32_t r = 0; r < table_rows; ++r) {
      for (std::uint32_t c = 0; c < columns; ++c) {
        wrapper_.Pieces(doc_.text, doc_.text.lines[block.first_line + r * columns + c], MarkdownFace::Ui, false);
        natural[c] = std::max(natural[c], std::ceil(wrapper_.NaturalWidth()));
      }
    }
    const float chrome = static_cast<float>(columns) * 2.0f * metrics_.cell_pad +
                         static_cast<float>(columns + 1) * metrics_.edge;
    const std::vector<float> widths = ShareColumns(natural, std::max(0.0f, ContentWidth() - chrome), minimum);
    const auto first_edge = static_cast<std::uint32_t>(layout_.edges.size());
    float edge = left_;
    layout_.edges.push_back(edge);
    for (const float width : widths) {
      edge += width + 2.0f * metrics_.cell_pad + metrics_.edge;
      layout_.edges.push_back(edge);
    }
    std::vector<Wrapped> cells(columns);
    for (std::uint32_t r = 0; r < table_rows; ++r) {
      std::size_t visual = 1;
      for (std::uint32_t c = 0; c < columns; ++c) {
        wrapper_.Pieces(doc_.text, doc_.text.lines[block.first_line + r * columns + c], MarkdownFace::Ui, false);
        wrapper_.Wrap(widths[c], cells[c]);
        visual = std::max(visual, cells[c].RowCount());
      }
      for (std::size_t v = 0; v < visual; ++v) {
        float tallest = metrics_.ui.line;
        for (std::uint32_t c = 0; c < columns; ++c) {
          if (v < cells[c].RowCount()) {
            tallest = std::max(tallest, cells[c].row_heights[v]);
          }
        }
        MarkdownRow& row = PushRow(MarkdownRowKind::Text, MarkdownFace::Ui, tallest);
        row.table_header = r == 0;
        row.rule_above = r == 0 && v == 0;
        row.rule_below = v + 1 == visual;
        row.first_edge = first_edge;
        row.edge_count = columns + 1;
        row.right = edge;
        for (std::uint32_t c = 0; c < columns; ++c) {
          if (v >= cells[c].RowCount()) {
            continue;
          }
          float used = 0.0f;
          for (std::uint32_t s = cells[c].RowBegin(v); s < cells[c].row_ends[v]; ++s) {
            used = std::max(used, cells[c].spans[s].x + cells[c].spans[s].width);
          }
          const MarkdownAlign align = doc_.alignments[block.first_align + c];
          float offset = 0.0f;
          if (align == MarkdownAlign::Right) {
            offset = widths[c] - used;
          } else if (align == MarkdownAlign::Center) {
            offset = std::floor((widths[c] - used) / (2.0f * metrics_.ui.cell)) * metrics_.ui.cell;
          }
          const float x = layout_.edges[first_edge + c] + metrics_.edge + metrics_.cell_pad + offset;
          for (std::uint32_t s = cells[c].RowBegin(v); s < cells[c].row_ends[v]; ++s) {
            MarkdownSpan span = cells[c].spans[s];
            span.x += x;
            layout_.spans.push_back(span);
          }
        }
        layout_.rows.back().span_count =
            static_cast<std::uint32_t>(layout_.spans.size()) - layout_.rows.back().first_span;
      }
    }
  }

  void LayOutImage(const MarkdownBlock& block) {
    const MarkdownImageSlot* slot = nullptr;
    std::uint32_t slot_index = 0;
    for (std::uint32_t i = 0; i < layout_.images.size(); ++i) {
      if (layout_.images[i].link == block.image) {
        slot = &layout_.images[i];
        slot_index = i;
        break;
      }
    }
    if (slot != nullptr && slot->state == MarkdownImageState::Ready && slot->width > 0 && slot->height > 0) {
      const float width = std::min(ContentWidth(), static_cast<float>(slot->width));
      const float height = std::round(width * static_cast<float>(slot->height) / static_cast<float>(slot->width));
      AltTextPieces(block);
      wrapper_.Wrap(width, wrapped_);
      MarkdownRow& row = PushRow(MarkdownRowKind::Image, MarkdownFace::Ui, std::max(height, 1.0f));
      row.image_slot = slot_index;
      row.image_width = width;
      row.image_height = height;
      const bool holds_a_line = wrapped_.RowCount() > 0 && wrapped_.row_heights[0] <= row.height;
      for (std::uint32_t s = 0; s < (holds_a_line ? wrapped_.row_ends[0] : 0); ++s) {
        MarkdownSpan span = wrapped_.spans[s];
        span.x += left_;
        layout_.spans.push_back(span);
      }
      layout_.rows.back().span_count = static_cast<std::uint32_t>(layout_.spans.size()) - layout_.rows.back().first_span;
      return;
    }
    if (HasAltText(block)) {
      LayOutLines(block, MarkdownFace::Ui);
      return;
    }
    AltTextPieces(block);
    wrapper_.Wrap(ContentWidth(), wrapped_);
    EmitWrapped(wrapped_, MarkdownRowKind::Text, MarkdownFace::Ui, 0.0f);
  }

  bool HasAltText(const MarkdownBlock& block) const {
    return block.line_count > 0 && doc_.text.lines[block.first_line].run_count > 0;
  }

  void AltTextPieces(const MarkdownBlock& block) {
    if (HasAltText(block)) {
      wrapper_.Pieces(doc_.text, doc_.text.lines[block.first_line], MarkdownFace::Ui, false);
    } else {
      wrapper_.PiecesOfText(doc_.text.Destination(block.image), MarkdownFace::Ui, block.image);
    }
  }

  void LayOutBlock(const MarkdownBlock& block) {
    switch (block.kind) {
      case MarkdownBlockKind::Paragraph:
        LayOutLines(block, MarkdownFace::Ui);
        return;
      case MarkdownBlockKind::Heading:
        LayOutLines(block, block.heading_level == 1   ? MarkdownFace::Heading1
                           : block.heading_level == 2 ? MarkdownFace::Heading2
                                                      : MarkdownFace::Ui);
        return;
      case MarkdownBlockKind::Code:
      case MarkdownBlockKind::FrontMatter:
        LayOutCode(block);
        return;
      case MarkdownBlockKind::Rule:
        PushRow(MarkdownRowKind::Rule, MarkdownFace::Ui, metrics_.ui.line);
        return;
      case MarkdownBlockKind::Table:
        LayOutTable(block);
        return;
      case MarkdownBlockKind::Image:
        LayOutImage(block);
        return;
    }
  }

  MarkdownLayout& layout_;
  const MarkdownDocument& doc_;
  const MarkdownLayoutMetrics& metrics_;
  LineWrapper wrapper_;
  Wrapped wrapped_;
  float y_ = 0.0f;
  float left_ = 0.0f;
  std::uint32_t block_ = 0;
  bool marker_pending_ = false;
};

}

float MarkdownFaceMetrics::Cell(bool bold, bool italic) const {
  const float styled = bold ? (italic ? bold_italic_cell : bold_cell) : (italic ? italic_cell : cell);
  return styled > 0.0f ? styled : cell;
}

bool MarkdownLayoutMetrics::SameFacesAs(const MarkdownLayoutMetrics& other) const {
  MarkdownLayoutMetrics at_other_width = *this;
  at_other_width.width = other.width;
  return at_other_width == other;
}

const MarkdownFaceMetrics& MarkdownLayoutMetrics::Face(MarkdownFace face) const {
  switch (face) {
    case MarkdownFace::Ui:
      return ui;
    case MarkdownFace::Code:
      return code;
    case MarkdownFace::Heading1:
      return heading1;
    case MarkdownFace::Heading2:
      return heading2;
  }
  return ui;
}

std::size_t MarkdownLayout::FirstRowAtOrBelow(float y) const {
  const auto found =
      std::partition_point(rows.begin(), rows.end(), [y](const MarkdownRow& row) { return row.y + row.height <= y; });
  return static_cast<std::size_t>(found - rows.begin());
}

std::optional<float> MarkdownLayout::TopOfBlock(std::uint32_t block) const {
  if (block >= block_first_row.size() || block_first_row[block] >= rows.size()) {
    return std::nullopt;
  }
  return rows[block_first_row[block]].y;
}

std::optional<float> MarkdownLayout::TopOfSourceLine(std::uint32_t line) const {
  if (document == nullptr || document->blocks.empty()) {
    return std::nullopt;
  }
  const std::vector<MarkdownBlock>& blocks = document->blocks;
  const auto after = std::partition_point(blocks.begin(), blocks.end(),
                                          [line](const MarkdownBlock& block) { return block.source_first <= line; });
  if (after == blocks.begin()) {
    return TopOfBlock(0);
  }
  return TopOfBlock(static_cast<std::uint32_t>(after - blocks.begin() - 1));
}

std::uint32_t MarkdownLayout::LinkAt(float x, float y) const {
  const std::size_t index = FirstRowAtOrBelow(y);
  if (index >= rows.size() || rows[index].y > y) {
    return 0;
  }
  const MarkdownRow& row = rows[index];
  for (std::uint32_t s = row.first_span; s < row.first_span + row.span_count; ++s) {
    const MarkdownSpan& span = spans[s];
    if (span.link != 0 && x >= span.x && x < span.x + span.width) {
      return span.link;
    }
  }
  return 0;
}

std::shared_ptr<const MarkdownLayout> LayOutMarkdown(std::shared_ptr<const MarkdownDocument> document,
                                                     const MarkdownLayoutMetrics& metrics,
                                                     std::vector<MarkdownImageSlot> images) {
  auto layout = std::make_shared<MarkdownLayout>();
  layout->document = std::move(document);
  layout->metrics = metrics;
  layout->images = std::move(images);
  if (layout->document != nullptr) {
    Builder(*layout).Build();
  }
  return layout;
}

std::shared_ptr<const MarkdownLayout> LayOutTooLargeMarkdown(const MarkdownLayoutMetrics& metrics) {
  auto layout = std::make_shared<MarkdownLayout>();
  layout->metrics = metrics;
  layout->rows.push_back(MarkdownRow{.height = metrics.ui.line, .kind = MarkdownRowKind::TooLarge, .right = metrics.width});
  layout->height = metrics.ui.line;
  return layout;
}

std::string MarkdownHeadingSlug(std::string_view heading) {
  std::string slug;
  slug.reserve(heading.size());
  for (const char c : util::Utf8CaseFold(heading)) {
    const auto byte = static_cast<unsigned char>(c);
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || byte >= 0x80) {
      slug.push_back(c);
    } else if (c == ' ') {
      slug.push_back('-');
    }
  }
  return slug;
}

}
