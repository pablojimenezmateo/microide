#pragma once

#include <utility>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "editor/RowInsets.h"
#include "util/StringUtil.h"

namespace microide::editor {

struct LayoutLine {
  std::string text;
  std::vector<std::size_t> source_columns;
  std::vector<std::size_t> text_offsets;
  std::size_t visual_columns = 0;
  std::size_t end_source_column = 0;
  std::size_t end_visual_column = 0;
  std::size_t caret_column = 0;
  bool caret_visible = false;
};

struct LineLayoutFacts {
  std::size_t visual_columns = 0;
  bool plain_ascii = false;
  bool known = false;
  bool tab_indented = false;
  std::size_t leading_tabs = 0;
};

class TextLayout {
 public:
  static bool VisualColumnsAreIdentity(std::string_view line);

  static std::size_t VisualColumnForTextColumn(std::string_view line,
                                               std::size_t text_column,
                                               std::size_t tab_size);
  static std::size_t AdvanceVisualColumnsOver(std::size_t visual_column,
                                              std::string_view text,
                                              std::size_t tab_size);
  static std::size_t TextColumnForVisualColumn(std::string_view line,
                                               std::size_t visual_column,
                                               std::size_t tab_size);
  static std::size_t ClampTextColumn(std::string_view line, std::size_t text_column);
  static std::size_t PreviousTextColumn(std::string_view line, std::size_t text_column);
  static std::size_t NextTextColumn(std::string_view line, std::size_t text_column);
  static void BuildVisibleLineInto(std::string_view line,
                                   std::size_t horizontal_scroll,
                                   std::size_t visible_columns,
                                   std::size_t tab_size,
                                   LayoutLine& out,
                                   LineLayoutFacts facts = {});

  struct VisibleLineWindow {
    std::string_view bytes;
    std::size_t start_byte = 0;
    std::size_t line_length = 0;
  };

  static std::size_t ComputeVisibleLineWindowStart(std::size_t horizontal_scroll,
                                                   std::size_t line_length,
                                                   std::size_t plain_prefix_end) {
    if (horizontal_scroll == 0 || line_length == 0) {
      return 0;
    }
    return std::min({horizontal_scroll, line_length, plain_prefix_end});
  }

  static std::size_t VisibleLineWindowBytes(std::size_t start_byte,
                                            std::size_t horizontal_scroll,
                                            std::size_t visible_columns) {
    const std::size_t reach = horizontal_scroll > start_byte ? horizontal_scroll - start_byte : 0;
    return (reach + visible_columns) * 4 + 4;
  }

  [[nodiscard]] static bool BuildVisibleLineWindowInto(const VisibleLineWindow& window,
                                                       std::size_t horizontal_scroll,
                                                       std::size_t visible_columns,
                                                       std::size_t tab_size,
                                                       LayoutLine& out,
                                                       LineLayoutFacts facts);
  static LayoutLine BuildVisibleLine(std::string_view line,
                                     std::size_t horizontal_scroll,
                                     std::size_t visible_columns,
                                     std::size_t tab_size,
                                     LineLayoutFacts facts = {});

  static LineLayoutFacts MeasureLineFacts(std::string_view line, std::size_t tab_size);

  class LineVisualColumnMap {
   public:
    LineVisualColumnMap(std::string_view line, std::size_t tab_size);
    std::size_t VisualColumnFor(std::size_t text_column) const;
    std::size_t LineVisualWidth() const { return line_visual_width_; }

   private:
    std::vector<std::size_t> boundaries_;
    std::vector<std::size_t> visuals_;
    std::size_t line_visual_width_ = 0;
  };

  enum class RowSide : std::uint8_t { kLeft, kOnRow, kRight };

  struct RowColumn {
    RowSide side = RowSide::kOnRow;
    std::size_t visual = 0;

    bool on_row() const { return side == RowSide::kOnRow; }
    bool operator==(const RowColumn&) const = default;
  };

  static constexpr RowColumn PlaceOnRow(std::size_t visual_column,
                                        std::size_t row_visual_start,
                                        std::size_t row_visual_end) {
    if (visual_column < row_visual_start) {
      return RowColumn{RowSide::kLeft, row_visual_start};
    }
    if (visual_column > row_visual_end) {
      return RowColumn{RowSide::kRight, row_visual_end};
    }
    return RowColumn{RowSide::kOnRow, visual_column};
  }

  static RowColumn RowColumnFromLayout(const LayoutLine& layout,
                                       std::size_t row_visual_start,
                                       std::size_t row_visual_end,
                                       std::size_t source_column);

  static RowColumn ResolveRowColumn(const LayoutLine* layout,
                                    const LineVisualColumnMap* visual_map,
                                    std::size_t row_visual_start,
                                    std::size_t row_visual_end,
                                    std::size_t source_column);

  static std::size_t AdvanceVisualColumn(std::size_t visual_column,
                                         char character,
                                         std::size_t tab_size) {
    if (character != '\t') {
      return visual_column + 1;
    }
    const std::size_t safe_tab_size = std::max<std::size_t>(1, tab_size);
    const std::size_t remainder = visual_column % safe_tab_size;
    return visual_column + (remainder == 0 ? safe_tab_size : safe_tab_size - remainder);
  }

  static std::size_t AdvanceVisualColumnAt(std::size_t visual_column,
                                           std::string_view text,
                                           std::size_t offset,
                                           std::size_t tab_size,
                                           std::size_t* next_offset) {
    const unsigned char lead = static_cast<unsigned char>(text[offset]);
    if (lead < 0x80) {
      *next_offset = offset + 1;
      return AdvanceVisualColumn(visual_column, static_cast<char>(lead), tab_size);
    }
    const std::size_t length = util::Utf8SequenceLength(text, offset);
    *next_offset = offset + length;
    return visual_column +
           util::GridCellWidth(util::DecodeUtf8Codepoint(text.substr(offset, length)));
  }

  static constexpr std::size_t kWrappedRowBudget = std::size_t{1} << 22;
  static std::size_t WrapColumnsWithinRowBudget(std::size_t visible_columns, std::size_t content_bytes) {
    return std::max({visible_columns, std::size_t{1}, content_bytes / kWrappedRowBudget});
  }

  template <typename EmitFn>
  static void WrapLineSegments(std::string_view line_text,
                               std::size_t tab_size,
                               std::size_t wrap_columns,
                               EmitFn&& emit) {
    if (line_text.empty()) {
      emit(std::size_t{0}, std::size_t{0}, std::size_t{0});
      return;
    }
    WrapLineSegmentsFrom(line_text, tab_size, wrap_columns, 0,
                         HangingIndentFor(line_text, tab_size, wrap_columns),
                         std::forward<EmitFn>(emit));
  }

  template <typename EmitFn>
  static void WrapLineSegmentsAround(std::string_view line_text,
                                     std::size_t tab_size,
                                     std::size_t wrap_columns,
                                     std::span<const RowInset> insets,
                                     EmitFn&& emit) {
    if (insets.empty()) {
      WrapLineSegments(line_text, tab_size, wrap_columns, std::forward<EmitFn>(emit));
      return;
    }
    const std::size_t hanging_indent = HangingIndentFor(line_text, tab_size, wrap_columns);
    const LineInsets line_insets(insets);
    WrapRowStart row;
    while (WrapOneRowCellByCell(line_text, tab_size, wrap_columns, hanging_indent, line_insets, row, emit)) {
    }
  }

  static std::size_t HangingIndentFor(std::string_view line_text,
                                      std::size_t tab_size,
                                      std::size_t wrap_columns) {
    std::size_t indent_visual = 0;
    for (std::size_t k = 0; k < line_text.size(); ++k) {
      const char ch = line_text[k];
      if (ch != ' ' && ch != '\t') {
        break;
      }
      indent_visual = AdvanceVisualColumn(indent_visual, ch, tab_size);
    }
    return std::min(indent_visual, wrap_columns / 2);
  }

  struct WrapRowStart {
    std::size_t text = 0;
    std::size_t visual = 0;
  };

  template <typename EmitFn>
  static void WrapLineSegmentsFrom(std::string_view tail,
                                   std::size_t tab_size,
                                   std::size_t wrap_columns,
                                   std::size_t visual_base,
                                   std::size_t hanging_indent,
                                   EmitFn&& emit) {
    if (tail.empty()) {
      emit(visual_base, visual_base, visual_base == 0 ? std::size_t{0} : hanging_indent);
      return;
    }
    WrapRowStart row{.text = 0, .visual = visual_base};
    std::size_t one_cell_per_byte_end = 0;
    for (;;) {
      if (one_cell_per_byte_end <= row.text) {
        one_cell_per_byte_end = row.text + util::FirstNonAsciiOrByte(tail.substr(row.text), '\t');
      }
      std::size_t row_indent = 0;
      std::size_t row_cells = 0;
      for (;;) {
        row_indent = row.visual == 0 ? std::size_t{0} : hanging_indent;
        row_cells = wrap_columns - row_indent;
        if (row_cells == 0 || row_cells >= one_cell_per_byte_end - row.text) {
          break;
        }
        const std::size_t last_space = tail.substr(row.text, row_cells).rfind(' ');
        const std::size_t advance = last_space == std::string_view::npos ? row_cells : last_space + 1;
        emit(row.visual, row.visual + advance, row_indent);
        row.text += advance;
        row.visual += advance;
      }
      if (one_cell_per_byte_end == tail.size() && row_cells != 0) {
        emit(row.visual, row.visual + (tail.size() - row.text), row_indent);
        return;
      }
      if (!WrapOneRowCellByCell(tail, tab_size, wrap_columns, hanging_indent, NoInsetsInLine{}, row, emit)) {
        return;
      }
    }
  }

  template <typename Insets, typename EmitFn>
  static bool WrapOneRowCellByCell(std::string_view tail,
                                   std::size_t tab_size,
                                   std::size_t wrap_columns,
                                   std::size_t hanging_indent,
                                   const Insets& insets,
                                   WrapRowStart& row,
                                   EmitFn&& emit) {
    const WrapRowStart start = row;
    const std::size_t row_indent = start.visual == 0 ? std::size_t{0} : hanging_indent;
    const std::size_t row_cells = wrap_columns - row_indent;
    WrapRowStart last_break = start;
    std::size_t visual = start.visual;
    std::size_t i = start.text;
    auto row_insets = insets.RowFrom(start.visual);
    const auto breaks_after_space = [&] {
      return last_break.text > start.text && last_break.visual > start.visual;
    };
    while (i < tail.size()) {
      const char ch = tail[i];
      std::size_t next_i = i;
      const std::size_t next_visual = AdvanceVisualColumnAt(visual, tail, i, tab_size, &next_i);
      if (next_visual > visual && visual > start.visual &&
          util::SaturatingAdd(next_visual - start.visual, row_insets.CellsThrough(visual)) > row_cells) {
        row = breaks_after_space() ? last_break : WrapRowStart{.text = i, .visual = visual};
        emit(start.visual, row.visual, row_indent);
        return true;
      }
      const bool zero_width = next_visual == visual;
      const std::size_t sequence_start = i;
      visual = next_visual;
      i = next_i;
      if (ch == ' ' || ch == '\t') {
        last_break = WrapRowStart{.text = i, .visual = visual};
      } else if (zero_width && last_break.text == sequence_start) {
        last_break.text = i;
      }
    }
    const std::size_t inset_cells = row_insets.CellsThrough(std::numeric_limits<std::size_t>::max());
    if (inset_cells > 0 && util::SaturatingAdd(visual - start.visual, inset_cells) > row_cells &&
        breaks_after_space() && last_break.visual < visual) {
      row = last_break;
      emit(start.visual, row.visual, row_indent);
      return true;
    }
    emit(start.visual, visual, row_indent);
    return false;
  }

  static std::size_t WrapLineRowCount(std::string_view line_text,
                                      std::size_t tab_size,
                                      std::size_t wrap_columns) {
    std::size_t rows = 0;
    WrapLineSegments(line_text, tab_size, wrap_columns,
                     [&rows](std::size_t, std::size_t, std::size_t) { ++rows; });
    return rows;
  }

  struct ByteRange {
    std::size_t start = 0;
    std::size_t end = 0;
    bool empty() const { return start >= end; }
  };

  static ByteRange IdentifierRangeAt(std::string_view line, std::size_t text_column);
};

}
