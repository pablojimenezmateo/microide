#include "workspace/shell/WorkspaceShell.h"

#include "workspace/MergeToolbarMetrics.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <optional>
#include <string_view>
#include <vector>

#include "editor/DecoratedTextGridRenderer.h"
#include "editor/RowDecorationBuilder.h"
#include "editor/SyntaxHighlighter.h"
#include "editor/TextLayout.h"
#include "render/ScopedRenderClip.h"
#include "render/Theme.h"
#include "util/PerformanceTrace.h"
#include "workspace/render/DiffDividerGeometry.h"
#include "workspace/render/CompareMergeRender.h"
#include "workspace/git/MergeResolverContext.h"
#include "workspace/render/DiffOverviewMarkers.h"
#include "workspace/render/OverviewRuler.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/render/ToolbarPaint.h"
#include "workspace/MergeWrapRows.h"
#include "workspace/SettingFlags.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

namespace microide::workspace {

namespace {

void PaintMergeHeader(SDL_Renderer* renderer,
                      const render::Theme& theme,
                      render::TextRenderer& text,
                      const MergeHeader& header,
                      std::string_view status,
                      const DiffSurfacePaint& paint) {
  PaintToolbar(renderer, header.toolbar, header.Items(), paint.pointer, paint.header_menu_open, theme, text);
  text.DrawString(renderer, header.status.x, header.status.y + std::floor((header.status.h - text.LineHeight()) * 0.5f),
                  theme.text_secondary, text.TruncateToWidthEphemeralView(status, header.status.w));
}

constexpr float kMergeDiffRowTint = 0.14f;
constexpr float kMergeDiffRowTintSelected = 0.22f;

SDL_Color MergeMarkerColor(const render::Theme& theme,
                           compare::MergeChoice choice,
                           bool valid) {
  if (!valid) {
    return theme.text_disabled;
  }

  switch (choice) {
    case compare::MergeChoice::Incoming:
      return theme.diff_added;
    case compare::MergeChoice::Current:
      return theme.diff_modified;
    case compare::MergeChoice::Both:
    case compare::MergeChoice::BothCurrentFirst:
    case compare::MergeChoice::BothIncomingFirst:
      return theme.accent;
    case compare::MergeChoice::Base:
    default:
      return theme.diff_deleted;
  }
}

void PaintMergeDividers(SDL_Renderer* renderer, const render::Theme& theme, const SDL_FRect& rect, float content_height,
                        const MergeSurfaceLayout& surface, const DiffSurfacePaint& paint) {
  const float divider_top = DiffDividerTop(rect, surface.header_y);
  const float divider_height = std::max(0.0f, content_height - (divider_top - rect.y));
  for (const auto& [column_x, dragged] : {std::pair{surface.center_x, paint.left_divider_dragged},
                                          std::pair{surface.right_x, paint.right_divider_dragged}}) {
    render::FillHairline(renderer,
                         MakeRect(column_x - surface.divider_width * 0.5f, divider_top, 1.0f, divider_height),
                         dragged ? theme.accent : theme.border);
  }
}

struct MergePaintPass {
  SDL_Renderer* renderer;
  const render::Theme& theme;
  const render::TextRenderer& editor_text;
  MergeTabState& merge_tab;
  const DiffSurfacePaint& paint;
  const MergeSurfaceLayout& surface;
  const MergeInteractionLayout& interaction;
  std::size_t selected_hunk;
};

void PaintMergeBaseBand(const MergePaintPass& pass, float content_width) {
  const MergeTabState& merge_tab = pass.merge_tab;
  const MergeSurfaceLayout& surface = pass.surface;
  const float base_y = surface.base_band_y;
  const float base_band_height = surface.header_y - base_y;
  if (base_band_height > 0.5f) {
    render::FillRect(pass.renderer, MakeRect(surface.left_x, base_y, content_width, base_band_height),
                   pass.theme.surface_raised);
    pass.editor_text.DrawString(pass.renderer, surface.left_x + surface.gutter_width, base_y + 2.0f,
                              pass.theme.text_secondary,
                              pass.editor_text.TruncateToWidthEphemeralView(merge_tab.base_label, content_width - 2.0f * kDiffPaneInset));
    for (std::size_t row = 0; row < merge_tab.model.base_lines.size() && row < 4; ++row) {
      const float y = base_y + 2.0f + surface.line_height * static_cast<float>(row + 1);
      pass.editor_text.DrawString(pass.renderer, surface.left_x + surface.gutter_width, y,
                                pass.theme.text_secondary,
                                pass.editor_text.TruncateToWidthEphemeralView(merge_tab.model.base_lines[row],
                                                  content_width - 2.0f * kDiffPaneInset));
    }
  }
}

void PaintMergeColumnTitles(const MergePaintPass& pass) {
  const MergeSurfaceLayout& surface = pass.surface;
  const auto draw_title = [&](float column_x, float width, std::string_view label) {
    pass.editor_text.DrawString(pass.renderer, column_x + surface.gutter_width, surface.header_y,
                                pass.theme.text_secondary,
                                pass.editor_text.TruncateToWidthEphemeralView(label, width - kDiffPaneInset));
  };
  draw_title(surface.left_x, surface.left_width, pass.merge_tab.incoming_label);
  draw_title(surface.center_x, surface.center_width, pass.merge_tab.result_label);
  draw_title(surface.right_x, surface.right_width, pass.merge_tab.current_label);
}

std::optional<std::size_t> MergeConflictAtSourceRow(const MergeTabState& merge_tab, std::size_t visual_row,
                                                    bool incoming) {
  const auto conflict_index = FindMergeTrackedConflictAtSourceLine(merge_tab, visual_row, incoming);
  return conflict_index.has_value() && *conflict_index < MergeVisualConflicts(merge_tab).size() ? conflict_index
                                                                                                : std::nullopt;
}

struct MergeSideRow {
  const std::vector<std::string_view>* lines = nullptr;
  const MergeTrackedConflict* conflict = nullptr;
  bool selected = false;
  bool present = false;
  float pane_x = 0.0f;
  float pane_width = 0.0f;
  std::size_t indent = 0;
  std::size_t visual_start = 0;
  std::size_t visual_end = 0;
  SDL_Color valid_conflict_tint{};
};

void PaintMergeSideRow(const MergePaintPass& pass, const MergeSideRow& side, const SurfaceTokenWindow& token_window,
                       editor::DecoratedTextRow& scratch_row, std::size_t line_index, bool first_wrap_row, float y) {
  const float char_width = pass.editor_text.CharWidth();
  if (line_index >= side.lines->size() || !side.present) {
    return;
  }
  const SDL_Color base = side.selected ? pass.theme.row_highlight : pass.theme.editor_background;
  const SDL_Color background =
      side.conflict != nullptr
          ? render::BlendColors(base, side.conflict->valid ? side.valid_conflict_tint : pass.theme.diff_deleted,
                                side.selected ? kMergeDiffRowTintSelected : kMergeDiffRowTint)
          : base;
  editor::RowDecorationInput input;
  input.text_x = side.pane_x + pass.surface.gutter_width + static_cast<float>(side.indent) * char_width;
  input.y = y;
  input.char_width = char_width;
  input.line_height = pass.surface.line_height;
  input.row_visual_start = side.visual_start;
  input.row_visual_end = side.visual_end;
  input.text = (*side.lines)[line_index];
  input.line_length = input.text.size();
  thread_local editor::LayoutLine layout;
  editor::TextLayout::BuildVisibleLineInto(input.text, side.visual_start, side.visual_end - side.visual_start,
                                           pass.merge_tab.result_viewport.tab_size(), layout);
  input.layout = &layout;
  input.tokens = &token_window.Tokens(line_index);
  input.plain_color = side.selected ? pass.theme.text_primary : pass.theme.text_secondary;
  input.has_background_fill = true;
  input.background_fill = editor::DecoratedTextFill{
      .rect = MakeRect(side.pane_x, y - 1.0f, pass.surface.gutter_width + side.pane_width,
                       pass.surface.line_height),
      .color = background,
  };
  input.text_renderer = &pass.editor_text;
  input.theme = &pass.theme;
  editor::BuildDecoratedRow(scratch_row, input);
  editor::DecoratedTextGridRenderer().RenderRow(pass.renderer, pass.editor_text, scratch_row);
  if (first_wrap_row) {
    std::array<char, 20> line_number_buf;
    pass.editor_text.DrawString(
        pass.renderer, side.pane_x, y, side.selected ? pass.theme.current_line_number : pass.theme.line_number,
        FormatLineNumber(line_index + 1, line_number_buf));
  }
}

void PaintMergeSideRows(const MergePaintPass& pass, editor::DecoratedTextRow& incoming_row,
                        editor::DecoratedTextRow& current_row) {
  util::PerformanceTrace::Scope side_rows_scope("WorkspaceShell::RenderMergeSurface::SideRows");
  MergeTabState& merge_tab = pass.merge_tab;
  const MergeSurfaceLayout& surface = pass.surface;
  const bool wrapped = merge_tab.wrap_layout.active();
  for (int row = 0; row < surface.visible_rows; ++row) {
    const std::size_t visual_row =
        static_cast<std::size_t>(std::max(0, merge_tab.scroll_row + row));
    if (visual_row >= MergeSourceVisualRowCount(merge_tab)) {
      break;
    }
    const DiffWrapRow wrap_row = merge_tab.wrap_layout.RowAt(visual_row);
    const std::size_t line_index = wrap_row.unit;
    const float y = surface.rows_y + static_cast<float>(row) * surface.line_height;
    const std::optional<std::size_t> incoming_conflict_index =
        MergeConflictAtSourceRow(merge_tab, visual_row, true);
    const std::optional<std::size_t> current_conflict_index =
        MergeConflictAtSourceRow(merge_tab, visual_row, false);
    const MergeSideRow incoming{
        .lines = &merge_tab.model.incoming_lines,
        .conflict = incoming_conflict_index.has_value()
                        ? &merge_tab.conflicts[*incoming_conflict_index]
                        : nullptr,
        .selected = incoming_conflict_index.has_value() && *incoming_conflict_index == pass.selected_hunk,
        .present = wrap_row.left_present,
        .pane_x = surface.left_x,
        .pane_width = surface.left_width,
        .indent = wrap_row.left_indent,
        .visual_start = wrapped ? wrap_row.left_start : merge_tab.horizontal_scroll,
        .visual_end = wrapped ? wrap_row.left_end
                              : merge_tab.horizontal_scroll + surface.visible_columns,
        .valid_conflict_tint = pass.theme.diff_added,
    };
    const MergeSideRow current{
        .lines = &merge_tab.model.current_lines,
        .conflict = current_conflict_index.has_value()
                        ? &merge_tab.conflicts[*current_conflict_index]
                        : nullptr,
        .selected = current_conflict_index.has_value() && *current_conflict_index == pass.selected_hunk,
        .present = wrap_row.right_present,
        .pane_x = surface.right_x,
        .pane_width = surface.right_width,
        .indent = wrap_row.right_indent,
        .visual_start = wrapped ? wrap_row.right_start : merge_tab.horizontal_scroll,
        .visual_end = wrapped ? wrap_row.right_end
                              : merge_tab.horizontal_scroll + surface.visible_columns,
        .valid_conflict_tint = pass.theme.diff_modified,
    };
    PaintMergeSideRow(pass, incoming, merge_tab.incoming_token_window, incoming_row,
                   line_index, wrap_row.first, y);
    PaintMergeSideRow(pass, current, merge_tab.current_token_window, current_row,
                   line_index, wrap_row.first, y);
  }
}

void PaintMergeConflictFrames(const MergePaintPass& pass) {
  const std::span<const MergeTrackedConflict> visual_conflicts = MergeVisualConflicts(pass.merge_tab);
  for (std::size_t i = 0; i < visual_conflicts.size(); ++i) {
    const MergeTrackedConflict& conflict = visual_conflicts[i];
    const std::optional<SDL_FRect> conflict_rect = ComputeVisibleLineRangeRect(
        pass.interaction.result.rect, pass.interaction.result.lines, conflict.start_line,
        std::max(conflict.end_line, conflict.start_line + std::size_t{1}));
    if (!conflict_rect.has_value()) {
      continue;
    }
    render::OutlineRect(pass.renderer, *conflict_rect,
             !conflict.valid           ? pass.theme.diff_deleted
             : i == pass.selected_hunk ? pass.theme.accent
                                       : pass.theme.border);
  }
}

std::optional<std::pair<std::size_t, compare::MergeChoice>> HoveredMergePreview(const MergeTabState& merge_tab) {
  if (!merge_tab.hover_state.has_value()) {
    return std::nullopt;
  }
  switch (merge_tab.hover_state->kind) {
    case MergeHoverState::Kind::IncomingConflict:
    case MergeHoverState::Kind::IncomingAccept:
    case MergeHoverState::Kind::CurrentConflict:
    case MergeHoverState::Kind::CurrentAccept:
    case MergeHoverState::Kind::ResultAction:
      return std::pair{merge_tab.hover_state->conflict_index, merge_tab.hover_state->preview_choice};
    case MergeHoverState::Kind::None:
    case MergeHoverState::Kind::ResultConflict:
    default:
      return std::nullopt;
  }
}

void PaintMergeConflictAction(const MergePaintPass& pass, const SDL_FRect& rect, std::string_view label, bool chosen) {
  if (rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  const std::optional<SDL_FPoint>& pointer = pass.paint.pointer;
  render::FillRect(pass.renderer, rect, pass.theme.surface_raised);
  detail::DrawTextAction(
      pass.editor_text, pass.renderer, pass.theme, rect, pass.editor_text.TruncateToWidthEphemeralView(label, rect.w - 2.0f * ui::kGapL),
      detail::TextActionState{.hovered = chosen || (pointer.has_value() && Contains(rect, pointer->x, pointer->y))});
}

void PaintMergeResultActions(const MergePaintPass& pass, const MergeTrackedConflict& conflict,
                             const MergeHoverState& hover) {
  const std::array<SDL_FRect, 4> rects = BuildMergeResultActionButtonRects(pass.surface, pass.interaction, conflict);
  constexpr std::array<std::pair<std::string_view, compare::MergeChoice>, 4> kActions{{
      {"Base", compare::MergeChoice::Base},
      {"Remote", compare::MergeChoice::Incoming},
      {"Local", compare::MergeChoice::Current},
      {"Both", compare::MergeChoice::Both},
  }};
  for (std::size_t i = 0; i < kActions.size(); ++i) {
    PaintMergeConflictAction(
        pass, rects[i], kActions[i].first,
        hover.kind == MergeHoverState::Kind::ResultAction && hover.preview_choice == kActions[i].second);
  }
}

}

void EnsureMergeOverviewMarkers(const render::Theme& theme,
                                const SDL_FRect& inner_lane,
                                std::size_t total_rows,
                                std::uint64_t theme_token,
                                MergeTabState& merge_tab) {
  if (merge_tab.scrollbar_marker_cache_valid &&
      merge_tab.scrollbar_marker_cache_revision == merge_tab.model_revision &&
      merge_tab.scrollbar_marker_cache_rows == total_rows &&
      merge_tab.scrollbar_marker_cache_theme_token == theme_token &&
      RectsEqual(merge_tab.scrollbar_marker_cache_track, inner_lane)) {
    return;
  }

  const std::span<const MergeTrackedConflict> conflicts = MergeVisualConflicts(merge_tab);
  std::vector<overview::MarkerInput>& inputs = merge_tab.scrollbar_marker_input_scratch;
  inputs.clear();
  inputs.reserve(conflicts.size());
  for (const auto& conflict : conflicts) {
    const int start_row = static_cast<int>(std::min(
        {conflict.incoming_start_line, conflict.start_line, conflict.current_start_line}));
    const int end_row = static_cast<int>(std::max(
        {std::max(conflict.incoming_end_line, conflict.incoming_start_line + 1),
         std::max(conflict.end_line, conflict.start_line + 1),
         std::max(conflict.current_end_line, conflict.current_start_line + 1)}));
    inputs.push_back(overview::MarkerInput{
        .start_row = start_row,
        .end_row = end_row,
        .color = MergeMarkerColor(theme, conflict.last_choice, conflict.valid),
        .priority = 0});
  }
  overview::BuildMarkersInto(inner_lane, total_rows, inputs, merge_tab.scrollbar_marker_cache);
  merge_tab.scrollbar_marker_cache_track = inner_lane;
  merge_tab.scrollbar_marker_cache_revision = merge_tab.model_revision;
  merge_tab.scrollbar_marker_cache_rows = total_rows;
  merge_tab.scrollbar_marker_cache_theme_token = theme_token;
  merge_tab.scrollbar_marker_cache_valid = true;
}

std::optional<WorkspaceShell::TextInputVisual> WorkspaceShell::BuildMergeTextInputVisual(
    const SDL_FRect& editor_surface) const {
  const MergeTabState* merge_tab = ActiveMergeTab();
  if (merge_tab == nullptr) {
    return std::nullopt;
  }

  const MergeSurfaceLayout surface_layout =
      ComputeMergeSurfaceLayout(editor_surface, *merge_tab);
  TextGridInteractionLayout grid =
      BuildMergeResultInteractionLayout(editor_surface, surface_layout, *merge_tab).text;
  PlaceGridOnRow(grid, merge_tab->result_viewport, merge_tab->result_viewport.cursor_visual_row());
  return CaretTextInputVisual(grid, merge_tab->result_viewport.cursor_visual_column(),
                              merge_tab->result_viewport.cursor_visual_row(), theme_.text_primary,
                              theme_.editor_background);
}

void WorkspaceShell::RenderMergeScrollbars(SDL_Renderer* renderer,
                                           const SDL_FRect& editor_surface,
                                           MergeTabState& merge_tab_state,
                                           const DiffSurfacePaint& paint) {
  MergeTabState* merge_tab = &merge_tab_state;
  if (renderer == nullptr) {
    return;
  }

  const MergeSurfaceLayout surface_layout =
      ComputeMergeSurfaceLayout(editor_surface, *merge_tab);
  const auto scroll_layout =
      ComputeMergeScrollLayout(editor_surface, surface_layout, *merge_tab);

  if (scroll_layout.vertical_scrollbar.has_value()) {
    const std::size_t line_count = MergeTotalVisualRowCount(*merge_tab);
    const SDL_FRect track = scroll_layout.vertical_scrollbar->track;
    const SDL_FRect lane = overview::LaneRect(track, editor_surface.x);
    const SDL_FRect inner_lane = overview::LaneInnerRect(lane);
    EnsureMergeOverviewMarkers(theme_, inner_lane, line_count, overview::ThemeMarkerToken(theme_),
                               *merge_tab);
    overview::DrawLane(renderer, theme_, lane, merge_tab->scrollbar_marker_cache);
    detail::DrawScrollbarTrack(renderer, theme_, track);
    detail::DrawScrollbarThumb(renderer, theme_, scroll_layout.vertical_scrollbar->thumb,
                       paint.vertical_bar_dragged);
  }

  if (scroll_layout.horizontal_scrollbar.has_value()) {
    detail::DrawScrollbar(renderer, theme_, scroll_layout.horizontal_scrollbar->track,
                  scroll_layout.horizontal_scrollbar->thumb,
                  paint.horizontal_bar_dragged);
  }
}

void WorkspaceShell::PaintMergePreview(SDL_Renderer* renderer, const MergeResultInteractionLayout& result,
                                       const std::pair<std::size_t, compare::MergeChoice>& preview,
                                       MergeTabState& merge_tab) {
  static const std::vector<editor::SyntaxTokenKind> kNoTokens;
  const auto& conflict = MergeVisualConflicts(merge_tab)[preview.first];
  const std::size_t preview_first_line =
      merge_tab.conflicts[preview.first].start_line;
  const std::span<const std::string> preview_lines =
      EnsureMergePreviewLines(merge_tab, preview.first, preview.second);
  if (preview_lines.empty()) {
    return;
  }
  const std::size_t preview_height_lines =
      std::max(preview_lines.size(), conflict.end_line > conflict.start_line
                                      ? conflict.end_line - conflict.start_line
                                      : std::size_t{1});
  const std::optional<SDL_FRect> preview_rect = ComputeVisibleLineRangeRect(
      result.rect, result.lines, conflict.start_line,
      conflict.start_line + preview_height_lines);
  if (!preview_rect.has_value()) {
    return;
  }
  render::FillRect(renderer, *preview_rect,
                 render::BlendColors(theme_.editor_background, theme_.diff_modified, 0.18f));
  for (std::size_t line = 0; line < preview_lines.size(); ++line) {
    std::array<char, 20> line_number_buf;
    const std::size_t content_line = conflict.start_line + line;
    if (content_line < result.lines.scroll_line) {
      continue;
    }
    const float y =
        result.lines.first_line_y +
        static_cast<float>(content_line - result.lines.scroll_line) *
            result.lines.line_height;
    if (y >= result.rect.y + result.rect.h) {
      break;
    }
    editor_text_renderer_.DrawStringOn(renderer, result.rect.x, y, theme_.line_number,
                                theme_.editor_background,
                                FormatLineNumber(preview_first_line + line + 1,
                                                 line_number_buf));
    const std::string& preview_text = preview_lines[line];
    const editor::LayoutLine preview_layout = editor::TextLayout::BuildVisibleLine(
        preview_text, merge_tab.horizontal_scroll,
        result.metrics.visible_columns, merge_tab.result_viewport.tab_size());
    editor::RowDecorationInput preview_input;
    preview_input.text_x = result.metrics.text_x;
    preview_input.y = y;
    preview_input.char_width = editor_text_renderer_.CharWidth();
    preview_input.line_height = result.lines.line_height;
    preview_input.row_visual_start = merge_tab.horizontal_scroll;
    preview_input.row_visual_end =
        merge_tab.horizontal_scroll + result.metrics.visible_columns;
    preview_input.text = preview_text;
    preview_input.line_length = preview_input.text.size();
    preview_input.tokens = &kNoTokens;
    preview_input.plain_color = theme_.text_primary;
    preview_input.layout = &preview_layout;
    preview_input.tab_size = merge_tab.result_viewport.tab_size();
    preview_input.has_background_fill = false;
    preview_input.text_renderer = &editor_text_renderer_;
    preview_input.theme = &theme_;
    editor::DecoratedTextRow& preview_row = merge_incoming_scratch_row_;
    editor::BuildDecoratedRow(preview_row, preview_input);
    editor::DecoratedTextGridRenderer().RenderRow(renderer, editor_text_renderer_, preview_row);
  }
  render::OutlineRect(renderer, *preview_rect, theme_.accent);
}

void WorkspaceShell::RenderMergeSurface(SDL_Renderer* renderer,
                                        const SDL_FRect& rect,
                                        MergeTabState& merge_tab,
                                        bool focused,
                                        const DiffSurfacePaint& paint) {
  if (renderer == nullptr || rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }

  util::PerformanceTrace::Scope trace_scope("WorkspaceShell::RenderMergeSurface");
  DrawFilledRect(renderer, rect, theme_.editor_background);

  const MergeSurfaceLayout surface = ComputeMergeSurfaceLayout(rect, merge_tab);
  const float content_width =
      std::max(0.0f, rect.w - (surface.show_vertical ? kWorkspaceDiffScrollbarReserve : 0.0f));
  const float content_height =
      std::max(0.0f, rect.h - (surface.show_horizontal ? kWorkspaceDiffScrollbarReserve : 0.0f));
  const MergeInteractionLayout interaction = BuildMergeInteractionLayout(rect, surface, merge_tab);
  const MergePaintPass pass{
      .renderer = renderer,
      .theme = theme_,
      .editor_text = editor_text_renderer_,
      .merge_tab = merge_tab,
      .paint = paint,
      .surface = surface,
      .interaction = interaction,
      .selected_hunk = merge_tab.conflicts.empty() ? 0 : std::min(merge_tab.selected_hunk, merge_tab.conflicts.size() - 1),
  };

  {
    util::PerformanceTrace::Scope chrome_scope("WorkspaceShell::RenderMergeSurface::Chrome");
    const MergeResolverStatus resolver_status =
        BuildMergeResolverStatus(merge_tab.resolver_progress_buffer, merge_tab, merge_tab.remaining_conflicted_files);
    PaintMergeHeader(renderer, theme_, text_renderer_, ComputeMergeHeader(rect, merge_tab),
                     merge_tab.status_message.empty() ? resolver_status.progress_label
                                                      : std::string_view(merge_tab.status_message),
                     paint);
    PaintMergeBaseBand(pass, content_width);
    render::FillHairline(renderer, MakeRect(rect.x, surface.rows_y - 6.0f, content_width, 1.0f), theme_.border);
    PaintMergeDividers(renderer, theme_, rect, content_height, surface, paint);
  }
  PaintMergeColumnTitles(pass);
  PaintMergeSideRows(pass, merge_incoming_scratch_row_, merge_current_scratch_row_);

  {
    const render::ScopedRenderClip result_clip(renderer, interaction.result.rect);
    editor_view_renderer_.Render(renderer, editor_text_renderer_, theme_, merge_tab.result_viewport,
                                 interaction.result.rect, focused && prepared_frame_draw_editor_caret_, "",
                                 std::nullopt, paint.blame, paint.diagnostics, nullptr, paint.bracket_match,
                                 paint.indent_guides, paint.render_whitespace, nullptr, nullptr, nullptr,
                                 paint.line_numbers);
  }

  PaintMergeConflictFrames(pass);
  const std::span<const MergeTrackedConflict> visual_conflicts = MergeVisualConflicts(merge_tab);
  if (const auto preview = HoveredMergePreview(merge_tab);
      preview.has_value() && preview->first < visual_conflicts.size()) {
    PaintMergePreview(renderer, interaction.result, *preview, merge_tab);
  }

  if (!merge_tab.hover_state.has_value() || merge_tab.hover_state->conflict_index >= visual_conflicts.size()) {
    return;
  }
  const MergeHoverState& hover = *merge_tab.hover_state;
  const MergeTrackedConflict& conflict = visual_conflicts[hover.conflict_index];
  if (!conflict.valid) {
    return;
  }
  switch (hover.kind) {
    case MergeHoverState::Kind::IncomingConflict:
    case MergeHoverState::Kind::IncomingAccept:
      PaintMergeConflictAction(pass, BuildMergeSourceActionButtonRect(surface, interaction, merge_tab, conflict, true),
                               "Accept Remote", hover.kind == MergeHoverState::Kind::IncomingAccept);
      break;
    case MergeHoverState::Kind::CurrentConflict:
    case MergeHoverState::Kind::CurrentAccept:
      PaintMergeConflictAction(pass, BuildMergeSourceActionButtonRect(surface, interaction, merge_tab, conflict, false),
                               "Accept Local", hover.kind == MergeHoverState::Kind::CurrentAccept);
      break;
    case MergeHoverState::Kind::ResultConflict:
    case MergeHoverState::Kind::ResultAction:
      PaintMergeResultActions(pass, conflict, hover);
      break;
    case MergeHoverState::Kind::None:
    default:
      break;
  }
}

}
