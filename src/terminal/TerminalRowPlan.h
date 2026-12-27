#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "terminal/TerminalCell.h"
#include "terminal/TerminalSearch.h"
#include "terminal/TerminalSelection.h"
#include "util/AnsiPalette.h"
#include "util/FontStyle.h"
#include "util/Rgba8.h"

namespace microide::terminal {

struct TerminalPaintPalette {
  util::Rgba8 foreground{};
  util::Rgba8 background{};
  util::Rgba8 selection{};
  util::Rgba8 find_match{};
  util::Rgba8 find_current{};
  util::AnsiPalette ansi = util::kDarkAnsiPalette;
  bool reverse_video = false;

  util::Rgba8 base() const { return reverse_video ? foreground : background; }
};

util::Rgba8 InactiveTerminalSelection(util::Rgba8 selection);

struct TerminalCellColors {
  util::Rgba8 foreground{};
  util::Rgba8 background{};
};

TerminalCellColors ResolveTerminalCellColors(const TerminalStyle& style,
                                             const TerminalPaintPalette& palette);

struct TerminalRowEmphasis {
  static constexpr std::size_t kToRowEnd = std::numeric_limits<std::size_t>::max();
  static constexpr std::size_t kNoMatch = std::numeric_limits<std::size_t>::max();

  std::size_t selection_begin = 0;
  std::size_t selection_end = 0;
  bool selection_runs_past_row = false;
  const TerminalSearchMatch* matches = nullptr;
  std::size_t match_count = 0;
  std::size_t current_match = kNoMatch;
};

TerminalRowEmphasis TerminalRowSelectionEmphasis(const std::optional<TerminalSelectionBounds>& selection,
                                                 std::size_t row);


inline constexpr float kTerminalEmphasisMinimumContrast = 4.5f;

inline util::FontStyle FaceOf(const TerminalCell& cell) {
  return util::FontStyleFor(cell.style.bold(), cell.style.italic());
}

struct TerminalRowPaintPlan {
  struct Fill {
    std::size_t begin = 0;
    std::size_t end = 0;
    util::Rgba8 color{};
  };
  struct TextRun {
    std::size_t column = 0;
    std::size_t end = 0;
    util::Rgba8 color{};
    util::FontStyle face = util::FontStyle::Regular;
    std::size_t offset = 0;
    std::size_t length = 0;
  };
  struct Decoration {
    std::size_t begin = 0;
    std::size_t end = 0;
    util::Rgba8 color{};
    util::Rgba8 underline_color{};
    std::uint16_t bits = 0;
    TerminalUnderlineVariant variant = TerminalUnderlineVariant::Straight;
  };

  std::vector<Fill> fills;
  std::vector<TextRun> text_runs;
  std::vector<Decoration> decorations;

  std::string_view RunText(const TextRun& run) const {
    return std::string_view(text).substr(run.offset, run.length);
  }

  std::string text;
  struct Scratch {
    std::vector<TerminalCellColors> cells;
    struct ContrastEntry {
      std::uint64_t key = 0;
      util::Rgba8 result{};
    };
    std::array<ContrastEntry, 64> contrast{};
  } scratch;
};

void PlanTerminalRow(const TerminalLine& line,
                     std::size_t columns,
                     const TerminalRowEmphasis& emphasis,
                     const TerminalPaintPalette& palette,
                     TerminalRowPaintPlan& plan,
                     std::span<const TerminalUnderlineColor> underline_colors = {});

}
