#include "workspace/render/EditorRowUnits.h"

#include "editor/IndentGuides.h"

#include <algorithm>
#include <cstring>
#include <string_view>

#include "editor/PluginDecorationStore.h"
#include "util/Fnv1a.h"

namespace microide::workspace {
namespace {

struct RowRef {
  std::size_t line = 0;
  std::size_t row = 0;
};

std::uint64_t Mix(std::uint64_t hash, std::uint64_t value) { return util::MixHash(hash, value); }
std::uint64_t MixBytes(std::uint64_t hash, const char* data, std::size_t size) {
  return MixRowKeyBytes(hash, data, size);
}

std::uint64_t MixColor(std::uint64_t hash, SDL_Color color) { return Mix(hash, RowKeyColorBits(color)); }

std::uint64_t DiagnosticKeyTag(const editor::PublishedDiagnostic& diagnostic, std::size_t line) {
  const bool fix_mark_here = diagnostic.has_fix && diagnostic.range.start.line == line;
  return 0xD0 + static_cast<std::uint64_t>(diagnostic.severity) + (fix_mark_here ? 0x08 : 0x00);
}

std::uint64_t MixText(std::uint64_t hash, std::string_view text) {
  return MixBytes(Mix(hash, text.size()), text.data(), text.size());
}

}

std::uint64_t LineDecorationKey(std::uint64_t key, const editor::FileDecorations& decorations, std::size_t line) {
  const auto at = static_cast<std::uint32_t>(line);
  key = Mix(key, 0x5701);
  for (const editor::TextStyleDecoration& style : decorations.TextStylesForLine(at)) {
    key = Mix(key, static_cast<std::uint64_t>(style.start_column) << 32 | style.end_column);
    key = Mix(key, RowKeyColorBits(style.foreground) << 32 | RowKeyColorBits(style.background));
    key = Mix(key, RowKeyColorBits(style.line_color) << 8 | style.flags);
  }
  for (const editor::InlineTextDecoration& text : decorations.InlineTextsForLine(at)) {
    key = MixText(Mix(Mix(key, 0x1A11), text.anchor_column), text.text);
    key = MixColor(MixColor(key, text.color), text.background);
  }
  for (const editor::GutterMarkDecoration& mark : decorations.GutterMarksForLine(at)) {
    key = MixColor(Mix(Mix(Mix(key, 0x6A11), static_cast<std::uint64_t>(mark.shape)), mark.priority), mark.color);
  }
  for (const editor::CodeLensDecoration& lens : decorations.CodeLensesForLine(at)) {
    key = MixText(Mix(key, 0xC0DE), lens.text);
  }
  return key;
}

namespace {

std::uint64_t LineContentKey(const editor::TextViewport& viewport, const editor::FileDecorations* decorations,
                             std::size_t line) {
  const std::size_t length = viewport.lines().LineLength(line);
  std::uint64_t key = util::kFnv1aOffsetBasis;
  if (length <= kEditorRowKeyMaxHashedBytes) {
    const std::string_view text = viewport.lines().LineView(line);
    key = MixBytes(key, text.data(), text.size());
  } else {
    key = Mix(Mix(key, length), viewport.content_revision());
  }
  const std::vector<editor::SyntaxTokenKind>& tokens = viewport.HighlightedLineTokens(line);
  key = MixBytes(key, reinterpret_cast<const char*>(tokens.data()), tokens.size() * sizeof(editor::SyntaxTokenKind));
  return decorations != nullptr ? LineDecorationKey(key, *decorations, line) : key;
}

template <typename Fold>
void ForRowsOfLine(std::span<const RowRef> rows, std::size_t line, Fold&& fold) {
  auto it = std::lower_bound(rows.begin(), rows.end(), line,
                             [](const RowRef& ref, std::size_t wanted) { return ref.line < wanted; });
  for (; it != rows.end() && it->line == line; ++it) {
    fold(it->row);
  }
}

template <typename Fold>
void ForRangeLines(std::span<const RowRef> rows, const editor::SelectionRange& range, Fold&& fold) {
  if (rows.empty()) {
    return;
  }
  const bool forward = range.start.line < range.end.line ||
                       (range.start.line == range.end.line && range.start.column <= range.end.column);
  const editor::TextPosition& start = forward ? range.start : range.end;
  const editor::TextPosition& end = forward ? range.end : range.start;
  const std::size_t first = std::max(start.line, rows.front().line);
  const std::size_t last = std::min(end.line, rows.back().line);
  for (std::size_t line = first; line <= last; ++line) {
    const std::uint64_t from = line == start.line ? start.column : 0;
    const std::uint64_t to = line == end.line ? end.column : ~std::uint64_t{0};
    ForRowsOfLine(rows, line, [&](std::size_t row) { fold(row, from, to); });
  }
}

std::uint64_t KeyOfPaneLayout(std::uint64_t pane_key, const editor::EditorViewMetrics& metrics) {
  const auto& [gutter_width, text_x, sticky_band_top_y, first_line_y, line_height, sticky_scroll_rows, visible_rows,
               visible_columns] = metrics;
  return PaintFingerprint()
      .Add(pane_key)
      .Add(gutter_width)
      .Add(text_x)
      .Add(sticky_band_top_y)
      .Add(first_line_y)
      .Add(line_height)
      .Add(sticky_scroll_rows)
      .Add(visible_rows)
      .Add(visible_columns)
      .value();
}

void FoldLineStatesIntoRows(const EditorRowKeyInputs& inputs, std::span<const RowRef> by_line,
                            std::vector<std::uint64_t>& row_keys) {
  const editor::TextViewport& viewport = *inputs.viewport;
  const std::size_t scroll = viewport.scroll_line();
  const std::size_t line_count = viewport.line_count();
  const auto fold_into = [&](std::size_t row, std::uint64_t tag, std::uint64_t a, std::uint64_t b) {
    row_keys[row] = Mix(Mix(Mix(row_keys[row], tag), a), b);
  };

  ForRowsOfLine(by_line, viewport.cursor_line(),
                [&](std::size_t row) { fold_into(row, 0xCA, viewport.cursor_column(), 0); });
  if (inputs.indent_guides && viewport.cursor_line() < line_count) {
    const std::size_t tab_size = viewport.tab_size();
    const std::size_t active_guide = editor::ActiveIndentGuideColumn(
        viewport.lines(), tab_size, viewport.indent_width() == 0 ? 1 : viewport.indent_width(),
        viewport.cursor_line(), editor::LeadingVisualIndent(viewport.lines(), viewport.cursor_line(), tab_size),
        inputs.folds);
    ForRowsOfLine(by_line, viewport.cursor_line(), [&](std::size_t row) { fold_into(row, 0x16, active_guide, 0); });
  }
  if (inputs.caret_drawn) {
    if (viewport.soft_wrap()) {
      const std::size_t visual = viewport.cursor_visual_row();
      if (visual >= scroll && visual - scroll < row_keys.size()) {
        fold_into(visual - scroll, 0xCC, 1, 0);
      }
    } else {
      ForRowsOfLine(by_line, viewport.cursor_line(), [&](std::size_t row) { fold_into(row, 0xCC, 1, 0); });
    }
  }
  if (const auto selection = viewport.selection_range(); selection.has_value()) {
    ForRangeLines(by_line, *selection,
                  [&](std::size_t row, std::uint64_t from, std::uint64_t to) { fold_into(row, 0x5E, from, to); });
  }
  for (const auto& caret : viewport.secondary_caret_range_view()) {
    ForRowsOfLine(by_line, caret.position.line, [&](std::size_t row) {
      fold_into(row, 0xCB, caret.position.column,
                static_cast<std::uint64_t>(caret.wrap_affinity) << 1 | (inputs.caret_drawn ? 1u : 0u));
    });
    if (caret.selection_anchor.has_value()) {
      ForRangeLines(by_line, editor::SelectionRange{.start = *caret.selection_anchor, .end = caret.position},
                    [&](std::size_t row, std::uint64_t from, std::uint64_t to) { fold_into(row, 0x5F, from, to); });
    }
  }
  for (const editor::PublishedDiagnostic& diagnostic : inputs.diagnostics) {
    ForRangeLines(by_line, diagnostic.range, [&](std::size_t row, std::uint64_t, std::uint64_t) {
      if (const auto span = editor::DiagnosticSpanOnLine(diagnostic, by_line[row].line); span.has_value()) {
        fold_into(row, DiagnosticKeyTag(diagnostic, by_line[row].line), span->start_column, span->end_column);
      }
    });
  }
  for (const auto& [line, hash] : inputs.occurrence_lines) {
    ForRowsOfLine(by_line, line, [&](std::size_t row) { fold_into(row, 0x0C, hash, 0); });
  }
  for (const auto& [line, hash] : inputs.extra_line_keys) {
    ForRowsOfLine(by_line, line, [&](std::size_t row) { fold_into(row, 0xE0, hash, 0); });
  }
  for (const editor::BreakpointGutterMark& mark : inputs.breakpoint_marks) {
    const std::uint64_t look = (mark.enabled ? 1u : 0u) | (mark.verified ? 2u : 0u) | (mark.has_condition ? 4u : 0u) |
                               (mark.is_logpoint ? 8u : 0u);
    ForRowsOfLine(by_line, mark.line_index, [&](std::size_t row) { fold_into(row, 0xB9, look, 0); });
  }
  if (inputs.execution_line.has_value()) {
    ForRowsOfLine(by_line, *inputs.execution_line, [&](std::size_t row) { fold_into(row, 0xEC, 0, 0); });
  }
  if (inputs.bracket_pair.has_value()) {
    const editor::BracketMatchPair& pair = *inputs.bracket_pair;
    ForRowsOfLine(by_line, pair.open_line, [&](std::size_t row) { fold_into(row, 0xB0, pair.open_column, 0); });
    ForRowsOfLine(by_line, pair.close_line, [&](std::size_t row) { fold_into(row, 0xB1, pair.close_column, 0); });
  }
  if (inputs.active_search_match.has_value()) {
    ForRangeLines(by_line, *inputs.active_search_match,
                  [&](std::size_t row, std::uint64_t from, std::uint64_t to) { fold_into(row, 0xF1, from, to); });
  }
  if (!inputs.explicit_search_matches.empty() && !by_line.empty()) {
    const std::span<const editor::SelectionRange> matches = inputs.explicit_search_matches;
    const auto first_shown = std::partition_point(matches.begin(), matches.end(), [&](const editor::SelectionRange& m) {
      return m.start.line < by_line.front().line;
    });
    for (auto match = first_shown; match != matches.end() && match->start.line <= by_line.back().line; ++match) {
      ForRangeLines(by_line, *match,
                    [&](std::size_t row, std::uint64_t from, std::uint64_t to) { fold_into(row, 0xF2, from, to); });
    }
  }
  if (inputs.find_scope.has_value()) {
    ForRangeLines(by_line, *inputs.find_scope,
                  [&](std::size_t row, std::uint64_t from, std::uint64_t to) { fold_into(row, 0xF5, from, to); });
  }
  if (inputs.blame != nullptr && inputs.blame->visible) {
    for (const editor::EditorBlameLine& blame : inputs.blame->lines) {
      const std::uint64_t text = util::Fnv1aBytes(util::kFnv1aOffsetBasis, blame.text);
      ForRowsOfLine(by_line, blame.line_index, [&](std::size_t row) { fold_into(row, 0xB7, text, 0); });
    }
  }
}

std::uint64_t StickyBandKey(const EditorRowKeyInputs& inputs, std::uint64_t pane_key) {
  const editor::TextViewport& viewport = *inputs.viewport;
  const std::size_t line_count = viewport.line_count();
  std::uint64_t band = Mix(pane_key, 0x57);
  std::size_t first_sticky = ~std::size_t{0};
  std::size_t last_sticky = 0;
  for (const std::size_t line : inputs.sticky_lines) {
    if (line >= line_count) {
      continue;
    }
    first_sticky = std::min(first_sticky, line);
    last_sticky = std::max(last_sticky, line);
    band = Mix(Mix(band, line), LineContentKey(viewport, inputs.decorations, line));
    band = Mix(band, line == viewport.cursor_line() ? 1u : 2u);
    if (inputs.folds != nullptr && inputs.folds->FoldStartingAt(line).has_value()) {
      band = Mix(band, inputs.folds->IsCollapsedAtOpener(line) ? 3u : 2u);
    }
  }
  for (const editor::PublishedDiagnostic& diagnostic : inputs.diagnostics) {
    if (diagnostic.range.end.line < first_sticky || diagnostic.range.start.line > last_sticky) {
      continue;
    }
    for (const std::size_t line : inputs.sticky_lines) {
      if (const auto span = editor::DiagnosticSpanOnLine(diagnostic, line); span.has_value()) {
        band = Mix(Mix(Mix(Mix(band, line), DiagnosticKeyTag(diagnostic, line)),
                       span->start_column),
                   span->end_column);
      }
    }
  }
  return band;
}

}

void AppendEditorRowUnits(const EditorRowKeyInputs& inputs, std::vector<std::uint64_t>& row_keys,
                          std::vector<DerivedDamage::Unit>& units) {
  row_keys.clear();
  if (inputs.viewport == nullptr) {
    return;
  }
  const editor::TextViewport& viewport = *inputs.viewport;
  const editor::EditorViewMetrics& metrics = inputs.metrics;
  const std::uint64_t pane_key = KeyOfPaneLayout(inputs.pane_key, metrics);
  const std::uint64_t margin_key = KeyOfPaneLayout(inputs.margin_key, metrics);
  thread_local std::vector<RowRef> rows;
  rows.clear();

  const std::size_t scroll = viewport.scroll_line();
  const std::size_t visual_count = viewport.visual_line_count();
  const std::size_t line_count = viewport.line_count();
  viewport.SettleHighlightAfterLastEdit();
  std::uint64_t line_key = 0;
  std::size_t line_key_line = 0;
  bool line_key_valid = false;
  std::size_t fold_mark = 0;
  for (std::size_t row = 0; row < metrics.visible_rows; ++row) {
    const std::size_t visual = scroll + row;
    if (visual >= visual_count) {
      break;
    }
    const auto meta = viewport.WrappedVisualRowLayout(visual);
    if (meta.line_index >= line_count) {
      break;
    }
    std::uint64_t key = Mix(pane_key, meta.line_index);
    key = Mix(key, meta.visual_start);
    key = Mix(key, meta.visual_end);
    key = Mix(key, meta.indent);
    if (!line_key_valid || meta.line_index != line_key_line) {
      line_key = LineContentKey(viewport, inputs.decorations, meta.line_index);
      line_key_line = meta.line_index;
      line_key_valid = true;
    }
    key = Mix(key, line_key);
    while (fold_mark < inputs.fold_marks.size() && inputs.fold_marks[fold_mark].visual_row_index < visual) {
      ++fold_mark;
    }
    if (fold_mark < inputs.fold_marks.size() && inputs.fold_marks[fold_mark].visual_row_index == visual) {
      key = Mix(key, inputs.fold_marks[fold_mark].collapsed ? 3u : 2u);
    }
    row_keys.push_back(key);
    rows.push_back(RowRef{.line = meta.line_index, .row = row});
  }
  FoldLineStatesIntoRows(inputs, rows, row_keys);

  const float pane_bottom = inputs.pane_rect.y + inputs.pane_rect.h;
  const float band_height = metrics.first_line_y - metrics.sticky_band_top_y;
  const bool sticky_band = metrics.sticky_scroll_rows > 0 && band_height > 0.0f;
  const float head_bottom = std::min(sticky_band ? metrics.sticky_band_top_y : metrics.first_line_y, pane_bottom);
  if (head_bottom > inputs.pane_rect.y) {
    units.push_back({SDL_FRect{inputs.pane_rect.x, inputs.pane_rect.y, inputs.pane_rect.w,
                               head_bottom - inputs.pane_rect.y},
                     Mix(margin_key, 0x4EAD)});
  }
  if (sticky_band) {
    units.push_back({SDL_FRect{inputs.pane_rect.x, metrics.sticky_band_top_y, inputs.pane_rect.w, band_height},
                     StickyBandKey(inputs, pane_key)});
  }
  if (inputs.rows_have_gaps) {
    std::uint64_t all = Mix(pane_key, row_keys.size());
    for (const std::uint64_t key : row_keys) {
      all = Mix(all, key);
    }
    units.push_back({SDL_FRect{inputs.pane_rect.x, metrics.first_line_y, inputs.pane_rect.w,
                               std::max(0.0f, pane_bottom - metrics.first_line_y)},
                     all});
    return;
  }
  for (std::size_t row = 0; row < row_keys.size(); ++row) {
    const float top = metrics.first_line_y + static_cast<float>(row) * metrics.line_height;
    const float height = std::min(metrics.line_height, pane_bottom - top);
    units.push_back({SDL_FRect{inputs.pane_rect.x, top, inputs.pane_rect.w, std::max(0.0f, height)}, row_keys[row]});
  }
  const float tail_top = metrics.first_line_y + static_cast<float>(row_keys.size()) * metrics.line_height;
  std::uint64_t tail = Mix(margin_key, 0x7A11);
  if (scroll + row_keys.size() >= visual_count) {
    const std::size_t past_last = rows.empty() ? 0 : rows.back().line + 1;
    for (const auto& [line, hash] : inputs.extra_line_keys) {
      if (line >= past_last) {
        tail = Mix(Mix(Mix(tail, 0xE0), line), hash);
      }
    }
  }
  units.push_back({SDL_FRect{inputs.pane_rect.x, tail_top, inputs.pane_rect.w, std::max(0.0f, pane_bottom - tail_top)},
                   tail});
}

}
