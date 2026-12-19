#include "terminal/TerminalRowPlan.h"

#include <algorithm>
#include <utility>

#include "util/ColorMath.h"

namespace microide::terminal {

namespace {

bool SameColor(util::Rgba8 a, util::Rgba8 b) {
  return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

enum class Emphasis : std::uint8_t { None, FindMatch, FindCurrent, Selection };

std::size_t EmphasisColumn(const TerminalLine& line, std::size_t column) {
  return column > 0 && column < line.cells.size() && line.cells[column].style.wide_trailing()
             ? column - 1
             : column;
}

Emphasis EmphasisAt(const TerminalRowEmphasis& emphasis, std::size_t column) {
  if (column >= emphasis.selection_begin && column < emphasis.selection_end) {
    return Emphasis::Selection;
  }
  for (std::size_t index = 0; index < emphasis.match_count; ++index) {
    const TerminalSearchMatch& match = emphasis.matches[index];
    if (column >= match.column && column < match.column + match.length) {
      return index == emphasis.current_match ? Emphasis::FindCurrent : Emphasis::FindMatch;
    }
  }
  return Emphasis::None;
}

util::Rgba8 WashFor(Emphasis emphasis, const TerminalPaintPalette& palette) {
  switch (emphasis) {
    case Emphasis::Selection:
      return palette.selection;
    case Emphasis::FindMatch:
      return palette.find_match;
    case Emphasis::FindCurrent:
      return palette.find_current;
    case Emphasis::None:
      break;
  }
  return util::Rgba8{0, 0, 0, 0};
}

util::Rgba8 LegibleOn(util::Rgba8 foreground, util::Rgba8 background, TerminalRowPaintPlan::Scratch& scratch) {
  const auto pack = [](util::Rgba8 c) {
    return static_cast<std::uint64_t>(c.r) << 24 | static_cast<std::uint64_t>(c.g) << 16 |
           static_cast<std::uint64_t>(c.b) << 8 | c.a;
  };
  const std::uint64_t key = pack(foreground) << 32 | pack(background);
  auto& entry = scratch.contrast[(key ^ (key >> 29) ^ (key >> 13)) % scratch.contrast.size()];
  if (entry.key != key) {
    entry.key = key;
    entry.result = util::EnsureContrast(foreground, background, kTerminalEmphasisMinimumContrast);
  }
  return entry.result;
}

}

util::Rgba8 InactiveTerminalSelection(util::Rgba8 selection) {
  selection.a = static_cast<std::uint8_t>(selection.a / 2);
  return selection;
}


TerminalCellColors ResolveTerminalCellColors(const TerminalStyle& style,
                                             const TerminalPaintPalette& palette) {
  TerminalCellColors colors{
      .foreground = style.foreground.has_value() ? (style.foreground.Resolve(palette.ansi))
                                                 : palette.foreground,
      .background = style.background.has_value() ? (style.background.Resolve(palette.ansi))
                                                 : palette.background,
  };
  if (style.inverse() != palette.reverse_video) {
    std::swap(colors.foreground, colors.background);
  }
  if (style.dim()) {
    colors.foreground = util::TerminalDim(colors.foreground, colors.background);
  }
  if (style.hidden()) {
    colors.foreground = colors.background;
  }
  return colors;
}

TerminalRowEmphasis TerminalRowSelectionEmphasis(const std::optional<TerminalSelectionBounds>& selection,
                                                 std::size_t row) {
  TerminalRowEmphasis emphasis;
  if (!selection.has_value() || row < selection->start.row || row > selection->end.row) {
    return emphasis;
  }
  emphasis.selection_begin = row == selection->start.row ? selection->start.column : 0;
  emphasis.selection_runs_past_row = row < selection->end.row;
  emphasis.selection_end =
      emphasis.selection_runs_past_row ? TerminalRowEmphasis::kToRowEnd : selection->end.column;
  if (emphasis.selection_end < emphasis.selection_begin) {
    emphasis.selection_end = emphasis.selection_begin;
  }
  return emphasis;
}

void PlanTerminalRow(const TerminalLine& line,
                     std::size_t columns,
                     const TerminalRowEmphasis& emphasis,
                     const TerminalPaintPalette& palette,
                     TerminalRowPaintPlan& plan,
                     std::span<const TerminalUnderlineColor> underline_colors) {
  plan.fills.clear();
  plan.text_runs.clear();
  plan.decorations.clear();
  plan.text.clear();
  const std::size_t visible = std::min(line.cells.size(), columns);
  const util::Rgba8 base = palette.base();

  std::vector<TerminalCellColors>& cells = plan.scratch.cells;
  cells.resize(visible);
  for (std::size_t column = 0; column < visible; ++column) {
    const TerminalStyle& style = line.cells[column].style;
    TerminalCellColors colors = ResolveTerminalCellColors(style, palette);
    const Emphasis kind = EmphasisAt(emphasis, EmphasisColumn(line, column));
    if (kind != Emphasis::None) {
      colors.background = util::CompositeOver(WashFor(kind, palette), colors.background);
      colors.foreground = style.hidden() ? colors.background
                                         : LegibleOn(colors.foreground, colors.background, plan.scratch);
    }
    cells[column] = colors;
  }

  for (std::size_t column = 0; column < visible;) {
    const util::Rgba8 color = cells[column].background;
    std::size_t end = column + 1;
    while (end < visible && SameColor(cells[end].background, color)) {
      ++end;
    }
    if (!SameColor(color, base)) {
      plan.fills.push_back({.begin = column, .end = end, .color = color});
    }
    column = end;
  }
  if (emphasis.selection_runs_past_row) {
    const std::size_t begin = std::max(visible, emphasis.selection_begin);
    if (begin < columns) {
      const util::Rgba8 wash = util::CompositeOver(palette.selection, base);
      if (!plan.fills.empty() && plan.fills.back().end == begin &&
          SameColor(plan.fills.back().color, wash)) {
        plan.fills.back().end = columns;
      } else {
        plan.fills.push_back({.begin = begin, .end = columns, .color = wash});
      }
    }
  }

  const auto is_wide_lead = [&](std::size_t column) {
    return column + 1 < line.cells.size() && line.cells[column + 1].style.wide_trailing();
  };
  const auto is_cut_by_the_last_column = [&](std::size_t column) {
    return is_wide_lead(column) && column + 1 >= visible;
  };
  for (std::size_t column = 0; column < visible;) {
    if (line.cells[column].style.wide_trailing() || is_cut_by_the_last_column(column)) {
      ++column;
      continue;
    }
    const util::Rgba8 color = cells[column].foreground;
    const auto face_of = [&](std::size_t index) {
      const TerminalStyle& style = line.cells[index].style;
      return util::FontStyleFor(style.bold(), style.italic());
    };
    const util::FontStyle face = face_of(column);
    std::size_t end = column + 1;
    if (!is_wide_lead(column)) {
      while (end < visible && !line.cells[end].style.wide_trailing() && !is_wide_lead(end) &&
             SameColor(cells[end].foreground, color) && face_of(end) == face) {
        ++end;
      }
    }
    const std::size_t offset = plan.text.size();
    bool visible_text = false;
    for (std::size_t index = column; index < end; ++index) {
      const std::string_view glyph = line.cells[index].DisplayText();
      if (glyph.empty()) {
        plan.text.push_back(' ');
        continue;
      }
      visible_text = visible_text || glyph != " ";
      plan.text.append(glyph);
    }
    bool blank_after = false;
    while (plan.text.size() > offset && plan.text.back() == ' ') {
      plan.text.pop_back();
      blank_after = true;
    }
    if (!blank_after && end < visible && !line.cells[end].style.wide_trailing()) {
      const std::string_view next = line.cells[end].DisplayText();
      blank_after = next.empty() || next == " ";
    }
    if (blank_after && plan.text.size() > offset &&
        static_cast<unsigned char>(plan.text.back()) >= 0x80 && !is_wide_lead(end - 1)) {
      plan.text.push_back(' ');
    }
    if (visible_text) {
      plan.text_runs.push_back({.column = column,
                                .end = end,
                                .color = color,
                                .face = face,
                                .offset = offset,
                                .length = plan.text.size() - offset});
    } else {
      plan.text.resize(offset);
    }
    column = end;
  }

  constexpr std::uint16_t kUnderlines =
      cell_attr::kUnderline | cell_attr::kDoubleUnderline;
  constexpr std::uint16_t kDecorationMask = kUnderlines | cell_attr::kStrikethrough;
  const auto stroke_at = [&](std::size_t column) {
    const TerminalCell& cell = line.cells[column];
    const auto bits = static_cast<std::uint16_t>(cell.style.attrs & kDecorationMask);
    TerminalRowPaintPlan::Decoration stroke{.bits = bits};
    if (bits == 0) {
      return stroke;
    }
    stroke.color = cells[column].foreground;
    stroke.underline_color = stroke.color;
    if ((bits & kUnderlines) != 0) {
      if ((bits & cell_attr::kUnderline) != 0) {
        stroke.variant = cell.style.underline_variant();
      }
      if (const TerminalColor color = FindUnderlineColor(underline_colors, cell.extra);
          color.has_value() && !cell.style.hidden()) {
        stroke.underline_color = (color.Resolve(palette.ansi));
      }
    }
    return stroke;
  };
  for (std::size_t column = 0; column < visible;) {
    TerminalRowPaintPlan::Decoration stroke = stroke_at(column);
    if (stroke.bits == 0) {
      ++column;
      continue;
    }
    std::size_t end = column + 1;
    while (end < visible) {
      const TerminalRowPaintPlan::Decoration next = stroke_at(end);
      if (next.bits != stroke.bits || next.variant != stroke.variant ||
          !SameColor(next.color, stroke.color) || !SameColor(next.underline_color, stroke.underline_color)) {
        break;
      }
      ++end;
    }
    stroke.begin = column;
    stroke.end = end;
    plan.decorations.push_back(stroke);
    column = end;
  }
}

}
