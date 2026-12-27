#include "workspace/shell/WorkspaceShell.h"

#include <array>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

#include "editor/DecoratedTextGridRenderer.h"
#include "editor/DiagnosticsRender.h"
#include "editor/GutterIconRegistry.h"
#include "editor/PluginDecorationStore.h"
#include "editor/IndentGuides.h"
#include "editor/RowDecorationBuilder.h"
#include "editor/SyntaxHighlighter.h"
#include "editor/TextLayout.h"
#include "render/DrawRecorder.h"
#include "render/Theme.h"
#include "util/PerformanceTrace.h"
#include "workspace/SettingFlags.h"
#include "workspace/render/DiffDividerGeometry.h"
#include "workspace/render/CompareMergeRender.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/render/DiffOverviewMarkers.h"
#include "workspace/render/CompareRowUnits.h"
#include "workspace/render/CompareReviewControls.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/render/ToolbarPaint.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/render/OverviewRuler.h"
#include "workspace/render/CompareVisibleLayoutCache.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

namespace microide::workspace {

namespace {

constexpr float kDiffRowTint = 0.17f;
constexpr float kDiffRowTintSelected = 0.26f;
constexpr float kDiffTokenTint = 0.42f;
constexpr float kDiffEdgeStripeWidth = 3.0f;
constexpr float kDiffGutterNumberInset = kDiffEdgeStripeWidth + 3.0f;

void DrawFittedText(const render::TextRenderer& font, SDL_Renderer* renderer, SDL_FPoint at, float width,
                    SDL_Color color, std::string_view text) {
  if (const std::string_view fitted = font.TruncateToWidthEphemeralView(text, width); !fitted.empty()) {
    font.DrawString(renderer, at.x, at.y, color, fitted);
  }
}

struct DiffSideStyle {
  SDL_Color background{};
  bool stripe = false;
  SDL_Color stripe_color{};
  SDL_Color token_fill{};
};

DiffSideStyle StyleDiffSide(const render::Theme& theme, compare::CompareSideChange change,
                            SDL_Color side_color, bool selected) {
  const SDL_Color base = selected ? theme.row_highlight : theme.editor_background;
  DiffSideStyle style{.background = base};
  switch (change) {
    case compare::CompareSideChange::Moved:
      side_color = theme.diff_moved;
      [[fallthrough]];
    case compare::CompareSideChange::Novel:
      style.background =
          render::BlendColors(base, side_color, selected ? kDiffRowTintSelected : kDiffRowTint);
      style.stripe = true;
      style.stripe_color = side_color;
      style.token_fill = render::BlendColors(base, side_color, kDiffTokenTint);
      break;
    case compare::CompareSideChange::LayoutOnly:
      style.stripe = true;
      style.stripe_color = theme.text_disabled;
      break;
    case compare::CompareSideChange::None:
      break;
  }
  return style;
}

SDL_Color CompareMarkerColor(const render::Theme& theme, compare::CompareRowKind kind) {
  switch (kind) {
    case compare::CompareRowKind::Added:
      return theme.diff_added;
    case compare::CompareRowKind::Deleted:
      return theme.diff_deleted;
    case compare::CompareRowKind::Modified:
      return theme.diff_modified;
    case compare::CompareRowKind::Unchanged:
    default:
      return theme.text_muted;
  }
}

char CompareRowMarker(compare::CompareRowKind kind) {
  switch (kind) {
    case compare::CompareRowKind::Added:
      return '+';
    case compare::CompareRowKind::Deleted:
      return '-';
    case compare::CompareRowKind::Modified:
      return '~';
    case compare::CompareRowKind::Unchanged:
    default:
      return ' ';
  }
}

bool AnySelectionSpansLines(std::span<const editor::TextViewportUndoHistory::SecondaryCaret> carets) {
  return std::ranges::any_of(carets, [](const auto& caret) {
    return caret.selection_anchor.has_value() && caret.selection_anchor->line != caret.position.line;
  });
}

void PaintCompareRowMarker(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text,
                           const CompareSurfaceLayout& surface, const compare::CompareRow& compare_row, float y,
                           bool selected) {
  const char marker = CompareRowMarker(compare_row.kind);
  const bool changed =
      compare_row.kind != compare::CompareRowKind::Unchanged && !compare::CompareRowIsLayoutOnly(compare_row);
  const SDL_Color color = changed    ? CompareMarkerColor(theme, compare_row.kind)
                          : selected ? theme.text_secondary
                                     : theme.text_muted;
  const float x = surface.center_x + std::min(1.0f, std::max(0.0f, surface.divider_width - 1.0f));
  DrawFittedText(text, renderer, SDL_FPoint{x, y}, surface.divider_width, color, std::string_view(&marker, 1));
}

void PaintCompareFrame(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text,
                       const SDL_FRect& rect, const CompareSurfaceLayout& surface, const CompareTabState& compare_tab,
                       float content_width, float content_height) {
  render::FillHairline(renderer, MakeRect(rect.x, surface.rows_y - 6.0f, content_width, 1.0f), theme.border);
  const float divider_top = DiffDividerTop(rect, surface.header_y);
  const float divider_height = std::max(0.0f, content_height - (divider_top - rect.y));
  for (const float x : {surface.center_x, surface.right_x - 1.0f}) {
    render::FillHairline(renderer, MakeRect(x, divider_top, 1.0f, divider_height), theme.border);
  }
  const auto draw_label = [&](float x, float width, std::string_view label) {
    text.DrawString(renderer, x + surface.gutter_width, surface.header_y, theme.text_secondary,
                    text.TruncateToWidthEphemeralView(label, width - kDiffPaneInset));
  };
  draw_label(surface.left_x, surface.left_width, compare_tab.left_label);
  draw_label(surface.right_x, surface.right_width, compare_tab.right_label);
}

void ComputeCompareIndentGuides(const CompareTabState* compare_tab, const CompareSurfaceLayout& surface,
                                std::vector<editor::IndentGuideRun>& compare_guide_left_runs_,
                                std::vector<editor::IndentGuideRun>& compare_guide_right_runs_) {
  thread_local std::vector<std::string_view> compare_guide_left_texts_;
  thread_local std::vector<std::string_view> compare_guide_right_texts_;
  thread_local std::vector<std::size_t> compare_guide_row_indices_;
  compare_guide_left_texts_.clear();
  compare_guide_right_texts_.clear();
  compare_guide_left_texts_.reserve(static_cast<std::size_t>(surface.visible_rows));
  compare_guide_right_texts_.reserve(static_cast<std::size_t>(surface.visible_rows));
  for (int row = 0; row < surface.visible_rows; ++row) {
    const int visual_index = compare_tab->scroll_row + row;
    if (visual_index < 0 || static_cast<std::size_t>(visual_index) >= CompareTabVisualRowCount(*compare_tab)) {
      break;
    }
    const DiffWrapRow guide_wrap_row = compare_tab->wrap_layout.RowAt(static_cast<std::size_t>(visual_index));
    const compare::ComparePresentationRow* guide_row = CompareTabPresentationRowAt(*compare_tab, guide_wrap_row.unit);
    const compare::CompareRow* model_row = guide_row != nullptr &&
                                                   guide_row->kind == compare::ComparePresentationRowKind::Model &&
                                                   guide_row->model_row_index < compare_tab->model.rows.size()
                                               ? &compare_tab->model.rows[guide_row->model_row_index]
                                               : nullptr;
    compare_guide_left_texts_.push_back(model_row != nullptr && guide_wrap_row.left_present
                                            ? std::string_view(model_row->left_text)
                                            : std::string_view{});
    compare_guide_right_texts_.push_back(model_row != nullptr && guide_wrap_row.right_present
                                             ? std::string_view(model_row->right_text)
                                             : std::string_view{});
  }
  compare_guide_row_indices_.resize(compare_guide_left_texts_.size());
  for (std::size_t i = 0; i < compare_guide_row_indices_.size(); ++i) {
    compare_guide_row_indices_[i] = i;
  }
  const std::size_t tab_size = compare_tab->right_viewport.tab_size();
  const std::size_t indent_width =
      compare_tab->right_viewport.indent_width() == 0 ? 1 : compare_tab->right_viewport.indent_width();
  editor::ComputeIndentGuides(editor::LineSpan(compare_guide_left_texts_), compare_guide_row_indices_, tab_size,
                              indent_width,
                              SIZE_MAX, 0, &compare_guide_left_runs_);
  editor::ComputeIndentGuides(editor::LineSpan(compare_guide_right_texts_), compare_guide_row_indices_, tab_size,
                              indent_width,
                              SIZE_MAX, 0, &compare_guide_right_runs_);
}

struct CompareControlPainter {
  SDL_Renderer* renderer = nullptr;
  const render::Theme& theme;
  render::TextRenderer& text;
  const CompareTabState& compare_tab;

  void DrawRowAction(const SDL_FRect& rect, std::string_view label, bool hovered) const {
    detail::DrawTextAction(text, renderer, theme, rect, label, detail::TextActionState{.hovered = hovered});
  }
  bool Hovered(CompareHoverKind kind, std::size_t presentation_row, int hunk) const {
    return compare_tab.hover_state.has_value() && compare_tab.hover_state->kind == kind &&
           compare_tab.hover_state->presentation_row == presentation_row && compare_tab.hover_state->hunk == hunk;
  }
};

void PaintCompareSummaryRow(const CompareControlPainter& control_painter,
                            const SDL_FRect& rect, const CompareSurfaceLayout& surface,
                            const CompareControlGeometry& control_geometry, float content_width,
                            const compare::ComparePresentationRow* presentation_row, std::size_t presentation_index,
                            int row, float y, bool selected) {
  SDL_Renderer* const renderer = control_painter.renderer;
  const render::Theme& theme = control_painter.theme;
  render::TextRenderer& text = control_painter.text;
  const CompareTabState* const compare_tab = &control_painter.compare_tab;
  const SDL_Color summary_background =
      selected ? theme.row_highlight : render::BlendColors(theme.editor_background, theme.surface_background, 0.24f);
  const SDL_FRect row_rect = MakeRect(rect.x, y - 1.0f, content_width, surface.line_height);
  render::FillRect(renderer, row_rect, summary_background);
  const std::string& summary = presentation_row->display_summary_text;
  float summary_width = content_width - 2.0f * kDiffPaneInset;
  if (presentation_row->kind == compare::ComparePresentationRowKind::ReviewNote) {
    const CompareNoteActionRects note = BuildCompareNoteActionRects(text, control_geometry, row);
    const SDL_Color block_fill = render::BlendColors(theme.editor_background, theme.accent, 0.16f);
    render::FillRect(renderer, note.block, block_fill);
    render::OutlineRect(renderer, note.block, render::BlendColors(theme.border, theme.accent, 0.5f));
    render::FillRect(renderer, MakeRect(note.block.x, note.block.y, 3.0f, note.block.h), theme.accent);
    const std::string_view caption = CompareNoteCaption(*compare_tab, presentation_row->hunk_index);
    const float caption_x = note.text_x;
    const float caption_width = text.MeasureWidth(caption);
    const float text_limit = note.text_right_edge;
    if (caption_x + caption_width < text_limit) {
      const bool sent = CompareNoteSent(*compare_tab, presentation_row->hunk_index);
      text.DrawStringOn(renderer, caption_x, y, sent ? theme.text_muted : theme.accent, block_fill, caption);
      text.DrawStringOn(
          renderer, caption_x + caption_width, y, sent ? theme.text_muted : theme.text_primary, block_fill,
          text.TruncateToWidthEphemeralView(presentation_row->summary_text, text_limit - caption_x - caption_width));
    }
    control_painter.DrawRowAction(
        note.edit, kCompareNoteEditLabel,
        control_painter.Hovered(CompareHoverKind::NoteEdit, presentation_index, presentation_row->hunk_index));
    control_painter.DrawRowAction(
        note.remove, kCompareNoteDeleteLabel,
        control_painter.Hovered(CompareHoverKind::NoteDelete, presentation_index, presentation_row->hunk_index));
    return;
  }
  if (presentation_row->kind == compare::ComparePresentationRowKind::CollapsedContext) {
    const SDL_FRect block_rect =
        CompareCollapsedContextBlockRect(rect, surface.rows_y, surface.line_height, surface.show_vertical, row);
    render::FillRect(
        renderer, block_rect,
        selected ? theme.chrome_active : render::BlendColors(theme.surface_raised, theme.editor_background, 0.30f));
    render::OutlineRect(renderer, block_rect, selected ? theme.accent : theme.border);
    const auto action_rects = BuildCollapsedContextActionRects(
        text, block_rect, presentation_row->previous_hunk_index >= 0, presentation_row->next_hunk_index >= 0);
    const auto hovered_action = [&compare_tab, presentation_index, presentation_row](CompareHoverKind kind) {
      return compare_tab->hover_state.has_value() && compare_tab->hover_state->kind == kind &&
             compare_tab->hover_state->presentation_row == presentation_index &&
             compare_tab->hover_state->collapsed_run_start_model_row ==
                 presentation_row->collapsed_run_start_model_row &&
             compare_tab->hover_state->collapsed_run_length == presentation_row->collapsed_run_length;
    };
    const float summary_x = block_rect.x + kDiffPaneInset;
    summary_width = std::max(0.0f, action_rects.text_right_edge - summary_x);
    if (action_rects.previous_rect.has_value()) {
      control_painter.DrawRowAction(*action_rects.previous_rect, "Show previous 20",
                                    hovered_action(CompareHoverKind::CollapsedContextPreviousAction));
    }
    if (action_rects.all_rect.has_value()) {
      control_painter.DrawRowAction(*action_rects.all_rect, "Show all",
                                    hovered_action(CompareHoverKind::CollapsedContextAllAction));
    }
    if (action_rects.next_rect.has_value()) {
      control_painter.DrawRowAction(*action_rects.next_rect, "Show next 20",
                                    hovered_action(CompareHoverKind::CollapsedContextNextAction));
    }
    text.DrawString(renderer, summary_x, y, selected ? theme.text_primary : theme.text_secondary,
                    text.TruncateToWidthEphemeralView(summary, summary_width));
  } else {
    text.DrawString(renderer, surface.left_x + surface.gutter_width, y,
                    selected ? theme.text_primary : theme.text_muted,
                    text.TruncateToWidthEphemeralView(summary, summary_width));
  }
}

void PaintCompareHeader(const CompareControlPainter& control_painter,
                        const CompareHeader& header,
                        const DiffSurfacePaint& paint) {
  SDL_Renderer* const renderer = control_painter.renderer;
  const render::Theme& theme = control_painter.theme;
  render::TextRenderer& text = control_painter.text;
  const CompareTabState& compare_tab = control_painter.compare_tab;
  PaintToolbar(renderer, header.toolbar, header.Items(), paint.pointer, paint.header_menu_open, theme, text);
  std::array<char, kCompareHeaderFactsBytes> facts_buffer{};
  const CompareHeaderText line = LayOutCompareHeaderText(text, header.status, compare_tab, facts_buffer);
  const std::string_view primary = line.facts.substr(0, line.primary_length);
  text.DrawString(renderer, line.rect.x, line.text_y, theme.text_primary, primary);
  const std::size_t stable_end = std::max(primary.size(), line.stable_length);
  const auto draw_secondary = [&](std::size_t from, std::size_t to) {
    if (from < to) {
      text.DrawString(renderer, line.rect.x + text.MeasureWidth(line.facts.substr(0, from)), line.text_y,
                      theme.text_secondary, line.facts.substr(from, to - from));
    }
  };
  draw_secondary(primary.size(), stable_end);
  draw_secondary(stable_end, line.facts.size());
}

void PaintCompareHunkControls(const CompareControlPainter& control_painter,
                              const CompareHunkReviewRects& controls,
                              std::size_t presentation_index,
                              int hunk) {
  const compare::BranchReviewMarkerStatus status = CompareHunkReviewStatus(control_painter.compare_tab, hunk);
  if (controls.toggle.has_value()) {
    PaintToolbarButton(control_painter.renderer,
                       ToolbarButtonPaint{.rect = *controls.toggle,
                                          .glyph = ToolbarGlyph::Check,
                                          .kind = ToolbarItemKind::Toggle,
                                          .hovered = control_painter.Hovered(CompareHoverKind::HunkToggleReviewed,
                                                                             presentation_index, hunk),
                                          .active = status == compare::BranchReviewMarkerStatus::Reviewed},
                       control_painter.theme, control_painter.text);
  }
  if (controls.comment.has_value()) {
    PaintToolbarButton(
        control_painter.renderer,
        ToolbarButtonPaint{.rect = *controls.comment,
                           .glyph = ToolbarGlyph::Comment,
                           .hovered = control_painter.Hovered(CompareHoverKind::HunkComment, presentation_index, hunk)},
        control_painter.theme, control_painter.text);
  }
}
}

void EnsureCompareOverviewMarkers(const render::Theme& theme,
                                  const SDL_FRect& inner_lane,
                                  std::uint64_t theme_token,
                                  CompareTabState& compare_tab) {
  const std::size_t marker_rows = CompareTabVisualRowCount(compare_tab);
  const std::pair columns{compare_tab.wrap_layout.built_left_columns(), compare_tab.wrap_layout.built_right_columns()};
  if (compare_tab.scrollbar_marker_cache_valid &&
      compare_tab.scrollbar_marker_cache_revision == compare_tab.presentation_revision &&
      compare_tab.scrollbar_marker_cache_rows == marker_rows &&
      compare_tab.scrollbar_marker_cache_columns == columns &&
      compare_tab.scrollbar_marker_cache_theme_token == theme_token &&
      RectsEqual(compare_tab.scrollbar_marker_cache_track, inner_lane)) {
    return;
  }

  BuildCompareScrollbarRunsInto(compare_tab.presentation, compare_tab.model,
                                compare_tab.scrollbar_run_scratch);
  const std::vector<CompareScrollbarRun>& runs = compare_tab.scrollbar_run_scratch;
  std::vector<overview::MarkerInput>& inputs = compare_tab.scrollbar_marker_input_scratch;
  inputs.clear();
  inputs.reserve(runs.size());
  for (const CompareScrollbarRun& run : runs) {
    inputs.push_back(overview::MarkerInput{
        .start_row = static_cast<int>(ComparePresentationRowToVisualRow(
            compare_tab, static_cast<std::size_t>(std::max(0, run.start_row)))),
        .end_row = static_cast<int>(
            compare_tab.wrap_layout.FirstRowPastUnits(static_cast<std::size_t>(std::max(0, run.end_row)))),
        .color = run.layout_only ? theme.text_disabled
                 : run.moved     ? theme.diff_moved
                                 : CompareMarkerColor(theme, run.kind),
        .priority = 0});
  }
  overview::BuildMarkersInto(inner_lane, marker_rows, inputs,
                             compare_tab.scrollbar_marker_cache);
  compare_tab.scrollbar_marker_cache_track = inner_lane;
  compare_tab.scrollbar_marker_cache_revision = compare_tab.presentation_revision;
  compare_tab.scrollbar_marker_cache_rows = marker_rows;
  compare_tab.scrollbar_marker_cache_columns = columns;
  compare_tab.scrollbar_marker_cache_theme_token = theme_token;
  compare_tab.scrollbar_marker_cache_valid = true;
}

class CompareRowColumnMap {
 public:
  CompareRowColumnMap(std::string_view text, std::size_t tab_size)
      : text_(text),
        tab_size_(tab_size),
        needed_(text.size() <= kMaxMappedBytes && !editor::TextLayout::VisualColumnsAreIdentity(text)) {}

  const editor::TextLayout::LineVisualColumnMap* Ensure() {
    if (needed_ && !map_.has_value()) {
      map_.emplace(text_, tab_size_);
    }
    return Built();
  }
  const editor::TextLayout::LineVisualColumnMap* Built() const { return map_.has_value() ? &*map_ : nullptr; }

 private:
  static constexpr std::size_t kMaxMappedBytes = 1u << 20;

  std::string_view text_;
  std::size_t tab_size_ = 0;
  bool needed_ = false;
  std::optional<editor::TextLayout::LineVisualColumnMap> map_;
};

struct WorkspaceShell::CompareRowsPass {
  SDL_Renderer* renderer = nullptr;
  CompareTabState* compare_tab = nullptr;
  const CompareSurfaceLayout* surface = nullptr;
  const editor::DecoratedTextGridRenderer* row_renderer = nullptr;
  bool wrapped = false;
  bool render_whitespace_enabled = false;
  bool draw_compare_caret = false;
  float char_width_px = 0.0f;
  std::span<const editor::PublishedDiagnostic> right_diagnostics;
  const editor::FileDecorations* right_plugin_decorations = nullptr;
  const std::optional<editor::EditorBlameOverlay>* blame_overlay = nullptr;
  std::size_t* blame_index = nullptr;
  std::optional<editor::BracketMatchPair> bracket_match_pair;
  const TextGridInteractionLayout* right_interaction = nullptr;
  std::optional<editor::SelectionRange> right_selection;
  std::span<const editor::TextViewportUndoHistory::SecondaryCaret> right_secondaries;
  bool right_secondaries_span_lines = false;
  const std::vector<editor::IndentGuideRun>* left_guides = nullptr;
  const std::vector<editor::IndentGuideRun>* right_guides = nullptr;
  editor::WhitespaceWalkCursor* left_whitespace_cursor = nullptr;
  editor::WhitespaceWalkCursor* right_whitespace_cursor = nullptr;

  std::span<const editor::TextViewportUndoHistory::SecondaryCaret> RightSecondariesOnLine(std::size_t line) const {
    if (right_secondaries_span_lines) {
      return right_secondaries;
    }
    const auto lower =
        std::lower_bound(right_secondaries.begin(), right_secondaries.end(), line,
                         [](const auto& caret, std::size_t value) { return caret.position.line < value; });
    const auto upper = std::upper_bound(lower, right_secondaries.end(), line, [](std::size_t value, const auto& caret) {
      return value < caret.position.line;
    });
    return right_secondaries.subspan(static_cast<std::size_t>(lower - right_secondaries.begin()),
                                     static_cast<std::size_t>(upper - lower));
  }

  void AppendGuides(std::vector<editor::DecoratedTextFill>& fills, const std::vector<editor::IndentGuideRun>& runs,
                    std::size_t visible_row, std::size_t row_start, std::size_t row_end, float text_x, float y,
                    SDL_Color color) const {
    for (const editor::IndentGuideRun& guide : runs) {
      if (visible_row < guide.start_row || visible_row > guide.end_row) {
        continue;
      }
      if (guide.column < row_start || guide.column >= row_end) {
        continue;
      }
      fills.push_back(editor::DecoratedTextFill{
          .rect = MakeRect(text_x + static_cast<float>(guide.column - row_start) * char_width_px, y - 1.0f, 1.0f,
                           surface->line_height),
          .color = color,
      });
    }
  }

  void AppendRightColumnFills(const compare::CompareRow& compare_row, std::size_t line, CompareRowColumnMap& columns,
                              const render::Theme& theme, std::vector<editor::RowFillSpan>& fills) const;
  void DrawRightGutter(const CompareSidePaint& side, std::size_t line, const render::Theme& theme,
                       const render::TextRenderer& text) const;
  void DrawRightCarets(const CompareSidePaint& side, std::size_t line, CompareRowColumnMap& columns,
                       const render::Theme& theme) const;
  void DrawRightBlame(const CompareSidePaint& side, std::size_t line, const render::Theme& theme,
                      const render::TextRenderer& text) const;
};

struct WorkspaceShell::CompareSidePaint {
  int row = 0;
  float y = 0.0f;
  bool selected = false;
  std::size_t model_index = 0;
  int visual_index = 0;
  std::size_t presentation_index = 0;
  DiffWrapRow wrap_row{};
  const compare::CompareRow* compare_row = nullptr;
  SDL_Color color{};
  SDL_Color row_background{};
  std::size_t row_start = 0;
  std::size_t row_end = 0;
  DiffSideStyle style{};
  bool line_number_hidden = false;
};

void WorkspaceShell::CompareRowsPass::AppendRightColumnFills(const compare::CompareRow& compare_row, std::size_t line,
                                                             CompareRowColumnMap& columns, const render::Theme& theme,
                                                             std::vector<editor::RowFillSpan>& fills) const {
  const auto append_selection = [&](const editor::SelectionRange& sel) {
    if (line < sel.start.line || line > sel.end.line) {
      return;
    }
    columns.Ensure();
    fills.push_back(editor::RowFillSpan{
        .start_column = line == sel.start.line ? sel.start.column : 0,
        .end_column = line == sel.end.line ? sel.end.column : compare_row.right_text.size(),
        .color = theme.selection_fill,
        .geometry = editor::RowFillSpan::Geometry::kRange,
    });
  };
  if (right_selection.has_value()) {
    append_selection(*right_selection);
  }
  for (const auto& caret : RightSecondariesOnLine(line)) {
    if (!caret.selection_anchor.has_value()) {
      continue;
    }
    editor::SelectionRange sel{*caret.selection_anchor, caret.position};
    if (sel.end.line < sel.start.line || (sel.end.line == sel.start.line && sel.end.column < sel.start.column)) {
      std::swap(sel.start, sel.end);
    }
    append_selection(sel);
  }
  if (bracket_match_pair.has_value()) {
    const auto append_bracket_cell = [&](std::size_t bracket_line, std::size_t bracket_column) {
      if (bracket_line != line || bracket_column >= compare_row.right_text.size()) {
        return;
      }
      columns.Ensure();
      fills.push_back(editor::RowFillSpan{
          .start_column = bracket_column,
          .end_column = bracket_column + 1,
          .color = theme.bracket_match_background,
          .geometry = editor::RowFillSpan::Geometry::kSingleCell,
      });
    };
    append_bracket_cell(bracket_match_pair->open_line, bracket_match_pair->open_column);
    append_bracket_cell(bracket_match_pair->close_line, bracket_match_pair->close_column);
  }
}

void WorkspaceShell::CompareRowsPass::DrawRightGutter(const CompareSidePaint& side, std::size_t line,
                                                      const render::Theme& theme,
                                                      const render::TextRenderer& text) const {
  if (const auto severity = editor::HighestDiagnosticSeverityForLine(right_diagnostics, line); severity.has_value()) {
    editor::DrawDiagnosticGutterMarker(renderer, theme, surface->right_x, side.y, surface->gutter_width,
                                       surface->line_height, *severity);
  }
  if (right_plugin_decorations != nullptr) {
    const std::span<const editor::GutterMarkDecoration> marks =
        right_plugin_decorations->GutterMarksForLine(static_cast<std::uint32_t>(line));
    if (!marks.empty()) {
      editor::GutterIconRegistry::Draw(renderer, marks.front().shape, marks.front().color, surface->right_x, side.y,
                                       surface->gutter_width, surface->line_height);
    }
  }
  std::array<char, 20> line_number_buf;
  DrawFittedText(text, renderer, SDL_FPoint{surface->right_x + kDiffGutterNumberInset, side.y},
                 surface->gutter_width - 4.0f - kDiffGutterNumberInset,
                 side.selected ? theme.current_line_number : theme.line_number,
                 FormatLineNumber(line + 1, line_number_buf));
}

void WorkspaceShell::CompareRowsPass::DrawRightCarets(const CompareSidePaint& side, std::size_t line,
                                                      CompareRowColumnMap& columns, const render::Theme& theme) const {
  const auto draw_caret = [&](std::size_t column) {
    const editor::TextLayout::LineVisualColumnMap* caret_map = columns.Ensure();
    const std::size_t caret_visual =
        caret_map != nullptr ? caret_map->VisualColumnFor(column) : std::min(column, side.compare_row->right_text.size());
    const bool on_this_row =
        wrapped ? compare_tab->wrap_layout.RowForUnitColumn(side.presentation_index, caret_visual, true) ==
                      static_cast<std::size_t>(side.visual_index)
                : caret_visual >= side.row_start && caret_visual <= side.row_end;
    if (!on_this_row) {
      return;
    }
    const std::size_t caret_cell = wrapped ? side.wrap_row.right_indent + (caret_visual - side.row_start) : caret_visual;
    render::FillRect(renderer,
                   MakeRect(TextGridCursorX(*right_interaction, caret_cell), side.y - 1.0f, 1.5f, surface->line_height),
                   theme.cursor);
  };
  if (line == compare_tab->right_viewport.cursor_line()) {
    draw_caret(compare_tab->right_viewport.cursor_column());
  }
  for (const auto& caret : RightSecondariesOnLine(line)) {
    if (caret.position.line == line) {
      draw_caret(caret.position.column);
    }
  }
}

void WorkspaceShell::CompareRowsPass::DrawRightBlame(const CompareSidePaint& side, std::size_t line,
                                                     const render::Theme& theme,
                                                     const render::TextRenderer& text) const {
  if (!blame_overlay->has_value() || !(*blame_overlay)->visible) {
    return;
  }
  const bool last_row_of_line =
      !wrapped || compare_tab->wrap_layout.RowForUnitColumn(side.presentation_index,
                                                            std::numeric_limits<std::size_t>::max(),
                                                            true) == static_cast<std::size_t>(side.visual_index);
  if (!last_row_of_line) {
    return;
  }
  const auto& lines = (*blame_overlay)->lines;
  while (*blame_index < lines.size() && lines[*blame_index].line_index < line) {
    ++*blame_index;
  }
  if (*blame_index < lines.size() && lines[*blame_index].line_index == line) {
    const editor::EditorBlameLine& blame = lines[*blame_index];
    text.DrawStringOn(renderer, blame.rect.x, blame.rect.y, theme.text_disabled, side.row_background, blame.text);
  }
}

void WorkspaceShell::RenderCompareSurface(SDL_Renderer* renderer,
                                          const SDL_FRect& rect,
                                          CompareTabState& compare_tab_state,
                                          bool draw_compare_caret,
                                          const CompareRenderProjectInputs& project_inputs) {
  CompareTabState* compare_tab = &compare_tab_state;
  if (renderer == nullptr || rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }

  util::PerformanceTrace::Scope trace_scope("WorkspaceShell::RenderCompareSurface");
  if (render::ActiveDrawRecorder() == nullptr) {
    ++render_compare_surface_invocation_count_;
  }
  static const editor::DecoratedTextGridRenderer kDecoratedRowRenderer;

  DrawFilledRect(renderer, rect, theme_.editor_background);

  const CompareSurfaceLayout surface = ComputeCompareSurfaceLayout(rect, *compare_tab);
  const std::size_t visible_start_row = static_cast<std::size_t>(std::max(0, compare_tab->scroll_row));
  {
    util::PerformanceTrace::Scope layouts_scope(
        "WorkspaceShell::RenderCompareSurface::VisibleLayouts");
    PrepareCompareVisibleLayoutsForWindow(
        *compare_tab, visible_start_row,
        visible_start_row + static_cast<std::size_t>(std::max(1, surface.visible_rows)),
        surface.left_visible_columns, surface.right_visible_columns);
  }
  const TextGridInteractionLayout right_interaction =
      BuildCompareRightInteractionLayout(surface, *compare_tab);
  const std::optional<editor::SelectionRange> right_selection =
      compare_tab->right_view_active ? compare_tab->right_viewport.selection_range() : std::nullopt;
  const std::span<const editor::TextViewportUndoHistory::SecondaryCaret> right_secondaries =
      compare_tab->right_view_active
          ? compare_tab->right_viewport.secondary_caret_range_view()
          : std::span<const editor::TextViewportUndoHistory::SecondaryCaret>{};
  const DiffSurfacePaint& paint = *project_inputs.paint;
  const float bottom_reserved =
      surface.show_horizontal ? kWorkspaceDiffScrollbarReserve : 0.0f;
  const float right_reserved =
      surface.show_vertical ? kWorkspaceDiffScrollbarReserve : 0.0f;
  const float content_width = std::max(0.0f, rect.w - right_reserved);
  const float content_height = std::max(0.0f, rect.h - bottom_reserved);
  std::size_t blame_index = 0;
  PaintCompareFrame(renderer, theme_, editor_text_renderer_, rect, surface, *compare_tab, content_width,
                    content_height);
  PaintCompareHeader(CompareControlPainter{.renderer = renderer,
                                           .theme = theme_,
                                           .text = text_renderer_,
                                           .compare_tab = *compare_tab},
                     ComputeCompareHeader(rect, *compare_tab), paint);
  const CompareControlGeometry control_geometry = MakeCompareControlGeometry(rect, surface);
  const CompareControlPainter control_painter{
      .renderer = renderer, .theme = theme_, .text = editor_text_renderer_, .compare_tab = *compare_tab};

  util::PerformanceTrace::Scope side_rows_scope("WorkspaceShell::RenderCompareSurface::SideRows");
  const bool wrapped = compare_tab->wrap_layout.active();
  const std::optional<editor::BracketMatchPair> bracket_match_pair = CompareBracketMatch(*compare_tab, paint.bracket_match);

  thread_local std::vector<editor::IndentGuideRun> compare_guide_left_runs_;
  thread_local std::vector<editor::IndentGuideRun> compare_guide_right_runs_;
  compare_guide_left_runs_.clear();
  compare_guide_right_runs_.clear();
  if (paint.indent_guides) {
    ComputeCompareIndentGuides(compare_tab, surface, compare_guide_left_runs_, compare_guide_right_runs_);
  }

  editor::WhitespaceWalkCursor left_whitespace_cursor;
  editor::WhitespaceWalkCursor right_whitespace_cursor;
  const CompareRowsPass rows{
      .renderer = renderer,
      .compare_tab = compare_tab,
      .surface = &surface,
      .row_renderer = &kDecoratedRowRenderer,
      .wrapped = wrapped,
      .render_whitespace_enabled = paint.render_whitespace,
      .draw_compare_caret = draw_compare_caret,
      .char_width_px = editor_text_renderer_.CharWidth(),
      .right_diagnostics = paint.diagnostics,
      .right_plugin_decorations = paint.decorations,
      .blame_overlay = &paint.blame,
      .blame_index = &blame_index,
      .bracket_match_pair = bracket_match_pair,
      .right_interaction = &right_interaction,
      .right_selection = right_selection,
      .right_secondaries = right_secondaries,
      .right_secondaries_span_lines = AnySelectionSpansLines(right_secondaries),
      .left_guides = &compare_guide_left_runs_,
      .right_guides = &compare_guide_right_runs_,
      .left_whitespace_cursor = &left_whitespace_cursor,
      .right_whitespace_cursor = &right_whitespace_cursor,
  };
  for (int row = 0; row < surface.visible_rows; ++row) {
    const int visual_index = compare_tab->scroll_row + row;
    if (visual_index < 0 ||
        static_cast<std::size_t>(visual_index) >= CompareTabVisualRowCount(*compare_tab)) {
      break;
    }
    const DiffWrapRow wrap_row =
        compare_tab->wrap_layout.RowAt(static_cast<std::size_t>(visual_index));
    const std::size_t presentation_index = wrap_row.unit;

    const compare::ComparePresentationRow* presentation_row =
        CompareTabPresentationRowAt(*compare_tab, presentation_index);
    if (presentation_row == nullptr) {
      break;
    }

    const float y = surface.rows_y + static_cast<float>(row) * surface.line_height;
    const bool selected = presentation_index == compare_tab->selected_row;
    if (presentation_row->kind != compare::ComparePresentationRowKind::Model) {
      PaintCompareSummaryRow(control_painter, rect, surface, control_geometry, content_width,
                             presentation_row, presentation_index, row, y, selected);
      continue;
    }

    const std::size_t model_index = presentation_row->model_row_index;
    if (model_index >= compare_tab->model.rows.size()) {
      break;
    }

    const auto& compare_row = compare_tab->model.rows[model_index];
    if (selected) {
      DrawFilledRect(renderer, MakeRect(rect.x + 1.0f, y - 1.0f, 2.0f, surface.line_height),
                     theme_.accent);
      DrawFilledRect(renderer,
                     MakeRect(rect.x + content_width - 3.0f, y - 1.0f, 2.0f, surface.line_height),
                     theme_.accent);
    }

    CompareSidePaint side{.row = row,
                          .y = y,
                          .selected = selected,
                          .model_index = model_index,
                          .visual_index = visual_index,
                          .presentation_index = presentation_index,
                          .wrap_row = wrap_row,
                          .compare_row = &compare_row,
                          .color = selected ? theme_.text_primary : theme_.text_secondary,
                          .row_start = wrapped ? wrap_row.left_start : compare_tab->horizontal_scroll,
                          .row_end = wrapped ? wrap_row.left_end
                                             : compare_tab->horizontal_scroll + surface.left_visible_columns,
                          .style = StyleDiffSide(theme_, compare::LeftSideChange(compare_row), theme_.diff_deleted,
                                                 selected)};
    side.row_background = side.style.background;
    PaintCompareLeftSide(rows, side);
    const int hunk_controls_hunk = CompareHunkControlsOnRow(*compare_tab, wrap_row, row);
    const CompareHunkReviewRects hunk_controls =
        hunk_controls_hunk >= 0 ? BuildCompareHunkReviewRects(control_geometry, *compare_tab, hunk_controls_hunk, row)
                                : CompareHunkReviewRects{};
    side.style = StyleDiffSide(theme_, compare::RightSideChange(compare_row), theme_.diff_added, selected);
    side.row_background = side.style.background;
    side.row_start = wrapped ? wrap_row.right_start : compare_tab->horizontal_scroll;
    side.row_end = wrapped ? wrap_row.right_end : compare_tab->horizontal_scroll + surface.right_visible_columns;
    side.line_number_hidden = hunk_controls.toggle.has_value() || hunk_controls.comment.has_value();
    PaintCompareRightSide(rows, side);
    if (wrap_row.first) {
      PaintCompareRowMarker(renderer, theme_, editor_text_renderer_, surface, compare_row, y, selected);
    }
    if (hunk_controls_hunk >= 0) {
      PaintCompareHunkControls(control_painter, hunk_controls, presentation_index, hunk_controls_hunk);
    }
  }
}

void WorkspaceShell::PaintCompareLeftSide(const CompareRowsPass& rows, const CompareSidePaint& side) {
  const SDL_Color left_color = side.color;
  const SDL_Color left_row_background = side.row_background;
  const std::size_t left_row_start = side.row_start;
  const std::size_t left_row_end = side.row_end;
  const DiffSideStyle& left_style = side.style;
  SDL_Renderer* const renderer = rows.renderer;
  CompareTabState* const compare_tab = rows.compare_tab;
  const CompareSurfaceLayout& surface = *rows.surface;
  const editor::DecoratedTextGridRenderer& kDecoratedRowRenderer = *rows.row_renderer;
  const bool wrapped = rows.wrapped;
  const bool render_whitespace_enabled = rows.render_whitespace_enabled;
  const float char_width_px = rows.char_width_px;
  const std::vector<editor::IndentGuideRun>& compare_guide_left_runs_ = *rows.left_guides;
  editor::WhitespaceWalkCursor& left_whitespace_cursor = *rows.left_whitespace_cursor;
  const int row = side.row;
  const float y = side.y;
  const bool selected = side.selected;
  const std::size_t model_index = side.model_index;
  const DiffWrapRow& wrap_row = side.wrap_row;
  const compare::CompareRow& compare_row = *side.compare_row;
  if (compare_row.left_line > 0 && wrap_row.left_present) {
    std::array<char, 20> line_number_buf;
    const std::vector<editor::SyntaxTokenKind>* cached_tokens = &CompareRowLeftTokens(*compare_tab, compare_row);
    const std::vector<compare::CompareTextSpan>& left_changed_spans = compare_row.left_changed_spans;
    editor::RowDecorationInput left_input;
    left_input.text_x =
        surface.left_x + surface.gutter_width + static_cast<float>(wrap_row.left_indent) * char_width_px;
    left_input.y = y;
    left_input.char_width = char_width_px;
    left_input.line_height = surface.line_height;
    left_input.row_visual_start = left_row_start;
    left_input.row_visual_end = left_row_end;
    left_input.text = compare_row.left_text;
    left_input.line_length = left_input.text.size();
    left_input.tokens = cached_tokens;
    left_input.plain_color = selected ? theme_.text_primary : left_color;
    left_input.has_background_fill = true;
    left_input.background_fill = editor::DecoratedTextFill{
        .rect = MakeRect(surface.left_x, y - 1.0f, surface.gutter_width + surface.left_width, surface.line_height),
        .color = left_row_background,
    };
    left_input.has_edge_stripe = left_style.stripe;
    if (left_style.stripe) {
      left_input.edge_stripe_fill = editor::DecoratedTextFill{
          .rect = MakeRect(surface.left_x, y - 1.0f, kDiffEdgeStripeWidth, surface.line_height),
          .color = left_style.stripe_color,
      };
    }
    left_input.changed_spans = std::span<const compare::CompareTextSpan>(left_changed_spans);
    left_input.changed_span_fill = left_style.token_fill;
    left_input.layout =
        CompareVisibleLayoutForRow(*compare_tab, model_index, false, left_row_start,
                                   wrapped ? left_row_end - left_row_start : surface.left_visible_columns);
    compare_whitespace_scratch_.clear();
    if (render_whitespace_enabled) {
      editor::AppendWhitespaceMarkers(compare_whitespace_scratch_, compare_row.left_text,
                                      compare_tab->right_viewport.tab_size(), left_row_start, left_row_end,
                                      left_input.text_x, char_width_px, y, surface.line_height, theme_.text_disabled,
                                      editor::WhitespaceRowResume{&left_whitespace_cursor, model_index});
    }
    rows.AppendGuides(compare_whitespace_scratch_, compare_guide_left_runs_, static_cast<std::size_t>(row),
                      left_row_start, left_row_end, left_input.text_x, y, theme_.border);
    left_input.prepositioned_fills = std::span<const editor::DecoratedTextFill>(compare_whitespace_scratch_);
    left_input.text_renderer = &editor_text_renderer_;
    left_input.theme = &theme_;
    editor::DecoratedTextRow& left_row = compare_left_scratch_row_;
    editor::BuildDecoratedRow(left_row, left_input);
    kDecoratedRowRenderer.RenderRow(renderer, editor_text_renderer_, left_row);
    if (wrap_row.first) {
      DrawFittedText(editor_text_renderer_, renderer, SDL_FPoint{surface.left_x + kDiffGutterNumberInset, y},
                     surface.gutter_width - 4.0f - kDiffGutterNumberInset,
                     selected ? theme_.current_line_number : theme_.line_number,
                     FormatLineNumber(static_cast<std::size_t>(compare_row.left_line), line_number_buf));
    }
  } else if (wrapped && compare_row.left_line > 0) {
    DrawFilledRect(renderer,
                   MakeRect(surface.left_x, y - 1.0f, surface.gutter_width + surface.left_width, surface.line_height),
                   left_row_background);
  }
}

void WorkspaceShell::PaintCompareRightSide(const CompareRowsPass& rows, const CompareSidePaint& side) {
  const SDL_Color right_color = side.color;
  const SDL_Color right_row_background = side.row_background;
  const std::size_t right_row_start = side.row_start;
  const std::size_t right_row_end = side.row_end;
  const DiffSideStyle& right_style = side.style;
  SDL_Renderer* const renderer = rows.renderer;
  CompareTabState* const compare_tab = rows.compare_tab;
  const CompareSurfaceLayout& surface = *rows.surface;
  const editor::DecoratedTextGridRenderer& kDecoratedRowRenderer = *rows.row_renderer;
  const bool wrapped = rows.wrapped;
  const bool render_whitespace_enabled = rows.render_whitespace_enabled;
  const float char_width_px = rows.char_width_px;
  const std::span<const editor::PublishedDiagnostic> right_diagnostics = rows.right_diagnostics;
  const editor::FileDecorations* const right_plugin_decorations = rows.right_plugin_decorations;
  const TextGridInteractionLayout& right_interaction = *rows.right_interaction;
  const std::vector<editor::IndentGuideRun>& compare_guide_right_runs_ = *rows.right_guides;
  editor::WhitespaceWalkCursor& right_whitespace_cursor = *rows.right_whitespace_cursor;
  const int row = side.row;
  const float y = side.y;
  const bool selected = side.selected;
  const std::size_t model_index = side.model_index;
  const DiffWrapRow& wrap_row = side.wrap_row;
  const compare::CompareRow& compare_row = *side.compare_row;
  if (compare_row.right_line > 0 && wrap_row.right_present) {
    const std::size_t right_line_index = static_cast<std::size_t>(compare_row.right_line - 1);
    CompareRowColumnMap columns(compare_row.right_text, compare_tab->right_viewport.tab_size());
    std::vector<editor::RowFillSpan>& right_column_fills = compare_right_fill_scratch_;
    right_column_fills.clear();
    rows.AppendRightColumnFills(compare_row, right_line_index, columns, theme_, right_column_fills);
    const std::vector<editor::SyntaxTokenKind>* cached_tokens =
        CompareRowRightTokensAliasLeft(*compare_tab, static_cast<std::size_t>(model_index))
            ? &CompareRowLeftTokens(*compare_tab, compare_row)
            : &CompareRowRightOwnTokens(*compare_tab, compare_row);
    const std::vector<compare::CompareTextSpan>& right_changed_spans = compare_row.right_changed_spans;
    editor::RowDecorationInput right_input;
    right_input.text_x = right_interaction.text_x + static_cast<float>(wrap_row.right_indent) * char_width_px;
    right_input.y = y;
    right_input.char_width = right_interaction.char_width;
    right_input.line_height = surface.line_height;
    right_input.row_visual_start = right_row_start;
    right_input.row_visual_end = right_row_end;
    right_input.text = compare_row.right_text;
    right_input.line_length = right_input.text.size();
    right_input.tokens = cached_tokens;
    right_input.plain_color = selected ? theme_.text_primary : right_color;
    right_input.visual_map = columns.Built();
    right_input.has_background_fill = true;
    right_input.background_fill = editor::DecoratedTextFill{
        .rect = MakeRect(surface.right_x, y - 1.0f, surface.gutter_width + surface.right_width, surface.line_height),
        .color = right_row_background,
    };
    right_input.has_edge_stripe = right_style.stripe;
    if (right_style.stripe) {
      right_input.edge_stripe_fill = editor::DecoratedTextFill{
          .rect = MakeRect(surface.right_x, y - 1.0f, kDiffEdgeStripeWidth, surface.line_height),
          .color = right_style.stripe_color,
      };
    }
    right_input.column_fills = std::span<const editor::RowFillSpan>(right_column_fills);
    right_input.changed_spans = std::span<const compare::CompareTextSpan>(right_changed_spans);
    right_input.changed_span_fill = right_style.token_fill;
    right_input.layout =
        CompareVisibleLayoutForRow(*compare_tab, model_index, true, right_row_start,
                                   wrapped ? right_row_end - right_row_start : surface.right_visible_columns);
    compare_whitespace_scratch_.clear();
    if (render_whitespace_enabled) {
      editor::AppendWhitespaceMarkers(compare_whitespace_scratch_, compare_row.right_text,
                                      compare_tab->right_viewport.tab_size(), right_row_start, right_row_end,
                                      right_input.text_x, char_width_px, y, surface.line_height, theme_.text_disabled,
                                      editor::WhitespaceRowResume{&right_whitespace_cursor, model_index});
    }
    rows.AppendGuides(compare_whitespace_scratch_, compare_guide_right_runs_, static_cast<std::size_t>(row),
                      right_row_start, right_row_end, right_input.text_x, y, theme_.border);
    right_input.prepositioned_fills = std::span<const editor::DecoratedTextFill>(compare_whitespace_scratch_);
    if (right_plugin_decorations != nullptr) {
      right_input.text_styles =
          right_plugin_decorations->TextStylesForLine(static_cast<std::uint32_t>(right_line_index));
    }
    if (!right_diagnostics.empty()) {
      right_input.diagnostics = right_diagnostics;
      right_input.diagnostic_line_index = right_line_index;
      right_input.diagnostic_horizontal_scroll = right_row_start;
      right_input.diagnostic_visible_columns =
          wrapped ? right_row_end - right_row_start : surface.right_visible_columns;
      right_input.tab_size = compare_tab->right_viewport.tab_size();
    }
    right_input.text_renderer = &editor_text_renderer_;
    right_input.theme = &theme_;
    editor::DecoratedTextRow& right_row = compare_right_scratch_row_;
    editor::BuildDecoratedRow(right_row, right_input);
    kDecoratedRowRenderer.RenderRow(renderer, editor_text_renderer_, right_row);
    if (wrap_row.first && !side.line_number_hidden) {
      rows.DrawRightGutter(side, right_line_index, theme_, editor_text_renderer_);
    }
    if (rows.draw_compare_caret) {
      rows.DrawRightCarets(side, right_line_index, columns, theme_);
    }
    rows.DrawRightBlame(side, right_line_index, theme_, editor_text_renderer_);
  } else if (wrapped && compare_row.right_line > 0) {
    DrawFilledRect(renderer,
                   MakeRect(surface.right_x, y - 1.0f, surface.gutter_width + surface.right_width, surface.line_height),
                   right_row_background);
  }
}

void WorkspaceShell::RenderCompareScrollbars(SDL_Renderer* renderer,
                                             const SDL_FRect& editor_surface,
                                             CompareTabState& compare_tab_state,
                                             const DiffSurfacePaint& paint) {
  CompareTabState* compare_tab = &compare_tab_state;
  if (renderer == nullptr) {
    return;
  }

  const CompareSurfaceLayout surface_layout =
      ComputeCompareSurfaceLayout(editor_surface, *compare_tab);
  const auto scroll_layout =
      ComputeCompareScrollLayout(editor_surface, surface_layout, *compare_tab);

  if (scroll_layout.vertical_scrollbar.has_value()) {
    const SDL_FRect track = scroll_layout.vertical_scrollbar->track;
    const SDL_FRect lane = overview::LaneRect(track, editor_surface.x);
    const SDL_FRect inner_lane = overview::LaneInnerRect(lane);
    EnsureCompareOverviewMarkers(theme_, inner_lane, overview::ThemeMarkerToken(theme_),
                                 *compare_tab);
    overview::DrawLane(renderer, theme_, lane, compare_tab->scrollbar_marker_cache);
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

}
