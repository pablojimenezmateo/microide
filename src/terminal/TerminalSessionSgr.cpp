#include "terminal/TerminalSessionEscapeInternal.h"

#include "terminal/TerminalAnsiColors.h"
#include "terminal/TerminalCsiParser.h"
#include "util/AnsiPalette.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace microide::terminal {

namespace {

std::uint8_t ClampColorComponent(int value) {
  return static_cast<std::uint8_t>(std::clamp(value, 0, 255));
}

std::optional<TerminalColor> ParseExtendedSgrColor(const std::vector<std::vector<int>>& groups,
                                               std::size_t& gi) {
  const std::vector<int>& leading = groups[gi];
  std::vector<int> seq;
  if (leading.size() > 1) {
    seq.assign(leading.begin() + 1, leading.end());
  } else {
    if (gi + 1 >= groups.size()) {
      return std::nullopt;
    }
    const int space = groups[gi + 1].empty() ? 0 : groups[gi + 1].front();
    const std::size_t need = space == 2 ? 3 : space == 5 ? 1 : 0;
    ++gi;
    seq.push_back(space);
    for (std::size_t k = 0; k < need && gi + 1 < groups.size(); ++k) {
      ++gi;
      seq.push_back(groups[gi].empty() ? 0 : groups[gi].front());
    }
  }

  if (seq.empty()) {
    return std::nullopt;
  }
  const int space = seq.front();
  if (space == 5 && seq.size() >= 2) {
    const int index = seq[1];
    return index >= 16 && index <= 255 ? TerminalColor(util::Ansi256Color(index, util::kDarkAnsiPalette))
                                       : TerminalColor::Palette(index >= 0 && index < 16 ? index : 0);
  }
  if (space == 2 && seq.size() >= 4) {
    const std::size_t n = seq.size();
    return util::Rgba8{ClampColorComponent(seq[n - 3]), ClampColorComponent(seq[n - 2]),
                       ClampColorComponent(seq[n - 1]), 0xff};
  }
  return std::nullopt;
}

}

bool detail::ApplySgrParameters(TerminalStyle& style, TerminalColor& underline_color,
                                std::string_view body) {
  const TerminalColor underline_before = underline_color;
  thread_local std::vector<std::vector<int>> groups;
  ParseSgrParametersInto(body, groups);
  for (std::size_t gi = 0; gi < groups.size(); ++gi) {
    const std::vector<int>& group = groups[gi];
    const int code = group.empty() ? 0 : group.front();
    switch (code) {
      case 0:
        style = TerminalStyle{};
        underline_color.reset();
        break;
      case 1:
        style.set(cell_attr::kBold, true);
        if (style.has_basic_foreground()) {
          style.foreground = TerminalColor::Palette(style.basic_foreground_index() + 8);
        }
        break;
      case 2:
        style.set(cell_attr::kDim, true);
        break;
      case 3:
        style.set(cell_attr::kItalic, true);
        break;
      case 4: {
        const int shape = group.size() > 1 ? group[1] : 1;
        style.set(cell_attr::kUnderline, shape != 0 && shape != 2);
        style.set(cell_attr::kDoubleUnderline, shape == 2);
        style.set_underline_variant(shape == 3   ? TerminalUnderlineVariant::Curly
                                    : shape == 4 ? TerminalUnderlineVariant::Dotted
                                    : shape == 5 ? TerminalUnderlineVariant::Dashed
                                                 : TerminalUnderlineVariant::Straight);
        break;
      }
      case 5:
      case 6:
        style.set(cell_attr::kBlink, true);
        break;
      case 7:
        style.set(cell_attr::kInverse, true);
        break;
      case 8:
        style.set(cell_attr::kHidden, true);
        break;
      case 9:
        style.set(cell_attr::kStrikethrough, true);
        break;
      case 21:
        style.set(cell_attr::kDoubleUnderline, true);
        style.set(cell_attr::kUnderline, false);
        style.set_underline_variant(TerminalUnderlineVariant::Straight);
        break;
      case 22:
        style.set(cell_attr::kBold, false);
        style.set(cell_attr::kDim, false);
        if (style.has_basic_foreground()) {
          style.foreground = TerminalColor::Palette(style.basic_foreground_index());
        }
        break;
      case 23:
        style.set(cell_attr::kItalic, false);
        break;
      case 24:
        style.set(cell_attr::kUnderline, false);
        style.set(cell_attr::kDoubleUnderline, false);
        style.set_underline_variant(TerminalUnderlineVariant::Straight);
        break;
      case 25:
        style.set(cell_attr::kBlink, false);
        break;
      case 27:
        style.set(cell_attr::kInverse, false);
        break;
      case 28:
        style.set(cell_attr::kHidden, false);
        break;
      case 29:
        style.set(cell_attr::kStrikethrough, false);
        break;
      case 38:
        if (auto color = ParseExtendedSgrColor(groups, gi)) {
          style.foreground = *color;
          style.clear_basic_foreground();
        }
        break;
      case 39:
        style.foreground.reset();
        style.clear_basic_foreground();
        break;
      case 48:
        if (auto color = ParseExtendedSgrColor(groups, gi)) {
          style.background = *color;
        }
        break;
      case 49:
        style.background.reset();
        break;
      case 58:
        if (auto color = ParseExtendedSgrColor(groups, gi)) {
          underline_color = *color;
        }
        break;
      case 59:
        underline_color.reset();
        break;
      default:
        if (code >= 30 && code <= 37) {
          style.set_basic_foreground(code - 30);
          style.foreground = TerminalColor::Palette(code - 30 + (style.bold() ? 8 : 0));
        } else if (code >= 40 && code <= 47) {
          style.background = TerminalColor::Palette(code - 40);
        } else if (code >= 90 && code <= 97) {
          style.clear_basic_foreground();
          style.foreground = TerminalColor::Palette(code - 90 + 8);
        } else if (code >= 100 && code <= 107) {
          style.background = TerminalColor::Palette(code - 100 + 8);
        }
        break;
    }
  }
  return underline_color != underline_before;
}

}
