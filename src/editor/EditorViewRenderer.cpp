#include "editor/EditorViewRenderer.h"

#include "editor/WrappedCaretRow.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <string>

#include "editor/DecoratedTextGridRenderer.h"
#include "editor/BreakpointRender.h"
#include "editor/DiagnosticsRender.h"
#include "editor/ExecutionLineRender.h"
#include "editor/GutterMetrics.h"
#include "editor/RowDecorationBuilder.h"
#include "editor/WelcomeView.h"
#include "render/SurfacePrimitives.h"
#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"
#include "util/StringUtil.h"
#include "workspace/WorkspaceUiText.h"

namespace microide::editor {

namespace {

void AppendSelectionFills(const std::optional<SelectionRange>& primary,
                          std::span<const TextViewportUndoHistory::SecondaryCaret> secondary_carets,
                          std::size_t line_index, std::size_t line_length, SDL_Color color,
                          std::vector<RowFillSpan>& fills) {
  const auto append = [&](const SelectionRange& range) {
    if (line_index < range.start.line || line_index > range.end.line) {
      return;
    }
    fills.push_back(RowFillSpan{
        .start_column = line_index == range.start.line ? range.start.column : 0,
        .end_column = line_index == range.end.line ? range.end.column : line_length,
        .color = color,
        .geometry = RowFillSpan::Geometry::kRange,
    });
  };
  if (primary.has_value()) {
    append(*primary);
  }
  const auto selected_by = [](const TextViewportUndoHistory::SecondaryCaret& caret) {
    return OrderedRange(SelectionRange{caret.selection_anchor.value_or(caret.position), caret.position});
  };
  for (auto caret = std::partition_point(
           secondary_carets.begin(), secondary_carets.end(),
           [&](const auto& before) { return selected_by(before).end.line < line_index; });
       caret != secondary_carets.end() && selected_by(*caret).start.line <= line_index; ++caret) {
    append(selected_by(*caret));
  }
}

const DecoratedTextGridRenderer kDecoratedRowRenderer;

template <typename RowCanShowSpan>
std::optional<SDL_Color> AppendExplicitMatchFills(std::span<const SelectionRange> matches,
                                                  const std::optional<SelectionRange>& active_match,
                                                  const render::Theme& theme, std::size_t line_index,
                                                  std::size_t line_length, const RowCanShowSpan& row_can_show_span,
                                                  std::vector<RowFillSpan>& fills) {
  const auto color_of = [&](const SelectionRange& match) {
    const bool is_active = active_match.has_value() && active_match->start.line == match.start.line &&
                           active_match->start.column == match.start.column;
    return is_active ? theme.search_match_active : theme.search_match;
  };
  const auto first = std::partition_point(
      matches.begin(), matches.end(), [&](const SelectionRange& match) { return match.start.line < line_index; });
  const auto past = std::partition_point(
      first, matches.end(), [&](const SelectionRange& match) { return match.start.line == line_index; });
  const auto starts_past_row = [&](const SelectionRange& match) {
    return !row_can_show_span(match.start.column, std::numeric_limits<std::size_t>::max());
  };
  for (auto match = first; match != past && !starts_past_row(*match); ++match) {
    const std::size_t content_end = std::min(match->end.column, line_length);
    if (content_end > match->start.column && row_can_show_span(match->start.column, content_end)) {
      fills.push_back(RowFillSpan{
          .start_column = match->start.column,
          .end_column = content_end,
          .color = color_of(*match),
          .geometry = RowFillSpan::Geometry::kRange,
      });
    }
  }
  if (first == past || std::prev(past)->end.column <= line_length) {
    return std::nullopt;
  }
  return color_of(*std::prev(past));
}

SDL_FRect MakeRowBackgroundRect(const SDL_FRect& rect, float y, float line_height) {
  return SDL_FRect{rect.x + 1.0f, y - 1.0f, rect.w - 2.0f, line_height};
}

bool IsLogicalLineHead(bool soft_wrap, std::size_t visual_start) {
  return !soft_wrap || visual_start == 0;
}

float ComputeGutterWidth(const render::TextRenderer& text_renderer, std::size_t line_count,
                         bool show_line_numbers) {
  if (!show_line_numbers) {
    return kGutterLineNumberInset + kGutterFoldColumnWidth;
  }
  char buf[20];
  const auto [end, _] = std::to_chars(buf, buf + sizeof(buf), std::max<std::size_t>(1, line_count));
  const float digits_width = text_renderer.MeasureWidth(std::string_view{buf, end});
  return std::max(56.0f,
                  kGutterLineNumberInset + digits_width + kGutterFoldGap +
                      kGutterFoldColumnWidth);
}

}

void DrawWelcomeView(SDL_Renderer* renderer,
                     const render::TextRenderer& text_renderer,
                     const render::Theme& theme,
                     const SDL_FRect& rect,
                     const WelcomeViewModel& model) {
  constexpr float kChordGap = 16.0f;
  const float line_height = text_renderer.LineHeight();
  const WelcomeLayout layout = ComputeWelcomeLayout(rect, model, line_height);
  const auto draw_line = [&](const std::optional<float>& y, SDL_Color color, std::string_view text) {
    if (y.has_value()) {
      text_renderer.DrawString(renderer, layout.x, *y, color,
                               text_renderer.TruncateToWidthEphemeralView(text, layout.width));
    }
  };
  draw_line(layout.title_y, theme.chrome_text, model.title);
  if (layout.detail_y.has_value()) {
    const std::string_view facts = std::string_view(model.detail).substr(model.detail_path_length);
    const float path_room = layout.width - text_renderer.MeasureWidth(facts);
    if (text_renderer.MeasureWidth(model.detail) <= layout.width || model.detail_path_length == 0 || path_room <= 0.0f) {
      draw_line(layout.detail_y, theme.text_muted, model.detail);
    } else {
      const std::string_view path = text_renderer.TruncateMiddleEphemeralView(
          std::string_view(model.detail).substr(0, model.detail_path_length), path_room);
      text_renderer.DrawString(renderer, layout.x, *layout.detail_y, theme.text_muted, path);
      text_renderer.DrawString(renderer, layout.x + text_renderer.MeasureWidth(path), *layout.detail_y,
                               theme.text_muted, facts);
    }
  }
  draw_line(layout.start_heading_y, theme.text_muted, model.start_heading);
  draw_line(layout.recent_heading_y, theme.text_muted, model.recent_heading);

  const auto draw_pair = [&](const SDL_FRect& row, std::string_view lead, std::string_view trail) {
    const float y = row.y + std::floor(std::max(0.0f, row.h - line_height) * 0.5f);
    const std::string_view shown_lead = text_renderer.TruncateToWidthEphemeralView(lead, row.w * 0.6f);
    text_renderer.DrawString(renderer, row.x, y, theme.accent, shown_lead);
    const float trail_x = row.x + text_renderer.MeasureWidth(shown_lead) + kChordGap;
    if (!trail.empty() && trail_x < row.x + row.w) {
      text_renderer.DrawString(renderer, trail_x, y, theme.text_muted,
                               text_renderer.TruncateToWidthEphemeralView(trail, row.x + row.w - trail_x));
    }
  };
  for (const WelcomeHitRegion& region : layout.hit_regions) {
    if (region.kind == WelcomeHitRegion::Kind::StartLink && region.index < model.start_links.size()) {
      const WelcomeLink& link = model.start_links[region.index];
      draw_pair(region.rect, link.label, link.chord);
    } else if (region.kind == WelcomeHitRegion::Kind::Recent && region.index < model.recents.size()) {
      const WelcomeRecent& recent = model.recents[region.index];
      draw_pair(region.rect, recent.name, recent.path_display);
    }
  }
}

SDL_FRect FoldGutterMarkerRect(float gutter_x,
                               float gutter_width,
                               float row_y,
                               float line_height) {
  return SDL_FRect{gutter_x + gutter_width - kGutterFoldRightPad - kGutterFoldMarkerSize,
                   row_y +
                       std::max(1.0f,
                                std::floor((line_height - kGutterFoldMarkerSize) * 0.5f)),
                   kGutterFoldMarkerSize,
                   kGutterFoldMarkerSize};
}

EditorViewMetrics EditorViewRenderer::ComputeMetrics(const render::TextRenderer& text_renderer,
                                                     const TextViewport& viewport,
                                                     const SDL_FRect& rect,
                                                     std::size_t sticky_scroll_rows,
                                                     bool show_line_numbers) {
  EditorViewMetrics metrics;
  const float char_width = std::max(1.0f, text_renderer.CharWidth());
  metrics.gutter_width = ComputeGutterWidth(text_renderer, viewport.line_count(), show_line_numbers);
  metrics.text_x = rect.x + metrics.gutter_width + 12.0f;
  metrics.line_height = text_renderer.LineHeight();
  metrics.sticky_band_top_y = rect.y + 8.0f;
  const int max_total_rows =
      std::max(1, static_cast<int>(std::floor((rect.h - 12.0f) / metrics.line_height)));
  const std::size_t sticky_budget = static_cast<std::size_t>(std::max(0, max_total_rows - 1));
  const std::size_t sticky_clamped = std::min(sticky_scroll_rows, sticky_budget);
  metrics.sticky_scroll_rows = sticky_clamped;
  metrics.first_line_y =
      metrics.sticky_band_top_y + static_cast<float>(sticky_clamped) * metrics.line_height;
  metrics.visible_rows =
      static_cast<std::size_t>(std::max(1, max_total_rows - static_cast<int>(sticky_clamped)));
  constexpr float kTextRightReserve = 33.0f;
  metrics.visible_columns = static_cast<std::size_t>(
      std::max(8.0f, (rect.w - metrics.gutter_width - kTextRightReserve) / char_width));
  return metrics;
}

std::optional<BracketMatchPair> EditorViewRenderer::BracketMatch(const TextViewport& viewport) const {
  std::optional<BracketMatchPair> bracket_match_pair;
  const std::size_t caret_line = viewport.cursor_line();
  const std::size_t caret_column = viewport.cursor_column();
  const std::uint64_t content_revision = viewport.content_revision();
  auto cache_it = std::find_if(
      bracket_match_cache_entries_.begin(), bracket_match_cache_entries_.end(),
      [&](const BracketMatchCacheEntry& entry) {
        return entry.viewport == &viewport && entry.content_revision == content_revision &&
               entry.caret_line == caret_line && entry.caret_column == caret_column;
      });
  if (cache_it != bracket_match_cache_entries_.end()) {
    bracket_match_pair = cache_it->pair;
    ++bracket_match_cache_hits_;
    if (cache_it != bracket_match_cache_entries_.begin()) {
      std::iter_swap(bracket_match_cache_entries_.begin(), cache_it);
    }
  } else {
    util::PerformanceTrace::Scope match_scope("EditorViewRenderer::Render::BracketMatch");
    bracket_match_pair = FindBracketMatch(viewport, caret_line, caret_column);
    auto same_viewport_it = std::find_if(
        bracket_match_cache_entries_.begin(), bracket_match_cache_entries_.end(),
        [&](const BracketMatchCacheEntry& entry) { return entry.viewport == &viewport; });
    BracketMatchCacheEntry updated_entry{
        .viewport = &viewport,
        .content_revision = content_revision,
        .caret_line = caret_line,
        .caret_column = caret_column,
        .pair = bracket_match_pair,
    };
    if (same_viewport_it != bracket_match_cache_entries_.end()) {
      *same_viewport_it = updated_entry;
      if (same_viewport_it != bracket_match_cache_entries_.begin()) {
        std::iter_swap(bracket_match_cache_entries_.begin(), same_viewport_it);
      }
    } else if (bracket_match_cache_entries_.size() < kBracketMatchCacheLimit) {
      bracket_match_cache_entries_.push_back(updated_entry);
      if (bracket_match_cache_entries_.size() > 1) {
        std::iter_swap(bracket_match_cache_entries_.begin(),
                       bracket_match_cache_entries_.end() - 1);
      }
    } else {
      bracket_match_cache_entries_.back() = updated_entry;
      std::iter_swap(bracket_match_cache_entries_.begin(),
                     bracket_match_cache_entries_.end() - 1);
    }
    ++bracket_match_cache_misses_;
  }
  return bracket_match_pair;
}

const std::vector<IndentGuideRun>* EditorViewRenderer::ResolveIndentGuides(
    const TextViewport& viewport, const std::vector<std::size_t>& visible_rows_for_guides,
    const FoldingModel* folding_model) const {
  util::PerformanceTrace::Scope scope("EditorViewRenderer::Render::IndentGuides");
  const auto& lines = viewport.lines();
  const std::size_t scroll_line = viewport.scroll_line();
  const std::size_t cursor_line = viewport.cursor_line();
  const std::vector<IndentGuideRun>* indent_guides_to_paint = nullptr;
  const std::size_t indent_width =
      viewport.indent_width() == 0 ? 1 : viewport.indent_width();
  const std::size_t fold_emphasis_revision =
      folding_model != nullptr ? folding_model->revision() : std::size_t{0};
  auto cache_it = std::find_if(
      indent_guides_cache_entries_.begin(), indent_guides_cache_entries_.end(),
      [&](const IndentGuidesCacheEntry& entry) {
        return entry.viewport == &viewport &&
               entry.content_revision == viewport.content_revision() &&
               entry.layout_shape_revision == viewport.layout_shape_revision() &&
               entry.fold_revision == viewport.folding_revision() &&
               entry.fold_emphasis_revision == fold_emphasis_revision &&
               entry.scroll_line == scroll_line &&
               entry.visible_rows_count == visible_rows_for_guides.size() &&
               entry.indent_width == indent_width && entry.caret_line == cursor_line;
      });
  if (cache_it != indent_guides_cache_entries_.end()) {
    indent_guides_to_paint = &cache_it->runs;
    indent_guides_cache_last_runs_ = indent_guides_to_paint;
    ++indent_guides_cache_hits_;
    if (cache_it != indent_guides_cache_entries_.begin()) {
      std::iter_swap(indent_guides_cache_entries_.begin(), cache_it);
      indent_guides_to_paint = &indent_guides_cache_entries_.front().runs;
      indent_guides_cache_last_runs_ = indent_guides_to_paint;
    }
  } else {
    const std::size_t caret_indent =
        cursor_line < lines.size()
            ? LeadingVisualIndent(lines, cursor_line, viewport.tab_size())
            : 0;
    auto same_viewport_it = std::find_if(
        indent_guides_cache_entries_.begin(), indent_guides_cache_entries_.end(),
        [&](const IndentGuidesCacheEntry& entry) { return entry.viewport == &viewport; });
    IndentGuidesCacheEntry* target_entry = nullptr;
    if (same_viewport_it != indent_guides_cache_entries_.end()) {
      target_entry = &*same_viewport_it;
    } else if (indent_guides_cache_entries_.size() < kIndentGuidesCacheLimit) {
      indent_guides_cache_entries_.push_back(IndentGuidesCacheEntry{});
      target_entry = &indent_guides_cache_entries_.back();
    } else {
      target_entry = &indent_guides_cache_entries_.back();
    }
    target_entry->viewport = &viewport;
    target_entry->content_revision = viewport.content_revision();
    target_entry->layout_shape_revision = viewport.layout_shape_revision();
    target_entry->fold_revision = viewport.folding_revision();
    target_entry->fold_emphasis_revision = fold_emphasis_revision;
    target_entry->scroll_line = scroll_line;
    target_entry->visible_rows_count = visible_rows_for_guides.size();
    target_entry->indent_width = indent_width;
    target_entry->caret_line = cursor_line;
    ComputeIndentGuides(lines, visible_rows_for_guides, viewport.tab_size(),
                        indent_width, cursor_line, caret_indent, &target_entry->runs,
                        folding_model);
    indent_guides_to_paint = &target_entry->runs;
    indent_guides_cache_last_runs_ = indent_guides_to_paint;
    if (target_entry != &indent_guides_cache_entries_.front()) {
      std::iter_swap(indent_guides_cache_entries_.begin(),
                     indent_guides_cache_entries_.begin() +
                         static_cast<std::ptrdiff_t>(target_entry -
                                                     indent_guides_cache_entries_.data()));
      indent_guides_to_paint = &indent_guides_cache_entries_.front().runs;
      indent_guides_cache_last_runs_ = indent_guides_to_paint;
    }
    ++indent_guides_cache_misses_;
  }
  return indent_guides_to_paint;
}

void EditorViewRenderer::RenderStickyRows(const FramePaint& frame,
                                          std::span<const std::size_t> sticky_lines) const {
  SDL_Renderer* const renderer = frame.renderer;
  const render::TextRenderer& text_renderer = frame.text_renderer;
  const render::Theme& theme = frame.theme;
  TextViewport& viewport = frame.viewport;
  const SDL_FRect& rect = frame.rect;
  const EditorViewMetrics& metrics = frame.metrics;
  const SDL_FRect& gutter = frame.gutter;
  const std::span<const PublishedDiagnostic> diagnostics = frame.diagnostics;
  const FileDecorations* const plugin_decorations = frame.plugin_decorations;
  const FoldingModel* const folding_model = frame.folding_model;
  const bool show_line_numbers = frame.show_line_numbers;
  const auto& lines = viewport.lines();
  const std::size_t cursor_line = viewport.cursor_line();
  const bool soft_wrap = viewport.soft_wrap();
  char line_number_buf[20];
  util::PerformanceTrace::Scope scope("EditorViewRenderer::Render::StickyRows");
  for (std::size_t si = 0; si < sticky_lines.size(); ++si) {
    const std::size_t line_index = sticky_lines[si];
    if (line_index >= lines.size()) {
      continue;
    }
    const float y =
        metrics.sticky_band_top_y + static_cast<float>(si) * metrics.line_height;
    const bool selected = line_index == cursor_line;
    const SDL_Color row_background = selected ? theme.row_highlight : theme.editor_background;
    const std::size_t opener_visual = viewport.VisualRowForLine(line_index);
    if (opener_visual >= viewport.visual_line_count()) {
      continue;
    }
    const auto row_meta = viewport.WrappedVisualRowLayout(opener_visual);
    const LayoutLine& row_layout = soft_wrap
                                       ? viewport.VisibleWrappedRowLayoutRef(opener_visual)
                                       : viewport.VisibleLineLayoutRef(line_index);

    DecoratedTextRow& sticky_row = sticky_scratch_row_;
    const std::vector<SyntaxTokenKind>* sticky_tokens = nullptr;
    {
      util::PerformanceTrace::Scope token_scope("EditorViewRenderer::Render::StickyHighlightedLineTokens");
      sticky_tokens = &viewport.HighlightedLineTokens(line_index);
    }
    RowDecorationInput sticky_input;
    sticky_input.text_x = metrics.text_x;
    sticky_input.y = y;
    sticky_input.char_width = text_renderer.CharWidth();
    sticky_input.line_height = metrics.line_height;
    sticky_input.row_visual_start = row_meta.visual_start;
    sticky_input.row_visual_end = row_meta.visual_end;
    sticky_input.line_length = lines.LineLength(line_index);
    sticky_input.text = AnyDiagnosticCoversLine(diagnostics, line_index)
                            ? lines.LineView(line_index)
                            : std::string_view{};
    sticky_input.tokens = sticky_tokens;
    sticky_input.plain_color = selected ? theme.text_primary : theme.text_secondary;
    sticky_input.layout = &row_layout;
    sticky_input.has_background_fill = true;
    sticky_input.background_fill = DecoratedTextFill{
        .rect = MakeRowBackgroundRect(rect, y, metrics.line_height),
        .color = row_background,
    };
    sticky_input.diagnostics = diagnostics;
    sticky_input.diagnostic_line_index = line_index;
    sticky_input.diagnostic_horizontal_scroll = row_meta.visual_start;
    sticky_input.diagnostic_visible_columns = row_meta.visual_end - row_meta.visual_start;
    sticky_input.tab_size = viewport.tab_size();
    if (plugin_decorations != nullptr) {
      sticky_input.text_styles =
          plugin_decorations->TextStylesForLine(static_cast<std::uint32_t>(line_index));
    }
    sticky_input.text_renderer = &text_renderer;
    sticky_input.theme = &theme;
    BuildDecoratedRow(sticky_row, sticky_input);
    {
      util::PerformanceTrace::Scope row_render_scope("EditorViewRenderer::Render::StickyDecoratedRow");
      kDecoratedRowRenderer.RenderRow(renderer, text_renderer, sticky_row);
    }
    if (const auto severity = HighestDiagnosticSeverityForLine(diagnostics, line_index);
        severity.has_value()) {
      DrawDiagnosticGutterMarker(renderer, theme, gutter.x, y, gutter.w, metrics.line_height,
                                 *severity);
    }
    if (show_line_numbers && IsLogicalLineHead(soft_wrap, row_meta.visual_start)) {
      const auto [end_sticky, _] =
          std::to_chars(line_number_buf, line_number_buf + sizeof(line_number_buf),
                        line_index + 1);
      text_renderer.DrawStringOn(
          renderer, gutter.x + kGutterLineNumberInset, y,
          selected ? theme.current_line_number : theme.line_number,
          selected ? theme.row_highlight : theme.gutter_background,
          std::string_view{line_number_buf, end_sticky});
    }
    if (folding_model != nullptr && IsLogicalLineHead(soft_wrap, row_meta.visual_start) &&
        folding_model->FoldStartingAt(line_index).has_value()) {
      DrawFoldGutterMarker(renderer,
                           selected ? theme.current_line_number : theme.line_number,
                           theme.row_highlight, theme.border,
                           FoldGutterMarkerRect(gutter.x, gutter.w, y, metrics.line_height),
                           folding_model->IsCollapsedAtOpener(line_index));
    }
  }
  render::SetDrawColor(renderer, theme.border);
  const SDL_FRect sticky_divider =
      SDL_FRect{rect.x, metrics.first_line_y - 1.0f, rect.w, 1.0f};
  render::FillRectInDrawColor(renderer, sticky_divider);
}

void EditorViewRenderer::Render(SDL_Renderer* renderer,
                                const render::TextRenderer& text_renderer,
                                const render::Theme& theme,
                                TextViewport& viewport,
                                const SDL_FRect& rect,
                                bool draw_caret,
                                std::string_view search_query,
                                const std::optional<SelectionRange>& active_search_match,
                                const std::optional<EditorBlameOverlay>& blame_overlay,
                                std::span<const PublishedDiagnostic> diagnostics,
                                const EditorViewModel* view_model,
                                bool bracket_match_highlight_enabled,
                                bool indent_guides_enabled,
                                bool render_whitespace_enabled,
                                const FoldingModel* folding_model,
                                const WelcomeViewModel* welcome_view,
                                const FileDecorations* plugin_decorations,
                                bool show_line_numbers,
                                std::span<const SelectionRange> explicit_search_matches,
                                const std::optional<SelectionRange>& find_scope) const {
  if (renderer == nullptr) {
    return;
  }
  RunRows(renderer,
          RowsArgs{.text_renderer = text_renderer,
                   .theme = theme,
                   .viewport = viewport,
                   .rect = rect,
                   .draw_caret = draw_caret,
                   .search_query = search_query,
                   .active_search_match = active_search_match,
                   .blame_overlay = blame_overlay,
                   .diagnostics = diagnostics,
                   .view_model = view_model,
                   .bracket_match_highlight_enabled = bracket_match_highlight_enabled,
                   .indent_guides_enabled = indent_guides_enabled,
                   .render_whitespace_enabled = render_whitespace_enabled,
                   .folding_model = folding_model,
                   .welcome_view = welcome_view,
                   .plugin_decorations = plugin_decorations,
                   .show_line_numbers = show_line_numbers,
                   .explicit_search_matches = explicit_search_matches,
                   .find_scope = find_scope},
          nullptr);
}

void EditorViewRenderer::FingerprintRows(const RowsArgs& args,
                                         std::vector<EditorRowRecordFingerprint>& fingerprints) const {
  fingerprints.clear();
  RunRows(nullptr, args, &fingerprints);
}

void EditorViewRenderer::RunRows(SDL_Renderer* renderer, const RowsArgs& args,
                                 std::vector<EditorRowRecordFingerprint>* fingerprints) const {
  const render::TextRenderer& text_renderer = args.text_renderer;
  const render::Theme& theme = args.theme;
  TextViewport& viewport = args.viewport;
  const SDL_FRect& rect = args.rect;
  const bool draw_caret = args.draw_caret;
  const std::string_view search_query = args.search_query;
  const std::optional<SelectionRange>& active_search_match = args.active_search_match;
  const std::optional<EditorBlameOverlay>& blame_overlay = args.blame_overlay;
  const std::span<const PublishedDiagnostic> diagnostics = args.diagnostics;
  const EditorViewModel* view_model = args.view_model;
  const bool bracket_match_highlight_enabled = args.bracket_match_highlight_enabled;
  const bool indent_guides_enabled = args.indent_guides_enabled;
  const bool render_whitespace_enabled = args.render_whitespace_enabled;
  const FoldingModel* folding_model = args.folding_model;
  const WelcomeViewModel* welcome_view = args.welcome_view;
  const FileDecorations* plugin_decorations = args.plugin_decorations;
  const bool show_line_numbers = args.show_line_numbers;
  const std::span<const SelectionRange> explicit_search_matches = args.explicit_search_matches;
  const std::optional<SelectionRange>& find_scope = args.find_scope;
  const bool painting = renderer != nullptr;
  if ((!painting && fingerprints == nullptr) || rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }

  util::PerformanceTrace::Scope trace_scope("EditorViewRenderer::Render");
  if (painting) {
    render::SetDrawColor(renderer, theme.editor_background);
    render::FillRectInDrawColor(renderer, rect);
  }

  if (viewport.is_placeholder()) {
    if (painting) {
      if (welcome_view != nullptr) {
        DrawWelcomeView(renderer, text_renderer, theme, rect, *welcome_view);
      }
      viewport.SetViewportSize(1, 1);
    }
    return;
  }

  std::optional<BracketMatchPair> bracket_match_pair;
  if (bracket_match_highlight_enabled) {
    bracket_match_pair = BracketMatch(viewport);
  }
  if (painting) {
    last_bracket_match_pair_ = bracket_match_pair;
  }

  const std::size_t sticky_row_count =
      view_model != nullptr ? view_model->sticky_lines.size() : 0;
  const EditorViewMetrics metrics =
      ComputeMetrics(text_renderer, viewport, rect, sticky_row_count, show_line_numbers);
  const SDL_FRect gutter = SDL_FRect{rect.x, rect.y, metrics.gutter_width, rect.h};
  if (painting) {
    render::SetDrawColor(renderer, theme.gutter_background);
    render::FillRectInDrawColor(renderer, gutter);
    const SDL_FRect gutter_divider = SDL_FRect{gutter.x + gutter.w - 1.0f, gutter.y, 1.0f, gutter.h};
    render::SetDrawColor(renderer, theme.border);
    render::FillRectInDrawColor(renderer, gutter_divider);
    viewport.SetViewportSize(metrics.visible_rows, metrics.visible_columns);
  }

  const auto& lines = viewport.lines();
  const std::size_t scroll_line = viewport.scroll_line();
  const std::size_t cursor_line = viewport.cursor_line();
  const bool soft_wrap = viewport.soft_wrap();
  const std::span<const TextViewportUndoHistory::SecondaryCaret> secondary_carets =
      viewport.secondary_caret_range_view();
  const auto selection = viewport.selection_range();
  char line_number_buf[20];
  if (search_query.empty()) {
    lowered_search_query_scratch_.clear();
  } else {
    util::ToLowerAsciiInto(search_query, lowered_search_query_scratch_);
  }
  const std::string& lowered_search_query = lowered_search_query_scratch_;
  std::size_t blame_index = 0;
  std::size_t secondary_caret_index = 0;
  std::string& lowered_line_scratch = lowered_line_scratch_;
  if (painting) {
    last_fold_gutter_marks_.clear();
  }
  if (painting && view_model != nullptr) {
    last_fold_gutter_marks_.insert(last_fold_gutter_marks_.end(),
                                   view_model->fold_gutter_marks.begin(),
                                   view_model->fold_gutter_marks.end());
  }
  const std::vector<FoldGutterMark>* fold_gutter_marks =
      view_model != nullptr ? &view_model->fold_gutter_marks : nullptr;
  std::size_t fold_gutter_mark_index = 0;
  const std::vector<BreakpointGutterMark>* breakpoint_gutter_marks =
      view_model != nullptr ? &view_model->breakpoint_gutter_marks : nullptr;
  std::size_t breakpoint_gutter_mark_index = 0;

  std::vector<std::size_t>& visible_rows_for_guides = visible_rows_for_guides_scratch_;
  visible_rows_for_guides.clear();
  if (indent_guides_enabled) {
    visible_rows_for_guides.reserve(metrics.visible_rows);
    for (std::size_t row = 0; row < metrics.visible_rows; ++row) {
      const std::size_t visual_row_index = scroll_line + row;
      if (visual_row_index >= viewport.visual_line_count()) break;
      const auto row_meta = viewport.WrappedVisualRowLayout(visual_row_index);
      visible_rows_for_guides.push_back(row_meta.line_index);
    }
  }

  const std::vector<IndentGuideRun>* indent_guides_to_paint =
      indent_guides_enabled ? ResolveIndentGuides(viewport, visible_rows_for_guides, folding_model)
                            : nullptr;
  if (!indent_guides_enabled) {
    indent_guides_cache_last_runs_ = nullptr;
  }

  const FramePaint frame{
      .renderer = renderer,
      .text_renderer = text_renderer,
      .theme = theme,
      .viewport = viewport,
      .rect = rect,
      .metrics = metrics,
      .gutter = gutter,
      .diagnostics = diagnostics,
      .plugin_decorations = plugin_decorations,
      .folding_model = folding_model,
      .show_line_numbers = show_line_numbers,
  };
  if (painting && metrics.sticky_scroll_rows > 0 && view_model != nullptr &&
      !view_model->sticky_lines.empty()) {
    RenderStickyRows(frame, view_model->sticky_lines);
  }

  util::PerformanceTrace::Scope rows_scope("EditorViewRenderer::Render::Rows");
  const EditorRowYLayout row_y_layout(
      metrics.first_line_y, metrics.line_height, static_cast<std::uint32_t>(scroll_line),
      view_model != nullptr ? view_model->row_gaps : std::span<const RowGap>{});
  gutter_number_scratch_.clear();
  const std::size_t caret_visual_row = soft_wrap ? viewport.cursor_visual_row() : 0;
  const float char_width_px = text_renderer.CharWidth();
  WhitespaceWalkCursor whitespace_cursor;
  std::optional<SDL_Rect> row_clip;
  if (painting && SDL_RenderClipEnabled(renderer)) {
    SDL_Rect clip{};
    if (SDL_GetRenderClipRect(renderer, &clip)) {
      row_clip = clip;
    }
  }
  for (std::size_t row = 0; row < metrics.visible_rows; ++row) {
    const std::size_t visual_row_index = scroll_line + row;
    if (visual_row_index >= viewport.visual_line_count()) {
      break;
    }
    const auto row_meta = viewport.WrappedVisualRowLayout(visual_row_index);
    const std::size_t line_index = row_meta.line_index;
    const LayoutLine& row_layout = [&]() -> const LayoutLine& {
      util::PerformanceTrace::Scope layout_scope("EditorViewRenderer::Render::RowLayout");
      return soft_wrap ? viewport.VisibleWrappedRowLayoutRef(visual_row_index)
                       : viewport.VisibleLineLayoutRef(line_index);
    }();
    const TextViewport::LineCaret row_caret =
        soft_wrap ? viewport.CaretForWrappedRow(visual_row_index, caret_visual_row)
                  : viewport.CaretForLine(line_index);
    if (line_index >= lines.size()) {
      break;
    }

    const float y = row_y_layout.RowTop(row);
    if (y >= rect.y + rect.h) {
      break;
    }
    if (row_clip.has_value() &&
        (y + 2.0f * metrics.line_height <= static_cast<float>(row_clip->y) ||
         y - metrics.line_height >= static_cast<float>(row_clip->y + row_clip->h))) {
      while (breakpoint_gutter_marks != nullptr &&
             breakpoint_gutter_mark_index < breakpoint_gutter_marks->size() &&
             (*breakpoint_gutter_marks)[breakpoint_gutter_mark_index].visual_row_index <= visual_row_index) {
        ++breakpoint_gutter_mark_index;
      }
      while (fold_gutter_marks != nullptr && fold_gutter_mark_index < fold_gutter_marks->size() &&
             (*fold_gutter_marks)[fold_gutter_mark_index].visual_row_index <= visual_row_index) {
        ++fold_gutter_mark_index;
      }
      whitespace_cursor = WhitespaceWalkCursor{};
      continue;
    }
    const std::size_t row_visual_origin =
        soft_wrap ? row_meta.visual_start : viewport.horizontal_scroll();
    const float row_text_x =
        metrics.text_x + static_cast<float>(row_meta.indent) * char_width_px;
    std::span<const InlineTextDecoration> row_inline_texts;
    InlayRowDisplacement row_inlay;
    if (plugin_decorations != nullptr && !soft_wrap) {
      row_inline_texts =
          plugin_decorations->InlineTextsForLine(static_cast<std::uint32_t>(line_index));
      BuildInlayRowSpans(row_inline_texts, &row_layout, nullptr, row_visual_origin,
                         row_meta.visual_end, text_renderer, char_width_px, inlay_span_scratch_);
      row_inlay = InlayRowDisplacement(inlay_span_scratch_);
    }
    const auto inlay_shift_px = [&](std::size_t absolute_visual) -> float {
      if (row_inlay.empty() || absolute_visual < row_visual_origin) {
        return 0.0f;
      }
      return static_cast<float>(
                 row_inlay.CellsInsertedBefore(absolute_visual - row_visual_origin)) *
             char_width_px;
    };
    const bool selected = line_index == cursor_line;
    const bool is_execution_line = view_model != nullptr &&
                                   view_model->execution_line_index.has_value() &&
                                   *view_model->execution_line_index == line_index;
    const bool active_search_line =
        active_search_match.has_value() &&
        line_index >= active_search_match->start.line &&
        line_index <= active_search_match->end.line;
    const SDL_Color row_background = selected ? theme.row_highlight : theme.editor_background;
    const bool row_shows_source = !row_layout.source_columns.empty();
    const std::size_t row_first_source =
        row_shows_source ? row_layout.source_columns.front() : 0;
    const std::size_t row_last_source_plus_one =
        row_shows_source ? row_layout.source_columns.back() + 1 : 0;
    const auto row_can_show_span = [&](std::size_t start_column, std::size_t end_column) {
      return row_shows_source && end_column > row_first_source &&
             start_column <= row_last_source_plus_one;
    };

    column_fill_scratch_.clear();
    prepositioned_fill_scratch_.clear();

    if (find_scope.has_value() && line_index >= find_scope->start.line &&
        line_index <= find_scope->end.line) {
      const std::size_t scope_start = line_index == find_scope->start.line ? find_scope->start.column : 0;
      const std::size_t scope_end =
          line_index == find_scope->end.line ? find_scope->end.column : lines.LineLength(line_index);
      if (scope_end > scope_start && row_can_show_span(scope_start, scope_end)) {
        column_fill_scratch_.push_back(RowFillSpan{
            .start_column = scope_start,
            .end_column = scope_end,
            .color = render::FindScopeFill(theme),
            .geometry = RowFillSpan::Geometry::kRange,
        });
      }
    }

    if (!explicit_search_matches.empty()) {
      const std::optional<SDL_Color> line_break =
          AppendExplicitMatchFills(explicit_search_matches, active_search_match, theme, line_index,
                                   lines.LineLength(line_index), row_can_show_span, column_fill_scratch_);
      const std::size_t line_end = row_layout.visual_columns;
      const bool line_ends_on_this_row =
          !soft_wrap || visual_row_index + 1 >= viewport.visual_line_count() ||
          viewport.WrappedVisualRowLayout(visual_row_index + 1).line_index != line_index;
      if (line_break.has_value() && line_ends_on_this_row && line_end >= row_visual_origin &&
          line_end - row_visual_origin <= metrics.visible_columns) {
        prepositioned_fill_scratch_.push_back(DecoratedTextFill{
            .rect = SDL_FRect{row_text_x + static_cast<float>(line_end - row_visual_origin) * char_width_px +
                                  inlay_shift_px(line_end),
                              y - 1.0f, char_width_px, metrics.line_height},
            .color = *line_break,
        });
      }
    } else if (!lowered_search_query.empty()) {
      const SearchMatchCacheKeyView cache_key_view{
          .viewport = &viewport,
          .content_revision = viewport.content_revision(),
          .line_index = line_index,
          .query = lowered_search_query,
      };
      auto cache_it = search_match_cache_.find(cache_key_view);
      if (cache_it == search_match_cache_.end()) {
        const std::string_view src = lines.LineView(line_index);
        util::ToLowerAsciiInto(src, lowered_line_scratch);
        std::vector<std::pair<std::size_t, std::size_t>> matches;
        std::size_t match_offset = lowered_line_scratch.find(lowered_search_query);
        while (match_offset != std::string::npos) {
          const std::size_t match_end = match_offset + lowered_search_query.size();
          matches.emplace_back(match_offset, match_end);
          match_offset = lowered_line_scratch.find(lowered_search_query, match_end);
        }
        if (search_match_cache_.size() >= kSearchMatchCacheLimit) {
          search_match_cache_.erase(search_match_cache_order_.front());
          search_match_cache_order_.pop_front();
        }
        SearchMatchCacheKey owning_key{
            .viewport = &viewport,
            .content_revision = viewport.content_revision(),
            .line_index = line_index,
            .query = std::string(lowered_search_query),
        };
        search_match_cache_order_.push_back(owning_key);
        auto [inserted_it, _] = search_match_cache_.emplace(std::move(owning_key), std::move(matches));
        cache_it = inserted_it;
      }

      const auto& line_matches = cache_it->second;
      auto match_lo = std::lower_bound(
          line_matches.begin(), line_matches.end(), row_first_source,
          [](const std::pair<std::size_t, std::size_t>& m, std::size_t column) {
            return m.first < column;
          });
      while (match_lo > line_matches.begin() && (match_lo - 1)->second > row_first_source) {
        --match_lo;
      }
      const auto match_hi = std::upper_bound(
          match_lo, line_matches.end(), row_last_source_plus_one,
          [](std::size_t column, const std::pair<std::size_t, std::size_t>& m) {
            return column < m.first;
          });
      for (auto match_it = row_shows_source ? match_lo : line_matches.end();
           match_it < match_hi; ++match_it) {
        const auto& [match_start, match_end] = *match_it;
        const bool is_active_match =
            active_search_line &&
            match_start == active_search_match->start.column &&
            line_index == active_search_match->start.line;
        column_fill_scratch_.push_back(RowFillSpan{
            .start_column = match_start,
            .end_column = match_end,
            .color = is_active_match ? theme.search_match_active : theme.search_match,
            .geometry = RowFillSpan::Geometry::kRange,
        });
      }
    }

    if (view_model != nullptr && !view_model->occurrence_ranges.empty()) {
      const auto occ_data = view_model->occurrence_ranges.data();
      const auto occ_end_ptr = occ_data + view_model->occurrence_ranges.size();
      const auto occ_lo = std::lower_bound(
          occ_data, occ_end_ptr, line_index,
          [](const OccurrenceRange& r, std::size_t l) { return r.line_index < l; });
      const auto occ_hi = std::upper_bound(
          occ_lo, occ_end_ptr, line_index,
          [](std::size_t l, const OccurrenceRange& r) { return l < r.line_index; });
      auto occ_visible_lo = std::lower_bound(
          occ_lo, occ_hi, row_first_source,
          [](const OccurrenceRange& r, std::size_t column) { return r.start_column < column; });
      while (occ_visible_lo > occ_lo && (occ_visible_lo - 1)->end_column > row_first_source) {
        --occ_visible_lo;
      }
      const auto occ_visible_hi = std::upper_bound(
          occ_visible_lo, occ_hi, row_last_source_plus_one,
          [](std::size_t column, const OccurrenceRange& r) { return column < r.start_column; });
      for (auto occ_it = row_shows_source ? occ_visible_lo : occ_hi; occ_it < occ_visible_hi;
           ++occ_it) {
        const OccurrenceRange& occ = *occ_it;
        if (occ.start_column >= occ.end_column) {
          continue;
        }
        const bool strong =
            occ.is_primary_seed || occ.kind == OccurrenceKind::Write;
        column_fill_scratch_.push_back(RowFillSpan{
            .start_column = occ.start_column,
            .end_column = occ.end_column,
            .color = strong ? theme.search_match_active : theme.search_match,
            .geometry = RowFillSpan::Geometry::kRange,
        });
      }
    }

    AppendSelectionFills(selection, secondary_carets, line_index, lines.LineLength(line_index), theme.selection_fill,
                         column_fill_scratch_);

    if (bracket_match_pair.has_value()) {
      const auto append_bracket_cell = [&](std::size_t bracket_line, std::size_t bracket_column) {
        if (bracket_line != line_index) return;
        if (bracket_column >= lines.LineLength(line_index)) return;
        column_fill_scratch_.push_back(RowFillSpan{
            .start_column = bracket_column,
            .end_column = bracket_column + 1,
            .color = theme.bracket_match_background,
            .geometry = RowFillSpan::Geometry::kSingleCell,
        });
      };
      append_bracket_cell(bracket_match_pair->open_line, bracket_match_pair->open_column);
      append_bracket_cell(bracket_match_pair->close_line, bracket_match_pair->close_column);
    }

    if (indent_guides_to_paint != nullptr) {
      const std::size_t row_start_visual = row_meta.visual_start;
      const std::size_t row_end_visual = row_meta.visual_end;
      for (const auto& guide : *indent_guides_to_paint) {
        if (row < guide.start_row || row > guide.end_row) continue;
        if (guide.column < row_start_visual || guide.column >= row_end_visual) continue;
        const SDL_Color color = guide.active ? theme.text_muted : theme.border;
        prepositioned_fill_scratch_.push_back(DecoratedTextFill{
            .rect =
                SDL_FRect{
                    row_text_x +
                        static_cast<float>(guide.column - row_start_visual) * char_width_px,
                    y - 1.0f,
                    1.0f,
                    metrics.line_height,
                },
            .color = color,
        });
      }
    }

    if (render_whitespace_enabled) {
      const std::size_t row_start_visual = row_meta.visual_start;
      const std::size_t row_end_visual = row_meta.visual_end;
      const float char_width = char_width_px;
      const bool use_vm_whitespace =
          view_model != nullptr && !view_model->whitespace_glyph_runs.empty() &&
          row + 1 < view_model->whitespace_row_offsets.size();
      if (use_vm_whitespace) {
        const std::size_t run_begin = view_model->whitespace_row_offsets[row];
        const std::size_t run_end = view_model->whitespace_row_offsets[row + 1];
        for (std::size_t gi = run_begin; gi < run_end; ++gi) {
          const WhitespaceGlyphRun& glyph = view_model->whitespace_glyph_runs[gi];
          const float cell_x =
              row_text_x + static_cast<float>(glyph.cell_visual_start - row_start_visual) *
                               char_width +
              inlay_shift_px(glyph.cell_visual_start);
          const float cell_w = static_cast<float>(glyph.cell_visual_extent) * char_width;
          PushWhitespaceMarker(prepositioned_fill_scratch_, glyph.is_tab_rule, cell_x, char_width,
                               cell_w, y, metrics.line_height, theme.text_disabled);
        }
      } else {
        const std::size_t walked_bytes = AppendWhitespaceMarkers(
            prepositioned_fill_scratch_, lines.LineView(line_index), viewport.tab_size(),
            row_start_visual, row_end_visual, row_text_x, char_width, y, metrics.line_height,
            theme.text_disabled, inlay_shift_px,
            WhitespaceRowResume{&whitespace_cursor, line_index,
                                viewport.PlainAsciiPrefixEnd(line_index, row_start_visual)});
        util::AddPerformanceCounter(util::PerfCounterId::EditorWhitespaceMarkerWalkBytes,
                                    walked_bytes);
      }
    }

    const std::vector<SyntaxTokenKind>* token_kinds = nullptr;
    {
      util::PerformanceTrace::Scope token_scope("EditorViewRenderer::Render::HighlightedLineTokens");
      token_kinds = &viewport.HighlightedLineTokens(line_index);
    }
    EditorRowRecord& record = scratch_record_;
    record.Clear();
    record.y = y;
    record.line_height = metrics.line_height;
    record.gutter_x = gutter.x;
    record.gutter_width = gutter.w;
    record.on_current_line = selected;
    DecoratedTextRow& row_desc = record.text;
    RowDecorationInput row_input;
    row_input.text_x = row_text_x;
    row_input.y = y;
    row_input.char_width = char_width_px;
    row_input.line_height = metrics.line_height;
    row_input.row_visual_start = row_visual_origin;
    row_input.row_visual_end = row_meta.visual_end;
    row_input.line_length = lines.LineLength(line_index);
    row_input.text = AnyDiagnosticCoversLine(diagnostics, line_index)
                         ? lines.LineView(line_index)
                         : std::string_view{};
    row_input.tokens = token_kinds;
    row_input.plain_color = selected ? theme.text_primary : theme.text_secondary;
    row_input.layout = &row_layout;
    row_input.has_background_fill = selected || is_execution_line;
    if (is_execution_line) {
      row_input.background_fill = DecoratedTextFill{
          .rect = MakeRowBackgroundRect(rect, y, metrics.line_height),
          .color = theme.debug_execution_line,
      };
    } else if (selected) {
      row_input.background_fill = DecoratedTextFill{
          .rect = MakeRowBackgroundRect(rect, y, metrics.line_height),
          .color = theme.row_highlight,
      };
    }
    row_input.column_fills = std::span<const RowFillSpan>(column_fill_scratch_);
    row_input.prepositioned_fills = std::span<const DecoratedTextFill>(prepositioned_fill_scratch_);
    if (plugin_decorations != nullptr) {
      row_input.text_styles =
          plugin_decorations->TextStylesForLine(static_cast<std::uint32_t>(line_index));
    }
    row_input.inlay = row_inlay;
    row_input.inlay_inline_texts = row_inline_texts;
    row_input.inlay_color = theme.text_disabled;
    row_input.diagnostics = diagnostics;
    row_input.diagnostic_line_index = line_index;
    row_input.diagnostic_horizontal_scroll = row_meta.visual_start;
    row_input.diagnostic_visible_columns = row_meta.visual_end - row_meta.visual_start;
    row_input.tab_size = viewport.tab_size();
    row_input.text_renderer = &text_renderer;
    row_input.theme = &theme;
    {
      util::PerformanceTrace::Scope build_scope("EditorViewRenderer::Render::BuildDecoratedRow");
      BuildDecoratedRow(row_desc, row_input);
    }
    if (IsLogicalLineHead(soft_wrap, row_meta.visual_start)) {
      if (const auto severity = HighestDiagnosticSeverityForLine(diagnostics, line_index);
          severity.has_value()) {
        record.diagnostic_marker = *severity;
      }
      record.fix_marker = AnyFixStartsOnLine(diagnostics, line_index);
    }
    if (plugin_decorations != nullptr && IsLogicalLineHead(soft_wrap, row_meta.visual_start)) {
      const std::span<const GutterMarkDecoration> marks =
          plugin_decorations->GutterMarksForLine(static_cast<std::uint32_t>(line_index));
      if (!marks.empty()) {
        record.plugin_mark = EditorRowRecord::PluginMark{.shape = marks.front().shape, .color = marks.front().color};
      }
    }
    if (breakpoint_gutter_marks != nullptr &&
        breakpoint_gutter_mark_index < breakpoint_gutter_marks->size() &&
        (*breakpoint_gutter_marks)[breakpoint_gutter_mark_index].visual_row_index ==
            visual_row_index) {
      const BreakpointGutterMark& bp_mark =
          (*breakpoint_gutter_marks)[breakpoint_gutter_mark_index];
      const BreakpointGutterKind bp_kind = bp_mark.is_logpoint ? BreakpointGutterKind::Logpoint
                                           : bp_mark.has_condition
                                               ? BreakpointGutterKind::Conditional
                                               : BreakpointGutterKind::Plain;
      record.breakpoint =
          EditorRowRecord::Breakpoint{.verified = bp_mark.verified, .kind = bp_kind, .enabled = bp_mark.enabled};
      ++breakpoint_gutter_mark_index;
    }
    if (is_execution_line && IsLogicalLineHead(soft_wrap, row_meta.visual_start)) {
      record.execution_marker = true;
    }
    if (fold_gutter_marks != nullptr && fold_gutter_mark_index < fold_gutter_marks->size() &&
        (*fold_gutter_marks)[fold_gutter_mark_index].visual_row_index == visual_row_index) {
      record.fold = EditorRowRecord::Fold{.rect = FoldGutterMarkerRect(gutter.x, gutter.w, y, metrics.line_height),
                                          .collapsed = (*fold_gutter_marks)[fold_gutter_mark_index].collapsed};
      ++fold_gutter_mark_index;
    }
    if (show_line_numbers && IsLogicalLineHead(soft_wrap, row_meta.visual_start)) {
      const auto [end, _] = std::to_chars(line_number_buf, line_number_buf + sizeof(line_number_buf),
                                          line_index + 1);
      record.number = EditorRowRecord::Number{};
      EditorRowRecord::Number& number = *record.number;
      number.x = gutter.x + kGutterLineNumberInset;
      number.length = static_cast<std::uint8_t>(end - line_number_buf);
      std::copy(line_number_buf, end, number.digits.begin());
    }

    if (draw_caret && selected && row_caret.visible) {
      const float caret_x = row_text_x + static_cast<float>(row_caret.column) * char_width_px +
                            inlay_shift_px(row_visual_origin + row_caret.column);
      record.caret_x = caret_x;
      if (view_model != nullptr && view_model->ghost_text_tail.has_value() &&
          view_model->ghost_text_tail->visual_row == visual_row_index) {
        record.ghost_text = view_model->ghost_text_tail->text;
      }
    }

    if (draw_caret) {
      while (secondary_caret_index < secondary_carets.size() &&
             secondary_carets[secondary_caret_index].position.line < line_index) {
        ++secondary_caret_index;
      }
      bool row_is_line_first = true;
      bool row_is_line_last = true;
      if (soft_wrap && secondary_caret_index < secondary_carets.size() &&
          secondary_carets[secondary_caret_index].position.line == line_index) {
        row_is_line_first = row_meta.visual_start == 0;
        row_is_line_last =
            visual_row_index + 1 >= viewport.visual_line_count() ||
            viewport.WrappedVisualRowLayout(visual_row_index + 1).line_index != line_index;
      }
      for (std::size_t idx = secondary_caret_index;
           idx < secondary_carets.size() &&
           secondary_carets[idx].position.line == line_index;
           ++idx) {
        const std::size_t row_start_visual_sc = row_visual_origin;
        const std::size_t row_end_visual_sc = row_meta.visual_end;
        const std::size_t visual_column = TextLayout::VisualColumnFromLayoutClipped(
            row_layout, row_start_visual_sc, row_end_visual_sc,
            secondary_carets[idx].position.column);
        if (soft_wrap) {
          if (!WrappedRowPaintsCaret(visual_column, row_start_visual_sc, row_end_visual_sc,
                                     row_is_line_first, row_is_line_last,
                                     secondary_carets[idx].wrap_affinity)) {
            continue;
          }
        } else {
          const bool caret_hits_last_column = visual_column == row_end_visual_sc &&
                                              row_end_visual_sc == row_layout.visual_columns;
          if (visual_column < row_start_visual_sc ||
              (visual_column >= row_end_visual_sc && !caret_hits_last_column)) {
            continue;
          }
        }
        const float caret_x =
            row_text_x + static_cast<float>(visual_column - row_start_visual_sc) * char_width_px +
            inlay_shift_px(visual_column);
        record.secondary_caret_xs.push_back(caret_x);
      }
    }

    if (plugin_decorations != nullptr && IsLogicalLineHead(soft_wrap, row_meta.visual_start)) {
      const std::span<const InlineTextDecoration> inline_texts =
          soft_wrap ? plugin_decorations->InlineTextsForLine(static_cast<std::uint32_t>(line_index))
                    : row_inline_texts;
      const std::span<const CodeLensDecoration> code_lenses =
          (view_model != nullptr && view_model->code_lens_above)
              ? std::span<const CodeLensDecoration>{}
              : plugin_decorations->CodeLensesForLine(static_cast<std::uint32_t>(line_index));
      if (!inline_texts.empty() || !code_lenses.empty()) {
        const std::size_t full_line_visual_columns =
            soft_wrap ? viewport.LogicalLineVisualWidth(line_index) : row_layout.visual_columns;
        BuildEolDecorationSegments(text_renderer, inline_texts, code_lenses,
                                   EolDecorationRow{.text_x = metrics.text_x,
                                                    .line_cells = full_line_visual_columns + row_inlay.TotalInsertedCells(),
                                                    .first_visible_cell = row_visual_origin,
                                                    .y = y,
                                                    .line_height = metrics.line_height,
                                                    .right_limit = rect.x + rect.w - 12.0f},
                                   eol_decoration_scratch_);
        for (const EolDecorationSegment& seg : eol_decoration_scratch_) {
          if (seg.kind == EolDecorationSegment::Kind::CodeLens) {
            record.trailing_texts.push_back(EditorRowRecord::TrailingText{
                .x = seg.rect.x, .y = seg.rect.y, .foreground = theme.accent, .text = code_lenses[seg.index].text});
          } else {
            const InlineTextDecoration& inl = inline_texts[seg.index];
            record.trailing_texts.push_back(EditorRowRecord::TrailingText{
                .x = seg.rect.x,
                .y = seg.rect.y,
                .foreground = inl.color.a != 0 ? inl.color : theme.text_disabled,
                .background = inl.background,
                .on_background = inl.background.a != 0,
                .text = inl.text});
          }
        }
      }
    }

    if (blame_overlay.has_value() && blame_overlay->visible) {
      while (blame_index < blame_overlay->lines.size() &&
             blame_overlay->lines[blame_index].line_index < line_index) {
        ++blame_index;
      }
      if (blame_index < blame_overlay->lines.size() &&
          blame_overlay->lines[blame_index].line_index == line_index) {
        record.blame = EditorRowRecord::Blame{.x = blame_overlay->lines[blame_index].rect.x,
                                              .y = blame_overlay->lines[blame_index].rect.y,
                                              .background = row_background,
                                              .text = blame_overlay->lines[blame_index].text};
      }
    }
    if (fingerprints != nullptr) {
      fingerprints->push_back(FingerprintOf(record));
    }
    if (painting) {
      DrawEditorRowRecord(renderer, text_renderer, theme, record, gutter_number_scratch_);
    }
  }

  if (painting && !gutter_number_scratch_.empty()) {
    util::PerformanceTrace::Scope gutter_scope("EditorViewRenderer::Render::GutterNumbers");
    gutter_number_run_scratch_.clear();
    gutter_number_run_scratch_.reserve(gutter_number_scratch_.size());
    for (const EditorGutterNumber& number : gutter_number_scratch_) {
      gutter_number_run_scratch_.push_back(render::TextRun{
          .x = number.x,
          .y = number.y,
          .color = number.color,
          .text = number.text,
      });
    }
    text_renderer.DrawEphemeralRuns(renderer, gutter_number_run_scratch_.data(),
                                    gutter_number_run_scratch_.size());
  }
}

SDL_Color WelcomeStageColor(const render::Theme& theme, WelcomeStageState state) {
  switch (state) {
    case WelcomeStageState::Done: return theme.diff_added;
    case WelcomeStageState::Failed: return theme.diagnostic_error;
    case WelcomeStageState::Attention: return theme.diagnostic_warning;
    case WelcomeStageState::Active: return theme.diagnostic_info;
  }
  return theme.diagnostic_info;
}

}
