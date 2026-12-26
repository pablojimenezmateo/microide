#include "render/SurfacePrimitives.h"
#include "workspace/coordinators/EditorPointerHit.h"
#include "workspace/markdown/MarkdownViewFrame.h"
#include "workspace/markdown/MarkdownViewService.h"
#include "workspace/UiMetrics.h"
#include "workspace/PopupFrame.h"
#include "workspace/render/SignatureHelpCard.h"
#include "workspace/render/TextInputVisual.h"
#include "workspace/services/LiveDockService.h"
#include "workspace/services/AgentStatusService.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/shell/ShellGlueCache.h"
#include "workspace/services/CompareReviewService.h"
#include "workspace/services/SidebarService.h"

#include "workspace/BreadcrumbLayout.h"
#include "workspace/OpenDocumentWatch.h"
#include "workspace/render/BottomPanelHeaderPaint.h"
#include "workspace/render/BottomPanelOutputPaint.h"
#include "workspace/render/SidebarListPaint.h"
#include "workspace/render/BottomPanelTerminalChromePaint.h"
#include "workspace/render/BottomPanelTerminalGridPaint.h"
#include "workspace/render/NotificationToastPaint.h"
#include "workspace/render/DebugPanePaint.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/render/CompareRowUnits.h"
#include "workspace/render/CompareReviewControls.h"
#include "workspace/render/ToolbarPaint.h"
#include "workspace/render/EditorBannerPaint.h"
#include "workspace/render/EditorRowUnits.h"
#include "workspace/render/GitSidebarPaint.h"
#include "workspace/render/MenuPopupPaint.h"
#include "workspace/ProjectSearchPanelLayout.h"
#include "workspace/render/SearchSidebarPaint.h"
#include "workspace/render/SettingsCardPaint.h"
#include "workspace/render/ShortcutsTabPaint.h"
#include "workspace/state/ToolTab.h"
#include "workspace/render/TabStripPaint.h"
#include "workspace/render/SidebarDockPaint.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/render/SidebarRailPaint.h"
#include "workspace/SidebarMetrics.h"
#include "workspace/render/TreeSidebarPaint.h"
#include "workspace/render/HoverCardLimits.h"
#include "workspace/WindowTitleText.h"
#include "workspace/render/TonePaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include <cstring>
#include <type_traits>
#include <algorithm>
#include <array>
#include <cassert>
#include <functional>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <tuple>
#include <vector>

#include "editor/PluginDecorationStore.h"
#include "editor/PluginSurfaceStore.h"
#include "editor/TextLayout.h"
#include "util/Fnv1a.h"
#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"
#include "workspace/render/DiffOverviewMarkers.h"
#include "workspace/render/OverviewRuler.h"
#include "workspace/PluginSurfacePreview.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "workspace/services/EditorTabService.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/WorkspaceTextSearch.h"
#include "workspace/git/MergeResultValidation.h"
#include "workspace/MergeWrapRows.h"
#include "render/DrawRecorder.h"
#include "render/ScopedRenderClip.h"
#include "workspace/SettingFlags.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/coordinators/WorkspaceTabCoordinator.h"
#include "workspace/coordinators/WorkspaceDiffTabCoordinator.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"

namespace microide::workspace {

using namespace detail;

namespace {

void AddSurfaceLayout(PaintFingerprint& key, const CompareSurfaceLayout& layout) {
  const auto& [line_height, gutter_width, divider_width, left_width, right_width, left_x, center_x, right_x,
               header_y, rows_y, visible_rows, left_visible_columns, right_visible_columns,
               visible_columns, min_divider_fraction, show_vertical, show_horizontal] = layout;
  key.Add(line_height).Add(gutter_width).Add(divider_width).Add(left_width).Add(right_width).Add(left_x)
      .Add(center_x).Add(right_x).Add(header_y).Add(rows_y).Add(visible_rows)
      .Add(left_visible_columns).Add(right_visible_columns).Add(visible_columns)
      .Add(min_divider_fraction).Add(show_vertical).Add(show_horizontal);
}

void AddSurfaceLayout(PaintFingerprint& key, const MergeSurfaceLayout& layout) {
  const auto& [line_height, gutter_width, divider_width, left_width, center_width, right_width, left_x, center_x,
               right_x, base_band_y, header_y, rows_y, visible_rows, visible_columns,
               min_divider_fraction, show_vertical, show_horizontal] = layout;
  key.Add(line_height).Add(gutter_width).Add(divider_width).Add(left_width).Add(center_width)
      .Add(right_width).Add(left_x).Add(center_x).Add(right_x).Add(base_band_y).Add(header_y)
      .Add(rows_y).Add(visible_rows).Add(visible_columns).Add(min_divider_fraction)
      .Add(show_vertical).Add(show_horizontal);
}

PaintFingerprint& AddViewportLayout(PaintFingerprint& key, const editor::TextViewport& viewport) {
  return key.Add(viewport.soft_wrap())
      .Add(viewport.tab_size())
      .Add(viewport.indent_width())
      .Add(viewport.layout_shape_revision())
      .Add(viewport.syntax_revision())
      .Add(std::string_view(viewport.language_id()));
}

template <typename PointerOver>
PreparedFrameState::FindWidgetPointerPaint FindWidgetPointer(const FindWidgetLayout& fw, const PointerOver& over) {
  PreparedFrameState::FindWidgetPointerPaint pointer;
  for (std::size_t i = 0; i < fw.toggle_count && i < fw.toggle_buttons.size(); ++i) {
    pointer.toggle_hovered[i] = over(fw.toggle_buttons[i]);
  }
  pointer.prev_hovered = over(fw.prev_button);
  pointer.next_hovered = over(fw.next_button);
  pointer.close_hovered = over(fw.close_button);
  pointer.replace_hovered = over(fw.replace_button);
  pointer.replace_all_hovered = over(fw.replace_all_button);
  pointer.disclosure_hovered = over(fw.disclosure);
  return pointer;
}

constexpr int kOverviewPrioDiagError = 90;
constexpr int kOverviewPrioDiagWarning = 80;
constexpr int kOverviewPrioSearchActive = 70;
constexpr int kOverviewPrioSearchMatch = 60;
constexpr int kOverviewPrioDiagInfo = 40;
constexpr int kOverviewPrioDiagHint = 30;

SDL_Color OverviewSeverityColor(const render::Theme& theme, editor::DiagnosticSeverity severity) {
  switch (severity) {
    case editor::DiagnosticSeverity::Error:
      return theme.diagnostic_error;
    case editor::DiagnosticSeverity::Warning:
      return theme.diagnostic_warning;
    case editor::DiagnosticSeverity::Info:
      return theme.diagnostic_info;
    case editor::DiagnosticSeverity::Hint:
    default:
      return theme.diagnostic_hint;
  }
}

int OverviewSeverityPriority(editor::DiagnosticSeverity severity) {
  switch (severity) {
    case editor::DiagnosticSeverity::Error:
      return kOverviewPrioDiagError;
    case editor::DiagnosticSeverity::Warning:
      return kOverviewPrioDiagWarning;
    case editor::DiagnosticSeverity::Info:
      return kOverviewPrioDiagInfo;
    case editor::DiagnosticSeverity::Hint:
    default:
      return kOverviewPrioDiagHint;
  }
}

std::uint64_t OverviewRowMappingKey(const editor::TextViewport& viewport) {
  const editor::FoldingModel* folds = viewport.folding_model();
  const bool rows_are_lines = !viewport.soft_wrap() && !(folds != nullptr && folds->has_any_collapsed_fold());
  if (rows_are_lines) {
    return 0;
  }
  return util::MixHash(util::MixHash(1, viewport.content_revision()), viewport.folding_revision());
}

void LayOutEditorOverviewMarkers(const render::Theme& theme, const editor::TextViewport& viewport,
                                 std::span<const editor::PublishedDiagnostic> diagnostics,
                                 std::uint64_t diagnostics_revision, editor::DiagnosticSeverity diag_min_severity,
                                 const BufferSearchState* search, EditorBarsPaint& bars) {
  thread_local std::vector<overview::MarkerInput> inputs;
  thread_local std::vector<std::uint32_t> buckets;
  thread_local std::vector<SDL_Color> palette;
  const SDL_FRect inner_lane = overview::LaneInnerRect(bars.lane);
  const std::size_t total_rows = viewport.visual_line_count();
  const auto marker_row = [&viewport](std::size_t line) { return viewport.VisualRowForLine(line); };

  static const BufferSearchState kNoSearch;
  const BufferSearchState& buffer_search = search != nullptr ? *search : kNoSearch;
  const bool search_active = search != nullptr && !buffer_search.matches.empty();

  EditorOverviewSignature sig;
  sig.viewport = &viewport;
  sig.line_count = total_rows;
  sig.diag_revision = diagnostics_revision;
  sig.diag_min_severity = static_cast<int>(diag_min_severity);
  sig.search_active = search_active;
  sig.search_revision = buffer_search.matches_revision;
  sig.search_selected = buffer_search.selected_index;
  sig.search_count = buffer_search.matches.size();
  sig.theme_token = overview::ThemeMarkerToken(theme);
  sig.row_mapping = OverviewRowMappingKey(viewport);

  if (!bars.markers_laid_out || bars.markers_signature != sig || !RectsEqual(bars.markers_lane, inner_lane)) {
    inputs.clear();
    {
      {
        const std::span<const editor::PublishedDiagnostic> filtered = diagnostics;
        constexpr std::size_t kMaxRow = static_cast<std::size_t>(std::numeric_limits<int>::max());
        const auto clamp_row = [&](std::size_t line) {
          const std::size_t row = marker_row(line);
          return row > kMaxRow ? std::numeric_limits<int>::max() : static_cast<int>(row);
        };
        for (const editor::PublishedDiagnostic& diagnostic : filtered) {
          const int start = clamp_row(diagnostic.range.start.line);
          const std::size_t end_line =
              std::max(diagnostic.range.end.line, diagnostic.range.start.line);
          const int end = std::max(start, clamp_row(end_line)) +
                          (clamp_row(end_line) < std::numeric_limits<int>::max() ? 1 : 0);
          inputs.push_back(overview::MarkerInput{.start_row = start,
                                                 .end_row = end,
                                                 .color = OverviewSeverityColor(theme, diagnostic.severity),
                                                 .priority = OverviewSeverityPriority(diagnostic.severity)});
        }
      }
    }
    if (search_active) {
      for (std::size_t i = 0; i < buffer_search.matches.size(); ++i) {
        const int line = static_cast<int>(marker_row(buffer_search.matches[i].start.line));
        const bool selected = i == buffer_search.selected_index;
        inputs.push_back(overview::MarkerInput{
            .start_row = line,
            .end_row = line + 1,
            .color = selected ? theme.search_match_active : theme.search_match,
            .priority = selected ? kOverviewPrioSearchActive : kOverviewPrioSearchMatch});
      }
    }
    overview::ReduceMarkersInto(inner_lane, total_rows, inputs, buckets, palette, bars.markers);
    PaintFingerprint laid_out;
    laid_out.Add(bars.markers.size());
    for (const overview::Marker& marker : bars.markers) {
      laid_out.Add(marker.rect).Add(marker.color);
    }
    bars.markers_fingerprint = laid_out.value();
    bars.markers_signature = sig;
    bars.markers_lane = inner_lane;
    bars.markers_laid_out = true;
  }

  const int caret_row = static_cast<int>(viewport.cursor_visual_row());
  bars.caret_marker_shown = overview::BuildMarker(
      inner_lane, total_rows,
      overview::MarkerInput{.start_row = caret_row, .end_row = caret_row + 1, .color = theme.cursor, .priority = 0},
      bars.caret_marker);
}

editor::EditorViewRenderer::RowsArgs EditorRowsArgsOf(const render::TextRenderer& text_renderer,
                                                      const render::Theme& theme,
                                                      const PreparedFrameState::EditorPanePaint& paint,
                                                      bool draw_caret) {
  static const std::optional<editor::EditorBlameOverlay> kNoBlame;
  return editor::EditorViewRenderer::RowsArgs{
      .text_renderer = text_renderer,
      .theme = theme,
      .viewport = *paint.viewport,
      .rect = paint.rect,
      .draw_caret = draw_caret,
      .search_query = paint.search_query,
      .active_search_match = paint.active_search_match,
      .blame_overlay = paint.blame_source != nullptr ? *paint.blame_source : kNoBlame,
      .diagnostics = paint.diagnostics,
      .view_model = &paint.view_model,
      .bracket_match_highlight_enabled = paint.bracket_match,
      .indent_guides_enabled = paint.indent_guides,
      .render_whitespace_enabled = paint.render_whitespace,
      .folding_model = paint.folding,
      .welcome_view = nullptr,
      .plugin_decorations = paint.decorations,
      .show_line_numbers = paint.line_numbers,
      .explicit_search_matches = paint.explicit_search_matches,
      .find_scope = paint.find_scope,
  };
}

std::span<const editor::SelectionRange> BufferSearchHighlightFragments(
    const editor::TextViewport& viewport,
    const std::vector<editor::SelectionRange>& matches,
    std::uint64_t matches_revision) {
  struct Cache {
    const void* viewport = nullptr;
    std::uint64_t content_revision = 0;
    std::uint64_t matches_revision = 0;
    bool valid = false;
    std::vector<editor::SelectionRange> fragments;
  };
  thread_local Cache cache;
  const std::uint64_t content_revision = viewport.content_revision();
  if (cache.valid && cache.viewport == &viewport &&
      cache.content_revision == content_revision && cache.matches_revision == matches_revision) {
    return cache.fragments;
  }

  cache.fragments = SplitRegexMatchHighlightFragments(viewport.lines(), matches);
  cache.viewport = &viewport;
  cache.content_revision = content_revision;
  cache.matches_revision = matches_revision;
  cache.valid = true;
  return cache.fragments;
}

}

void WorkspaceShell::ResizeTerminalToPanel(const WorkspaceLayout& layout) {
  TerminalTabState* tab = prepare_cached_bottom_panel_vm_.has_value()
                              ? prepare_cached_bottom_panel_vm_->terminal_tab
                              : nullptr;
  if (tab == nullptr) {
    return;
  }

  util::PerformanceTrace::Scope trace_scope("WorkspaceShell::ResizeTerminalToPanel");
  const int rows = BottomPanelVisibleRows(layout.bottom_panel.h);
  const TerminalPaneRectsLayout rects = tab->PaneRects(BottomPanelContentRect(layout));
  bool regridded = false;
  for (std::size_t i = 0; i < tab->panes.size() && i < rects.panes.size(); ++i) {
    TerminalPaneState* pane = tab->panes[i].get();
    if (pane == nullptr) {
      continue;
    }
    const float usable_width =
        std::max(16.0f, rects.panes[i].w - 24.0f - kWorkspaceScrollbarThickness - 6.0f);
    const int columns = std::max(
        1, static_cast<int>(
               std::floor(usable_width / std::max(1.0f, terminal_text_renderer_.CharWidth()))));
    if (pane->session.rows() == static_cast<std::size_t>(rows) &&
        pane->session.columns() == static_cast<std::size_t>(columns)) {
      continue;
    }
    pane->session.Resize(static_cast<std::size_t>(rows), static_cast<std::size_t>(columns));
    regridded = true;
  }
  if (regridded) {
    post_render_settle_frames_remaining_ = std::max(post_render_settle_frames_remaining_, 2);
  }
}

void WorkspaceShell::DrawFilledRect(SDL_Renderer* renderer,
                                    const SDL_FRect& rect,
                                    SDL_Color color) const {
  render::FillRect(renderer, rect, color);
}

void WorkspaceShell::DrawSurfaceFocusRing(SDL_Renderer* renderer, const SDL_FRect& region) const {
  if (renderer == nullptr || region.w <= 2.0f || region.h <= 2.0f) {
    return;
  }
  OutlineRect(renderer,
              MakeRect(region.x + 1.0f, region.y + 1.0f, region.w - 2.0f, region.h - 2.0f),
              theme_.accent);
}

void WorkspaceShell::DrawRect(SDL_Renderer* renderer,
                              const SDL_FRect& rect,
                              SDL_Color color) const {
  render::OutlineRect(renderer, rect, color);
}

std::string_view WorkspaceShell::TruncateLabelView(std::string_view text, float max_width) const {
  return text_renderer_.TruncateToWidthEphemeralView(text, max_width);
}

namespace {

template <typename Paint>
void RecordWhatPaintDraws(SDL_Renderer* renderer, std::uint64_t frame, const SDL_FRect& area, RecordedPaneDraws& pane,
                          Paint&& paint) {
  if (!RowKeyVerificationEnabled() || renderer == nullptr) {
    return;
  }
  pane.frame = frame;
  const render::DrawRecorder recorder(pane.draws, RowKeyVerificationDescribesDraws());
  const render::ScopedRenderClip surface_clip(renderer, area);
  paint();
}

}

struct WorkspaceShell::FramePrepPass {
  SDL_Renderer* renderer = nullptr;
  int width = 0;
  int height = 0;
  const SidebarSurfaceViewModel* sidebar_vm = nullptr;
  BottomPanelSurfaceViewModel* panel_vm = nullptr;
  const TextInputSurfaceViewModel* text_input_vm = nullptr;
  ProjectWorkspaceState* project_state = nullptr;
  WorkspaceLayout layout;
  std::uint64_t layout_generation_at_start = 0;
  bool workspace_layout_recomputed = false;
  std::vector<DerivedDamage::Unit>* chrome = nullptr;
  PaintPassExtents* extents = nullptr;
  NotificationsViewModel toasts;
  std::optional<SDL_FRect> modal;

  void ChromeUnit(const std::optional<SDL_FRect>& rect, std::uint64_t key, ChromePainter painter) const {
    const SDL_FRect at = rect.value_or(SDL_FRect{});
    chrome->push_back({at, key});
    if (painter != ChromePainter::Always) {
      (*extents)[static_cast<PaintPass>(painter)].Add(at);
    }
  }
};

WorkspaceShell::FrameToken WorkspaceShell::PrepareFrameOnce(SDL_Renderer* renderer,
                                                            int width,
                                                            int height) {
  if (renderer == nullptr || width <= 0 || height <= 0) {
    return FrameToken{};
  }
  ++prepared_frame_id_;

  clip_frame_overlay_view_models_valid_ = false;
  prepare_cached_sidebar_vm_.reset();
  prepare_cached_bottom_panel_vm_.reset();
  prepare_cached_debug_pane_vm_.reset();
  prepare_cached_text_input_vm_.reset();

  util::PerformanceTrace::Scope trace_scope("WorkspaceShell::PrepareFrameOnce");
  util::AddPerformanceCounter(util::PerfCounterId::FramePrepareCalls);
  FramePrepPass pass{.renderer = renderer,
                     .width = width,
                     .height = height,
                     .layout_generation_at_start = layout_memo_generation_};
  PrepareFrameState(pass);
  pass.project_state = pass.sidebar_vm->project_state;
  ResolveFrameLayout(pass);
  pass.chrome = &frame_state_.derived_damage.Begin(DerivedSurface::Chrome);
  {
    PaintPassExtents& extents = frame_state_.paint_pass_extents;
    extents.Clear();
    pass.extents = &extents;
    const WorkspaceLayout& layout = pass.layout;
    const auto region = [&extents](PaintPass paint_pass, const SDL_FRect& rect, bool shown) {
      extents.region_shown[static_cast<std::size_t>(paint_pass)] = shown;
      extents[paint_pass].Add(rect);
    };
    const auto shown = [](const SDL_FRect& r) { return r.w > 0.0f && r.h > 0.0f; };
    region(PaintPass::Editor, layout.editor_surface, shown(layout.editor_surface));
    region(PaintPass::Sidebar, layout.sidebar_rail, shown(layout.sidebar_rail) || shown(layout.sidebar));
    extents[PaintPass::Sidebar].Add(layout.sidebar);
    extents[PaintPass::Sidebar].Add(layout.sidebar_dock);
    region(PaintPass::RightPane, layout.right_pane, shown(layout.right_pane));
    region(PaintPass::BottomPanel, layout.bottom_panel, shown(layout.bottom_panel));
    region(PaintPass::WindowChrome, layout.menu_bar, true);
    for (const SDL_FRect& band : {layout.project_tab_strip, layout.tab_strip, layout.breadcrumb}) {
      extents[PaintPass::WindowChrome].Add(band);
    }
  }
  PrepareChromeFrame(pass);
  PrepareFrameCompletions(pass);
  PrepareEditorPaneMetrics(pass);
  PrepareEditorPaneUnits(pass);
  PrepareWorkbenchChromeUnits(pass);
  ResolvePointerOccluder(pass);
  PrepareWindowChromeUnits(pass);
  PreparePanelSurfaces(pass);
  PrepareSidebarSurfaces(pass);
  PrepareTextInputOverlays(pass);
  PrepareHoverFrame(pass);
  frame_state_.derived_damage.Commit(
      DerivedSurface::Chrome, [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
      DerivedDamage::Coalesce::Apart);
  if (RowKeyVerificationEnabled()) {
    const std::vector<SDL_FRect> clips =
        DamageAsAFrameClipsIt(pending_render_invalidation_.rects, PartialRedrawClipPadding(),
                              renderer != nullptr ? render::RendererDeviceScale(renderer) : SDL_FPoint{1.0f, 1.0f});
    ForgetChangedDrawsOfTheFrame();
    for (std::size_t group = 0; group < frame_state_.recorded_pane_draws.size(); ++group) {
      RecordedPaneDraws& pane = frame_state_.recorded_pane_draws[group];
      if (pane.frame == prepared_frame_id_) {
        char surface[] = "pane-0";
        surface[sizeof(surface) - 2] = static_cast<char>('0' + group);
        CheckChangedDrawsAreDamaged(surface, pending_render_invalidation_.full, clips, pane);
      }
    }
  }
  FrameToken::VisibleLineRange visible_line_range{};
  if (auto* viewport = ActiveEditorViewport(); viewport != nullptr && !viewport->is_placeholder()) {
    visible_line_range.viewport = viewport;
    visible_line_range.start_line = viewport->VisualRowLineIndex(viewport->scroll_line());
    const std::size_t last_visible_row = viewport->visible_lines() == 0
                                             ? viewport->scroll_line()
                                             : viewport->scroll_line() + viewport->visible_lines() - 1;
    visible_line_range.end_line =
        std::min(viewport->lines().size(), viewport->VisualRowLineIndex(last_visible_row) + 1);
  }
  if (last_mouse_position_valid_) {
    util::PerformanceTrace::Scope scope("WorkspaceShell::PrepareFrameOnce::UpdateMouseCursor");
    UpdateMouseCursor(last_mouse_x_, last_mouse_y_, !MenuSurfaceCapturingMouse(), pass.workspace_layout_recomputed,
                      true);
  }
  return FrameToken{prepared_frame_id_, visible_line_range};
}

void WorkspaceShell::PrepareFrameState(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::FrameState");
  SDL_Renderer* const renderer = pass.renderer;
  const int width = pass.width;
  const int height = pass.height;
  surface_texture_cache_.Upload(renderer);
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::PrepareFrameOnce::ConsumePendingResults");
    ConsumePendingProjectOpenDialogResult();
    ConsumePendingOpenFileDialogResult();
    ConsumePendingFontFileDialogResult();
    ConsumeProjectSearchUpdates();
    if (file_io_.reads.HasCompletions()) {
      file_io_.reads.DrainCompletions();
    }
    if (file_io_.writes.HasCompletions()) {
      file_io_.writes.DrainCompletions();
    }
    if (file_io_.compare_builds.HasCompletions()) {
      file_io_.compare_builds.DrainCompletions();
    }
    if (file_io_.gathers.HasCompletions()) {
      file_io_.gathers.DrainCompletions();
    }
  }
  MakeEditorTabService().ReconcileActiveCaretsWithDocuments();
  MakeEditorTabService().ObserveNavigationLocation();
  MakeCompareReviewService().ChooseSidebarMarksTarget();
  text_renderer_.EnsureInitialized(renderer, presentation_scale_x_, presentation_scale_y_);
  editor_text_renderer_.EnsureInitialized(renderer, presentation_scale_x_, presentation_scale_y_);
  if (BottomPanelShowsTerminal()) {
    terminal_text_renderer_.EnsureInitialized(renderer, presentation_scale_x_,
                                              presentation_scale_y_);
    ApplyTerminalFontPreferences();
  }
  window_presentation_.logical_width = width;
  window_presentation_.logical_height = height;
  {
    TerminalPanelService& terminal_panel = MakeTerminalPanelService();
    terminal_panel.SyncPanelMaximizedWithFocus();
    terminal_panel.NoteActiveTabShown();
  }
  {
    AgentStatusService agents(context_);
    (void)agents.Refresh();
    LiveDockService dock(context_);
    if (std::optional<std::string> follow = agents.FollowActivePane(); follow.has_value()) {
      dock.Select(std::move(*follow));
    }
    (void)dock.Refresh();
    if (const std::string_view wanted = LiveDockService::WantedHost(context_);
        wanted != context_.live_dock.subscribed_host && glue_->remote_host_service != nullptr) {
      context_.live_dock.subscribed_host.assign(wanted);
      glue_->remote_host_service->SetDockHost(context_.live_dock.subscribed_host);
      RefreshDockHostRows();
      (void)dock.Refresh();
    }
    LiveDockState& docked = context_.live_dock;
    if (const std::optional<WorkspaceLayout> side =
            LiveDockService::Expanded(context_) ? CurrentWorkspaceLayout() : std::nullopt;
        side.has_value()) {
      const float max_height = side->sidebar_dock_cap;
      const std::uint64_t wrap_inputs = PaintFingerprint()
                                            .Add(docked.revision)
                                            .Add(side->sidebar.w)
                                            .Add(max_height)
                                            .Add(text_renderer_.MetricsGeneration())
                                            .value();
      if (wrap_inputs != docked.wrap_inputs) {
        docked.wrap_inputs = wrap_inputs;
        docked.wrap = WrapSidebarDockRows(docked.rows.get(), side->sidebar.w, max_height, text_renderer_,
                                          std::move(docked.wrap));
        docked.line_count = docked.wrap != nullptr ? docked.wrap->lines.size() : 0;
      }
    }
  }
  SDL_Window* render_window = SDL_GetRenderWindow(renderer);
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::PrepareFrameOnce::SyncTextInputSurface");
    MakeTextInputCoordinator().SyncTextInputSurface(render_window);
  }
  if (const editor::TextViewport* viewport = ActiveEditorViewport(); viewport != nullptr) {
    MakeSidebarService().CatchUpSearchResults(*viewport);
  }
  const RenderViewModelBuilder view_models(context_);
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::PrepareFrameOnce::BuildSurfaceViewModels");
    pass.sidebar_vm = &prepare_cached_sidebar_vm_.emplace(view_models.BuildSidebarSurface());
    pass.panel_vm = &prepare_cached_bottom_panel_vm_.emplace(view_models.BuildBottomPanelSurface());
  if (DebugEnabled()) {
    prepare_cached_debug_pane_vm_.emplace(view_models.BuildDebugPaneSurface());
  }
  }
  ProjectWorkspaceState& project_state = *pass.sidebar_vm->project_state;
  if (pass.panel_vm->content == PanelContentKind::Terminal) {
    pass.panel_vm->terminal_tab = project_state.active_terminal_tab();
  }
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::PrepareFrameOnce::ApplyLiveSettings");
    ApplyLiveSettings();
  }
  SyncOpenDocumentWatch(project_state, file_index_watcher_.get());
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::PrepareFrameOnce::RefreshEditorFoldingModels");
    RefreshEditorFoldingModels();
  }
  for (EditorGroup& group : project_state.editor_groups) {
    if (!group.has_active_tab() || group.active_tab().kind != TabEntry::Kind::Compare ||
        !group.active_tab().compare.has_value()) {
      continue;
    }
    CompareTabState& compare_tab = *group.active_tab().compare;
    if (compare_tab.load_pending) {
      if (!compare_tab.pending_load.armed()) {
        (void)MakeDiffTabCoordinator().StartPendingCompareLoad(compare_tab);
      }
      continue;
    }
    if (compare_tab.refresh_owed && !compare_tab.pending_refresh.armed()) {
      (void)MakeDiffTabCoordinator().StartCompareTabRefresh(compare_tab);
    }
    if (compare_tab.right_editable &&
        (!compare_tab.derived_fingerprint_valid ||
         compare_tab.derived_right_content_revision !=
             compare_tab.right_viewport.content_revision())) {
      RefreshCompareTabDerivedState(compare_tab);
    }
  }
  pass.text_input_vm = &prepare_cached_text_input_vm_.emplace(view_models.BuildTextInputSurface());
}

void WorkspaceShell::ResolveFrameLayout(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::FrameLayout");
  ProjectWorkspaceState& project_state = *pass.project_state;

  WorkspaceLayout& layout = pass.layout;
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::PrepareFrameOnce::ComputeLayout");
    if (std::optional<WorkspaceLayout> current = CurrentWorkspaceLayout(); current.has_value()) {
      layout = std::move(*current);
    } else {
      layout = ComputeLayout(CurrentLayoutInputs(static_cast<float>(pass.width), static_cast<float>(pass.height)));
    }
  }
  pass.workspace_layout_recomputed = layout_memo_generation_ != pass.layout_generation_at_start;
  const bool workspace_layout_recomputed = pass.workspace_layout_recomputed;
  if (workspace_layout_recomputed) {
    ++prepare_frame_layout_compute_count_;
  }
  if (layout.layout_mode != layout_mode_service_.CurrentMode()) {
    layout_mode_service_.SetCurrentMode(layout.layout_mode);
  }
  {
    const OverlayMode overlay_mode = project_state.overlay.mode;
    const bool editor_widget = project_state.overlay.visible &&
                               (overlay_mode == OverlayMode::BufferSearch ||
                                overlay_mode == OverlayMode::BufferReplace ||
                                overlay_mode == OverlayMode::Completion ||
                                overlay_mode == OverlayMode::CodeActions);
    const bool editor_has_keys = project_state.surface.focus == FocusTarget::Editor ||
                                 (project_state.surface.focus == FocusTarget::Overlay && editor_widget);
    const void* focused_editor = editor_has_keys ? ActiveEditorViewport() : nullptr;
    if (frame_state_.focus_autosave_armed && frame_state_.focused_editor != nullptr &&
        focused_editor != frame_state_.focused_editor) {
      MaybeAutosaveDirtyTabs(true);
    }
    frame_state_.focused_editor = focused_editor;
  }
}

void WorkspaceShell::PrepareChromeFrame(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::ChromeFrame");
  const int width = pass.width;
  const int height = pass.height;
  const BottomPanelSurfaceViewModel& panel_vm = *pass.panel_vm;
  ProjectWorkspaceState& project_state = *pass.project_state;
  WorkspaceLayout& layout = pass.layout;
  const auto chrome_unit = [&pass](const std::optional<SDL_FRect>& rect, std::uint64_t key,
                                   ChromePainter painter) { pass.ChromeUnit(rect, key, painter); };
  {
    static_assert(std::has_unique_object_representations_v<render::Theme>,
                  "the theme is hashed by its bytes: no padding, no pointers");
    std::uint64_t style = MixRowKeyBytes(0x57u, reinterpret_cast<const char*>(&theme_), sizeof theme_);
    style = util::MixHash(style, text_renderer_.MetricsGeneration());
    style = util::MixHash(style, editor_text_renderer_.MetricsGeneration());
    style = util::MixHash(style, terminal_text_renderer_.MetricsGeneration());
    std::uint32_t scale_bits = 0;
    const float scale = UiScale();
    std::memcpy(&scale_bits, &scale, sizeof scale_bits);
    style = util::MixHash(style, scale_bits);
    chrome_unit(MakeRect(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)), style, ChromePainter::Always);
  }
  for (const SDL_FRect& region : {layout.sidebar_rail, layout.bottom_panel, layout.editor_surface, layout.right_pane,
                                  layout.status_bar, layout.tab_strip, TabStripBand(layout), layout.project_tab_strip}) {
    chrome_unit(region, 0, ChromePainter::Always);
  }
  {
    const ChromePainter panel_base = layout.sidebar_floats ? ChromePainter::Sidebar : ChromePainter::Always;
    chrome_unit(layout.sidebar, 0, panel_base);
    chrome_unit(layout.sidebar_dock, 0, panel_base);
    const bool shown = project_state.sidebar.visible && layout.sidebar.w > 0.0f && layout.sidebar.h > 0.0f;
    frame_state_.frame_base = PreparedFrameState::FrameBasePaint{
        .sidebar_visible = project_state.sidebar.visible,
        .bottom_panel_visible = BottomPanelVisible(),
        .sidebar_divider_lit = context_.interaction_state.drag_target == DragTarget::SidebarDivider,
    };
    chrome_unit(shown ? std::optional<SDL_FRect>(MakeRect(layout.sidebar.x + layout.sidebar.w, layout.sidebar.y,
                                                          kWorkspaceDividerThickness,
                                                          layout.sidebar.h + layout.sidebar_dock.h))
                      : std::nullopt,
                frame_state_.frame_base.sidebar_divider_lit ? 1u : 2u, panel_base);
    chrome_unit(layout.sidebar_floats ? std::optional<SDL_FRect>(SidebarRailEdge(layout)) : std::nullopt, 0,
                ChromePainter::Always);
  }
  {
    const PanelState& panel = project_state.panel;
    std::uint64_t shows = static_cast<std::uint64_t>(panel.content) + 1;
    if (panel.content == PanelContentKind::Terminal) {
      const TerminalTabState* tab = project_state.active_terminal_tab_index < project_state.terminal_tabs.size()
                                        ? project_state.terminal_tabs[project_state.active_terminal_tab_index].get()
                                        : nullptr;
      shows = util::MixHash(util::MixHash(shows, reinterpret_cast<std::uintptr_t>(tab)),
                        tab != nullptr ? tab->layout_revision : 0);
    } else if (panel.content == PanelContentKind::PluginSurface) {
      shows = MixRowKeyBytes(MixRowKeyBytes(shows, panel.surface_owner.data(), panel.surface_owner.size()),
                             panel.surface_id.data(), panel.surface_id.size());
      const auto* presentation = project_state.plugin_presentation_if_present();
      shows = util::MixHash(shows, presentation != nullptr ? presentation->surfaces.revision() : 0);
      shows = util::MixHash(shows, static_cast<std::uint64_t>(static_cast<std::int64_t>(panel.surface_scroll_y)));
      shows = util::MixHash(shows, context_.interaction_state.drag_target == DragTarget::BottomPanelScrollbar ? 1u : 0u);
      shows = util::MixHash(shows, surface_texture_cache_.residency_generation());
    }
    chrome_unit(panel.content != PanelContentKind::None && layout.bottom_panel.h > 0.0f
                    ? std::optional<SDL_FRect>(BottomPanelContentRect(layout))
                    : std::nullopt,
                shows, ChromePainter::BottomPanel);
  }
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::PrepareFrameOnce::RefreshStatusBar");
    RefreshStatusBar();
  }
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::PrepareFrameOnce::RefreshSettingsOverlayCatalog");
    RefreshSettingsOverlayCatalog();
  }
  if (panel_vm.content == PanelContentKind::Terminal && panel_vm.terminal_tab != nullptr) {
    const SDL_FRect& panel = layout.bottom_panel;
    std::uint64_t grid_key = util::Fnv1aValue(util::kFnv1aOffsetBasis, project_state.active_terminal_tab_index);
    grid_key = util::Fnv1aValue(grid_key, panel_vm.terminal_tab->layout_revision);
    for (const std::unique_ptr<TerminalPaneState>& pane : panel_vm.terminal_tab->panes) {
      grid_key = util::Fnv1aValue(grid_key, pane != nullptr ? pane->serial : 0u);
    }
    const auto& cached = last_terminal_panel_rect_;
    const bool unchanged = cached.has_value() && cached->x == panel.x && cached->y == panel.y &&
                           cached->w == panel.w && cached->h == panel.h &&
                           last_terminal_grid_key_ == grid_key;
    const bool held_for_side_pane_drag = cached.has_value() && last_terminal_grid_key_ == grid_key &&
                                         IsSidePaneDividerDrag(context_.interaction_state.drag_target);
    if (!unchanged && !held_for_side_pane_drag) {
      ResizeTerminalToPanel(layout);
      last_terminal_panel_rect_ = panel;
      last_terminal_grid_key_ = grid_key;
    }
  } else {
    last_terminal_panel_rect_.reset();
  }
  prepared_frame_layout_ = layout;
}

void WorkspaceShell::PrepareFrameCompletions(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::FrameCompletions");
  const SidebarSurfaceViewModel& sidebar_vm = *pass.sidebar_vm;
  BottomPanelSurfaceViewModel& panel_vm = *pass.panel_vm;
  ProjectWorkspaceState& project_state = *pass.project_state;
  WorkspaceLayout& layout = pass.layout;
  const auto chrome_unit = [&pass](const std::optional<SDL_FRect>& rect, std::uint64_t key,
                                   ChromePainter painter) { pass.ChromeUnit(rect, key, painter); };
  if (panel_vm.content != PanelContentKind::None) {
    const SDL_FRect panel_header =
        BottomPanelHeaderRect(layout);
    const auto measure = [this](std::string_view text) {
      return text_renderer_.MeasureWidth(text);
    };
    panel_vm.tabs = &tab_strip_service_.ComputeVisibleBottomPanelTabs(
        project_state, panel_header, layout_mode_service_.CurrentMode(), measure,
        output_channels_.Channels());
    panel_vm.tab_overflow =
        tab_strip_service_.ComputeBottomPanelTabOverflowControls(
            project_state, panel_header, layout_mode_service_.CurrentMode(),
            *panel_vm.tabs, output_channels_.Channels());
    if (TerminalTabState* tab = panel_vm.terminal_tab; tab != nullptr) {
      panel_vm.terminal_panes = tab->PaneRects(BottomPanelContentRect(layout));
      PrepareTerminalPanesForFrame(*tab, panel_vm.terminal_panes,
                                   layout.bottom_panel.h);
    }
  }
  if (panel_vm.content == PanelContentKind::Terminal && terminal_find_service_.visible()) {
    TerminalPaneState* terminal_tab = ActiveTerminalPane();
    terminal_find_service_.Refresh(terminal_tab);
    BottomPanelSurfaceViewModel& panel_out = panel_vm;
    panel_out.find_query = &terminal_find_service_.query();
    panel_out.find_matches = &terminal_find_service_.matches();
    panel_out.find_selected_index = terminal_find_service_.selected_index();
    OverlayFindWidgetViewModel& find_vm = panel_out.find;
    find_vm.fw = ComputeTerminalFindWidgetLayout(ActiveTerminalBodyRect(layout), layout);
    panel_out.find_visible = find_vm.fw.widget.w > 0.0f && find_vm.fw.widget.h > 0.0f;
    find_vm.search_focused = terminal_find_service_.focused();
    find_vm.toggles[0] = FindWidgetToggleViewModel{
        .label = "Aa", .active = terminal_find_service_.case_sensitive()};
    find_vm.toggles[1] = FindWidgetToggleViewModel{
        .label = "ab", .active = terminal_find_service_.whole_word()};
    find_vm.has_query = !terminal_find_service_.query().text().empty();
    find_vm.has_matches = !terminal_find_service_.matches().empty();
    find_vm.count_text = terminal_find_service_.count_text();
    find_vm.search_display_text = terminal_find_service_.query().text();
    if (find_vm.search_focused) {
      terminal_find_service_.SetDisplayText(
          ComputeSingleLineViewMetrics(terminal_find_service_.query(), "",
                                       std::max(1.0f, find_vm.fw.search_field.w - 12.0f))
              .displayed_text);
      find_vm.search_display_text = terminal_find_service_.display_text();
    }
  }
  if (panel_vm.content == PanelContentKind::PluginSurface &&
      panel_vm.plugin_surface != nullptr) {
    const float body_height =
        std::max(0.0f, layout.bottom_panel.h - ui::kHeaderHeight);
    int& surface_scroll = project_state.panel.surface_scroll_y;
    surface_scroll = std::clamp(
        surface_scroll, 0,
        MaxPluginSurfacePreviewScroll(*panel_vm.plugin_surface, body_height));
    panel_vm.plugin_surface_scroll_y =
        static_cast<float>(surface_scroll);
  }
  if (project_state.overlay.visible) {
    RefreshBufferSearchIfStale();
    ClampOverlayScrollRow(ComputeOverlayRect(layout.overlay_anchor));
  }
  MaybeExpireSignatureHelp();
  {
    const EditorGroupRectsLayout group_rects = ComputeEditorGroupRectsForState(layout);
    for (std::size_t gi = 0; gi < group_rects.groups.size() && gi < project_state.editor_groups.size();
         ++gi) {
      EditorGroup& group = project_state.editor_groups[gi];
      if (!group.has_active_tab()) {
        continue;
      }
      TabEntry& tab = group.active_tab();
      if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
        PopulateCompareSyntaxTokensForWindow(*tab.compare, group_rects.groups[gi].editor_surface);
      } else if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
        PopulateMergeSyntaxTokensForWindow(*tab.merge, group_rects.groups[gi].editor_surface);
      }
    }
  }
  if (sidebar_vm.visible && SidebarPanelShown(layout) && sidebar_vm.mode == SidebarMode::Git) {
    PrepareCommitBodyViewportForFrame(layout.sidebar);
  }
  {
    const EditorGroup& group = project_state.focused_group();
    const TabEntry* tab = group.has_active_tab() ? &group.active_tab() : nullptr;
    const bool dirty = tab != nullptr && TabCountsAsUnsaved(*tab);
    std::uint64_t inputs = util::Fnv1aByte(util::kFnv1aOffsetBasis, dirty ? 1u : 0u);
    inputs = util::Fnv1aBytes(inputs, tab != nullptr ? std::string_view(tab->title) : "");
    inputs = util::Fnv1aByte(inputs, 0u);
    inputs = util::Fnv1aBytes(inputs, project_state.root.native());
    if (inputs != frame_state_.window_title_inputs) {
      frame_state_.window_title_inputs = inputs;
      ComposeWindowTitle(frame_state_.window_title, tab != nullptr ? tab->title : "", dirty,
                         project_state.id.Label());
      if (dialog_window_ != nullptr) {
        SDL_SetWindowTitle(dialog_window_, frame_state_.window_title.c_str());
      }
    }
    std::optional<SDL_FRect>& title_rect = frame_state_.window_chrome.title_rect;
    title_rect.reset();
    const std::string_view full_title = frame_state_.window_title;
    const std::string_view shown_title =
        layout.layout_mode == LayoutMode::Compact ? WithoutDirtyMarker(full_title) : full_title;
    frame_state_.window_chrome.title_offset = full_title.size() - shown_title.size();
    if (CurrentWindowChromeState().custom_enabled) {
      title_rect = WindowTitleRect(layout.menu_bar, ComputeVisibleMenuBarItems(layout.menu_bar),
                                   MenuOverflowChevronRect(layout.menu_bar),
                                   ComputeVisibleWindowControlButtons(layout.menu_bar),
                                   text_renderer_.MeasureWidth(shown_title));
    }
    PaintFingerprint title;
    title.Add(title_rect.has_value());
    if (title_rect.has_value()) {
      title.Add(*title_rect).Add(shown_title);
    }
    chrome_unit(layout.menu_bar, title.value(), ChromePainter::WindowChrome);
  }
  frame_state_.caret_visible = CaretVisibleNow();
  prepared_frame_draw_editor_caret_ =
      frame_state_.caret_visible &&
      project_state.surface.focus == FocusTarget::Editor &&
      context_.text_input.active_surface == TextInputSurface::Editor &&
      context_.text_input.composition.text.empty();
  frame_state_.terminal_owns_caret = project_state.surface.focus == FocusTarget::Panel &&
                                     context_.text_input.active_surface == TextInputSurface::Terminal;
  {
    const BottomPanelSurfaceViewModel& panel = panel_vm;
    std::optional<SDL_FRect> bar;
    PaintFingerprint key;
    PreparedFrameState::FindWidgetPointerPaint& pointer = frame_state_.terminal_find_pointer;
    pointer = {};
    if (panel.content == PanelContentKind::Terminal && panel.find_visible) {
      const OverlayFindWidgetViewModel& find = panel.find;
      const FindWidgetLayout& fw = find.fw;
      pointer = FindWidgetPointer(fw, [this](const SDL_FRect& rect) { return PointerOver(rect); });
      bar = fw.widget;
      key.Add(fw.search_field)
          .Add(find.search_focused)
          .Add(find.search_display_text)
          .Add(fw.count_rect)
          .Add(find.count_text)
          .Add(find.has_matches)
          .Add(find.has_query);
      for (std::size_t index = 0; index < fw.toggle_count; ++index) {
        key.Add(fw.toggle_buttons[index]).Add(find.toggles[index].active).Add(pointer.toggle_hovered[index]);
      }
      for (const auto& [button, hovered] : {std::pair{fw.prev_button, pointer.prev_hovered},
                                            std::pair{fw.next_button, pointer.next_hovered},
                                            std::pair{fw.close_button, pointer.close_hovered}}) {
        key.Add(button).Add(hovered);
      }
    }
    chrome_unit(bar, key.value(), ChromePainter::BottomPanel);
  }
}

void WorkspaceShell::PrepareEditorPaneMetrics(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::EditorPaneMetrics");
  ProjectWorkspaceState& project_state = *pass.project_state;
  WorkspaceLayout& layout = pass.layout;
  {
    const bool fold_enabled = SettingFlagEnabled(GetSettingValue("editor.fold.enabled"), true);
    const bool sticky_enabled =
        fold_enabled && SettingFlagEnabled(GetSettingValue("editor.fold.sticky_scroll.enabled"), true);
    const int sticky_depth =
        ParseStickyScrollMaxDepthSetting(GetSettingValue("editor.fold.sticky_scroll.max_depth"));
    const bool line_numbers = SettingFlagEnabled(GetSettingValue("editor.line_numbers"), true);
    const bool blame_inline = SettingFlagEnabled(GetSettingValue("editor.blame.inline.enabled"), true);
    frame_state_.pane_metrics_valid.fill(false);
    const EditorPaneLayouts panes = EditorPaneLayoutsFromGroupRects(ComputeEditorGroupRectsForState(layout));
    for (const EditorPaneLayout& pane : panes) {
      if (pane.group_index >= project_state.editor_groups.size() || pane.group_index >= kMaxEditorGroups) {
        continue;
      }
      EditorGroup& group = project_state.editor_groups[pane.group_index];
      group.NoteActiveTabUse();
      editor::TextViewport* viewport = GroupActiveViewport(group);
      if (viewport == nullptr) {
        continue;
      }
      const editor::FoldingModel* folds = fold_enabled ? GroupFoldingModelPtr(group) : nullptr;
      const editor::EditorViewMetrics metrics = editor::EditorViewRenderer::SizeViewportWithStickyBand(
          editor_text_renderer_, *viewport, pane.rect, line_numbers,
          [&](const editor::TextViewport& view, std::size_t pane_rows) {
            return RenderViewModelBuilder::StickyScrollLines(view, folds, sticky_enabled && folds != nullptr,
                                                             sticky_depth, pane_rows)
                .size();
          });
      const std::size_t sticky_rows = metrics.sticky_scroll_rows;
      frame_state_.pane_metrics[pane.group_index] = metrics;
      frame_state_.pane_metrics_valid[pane.group_index] = true;
      if (pane.active && GroupActiveEditorTab(group) != nullptr) {
        editor_blame_overlay_service_.SetVisibleOverlay(
            blame_inline && !viewport->is_placeholder()
                ? editor_blame_overlay_service_.EditorOverlayForFrame(
                      prepared_frame_id_, project_state.root, editor_text_renderer_, git_blame_service_, *viewport,
                      pane.rect, 520.0f, sticky_rows, line_numbers)
                : std::nullopt,
            *viewport);
      }
    }
  }
  {
    const editor::TextViewport* viewport =
        GroupActiveViewport(project_state.editor_groups[project_state.clamped_focused_group_index()]);
    std::optional<editor::BracketMatchPair> pair;
    if (viewport != nullptr && !viewport->is_placeholder() &&
        SettingFlagEnabled(GetSettingValue("editor.brackets.match_highlight.enabled"), true)) {
      pair = editor_view_renderer_.BracketMatch(*viewport);
    }
    frame_state_.bracket_viewport = viewport;
    frame_state_.bracket_pair = pair;
  }
  {
    const editor::TextViewport* viewport =
        GroupActiveViewport(project_state.editor_groups[project_state.clamped_focused_group_index()]);
    auto& lines = frame_state_.occurrence_lines;
    lines.clear();
    if (viewport != nullptr && !viewport->is_placeholder() &&
        SettingFlagEnabled(GetSettingValue("editor.occurrences.enabled"), true)) {
      const std::span<const editor::OccurrenceRange> ranges =
          RenderViewModelBuilder(context_).OccurrenceRanges(
              *viewport, viewport->visible_lines(),
              SettingFlagEnabled(GetSettingValue("editor.search.case_sensitive"), false));
      for (const editor::OccurrenceRange& range : ranges) {
        if (lines.empty() || lines.back().first != range.line_index) {
          lines.emplace_back(range.line_index, util::kFnv1aOffsetBasis);
        }
        std::uint64_t& hash = lines.back().second;
        hash = util::MixHash(hash, range.start_column);
        hash = util::MixHash(hash, range.end_column);
        hash = util::MixHash(hash, static_cast<std::uint64_t>(range.kind) << 1 | (range.is_primary_seed ? 1u : 0u));
      }
    }
    frame_state_.occurrence_viewport = viewport;
  }
}

struct WorkspaceShell::EditorPanesPass {
  std::size_t focused_group = 0;
  PaintFingerprint settings;
  bool debug_enabled = false;
  bool find_shown = false;
  const BufferSearchState* buffer_search = nullptr;
  bool fold_enabled = false;
  bool sticky_enabled = false;
  int sticky_depth = 0;
  editor::DiagnosticSeverity min_severity{};
  editor::InsetGapFeatureFlags inset_flags{};
  const RenderViewModelBuilder* pane_builder = nullptr;
  std::uint64_t marker_theme_token = 0;
  bool render_whitespace = false;
  bool indent_guides = false;
  bool bracket_match = false;
  bool line_numbers = false;
  DragTarget drag = DragTarget::None;
  SDL_FPoint pointer{};
  bool tab_header_menu_open = false;
  std::array<bool, kMaxEditorGroups> committed{};
  std::array<std::array<DerivedDamage::Unit, 2>, kMaxEditorGroups> diff_bars{};

  DiffSurfacePaint& FillDiffPaint(DiffSurfacePaint& paint, const SDL_FRect& area, bool focused, DragTarget vertical,
                                  DragTarget horizontal) const {
    paint.render_whitespace = render_whitespace;
    paint.indent_guides = indent_guides;
    paint.bracket_match = bracket_match;
    paint.line_numbers = line_numbers;
    paint.vertical_bar_dragged = focused && drag == vertical;
    paint.horizontal_bar_dragged = focused && drag == horizontal;
    paint.left_divider_dragged = focused && drag == DragTarget::MergeLeftDivider;
    paint.right_divider_dragged = focused && drag == DragTarget::MergeRightDivider;
    paint.header_menu_open = focused && tab_header_menu_open;
    paint.pointer = Contains(area, pointer.x, pointer.y) ? std::optional<SDL_FPoint>(pointer) : std::nullopt;
    paint.blame.reset();
    paint.diagnostics = {};
    paint.decorations = nullptr;
    return paint;
  }

  template <typename BuildMarkers>
  void AppendDiffBars(std::size_t gi, const void* tab, const SDL_FRect& area, const ScrollSurfaceLayout& scroll,
                      const DiffSurfacePaint& paint, const BuildMarkers& build_markers) {
    std::array<DerivedDamage::Unit, 2>& units = diff_bars[gi];
    std::size_t slot = 0;
    const auto push = [&](const DerivedDamage::Unit& unit) { units[slot++] = unit; };
    if (scroll.horizontal_scrollbar.has_value()) {
      PaintFingerprint key;
      key.Add(reinterpret_cast<std::uintptr_t>(tab))
          .Add(scroll.horizontal_scrollbar->track)
          .Add(scroll.horizontal_scrollbar->thumb)
          .Add(paint.horizontal_bar_dragged);
      push({scroll.horizontal_scrollbar->track, key.value()});
    } else {
      push({});
    }
    if (scroll.vertical_scrollbar.has_value()) {
      const SDL_FRect& track = scroll.vertical_scrollbar->track;
      const SDL_FRect lane = overview::LaneRect(track, area.x);
      PaintFingerprint key;
      key.Add(reinterpret_cast<std::uintptr_t>(tab))
          .Add(lane)
          .Add(track)
          .Add(scroll.vertical_scrollbar->thumb)
          .Add(paint.vertical_bar_dragged);
      for (const overview::Marker& marker : build_markers(overview::LaneInnerRect(lane))) {
        key.Add(marker.rect).Add(marker.color);
      }
      const float left = std::min(lane.x, track.x);
      const float right = std::max(lane.x + lane.w, track.x + track.w);
      push({SDL_FRect{left, track.y, right - left, track.h}, key.value()});
    } else {
      push({});
    }
  }
};

void WorkspaceShell::PrepareEditorPaneUnits(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::EditorPaneUnits");
  ProjectWorkspaceState& project_state = *pass.project_state;
  WorkspaceLayout& layout = pass.layout;
  const auto chrome_unit = [&pass](const std::optional<SDL_FRect>& rect, std::uint64_t key,
                                   ChromePainter painter) { pass.ChromeUnit(rect, key, painter); };
  static_assert(static_cast<std::size_t>(DerivedSurface::EditorPane7) -
                        static_cast<std::size_t>(DerivedSurface::EditorPane0) + 1 ==
                    kMaxEditorGroups,
                "one derived surface per editor group");
  const EditorPaneLayouts panes = EditorPaneLayoutsFromGroupRects(ComputeEditorGroupRectsForState(layout));
  const std::size_t focused_group = project_state.clamped_focused_group_index();
  const auto setting = [this](std::string_view id, bool default_value) {
    return SettingFlagEnabled(GetSettingValue(id), default_value);
  };
  PaintFingerprint settings;
  settings.Add(setting("editor.brackets.match_highlight.enabled", true))
      .Add(setting("editor.view.indent_guides.enabled", true))
      .Add(setting("editor.view.render_whitespace", false))
      .Add(setting("editor.line_numbers", true))
      .Add(setting("editor.fold.enabled", true))
      .Add(setting("editor.fold.sticky_scroll.enabled", true))
      .Add(setting("editor.occurrences.enabled", true))
      .Add(std::string_view(GetSettingValue("diagnostics.min_severity").value_or("hint")))
      .Add(render::ThemeToken(theme_))
      .Add(editor_text_renderer_.MetricsGeneration());
  const bool debug_enabled = DebugEnabled();
  const bool insets_possible = project_state.plugin_presentation_if_present() != nullptr;
  const BufferSearchState& buffer_search = project_state.overlay.workflow.buffer_search;
  const bool find_shown = project_state.overlay.visible && (project_state.overlay.mode == OverlayMode::BufferSearch ||
                                                            project_state.overlay.mode == OverlayMode::BufferReplace);
  for (PreparedFrameState::EditorPanePaint& paint : frame_state_.editor_pane_paint) {
    paint.valid = false;
  }
  const bool fold_enabled = setting("editor.fold.enabled", true);
  const bool sticky_enabled = setting("editor.fold.sticky_scroll.enabled", true);
  const int sticky_depth = ParseStickyScrollMaxDepthSetting(GetSettingValue("editor.fold.sticky_scroll.max_depth"));
  const editor::DiagnosticSeverity min_severity =
      editor::ParseDiagnosticSeverity(GetSettingValue("diagnostics.min_severity").value_or("hint"));
  const editor::InsetGapFeatureFlags inset_flags =
      insets_possible ? editor::InsetGapFeatureFlags{.inline_surfaces = setting("plugins.inline_surfaces", false),
                                                     .code_lens_above = setting("plugins.code_lens_above", false),
                                                     .ghost_text = setting("plugins.ghost_text", false)}
                      : editor::InsetGapFeatureFlags{};
  const RenderViewModelBuilder pane_builder(context_);
  EditorPanesPass pane_pass{
      .focused_group = focused_group,
      .settings = settings,
      .debug_enabled = debug_enabled,
      .find_shown = find_shown,
      .buffer_search = &buffer_search,
      .fold_enabled = fold_enabled,
      .sticky_enabled = sticky_enabled,
      .sticky_depth = sticky_depth,
      .min_severity = min_severity,
      .inset_flags = inset_flags,
      .pane_builder = &pane_builder,
      .marker_theme_token = overview::ThemeMarkerToken(theme_),
      .render_whitespace = setting("editor.view.render_whitespace", false),
      .indent_guides = setting("editor.view.indent_guides.enabled", true),
      .bracket_match = setting("editor.brackets.match_highlight.enabled", true),
      .line_numbers = setting("editor.line_numbers", true),
      .drag = context_.interaction_state.drag_target,
      .pointer = SDL_FPoint{last_mouse_x_, last_mouse_y_},
      .tab_header_menu_open =
          context_.menu_state.menu_bar_open && context_.menu_state.active_menu_id == MenuId::TabHeaderOverflow,
  };
  for (const EditorPaneLayout& pane : panes) {
    const std::size_t gi = pane.group_index;
    if (gi >= kMaxEditorGroups || gi >= project_state.editor_groups.size() || !frame_state_.pane_metrics_valid[gi]) {
      continue;
    }
    EditorGroup& group = project_state.editor_groups[gi];
    const bool diff_in_front = group.has_active_tab() && (group.active_tab().kind == TabEntry::Kind::Compare ||
                                                          group.active_tab().kind == TabEntry::Kind::Merge);
    const bool tool_in_front = group.has_active_tab() && IsToolTab(group.active_tab().kind);
    editor::TextViewport* viewport = GroupActiveViewport(group);
    const auto surface = static_cast<DerivedSurface>(static_cast<std::size_t>(DerivedSurface::EditorPane0) + gi);
    std::vector<DerivedDamage::Unit>& units = frame_state_.derived_damage.Begin(surface);
    pane_pass.committed[gi] = true;
    const bool editor_in_front = !diff_in_front && !tool_in_front && viewport != nullptr;
    TabEntry* front = diff_in_front ? &group.active_tab() : nullptr;
    if (front != nullptr && front->compare.has_value()) {
      PrepareCompareFrontPaneUnits(pass, pane_pass, gi, *front->compare, units);
    } else if (front != nullptr && front->merge.has_value()) {
      PrepareMergeFrontPaneUnits(pass, pane_pass, gi, *front->merge, units);
    } else if (editor_in_front) {
      PrepareTextPaneUnits(pass, pane_pass, pane, viewport, units);
    }
    frame_state_.derived_damage.Commit(surface, [this](const SDL_FRect& rect) { RequestRedrawRect(rect); });
  }
  for (std::size_t gi = 0; gi < kMaxEditorGroups; ++gi) {
    if (!pane_pass.committed[gi]) {
      const auto surface = static_cast<DerivedSurface>(static_cast<std::size_t>(DerivedSurface::EditorPane0) + gi);
      frame_state_.derived_damage.Begin(surface);
      frame_state_.derived_damage.Commit(surface, [this](const SDL_FRect& rect) { RequestRedrawRect(rect); });
    }
  }
  {
    std::vector<PreparedFrameState::EditorPassPane>& dispatch = frame_state_.editor_pass_panes;
    dispatch.clear();
    const EditorGroupRectsLayout group_rects = ComputeEditorGroupRectsForState(layout);
    const bool focused_shows_diff = ActiveTabIsCompare() || ActiveTabIsMerge();
    std::array<bool, kMaxEditorGroups> shows_diff{};
    for (std::size_t gi = 0; gi < group_rects.groups.size() && gi < kMaxEditorGroups &&
                             gi < project_state.editor_groups.size();
         ++gi) {
      EditorGroup& group = project_state.editor_groups[gi];
      if (!group.has_active_tab()) {
        continue;
      }
      TabEntry& tab = group.active_tab();
      const bool compare = tab.kind == TabEntry::Kind::Compare && tab.compare.has_value();
      const bool merge = tab.kind == TabEntry::Kind::Merge && tab.merge.has_value();
      const bool focused = gi == focused_group;
      if ((!compare && !merge) || (focused && !focused_shows_diff)) {
        continue;
      }
      shows_diff[gi] = true;
      dispatch.push_back(PreparedFrameState::EditorPassPane{
          .kind = compare ? PreparedFrameState::EditorPassPane::Kind::Compare
                          : PreparedFrameState::EditorPassPane::Kind::Merge,
          .group = gi,
          .area = group_rects.groups[gi].editor_surface,
          .focused = focused,
          .compare = compare ? &*tab.compare : nullptr,
          .merge = merge ? &*tab.merge : nullptr,
      });
    }
    for (const EditorPaneLayout& pane : panes) {
      const std::size_t gi = pane.group_index;
      if (gi >= kMaxEditorGroups || shows_diff[gi] || !frame_state_.editor_pane_paint[gi].valid ||
          (gi < project_state.editor_groups.size() && project_state.editor_groups[gi].has_active_tab() &&
           IsToolTab(project_state.editor_groups[gi].active_tab().kind))) {
        continue;
      }
      dispatch.push_back(PreparedFrameState::EditorPassPane{.kind = PreparedFrameState::EditorPassPane::Kind::Editor,
                                                            .group = gi,
                                                            .area = pane.rect,
                                                            .active = pane.active});
    }
  }
  for (const std::array<DerivedDamage::Unit, 2>& bars : pane_pass.diff_bars) {
    for (const DerivedDamage::Unit& bar : bars) {
      chrome_unit(bar.rect.w > 0.0f && bar.rect.h > 0.0f ? std::optional<SDL_FRect>(bar.rect) : std::nullopt,
                  bar.fingerprint, ChromePainter::Editor);
    }
  }
}

void WorkspaceShell::PrepareCompareFrontPaneUnits(FramePrepPass& pass, EditorPanesPass& panes, std::size_t gi,
                                                  CompareTabState& compare, std::vector<DerivedDamage::Unit>& units) {
  ProjectWorkspaceState& project_state = *pass.project_state;
  const WorkspaceLayout& layout = pass.layout;
  const std::size_t focused_group = panes.focused_group;
  const PaintFingerprint& settings = panes.settings;
  const auto setting = [this](std::string_view id, bool default_value) {
    return SettingFlagEnabled(GetSettingValue(id), default_value);
  };
  const auto fill_diff_paint = [&](std::size_t group_index, const SDL_FRect& area, bool focused, DragTarget vertical,
                                   DragTarget horizontal) -> DiffSurfacePaint& {
    return panes.FillDiffPaint(frame_state_.diff_surface_paint[group_index], area, focused, vertical, horizontal);
  };
  const auto append_diff_bars = [&panes](std::size_t group_index, const void* tab, const SDL_FRect& area,
                                         const ScrollSurfaceLayout& scroll, const DiffSurfacePaint& paint,
                                         const auto& build_markers) {
    panes.AppendDiffBars(group_index, tab, area, scroll, paint, build_markers);
  };
  const std::uint64_t marker_theme_token = panes.marker_theme_token;
  const SDL_FRect area = ComputeEditorGroupRectsForState(layout).groups[gi].editor_surface;
  const CompareSurfaceLayout compare_surface = ComputeCompareSurfaceLayout(area, compare);
  ClampCompareScrollRow(compare, compare_surface.visible_rows);
  ClampCompareHorizontalScroll(compare, compare_surface.visible_columns);
  const bool focused = gi == focused_group;
  DiffSurfacePaint& diff_paint =
      fill_diff_paint(gi, area, focused, DragTarget::CompareVerticalScrollbar, DragTarget::CompareHorizontalScrollbar);
  if (focused) {
    if (compare.right_editable && compare.right_view_active) {
      diff_paint.blame = editor_blame_overlay_service_.BuildCompareOverlay(
          project_state.root, editor_text_renderer_, git_blame_service_, compare,
          EditorBlameOverlayService::CompareOverlayLayout{
              .pane_rect =
                  MakeRect(compare_surface.right_x, area.y, compare_surface.gutter_width + compare_surface.right_width,
                           std::max(0.0f, area.h - (compare_surface.show_horizontal ? 12.0f : 0.0f))),
              .right_x = compare_surface.right_x,
              .gutter_width = compare_surface.gutter_width,
              .right_width = compare_surface.right_width,
              .rows_y = compare_surface.rows_y,
              .line_height = compare_surface.line_height,
              .visible_rows = compare_surface.visible_rows,
              .visible_columns = compare_surface.visible_columns,
          },
          [&compare](std::size_t line_index,
                     std::size_t line_visual_columns) -> std::optional<EditorBlameOverlayService::CompareBlameAnchor> {
            const CompareRightLineAnchor anchor = CompareRightLineBlameAnchor(compare, line_index, line_visual_columns);
            if (!anchor.valid) {
              return std::nullopt;
            }
            return EditorBlameOverlayService::CompareBlameAnchor{.visual_row = anchor.visual_row,
                                                                 .end_column = anchor.end_column};
          });
    }
    editor_blame_overlay_service_.SetVisibleOverlay(diff_paint.blame);
  }
  PaintFingerprint surface_key;
  surface_key.Add(reinterpret_cast<std::uintptr_t>(&compare))
      .Add(settings.value())
      .Add(area)
      .Add(focused)
      .Add(compare.scroll_row)
      .Add(compare.horizontal_scroll)
      .Add(compare.right_view_active)
      .Add(compare.wrap_layout.active())
      .Add(compare.show_whitespace)
      .Add(compare.right_viewport.tab_size())
      .Add(compare.right_viewport.indent_width())
      .Add(compare.syntax_highlighting_enabled);
  AddSurfaceLayout(surface_key, compare_surface);
  {
    PaintFingerprint band;
    band.Add(surface_key.value()).Add(std::string_view(compare.left_label)).Add(std::string_view(compare.right_label));
    units.push_back(
        {SDL_FRect{area.x, area.y, area.w, std::max(0.0f, compare_surface.rows_y - 1.0f - area.y)}, band.value()});
    const CompareHeader compare_header = ComputeCompareHeader(area, compare);
    std::array<char, kCompareHeaderFactsBytes> facts_buffer{};
    const CompareHeaderText header_text =
        LayOutCompareHeaderText(text_renderer_, compare_header.status, compare, facts_buffer);
    units.push_back({header_text.stable_rect, PaintFingerprint()
                                                  .Add(surface_key.value())
                                                  .Add(header_text.facts.substr(0, header_text.stable_length))
                                                  .Add(header_text.primary_length)
                                                  .value()});
    units.push_back({header_text.changing_rect, PaintFingerprint()
                                                    .Add(surface_key.value())
                                                    .Add(header_text.facts.substr(header_text.stable_length))
                                                    .Add(header_text.primary_length)
                                                    .Add(header_text.stable_rect.w)
                                                    .value()});
    AppendToolbarUnits(units, compare_header.toolbar, compare_header.Items(), diff_paint.pointer,
                       diff_paint.header_menu_open, surface_key.value());
  }
  if (compare.right_editable && !compare.right_viewport.path().empty() && !compare.right_viewport.dirty()) {
    if (const auto* published = project_state.diagnostics_store.FindByPathKey(compare.right_viewport.path_key())) {
      diff_paint.diagnostics = *published;
    }
    if (const auto* presentation = project_state.plugin_presentation_if_present()) {
      diff_paint.decorations = presentation->decorations.FindByPathKey(compare.right_viewport.path_key());
    }
  }
  append_diff_bars(gi, &compare, area, ComputeCompareScrollLayout(area, compare_surface, compare), diff_paint,
                   [&](const SDL_FRect& inner_lane) -> const std::vector<overview::Marker>& {
                     EnsureCompareOverviewMarkers(theme_, inner_lane, marker_theme_token, compare);
                     return compare.scrollbar_marker_cache;
                   });
  const bool compare_caret_drawn = focused && compare.right_view_active && prepared_frame_draw_editor_caret_;
  AppendCompareRowUnits(
      compare,
      CompareRowGeometry{.surface = area,
                         .rows_y = compare_surface.rows_y,
                         .line_height = compare_surface.line_height,
                         .visible_rows = compare_surface.visible_rows},
      CompareRowKeyInputs{
          .surface_key = surface_key.value(),
          .bracket_pair = CompareBracketMatch(compare, setting("editor.brackets.match_highlight.enabled", true)),
          .blame = diff_paint.blame.has_value() ? &*diff_paint.blame : nullptr,
          .caret_drawn = compare_caret_drawn,
          .diagnostics = diff_paint.diagnostics,
          .decorations = diff_paint.decorations,
      },
      units);
  RecordWhatPaintDraws(pass.renderer, prepared_frame_id_, area, frame_state_.recorded_pane_draws[gi], [&]() {
    RenderCompareSurface(pass.renderer, area, compare, compare_caret_drawn,
                         CompareRenderProjectInputs{.paint = &diff_paint});
  });
}

void WorkspaceShell::PrepareMergeFrontPaneUnits(FramePrepPass& pass, EditorPanesPass& panes, std::size_t gi,
                                                MergeTabState& merge, std::vector<DerivedDamage::Unit>& units) {
  ProjectWorkspaceState& project_state = *pass.project_state;
  const WorkspaceLayout& layout = pass.layout;
  const std::size_t focused_group = panes.focused_group;
  const PaintFingerprint& settings = panes.settings;
  const auto fill_diff_paint = [&](std::size_t group_index, const SDL_FRect& area, bool focused, DragTarget vertical,
                                   DragTarget horizontal) -> DiffSurfacePaint& {
    return panes.FillDiffPaint(frame_state_.diff_surface_paint[group_index], area, focused, vertical, horizontal);
  };
  const auto append_diff_bars = [&panes](std::size_t group_index, const void* tab, const SDL_FRect& area,
                                         const ScrollSurfaceLayout& scroll, const DiffSurfacePaint& paint,
                                         const auto& build_markers) {
    panes.AppendDiffBars(group_index, tab, area, scroll, paint, build_markers);
  };
  const std::uint64_t marker_theme_token = panes.marker_theme_token;
  const SDL_FRect area = ComputeEditorGroupRectsForState(layout).groups[gi].editor_surface;
  const MergeSurfaceLayout merge_surface = ComputeMergeSurfaceLayout(area, merge);
  ClampMergeScrollRow(merge, merge_surface.visible_rows);
  ClampMergeHorizontalScroll(merge, merge_surface.visible_columns);
  ScrollMergePanesTogether(merge);
  const MergeInteractionLayout interaction = BuildMergeInteractionLayout(area, merge_surface, merge);
  merge.scroll_row = static_cast<int>(merge.result_viewport.scroll_line());
  merge.horizontal_scroll = merge.result_viewport.horizontal_scroll();
  const bool focused = gi == focused_group;
  DiffSurfacePaint& diff_paint =
      fill_diff_paint(gi, area, focused, DragTarget::CompareVerticalScrollbar, DragTarget::CompareHorizontalScrollbar);
  if (focused) {
    diff_paint.blame = editor_blame_overlay_service_.EditorOverlayForFrame(
        prepared_frame_id_, project_state.root, editor_text_renderer_, git_blame_service_, merge.result_viewport,
        interaction.result.rect, 280.0f, 0, LineNumbersEnabled());
    editor_blame_overlay_service_.SetVisibleOverlay(diff_paint.blame);
  }
  if (!merge.result_viewport.path().empty() && !merge.result_viewport.dirty()) {
    if (const auto* published = project_state.diagnostics_store.FindByPathKey(merge.result_viewport.path_key())) {
      diff_paint.diagnostics = *published;
    }
  }
  PaintFingerprint surface_key;
  surface_key.Add(reinterpret_cast<std::uintptr_t>(&merge))
      .Add(settings.value())
      .Add(area)
      .Add(focused)
      .Add(merge.scroll_row)
      .Add(merge.horizontal_scroll)
      .Add(merge.base_pane_visible)
      .Add(merge.wrap_layout.active())
      .Add(merge.conflicts.size());
  AddSurfaceLayout(surface_key, merge_surface);
  AddViewportLayout(surface_key, merge.result_viewport);
  for (const MergeTrackedConflict& conflict : merge.conflicts) {
    surface_key.Add(conflict.incoming_start_line)
        .Add(conflict.incoming_end_line)
        .Add(conflict.current_start_line)
        .Add(conflict.current_end_line)
        .Add(conflict.start_line)
        .Add(conflict.end_line);
  }
  surface_key.Add(diff_paint.left_divider_dragged).Add(diff_paint.right_divider_dragged);
  if (merge.hover_state.has_value()) {
    surface_key.Add(merge.hover_state->kind)
        .Add(merge.hover_state->conflict_index)
        .Add(merge.hover_state->preview_choice);
  }

  append_diff_bars(gi, &merge, area, ComputeMergeScrollLayout(area, merge_surface, merge), diff_paint,
                   [&](const SDL_FRect& inner_lane) -> const std::vector<overview::Marker>& {
                     EnsureMergeOverviewMarkers(theme_, inner_lane, MergeTotalVisualRowCount(merge), marker_theme_token,
                                                merge);
                     return merge.scrollbar_marker_cache;
                   });
  {
    PaintFingerprint header;
    header.Add(surface_key.value())
        .Add(std::string_view(merge.incoming_label))
        .Add(std::string_view(merge.result_label))
        .Add(std::string_view(merge.current_label))
        .Add(std::string_view(merge.base_label))
        .Add(std::string_view(merge.status_message))
        .Add(merge.marked_resolved)
        .Add(merge.remaining_conflicted_files)
        .Add(merge.result_viewport.dirty())
        .Add(static_cast<int>(ComputeMergeResultState(merge, merge.file_conflict)))
        .Add(merge.selected_hunk)
        .Add(CountRemainingMergeConflicts(merge.conflicts));
    if (merge.base_pane_visible) {
      for (std::size_t row = 0; row < merge.model.base_lines.size() && row < 4; ++row) {
        header.Add(std::string_view(merge.model.base_lines[row]));
      }
    }
    units.push_back(
        {SDL_FRect{area.x, area.y, area.w, std::max(0.0f, merge_surface.rows_y - 1.0f - area.y)}, header.value()});
    const MergeHeader merge_header = ComputeMergeHeader(area, merge);
    AppendToolbarUnits(units, merge_header.toolbar, merge_header.Items(), diff_paint.pointer,
                       diff_paint.header_menu_open, surface_key.value());
  }
  AppendMergeSideRowUnits(merge,
                          CompareRowGeometry{.surface = area,
                                             .rows_y = merge_surface.rows_y,
                                             .line_height = merge_surface.line_height,
                                             .visible_rows = merge_surface.visible_rows},
                          surface_key.value(), units);
  const std::span<const editor::PublishedDiagnostic> result_diagnostics = diff_paint.diagnostics;
  thread_local std::vector<std::pair<std::size_t, std::uint64_t>> conflict_lines;
  conflict_lines.clear();
  const std::size_t selected = merge.conflicts.empty() ? 0 : std::min(merge.selected_hunk, merge.conflicts.size() - 1);
  for (std::size_t i = 0; i < merge.conflicts.size(); ++i) {
    const MergeTrackedConflict& conflict = merge.conflicts[i];
    PaintFingerprint state;
    state.Add(i).Add(conflict.last_choice).Add(conflict.valid).Add(conflict.resolved).Add(i == selected);
    for (std::size_t line = conflict.start_line; line < std::max(conflict.end_line, conflict.start_line + 1); ++line) {
      conflict_lines.emplace_back(line, state.value());
    }
  }
  std::sort(conflict_lines.begin(), conflict_lines.end());
  AppendEditorRowUnits(EditorRowKeyInputs{.viewport = &merge.result_viewport,
                                          .pane_rect = interaction.result.rect,
                                          .metrics = interaction.result.metrics,
                                          .pane_key = surface_key.value(),
                                          .margin_key = surface_key.value(),
                                          .caret_drawn = focused && prepared_frame_draw_editor_caret_,
                                          .diagnostics = result_diagnostics,
                                          .bracket_pair = diff_paint.bracket_match ? editor_view_renderer_.BracketMatch(
                                                                                         merge.result_viewport)
                                                                                   : std::nullopt,
                                          .blame = diff_paint.blame.has_value() ? &*diff_paint.blame : nullptr,
                                          .extra_line_keys = conflict_lines},
                       frame_state_.editor_row_keys, units);
  RecordWhatPaintDraws(pass.renderer, prepared_frame_id_, area, frame_state_.recorded_pane_draws[gi],
                       [&]() { RenderMergeSurface(pass.renderer, area, merge, focused, diff_paint); });
}

void WorkspaceShell::FillEditorPanePaint(FramePrepPass& pass, EditorPanesPass& panes, std::size_t gi,
                                         const EditorPaneLayout& pane, EditorGroup& group,
                                         editor::TextViewport& viewport) {
  ProjectWorkspaceState& project_state = *pass.project_state;
  const auto setting = [this](std::string_view id, bool default_value) {
    return SettingFlagEnabled(GetSettingValue(id), default_value);
  };
  const BufferSearchState& buffer_search = *panes.buffer_search;
  const bool find_shown = panes.find_shown;
  const bool fold_enabled = panes.fold_enabled;
  const bool sticky_enabled = panes.sticky_enabled;
  const int sticky_depth = panes.sticky_depth;
  const editor::DiagnosticSeverity min_severity = panes.min_severity;
  const editor::InsetGapFeatureFlags inset_flags = panes.inset_flags;
  const RenderViewModelBuilder& pane_builder = *panes.pane_builder;
  PreparedFrameState::EditorPanePaint& paint = frame_state_.editor_pane_paint[gi];
  paint.valid = true;
  paint.viewport = &viewport;
  paint.folding = fold_enabled ? GroupFoldingModelPtr(group) : nullptr;
  paint.rect = pane.rect;
  paint.active = pane.active;
  paint.metrics = frame_state_.pane_metrics[gi];
  paint.bracket_match = pane.active && setting("editor.brackets.match_highlight.enabled", true);
  paint.indent_guides = setting("editor.view.indent_guides.enabled", true);
  paint.render_whitespace = setting("editor.view.render_whitespace", false);
  paint.line_numbers = setting("editor.line_numbers", true);
  paint.overview_ruler = setting("editor.view.overview_ruler.enabled", true);
  paint.diagnostics_min_severity = min_severity;
  paint.bars.vertical = false;
  paint.bars.horizontal = false;
  paint.bars.ruler = false;
  paint.bars.caret_marker_shown = false;
  paint.bars.vertical_dragged =
      pane.active && context_.interaction_state.drag_target == DragTarget::EditorVerticalScrollbar;
  paint.bars.horizontal_dragged =
      pane.active && context_.interaction_state.drag_target == DragTarget::EditorHorizontalScrollbar;
  paint.drop_indicator.reset();
  if (pane.active && context_.interaction_state.text_dragging() && context_.interaction_state.text_drag_has_drop) {
    paint.drop_indicator = editor::TextPosition{.line = context_.interaction_state.text_drag_drop_line,
                                                .column = context_.interaction_state.text_drag_drop_column};
  }
  const bool debug_on = DebugEnabled();
  if (viewport.is_placeholder()) {
    pane_builder.BuildEditorViewModelInto(
        paint.view_model, viewport, paint.metrics.visible_rows, paint.folding,
        setting("editor.occurrences.enabled", true), setting("editor.search.case_sensitive", false),
        fold_enabled && sticky_enabled && paint.folding != nullptr, sticky_depth, paint.render_whitespace, debug_on,
        debug_on ? &project_state.breakpoint_store : nullptr, debug_on ? &project_state.debug_execution : nullptr);
    paint.welcome = &pane_builder.BuildWelcomeView(WelcomeInputs{.recents = recents_service_,
                                                                  .branch = ShownBranch(status_bar_service_),
                                                                  .bindings = ResolvedKeybindings(),
                                                                  .bindings_generation = resolved_keybindings_.generation});
    paint.diagnostics = {};
    paint.decorations = nullptr;
    paint.blame = nullptr;
    paint.search_query.clear();
    paint.explicit_search_matches = {};
    paint.active_search_match.reset();
    paint.find_scope.reset();
    paint.blame_source = nullptr;
    paint.ruler_search = nullptr;
    return;
  }
  paint.welcome = nullptr;
  pane_builder.BuildEditorViewModelInto(
      paint.view_model, viewport, paint.metrics.visible_rows, paint.folding,
      setting("editor.occurrences.enabled", true) && pane.active, setting("editor.search.case_sensitive", false),
      fold_enabled && sticky_enabled && paint.folding != nullptr, sticky_depth, paint.render_whitespace, debug_on,
      debug_on ? &project_state.breakpoint_store : nullptr, debug_on ? &project_state.debug_execution : nullptr,
      inset_flags, paint.metrics.line_height);
  const std::span<const std::size_t> band_lines = paint.view_model.sticky_lines.first(
      std::min(paint.view_model.sticky_lines.size(), paint.metrics.sticky_scroll_rows));
  paint.sticky_lines_storage.assign(band_lines.begin(), band_lines.end());
  paint.view_model.sticky_lines = paint.sticky_lines_storage;
  paint.row_gaps_storage.assign(paint.view_model.row_gaps.begin(), paint.view_model.row_gaps.end());
  paint.view_model.row_gaps = paint.row_gaps_storage;
  paint.row_gap_contents_storage.assign(paint.view_model.row_gap_contents.begin(),
                                        paint.view_model.row_gap_contents.end());
  paint.view_model.row_gap_contents = paint.row_gap_contents_storage;
  paint.diagnostics = {};
  if (!viewport.path().empty()) {
    if (const auto* published = project_state.diagnostics_store.FindByPathKey(viewport.path_key())) {
      paint.diagnostics = editor::FilterDiagnosticsAtLeastSeverity(
          std::span<const editor::PublishedDiagnostic>(*published), min_severity, paint.filtered_diagnostics);
    }
  }
  paint.decorations = DrawnEditorDecorations(project_state, viewport);
  const std::optional<editor::EditorBlameOverlay>& blame = editor_blame_overlay_service_.VisibleOverlay();
  paint.blame = pane.active && blame.has_value() ? &*blame : nullptr;
  paint.blame_source = pane.active ? &blame : nullptr;
  paint.diagnostics_revision =
      viewport.path().empty() ? 0 : project_state.diagnostics_store.PathRevisionByKey(viewport.path_key());
  const bool find_here = pane.active && find_shown;
  const bool explicit_matches = find_here && buffer_search.HighlightsItsMatchList();
  paint.explicit_search_matches =
      explicit_matches ? BufferSearchHighlightFragments(viewport, buffer_search.matches, buffer_search.matches_revision)
                       : std::span<const editor::SelectionRange>{};
  paint.search_query.assign(find_here && !explicit_matches ? buffer_search.query.text() : std::string_view{});
  paint.active_search_match = pane.active ? ActiveBufferSearchMatch() : std::nullopt;
  paint.find_scope = find_here && buffer_search.scope.has_value()
                         ? std::optional<editor::SelectionRange>(buffer_search.scope->range)
                         : std::nullopt;
  paint.ruler_search = find_here ? &buffer_search : nullptr;
}

void WorkspaceShell::PrepareTextPaneUnits(FramePrepPass& pass, EditorPanesPass& panes, const EditorPaneLayout& pane,
                                          editor::TextViewport* viewport, std::vector<DerivedDamage::Unit>& units) {
  ProjectWorkspaceState& project_state = *pass.project_state;
  const std::size_t gi = pane.group_index;
  EditorGroup& group = project_state.editor_groups[gi];
  const std::size_t focused_group = panes.focused_group;
  const PaintFingerprint& settings = panes.settings;
  const auto setting = [this](std::string_view id, bool default_value) {
    return SettingFlagEnabled(GetSettingValue(id), default_value);
  };
  const bool debug_enabled = panes.debug_enabled;
  const BufferSearchState& buffer_search = *panes.buffer_search;
  const bool find_shown = panes.find_shown;
  const bool focused = gi == focused_group;
  FillEditorPanePaint(pass, panes, gi, pane, group, *viewport);
  if (viewport->is_placeholder()) {
    const editor::WelcomeViewModel* home = frame_state_.editor_pane_paint[gi].welcome;
    PaintFingerprint welcome;
    welcome.Add(pane.rect).Add(home != nullptr ? home->generation : 0).Add(settings.value());
    units.push_back({pane.rect, welcome.value()});
    return;
  }
  const PreparedFrameState::EditorPanePaint& paint = frame_state_.editor_pane_paint[gi];
  const editor::EditorViewMetrics& metrics = frame_state_.pane_metrics[gi];
  const editor::FoldingModel* folds = setting("editor.fold.enabled", true) ? GroupFoldingModelPtr(group) : nullptr;
  const editor::FileDecorations* decorations = DrawnEditorDecorations(project_state, *viewport);
  PaintFingerprint margin_key;
  margin_key.Add(settings.value()).Add(pane.rect).Add(focused);
  PaintFingerprint pane_key;
  pane_key.Add(margin_key.value())
      .Add(viewport->scroll_line())
      .Add(viewport->horizontal_scroll());
  AddViewportLayout(pane_key, *viewport)
      .Add(reinterpret_cast<std::uintptr_t>(decorations));
  if (debug_enabled) {
    pane_key.Add(project_state.breakpoint_store.revision())
        .Add(project_state.function_breakpoint_store.revision())
        .Add(project_state.debug_execution.stopped)
        .Add(project_state.debug_execution.focused_frame_index);
    const auto& frames = project_state.debug_execution.frames;
    if (project_state.debug_execution.focused_frame_index < frames.size()) {
      const auto& frame = frames[project_state.debug_execution.focused_frame_index];
      pane_key.Add(frame.line).Add(std::string_view(frame.source_path_normalized));
    }
  }
  {
    const editor::EditorViewModel& vm = paint.view_model;
    pane_key.Add(vm.sticky_lines.size());
    for (const std::size_t line : vm.sticky_lines) {
      const std::size_t shown = std::min(line, viewport->line_count() - 1);
      const std::size_t length = viewport->lines().LineLength(shown);
      pane_key.Add(line).Add(length);
      if (length <= kEditorRowKeyMaxHashedBytes) {
        pane_key.Add(viewport->lines().LineView(shown));
      } else {
        pane_key.Add(viewport->content_revision());
      }
    }
    pane_key.Add(vm.row_gaps.size()).Add(vm.row_gap_contents.size()).Add(vm.code_lens_above);
    for (const editor::RowGap& gap : vm.row_gaps) {
      pane_key.Add(gap.visual_row).Add(gap.height).Add(static_cast<int>(gap.placement));
    }
    for (const editor::RowGapContent& content : vm.row_gap_contents) {
      if (content.code_lens != nullptr) {
        pane_key.Add(std::string_view(content.code_lens->text));
      }
      if (content.surface != nullptr) {
        const editor::SurfaceContent& surface = *content.surface;
        pane_key.Add(surface.body.index()).Add(std::string_view(surface.title));
        pane_key.Add(surface.intrinsic_width).Add(surface.intrinsic_height);
        if (const auto* list = std::get_if<render::PluginDisplayList>(&surface.body)) {
          pane_key.Add(list->content_hash);
        } else if (const auto* raster = std::get_if<editor::RasterHandle>(&surface.body)) {
          pane_key.Add(raster->content_hash);
        }
        pane_key.Add(surface_texture_cache_.residency_generation());
      }
      if (content.ghost_text != nullptr) {
        for (const std::string& line : content.ghost_text->below_lines) {
          pane_key.Add(std::string_view(line));
        }
      }
    }
    if (vm.ghost_text_tail.has_value()) {
      pane_key.Add(vm.ghost_text_tail->visual_row).Add(vm.ghost_text_tail->text);
    }
    pane_key.Add(vm.execution_line_index.has_value() ? *vm.execution_line_index + 1 : 0);
    pane_key.Add(vm.breakpoint_gutter_marks.size());
    for (const editor::BreakpointGutterMark& mark : vm.breakpoint_gutter_marks) {
      pane_key.Add(mark.line_index).Add(mark.enabled).Add(mark.verified).Add(mark.has_condition).Add(mark.is_logpoint);
    }
    if (paint.drop_indicator.has_value()) {
      pane_key.Add(paint.drop_indicator->line).Add(paint.drop_indicator->column);
    }
  }
  if (focused && find_shown) {
    pane_key.Add(std::string_view(buffer_search.query.text())).Add(buffer_search.HighlightsItsMatchList());
  }
  const std::span<const editor::PublishedDiagnostic> diagnostics = paint.diagnostics;
  const EditorRowKeyInputs inputs{
      .viewport = viewport,
      .pane_rect = pane.rect,
      .metrics = metrics,
      .pane_key = pane_key.value(),
      .margin_key = margin_key.value(),
      .decorations = decorations,
      .rows_have_gaps = !paint.view_model.row_gaps.empty(),
      .sticky_lines = paint.view_model.sticky_lines,
      .caret_drawn = paint.active && prepared_frame_draw_editor_caret_,
      .diagnostics = diagnostics,
      .occurrence_lines = focused && frame_state_.occurrence_viewport == viewport
                              ? std::span<const std::pair<std::size_t, std::uint64_t>>(frame_state_.occurrence_lines)
                              : std::span<const std::pair<std::size_t, std::uint64_t>>{},
      .bracket_pair = focused && frame_state_.bracket_viewport == viewport ? frame_state_.bracket_pair : std::nullopt,
      .folds = folds,
      .indent_guides = paint.indent_guides,
      .fold_marks = paint.view_model.fold_gutter_marks,
      .active_search_match = focused ? ActiveBufferSearchMatch() : std::nullopt,
      .explicit_search_matches = paint.explicit_search_matches,
      .find_scope = paint.find_scope,
      .blame = paint.blame,
  };
  AppendEditorRowUnits(inputs, frame_state_.editor_row_keys, units);
  if (RowKeyVerificationEnabled()) {
    std::vector<editor::EditorRowRecordFingerprint>& records = frame_state_.editor_row_record_scratch;
    editor_view_renderer_.FingerprintRows(EditorRowsArgsOf(editor_text_renderer_, theme_, paint, inputs.caret_drawn),
                                          records);
    std::vector<std::size_t>& lines = frame_state_.editor_row_line_scratch;
    lines.clear();
    for (std::size_t row = 0; row < frame_state_.editor_row_keys.size(); ++row) {
      lines.push_back(viewport->WrappedVisualRowLayout(viewport->scroll_line() + row).line_index);
    }
    char surface[] = "editor-pane-0";
    surface[sizeof(surface) - 2] = static_cast<char>('0' + gi);
    CheckRowKeysAgainstRecords(surface, prepared_frame_id_, frame_state_.editor_row_keys, records, lines,
                               frame_state_.editor_row_key_history[gi]);
  }
  RecordWhatPaintDraws(pass.renderer, prepared_frame_id_, paint.rect, frame_state_.recorded_pane_draws[gi],
                       [&]() { PaintEditorPane(pass.renderer, gi, inputs.caret_drawn); });
  {
    const ScrollSurfaceLayout scroll = ComputeEditorScrollLayout(pane.rect, *viewport, metrics);
    PreparedFrameState::EditorPanePaint& pane_paint = frame_state_.editor_pane_paint[gi];
    EditorBarsPaint& bars = pane_paint.bars;
    bars.vertical = scroll.vertical_scrollbar.has_value();
    if (bars.vertical) {
      bars.vertical_track = scroll.vertical_scrollbar->track;
      bars.vertical_thumb = scroll.vertical_scrollbar->thumb;
      bars.lane = overview::LaneRect(bars.vertical_track, pane.rect.x);
      bars.ruler = pane_paint.overview_ruler;
      if (bars.ruler) {
        LayOutEditorOverviewMarkers(theme_, *viewport, pane_paint.diagnostics, pane_paint.diagnostics_revision,
                                    pane_paint.diagnostics_min_severity, pane_paint.ruler_search, bars);
      }
      const float left = std::min(bars.vertical_track.x, bars.lane.x);
      const float right = std::max(bars.vertical_track.x + bars.vertical_track.w, bars.lane.x + bars.lane.w);
      PaintFingerprint bar;
      bar.Add(render::ThemeToken(theme_))
          .Add(bars.vertical_track)
          .Add(bars.vertical_thumb)
          .Add(bars.vertical_dragged)
          .Add(bars.ruler)
          .Add(bars.lane)
          .Add(bars.ruler ? bars.markers_fingerprint : 0);
      units.push_back({SDL_FRect{left, bars.vertical_track.y, right - left, bars.vertical_track.h}, bar.value()});
      PaintFingerprint caret_mark;
      caret_mark.Add(bar.value()).Add(bars.caret_marker_shown);
      if (bars.caret_marker_shown) {
        caret_mark.Add(bars.caret_marker.color);
      }
      units.push_back({bars.caret_marker_shown ? bars.caret_marker.rect : SDL_FRect{}, caret_mark.value()});
    }
    bars.horizontal = scroll.horizontal_scrollbar.has_value();
    if (bars.horizontal) {
      bars.horizontal_track = scroll.horizontal_scrollbar->track;
      bars.horizontal_thumb = scroll.horizontal_scrollbar->thumb;
      PaintFingerprint bar;
      bar.Add(render::ThemeToken(theme_))
          .Add(bars.horizontal_track)
          .Add(bars.horizontal_thumb)
          .Add(bars.horizontal_dragged);
      units.push_back({bars.horizontal_track, bar.value()});
    }
  }
}

void WorkspaceShell::PrepareWorkbenchChromeUnits(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::WorkbenchChromeUnits");
  ProjectWorkspaceState& project_state = *pass.project_state;
  WorkspaceLayout& layout = pass.layout;
  const auto chrome_unit = [&pass](const std::optional<SDL_FRect>& rect, std::uint64_t key,
                                   ChromePainter painter) { pass.ChromeUnit(rect, key, painter); };
  {
    const OverlayState& overlay = project_state.overlay;
    const bool overlay_backdrop = overlay.visible && overlay.mode != OverlayMode::BufferSearch &&
                                  overlay.mode != OverlayMode::BufferReplace && !OverlayIsCaretPopup(overlay.mode);
    const bool prompt_backdrop = context_.prompts.surface_visible && !PromptGeometry(layout).in_place;
    const std::uint8_t backdrops = static_cast<std::uint8_t>(
        (overlay_backdrop ? 1u : 0u) | (prompt_backdrop ? 4u : 0u) | (context_.prompts.dirty_visible ? 8u : 0u));
    chrome_unit(CurrentWindowRect(), backdrops, ChromePainter::Always);
  }
  {
    const InteractionState& interaction = context_.interaction_state;
    const EditorGroupRectsLayout split_rects = ComputeEditorGroupRectsForState(layout);
    std::vector<PreparedFrameState::EditorAreaChromePaint::Divider>& dividers = frame_state_.editor_area_chrome.dividers;
    dividers.clear();
    for (const EditorSplitDividerRect& divider : split_rects.dividers) {
      dividers.push_back({.rect = divider.rect,
                          .lit = interaction.drag_target == DragTarget::EditorSplitDivider &&
                                 divider.node == interaction.drag_editor_split_node &&
                                 divider.boundary == interaction.drag_editor_split_boundary});
    }
    for (std::size_t slot = 0; slot + 1 < kMaxEditorGroups; ++slot) {
      chrome_unit(slot < dividers.size() ? std::optional<SDL_FRect>(dividers[slot].rect) : std::nullopt,
                  slot < dividers.size() ? (dividers[slot].lit ? 1u : 2u) : 0u, ChromePainter::Editor);
    }
  }
  chrome_unit(project_state.overlay.visible ? std::optional<SDL_FRect>(ComputeOverlayRect(layout.overlay_anchor))
                                            : std::nullopt,
              0, ChromePainter::Always);
  {
    std::optional<SDL_FRect> popup_rect;
    std::optional<SDL_FRect> submenu_rect;
    if (context_.menu_state.menu_bar_open) {
      popup_rect = ComputePopupMenuRect(layout.menu_bar, context_.menu_state.active_menu_id);
      if (context_.menu_state.active_submenu_id != MenuId::None) {
        submenu_rect = ActiveSubmenuRect(layout.menu_bar);
      }
    }
    frame_state_.menu_popup_rect = popup_rect;
    frame_state_.menu_submenu_rect = submenu_rect;
  }
  frame_state_.context_menu_rect = ComputeTreeContextMenuRect();
  assert((!prepare_cached_bottom_panel_vm_.has_value() ||
          prepare_cached_bottom_panel_vm_->focus == project_state.surface.focus) &&
         "frame prep moved the keyboard after the surface view models were built");
  chrome_unit(FocusSurfaceRect(layout, project_state.surface.focus),
              static_cast<std::uint64_t>(project_state.surface.focus), ChromePainter::Always);
  {
    const TabSlideState& slide = context_.interaction_state.tab_slide;
    for (std::size_t i = 0; i < kMaxAnimatingTabStrips; ++i) {
      std::optional<SDL_FRect> strip;
      std::uint64_t key = 0;
      if (i < slide.strips.size() && !slide.strips[i].idle()) {
        strip = TabStripRectForKind(slide.strips[i].kind, slide.strips[i].group_index);
        key = (static_cast<std::uint64_t>(slide.strips[i].kind) << 32) | slide.strips[i].group_index;
      }
      chrome_unit(strip, key, ChromePainter::WindowChrome);
    }
  }
}

void WorkspaceShell::PrepareWindowChromeUnits(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::WindowChromeUnits");
  WorkspaceLayout& layout = pass.layout;
  const auto chrome_unit = [&pass](const std::optional<SDL_FRect>& rect, std::uint64_t key,
                                   ChromePainter painter) { pass.ChromeUnit(rect, key, painter); };
  {
    PreparedFrameState::TabStripPaint& strip = frame_state_.project_strip;
    ResetTabStripPaint(strip);
    if (layout.project_tab_strip.h > 0.0f) {
      const TabDragState& drag = context_.interaction_state.tab_drag;
      const bool project_drag = drag.dragging && drag.kind == TabDragKind::Project;
      const std::span<const float> slide = context_.interaction_state.tab_slide.OffsetsFor(TabDragKind::Project, 0);
      const auto pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); };
      const std::vector<VisibleStripTab>& visible = tab_strip_chrome_.ComputeVisibleProjectTabs(layout.project_tab_strip);
      strip.shown = true;
      SettleTabStripTabs(strip, visible, slide, project_drag ? std::optional<std::size_t>(drag.source_index) : std::nullopt,
                         slide.empty() && !drag.dragging,
                         [this](const VisibleStripTab& tab, const SDL_FRect& rect) {
                           return FittedStripTabTitle(text_renderer_, tab, rect, kProjectTabStyle);
                         },
                         pointer_over, [](const VisibleStripTab& tab, bool hovered) {
                           return StripTabCloseSlot(tab.dirty, true, hovered);
                         });
      SettleTabStripOverflow(strip, tab_strip_chrome_.ComputeProjectTabOverflowControls(layout.project_tab_strip, visible),
                             pointer_over);
      if (project_drag) {
        SettleTabStripDrag(strip, visible, layout.project_tab_strip, drag.source_index, drag.pointer_x,
                           drag.grab_offset_x);
      }
    }
    chrome_unit(layout.project_tab_strip.h > 0.0f ? std::optional<SDL_FRect>(layout.project_tab_strip) : std::nullopt,
                FingerprintOf(strip, 0), ChromePainter::WindowChrome);
  }
  {
    std::vector<PreparedFrameState::WindowChromePaint::StatusItem>& items = frame_state_.window_chrome.status_items;
    items.clear();
    for (const VisibleStatusItem& item : ComputeVisibleStatusItems(layout.breadcrumb)) {
      items.push_back(PreparedFrameState::WindowChromePaint::StatusItem{
          .rect = item.rect,
          .text = item.item.text,
          .icon = item.item.icon,
          .tone = item.item.tone,
          .progress = item.item.progress,
          .hovered = item.hovered && !item.item.command.empty(),
          .left_aligned = item.item.alignment == StatusAlignment::Left,
      });
    }
    PaintFingerprint key;
    std::optional<SDL_FRect> all_items;
    for (const PreparedFrameState::WindowChromePaint::StatusItem& item : items) {
      key.Add(FingerprintOf(item));
      if (all_items.has_value()) {
        SDL_GetRectUnionFloat(&*all_items, &item.rect, &*all_items);
      } else {
        all_items = item.rect;
      }
    }
    chrome_unit(all_items, key.value(), ChromePainter::WindowChrome);
  }
  PrepareTabStripUnits(pass);
}

void WorkspaceShell::PrepareTabStripUnits(FramePrepPass& pass) {
  ProjectWorkspaceState& project_state = *pass.project_state;
  WorkspaceLayout& layout = pass.layout;
  const auto chrome_unit = [&pass](const std::optional<SDL_FRect>& rect, std::uint64_t key,
                                   ChromePainter painter) { pass.ChromeUnit(rect, key, painter); };
  static_assert(static_cast<std::size_t>(DerivedSurface::EditorTabs7) -
                        static_cast<std::size_t>(DerivedSurface::EditorTabs0) + 1 ==
                    kMaxEditorGroups,
                "one derived surface for the tabs of each editor group");
  const EditorGroupRectsLayout group_rects = ComputeEditorGroupRectsForState(layout);
  const std::size_t focused = project_state.clamped_focused_group_index();
  PreparedFrameState::WindowChromePaint& chrome = frame_state_.window_chrome;
  chrome.focused_group = focused;
  chrome.groups.resize(group_rects.groups.size());
  for (std::size_t gi = 0; gi < group_rects.groups.size(); ++gi) {
    chrome.groups[gi].tab_strip = group_rects.groups[gi].tab_strip;
    chrome.groups[gi].breadcrumb = group_rects.groups[gi].breadcrumb;
    const auto [text_x, text_right] = BreadcrumbTextSpan(
        chrome.groups[gi].breadcrumb, chrome.status_items,
        [](const PreparedFrameState::WindowChromePaint::StatusItem& item) { return item.left_aligned; });
    chrome.groups[gi].breadcrumb_text_x = text_x;
    chrome.groups[gi].breadcrumb_label.assign(TruncateLabelView(Breadcrumb(gi).label, text_right - text_x));
  }
  for (std::size_t gi = 0; gi < kMaxEditorGroups; ++gi) {
    const bool present = gi < group_rects.groups.size() && gi < project_state.editor_groups.size();
    PaintFingerprint strip;
    PaintFingerprint band;
    PreparedFrameState::TabStripPaint& strip_paint = frame_state_.editor_strips[gi];
    ResetTabStripPaint(strip_paint);
    if (present) {
      strip.Add(gi == focused).Add(group_rects.groups.size());
      const SDL_FRect& strip_rect = group_rects.groups[gi].tab_strip;
      if (strip_rect.h > 0.0f && HasActiveProjectCatalogEntry()) {
        const TabDragState& drag = context_.interaction_state.tab_drag;
        const std::span<const float> slide = context_.interaction_state.tab_slide.OffsetsFor(TabDragKind::Editor, gi);
        const bool still = slide.empty() && !drag.dragging;
        const std::vector<VisibleStripTab>& visible = tab_strip_chrome_.ComputeVisibleTabsForGroup(gi, strip_rect);
        const auto overflow = tab_strip_chrome_.ComputeTabOverflowControlsForGroup(gi, strip_rect, visible);
        const auto pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); };
        const bool editor_drag = drag.dragging && drag.kind == TabDragKind::Editor;
        strip_paint.shown = true;
        strip_paint.placeholder = visible.empty();
        const std::vector<TabEntry>& open_tabs = project_state.editor_groups[gi].open_tabs;
        SettleTabStripTabs(
            strip_paint, visible, slide,
            editor_drag && drag.source_group_index == gi ? std::optional<std::size_t>(drag.source_index) : std::nullopt,
            still,
            [this](const VisibleStripTab& tab, const SDL_FRect& rect) {
              return FittedStripTabTitle(text_renderer_, tab, rect, kEditorTabStyle);
            },
            pointer_over, [&open_tabs](const VisibleStripTab& tab, bool hovered) {
              const bool dirty = tab.index < open_tabs.size() && TabCountsAsUnsaved(open_tabs[tab.index]);
              return StripTabCloseSlot(dirty, tab.active, hovered);
            });
        SettleTabStripOverflow(strip_paint, overflow, pointer_over);
        if (!strip_paint.placeholder && editor_drag && gi == drag.target_group_index) {
          const bool cross_group = drag.source_group_index != gi;
          const bool source_known = drag.source_group_index < group_rects.groups.size();
          const SDL_FRect& source_strip =
              cross_group && source_known ? group_rects.groups[drag.source_group_index].tab_strip : strip_rect;
          const std::vector<VisibleStripTab>& source_tabs =
              !cross_group   ? visible
              : source_known ? tab_strip_chrome_.ComputeVisibleTabsForGroup(drag.source_group_index, source_strip)
                             : TabStripService::EmptyVisibleTabs();
          SettleTabStripDrag(strip_paint, source_tabs, source_strip, drag.source_index, drag.pointer_x,
                             drag.grab_offset_x);
        }
      }
      strip.Add(FingerprintOfStripChrome(strip_paint, 0));
      band.Add(gi == focused).Add(std::string_view(chrome.groups[gi].breadcrumb_label));
      band.Add(chrome.groups[gi].breadcrumb_text_x);
    }
    chrome_unit(present ? std::optional<SDL_FRect>(group_rects.groups[gi].tab_strip) : std::nullopt, strip.value(), ChromePainter::WindowChrome);
    const auto tabs_surface =
        static_cast<DerivedSurface>(static_cast<std::size_t>(DerivedSurface::EditorTabs0) + gi);
    std::vector<DerivedDamage::Unit>& tab_units = frame_state_.derived_damage.Begin(tabs_surface);
    if (present) {
      const SDL_FRect& strip_rect = group_rects.groups[gi].tab_strip;
      for (const PreparedFrameState::PanelTabPaint& tab : strip_paint.tabs) {
        SDL_FRect shown{};
        if (SDL_GetRectIntersectionFloat(&tab.rect, &strip_rect, &shown)) {
          tab_units.push_back({shown, PaintFingerprint()
                                          .Add(FingerprintOf(tab, 0))
                                          .Add(gi == focused)
                                          .Add(group_rects.groups.size())
                                          .value()});
          (*pass.extents)[PaintPass::WindowChrome].Add(shown);
        }
      }
    }
    frame_state_.derived_damage.Commit(
        tabs_surface, [this](const SDL_FRect& rect) { RequestRedrawRect(rect); }, DerivedDamage::Coalesce::Apart);
    chrome_unit(present ? std::optional<SDL_FRect>(group_rects.groups[gi].breadcrumb) : std::nullopt, band.value(), ChromePainter::WindowChrome);
  }
}

void WorkspaceShell::ResolvePointerOccluder(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::PointerOccluder");
  ProjectWorkspaceState& project_state = *pass.project_state;
  WorkspaceLayout& layout = pass.layout;
  frame_state_.pointer_occluder.reset();
  pass.toasts = notification_service_.Empty() ? NotificationsViewModel{}
                                              : RenderViewModelBuilder(context_).BuildNotifications(
                                                    notification_service_, layout.full, layout.status_bar, text_renderer_);
  const NotificationsViewModel& toasts = pass.toasts;
  std::optional<SDL_FRect> toast_under_pointer;
  if (last_mouse_position_valid_ && !context_.prompts.dirty_visible &&
      context_.interaction_state.drag_target == DragTarget::None) {
    if (const auto hit = NotificationHitAt(toasts, last_mouse_x_, last_mouse_y_); hit.has_value()) {
      for (const NotificationEntryViewModel& entry : toasts.entries) {
        if (entry.index == hit->index) {
          toast_under_pointer = entry.layout.rect;
        }
      }
    }
  }
  std::optional<SDL_FRect>& modal = pass.modal;
  if (context_.prompts.dirty_visible) {
    modal = ComputeDirtyPromptRect(layout.full);
  } else if (context_.prompts.surface_visible) {
    modal = PromptGeometry(layout).dialog;
  }
  if (toast_under_pointer.has_value()) {
    frame_state_.pointer_occluder = toast_under_pointer;
  } else if (IsDividerDrag(context_.interaction_state.drag_target)) {
    frame_state_.pointer_occluder = SDL_FRect{};
  } else if (modal.has_value()) {
    frame_state_.pointer_occluder =
        last_mouse_position_valid_ && Contains(*modal, last_mouse_x_, last_mouse_y_) ? *modal
                                                                                      : SDL_FRect{};
  } else if (last_mouse_position_valid_) {
    if (Contains(layout.menu_bar, last_mouse_x_, last_mouse_y_)) {
      frame_state_.pointer_occluder = layout.menu_bar;
    }
    for (const SDL_FRect& piece : FloatingChromeRects(FloatingSurfaces::Popups)) {
      if (Contains(piece, last_mouse_x_, last_mouse_y_)) {
        frame_state_.pointer_occluder = piece;
      }
    }
    if (frame_state_.pointer_occluder.has_value() && project_state.overlay.visible &&
        RectsEqual(*frame_state_.pointer_occluder, layout.menu_bar)) {
      const SDL_FRect card = ComputeOverlayRect(layout.overlay_anchor);
      if (Contains(card, last_mouse_x_, last_mouse_y_)) {
        frame_state_.pointer_occluder = card;
      }
    }
    if (!frame_state_.pointer_occluder.has_value() && MenuSurfaceCapturingMouse()) {
      frame_state_.pointer_occluder = SDL_FRect{};
    }
    if (!frame_state_.pointer_occluder.has_value() && project_state.overlay.visible) {
      const SDL_FRect card = ComputeOverlayRect(layout.overlay_anchor);
      if (Contains(card, last_mouse_x_, last_mouse_y_)) {
        frame_state_.pointer_occluder = card;
      }
    }
  }
}

void WorkspaceShell::PreparePanelSurfaces(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::PanelSurfaces");
  SDL_Renderer* const renderer = pass.renderer;
  WorkspaceLayout& layout = pass.layout;
  const NotificationsViewModel& toasts = pass.toasts;
  PrepareStatusBarFrame(layout);
  PrepareMenuPopupSurfaces(pass);
  PrepareBottomPanelHeaderSurface(pass);
  PrepareOutputBodySurface(pass);
  PrepareTerminalChromeSurface(pass);
  PrepareTerminalGridSurface(pass);
  PrepareNotificationToastsFrame(frame_state_, renderer, toasts, theme_, text_renderer_,
                                 [this](const SDL_FRect& rect) { RequestRedrawRect(rect); });
  PrepareDebugPaneSurface(pass);
}

void WorkspaceShell::PrepareMenuPopupSurfaces(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  WorkspaceLayout& layout = pass.layout;
  for (MenuPopupPaint& popup : frame_state_.menu_popups) {
    popup.Clear();
  }
  const auto popup_at = [this](MenuPopupSlot slot) -> MenuPopupPaint& {
    return frame_state_.menu_popups[static_cast<std::size_t>(slot)];
  };
  const auto lay_out = [this](MenuPopupPaint& popup, std::span<const MenuItemSpec> items, int active_item_index,
                              const SDL_FRect& rect) {
    popup.visible = true;
    popup.follows_pointer = true;
    popup.rect = rect;
    ComputeVisiblePopupMenuItemsInto(items, active_item_index, rect, menu_popup_rows_scratch_);
    for (const VisiblePopupMenuItem& item : menu_popup_rows_scratch_) {
      MenuRowPaint row{
          .rect = item.rect, .enabled = item.enabled, .checked = item.checked, .separator = item.separator};
      if (!item.separator) {
        const MenuItemSpec& spec = items[item.index];
        if (PointerOver(item.rect)) {
          popup.pointer_row = static_cast<int>(popup.rows.size());
        }
        row.hovered = item.hovered || popup.pointer_row == static_cast<int>(popup.rows.size());
        popup.SetLabel(row, MenuItemLabel(spec));
        popup.SetAccelerator(row, MenuItemAccelerator(spec));
      }
      popup.rows.push_back(row);
    }
  };
  if (context_.menu_state.menu_bar_open) {
    if (frame_state_.menu_popup_rect.has_value() && FindMenuSpec(context_.menu_state.active_menu_id) != nullptr) {
      lay_out(popup_at(MenuPopupSlot::Popup), MenuItems(context_.menu_state.active_menu_id),
              context_.menu_state.active_menu_item_index, *frame_state_.menu_popup_rect);
    }
    if (context_.menu_state.active_submenu_id != MenuId::None && frame_state_.menu_submenu_rect.has_value() &&
        FindMenuSpec(context_.menu_state.active_submenu_id) != nullptr) {
      lay_out(popup_at(MenuPopupSlot::Submenu), MenuItems(context_.menu_state.active_submenu_id),
              context_.menu_state.active_submenu_item_index, *frame_state_.menu_submenu_rect);
    }
  }
  if (const auto chevron = MenuOverflowChevronRect(layout.menu_bar);
      context_.menu_state.overflow_popup_open && chevron.has_value()) {
    const auto overflow = ComputeOverflowMenuBarItems(layout.menu_bar);
    if (!overflow.empty()) {
      MenuPopupPaint& popup = popup_at(MenuPopupSlot::Overflow);
      popup.visible = true;
      popup.rect = ComputeMenuOverflowPopupRect(*chevron, overflow.size());
      for (std::size_t i = 0; i < overflow.size(); ++i) {
        const MenuSpec* spec = FindMenuSpec(overflow[i]);
        MenuRowPaint row{.rect = MenuOverflowPopupRowRect(popup.rect, i),
                         .enabled = true,
                         .hovered = context_.menu_state.overflow_popup_active_index == static_cast<int>(i)};
        popup.SetLabel(row, spec != nullptr ? std::string_view(spec->label) : std::string_view{});
        popup.SetAccelerator(row, {});
        popup.rows.push_back(row);
      }
    }
  }
  if (context_.menu_state.tree_context_menu.open && frame_state_.context_menu_rect.has_value()) {
    const std::span<const MenuItemSpec> items = context_.menu_state.tree_context_menu.items;
    if (!items.empty()) {
      lay_out(popup_at(MenuPopupSlot::Context), items, context_.menu_state.tree_context_menu.active_item_index,
              *frame_state_.context_menu_rect);
    }
  }
  CommitMenuPopupUnits(frame_state_, renderer, theme_, text_renderer_.MetricsGeneration(),
                       [this](const SDL_FRect& rect) { RequestRedrawRect(rect); });
}

void WorkspaceShell::PrepareBottomPanelHeaderSurface(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  WorkspaceLayout& layout = pass.layout;
  const BottomPanelSurfaceViewModel& panel = *pass.panel_vm;
  std::string_view label = "Terminal";
  if (panel.content == PanelContentKind::Output) {
    label = "Output";
    for (const auto& channel : output_channels_.Channels()) {
      if (channel.id == panel.output_channel_id) {
        label = channel.label.empty() ? std::string_view(channel.id) : std::string_view(channel.label);
        break;
      }
    }
  }
  const SDL_FRect panel_header =
      BottomPanelHeaderRect(layout);
  PrepareBottomPanelHeaderFrame(
      frame_state_, BottomPanelHeaderInputs{
                        .renderer = renderer,
                        .layout = &layout,
                        .panel = &panel,
                        .theme = &theme_,
                        .label = label,
                        .new_terminal_rect = tab_strip_service_.BottomPanelTerminalNewTabRect(
                            layout_mode_service_.CurrentMode(), panel_header),
                        .maximize_rect = tab_strip_service_.BottomPanelMaximizeButtonRect(
                            layout_mode_service_.CurrentMode(), panel_header),
                        .divider_dragged = context_.interaction_state.drag_target == DragTarget::BottomPanelDivider,
                        .text = &text_renderer_,
                        .pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); },
                        .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
                    });
}

void WorkspaceShell::PrepareOutputBodySurface(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  WorkspaceLayout& layout = pass.layout;
  const BottomPanelSurfaceViewModel& panel = *pass.panel_vm;
  BottomPanelOutputInputs inputs{
      .renderer = renderer,
      .visible = panel.content == PanelContentKind::Output && layout.bottom_panel.h > 0.0f,
      .channels = &output_channels_,
      .channel_id = panel.output_channel_id,
      .project_root = panel.project_root,
      .theme = &theme_,
      .text_metrics = text_renderer_.MetricsGeneration(),
      .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
  };
  if (inputs.visible) {
    const std::vector<std::string>* entries = OutputChannelEntries(panel.output_channel_id);
    const std::size_t count = entries != nullptr ? entries->size() : 0;
    const LogSurfaceLayout log = ComputeBottomPanelLogLayout(layout, count);
    SetBottomPanelScrollRow(log.scroll.vertical_scroll, count, log.scroll.visible_rows);
    inputs.content = log.content_rect;
    inputs.text_x = log.text_x;
    inputs.text_y = log.text_y;
    inputs.text_width = log.text_width;
    inputs.line_height = log.line_height;
    inputs.first_row = log.scroll.vertical_scroll;
    inputs.visible_rows = log.scroll.visible_rows;
    inputs.scrollbar = log.scroll.vertical_scrollbar;
    inputs.scrollbar_active = context_.interaction_state.drag_target == DragTarget::BottomPanelScrollbar;
    inputs.empty_label = panel.empty_label;
  }
  PrepareBottomPanelOutputFrame(frame_state_, inputs);
}

void WorkspaceShell::PrepareTerminalChromeSurface(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  WorkspaceLayout& layout = pass.layout;
  const BottomPanelSurfaceViewModel& panel = *pass.panel_vm;
  TerminalChromeInputs inputs{
      .renderer = renderer,
      .visible = panel.content == PanelContentKind::Terminal && layout.bottom_panel.h > 0.0f,
      .theme = &theme_,
      .text_metrics = text_renderer_.MetricsGeneration(),
      .empty_label = panel.empty_label,
      .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
  };
  const TerminalTabState* tab = panel.terminal_tab;
  const DragTarget drag = context_.interaction_state.drag_target;
  if (inputs.visible && (tab == nullptr || tab->panes.empty())) {
    const LogSurfaceLayout empty = ComputeBottomPanelLogLayout(layout, 0);
    inputs.no_session_box = MakeRect(empty.text_x, empty.text_y, empty.text_width,
                                     std::max(0.0f, empty.content_rect.y + empty.content_rect.h - empty.text_y));
  } else if (inputs.visible) {
    const TerminalPaneRectsLayout& rects = panel.terminal_panes;
    for (std::size_t index = 0; index < tab->panes.size() && index < rects.panes.size(); ++index) {
      const TerminalPaneState* pane = tab->panes[index].get();
      TerminalPaneChromeInputs& chrome = inputs.panes.emplace_back();
      if (pane == nullptr) {
        continue;
      }
      const bool active = index == tab->active_pane;
      const SDL_FRect& body = rects.panes[index];
      const LogSurfaceLayout log =
          ComputeTerminalPaneLogLayout(body, layout.bottom_panel.h, *pane, pane->frame_line_count);
      chrome.text_box = MakeRect(log.text_x, log.text_y, log.text_width, std::max(0.0f, body.y + body.h - log.text_y));
      chrome.shows_hint = active && pane->frame_line_count == 0;
      chrome.scrollbar = log.scroll.vertical_scrollbar;
      chrome.scrollbar_active = active && drag == DragTarget::BottomPanelScrollbar;
    }
    for (const TerminalPaneDividerRect& divider : rects.dividers) {
      inputs.dividers.push_back(PreparedFrameState::TerminalDividerPaint{
          .rect = divider.rect,
          .active = drag == DragTarget::TerminalPaneDivider &&
                    divider.boundary == context_.interaction_state.drag_terminal_pane_boundary,
      });
    }
  }
  PrepareTerminalChromeFrame(frame_state_, inputs);
}

void WorkspaceShell::PrepareTerminalGridSurface(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  WorkspaceLayout& layout = pass.layout;
  const BottomPanelSurfaceViewModel& panel = *pass.panel_vm;
  const TerminalTabState* tab = panel.terminal_tab;
  TerminalGridInputs inputs{
      .renderer = renderer,
      .visible = panel.content == PanelContentKind::Terminal && layout.bottom_panel.h > 0.0f && tab != nullptr &&
                 !tab->panes.empty(),
      .theme = &theme_,
      .text_metrics = terminal_text_renderer_.MetricsGeneration(),
      .char_width = terminal_text_renderer_.CharWidth(),
      .terminal_text = &terminal_text_renderer_,
      .caret_phase_on = frame_state_.caret_visible,
      .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
  };
  if (inputs.visible) {
    const TerminalPaneRectsLayout& rects = panel.terminal_panes;
    for (std::size_t index = 0; index < tab->panes.size() && index < rects.panes.size(); ++index) {
      const TerminalPaneState* pane = tab->panes[index].get();
      TerminalGridPaneInputs& grid = inputs.panes.emplace_back();
      if (pane == nullptr) {
        continue;
      }
      const SDL_FRect& body = rects.panes[index];
      const LogSurfaceLayout log =
          ComputeTerminalPaneLogLayout(body, layout.bottom_panel.h, *pane, pane->frame_line_count);
      grid.body = body;
      grid.text_x = log.text_x;
      grid.text_y = log.text_y;
      grid.text_width = log.text_width;
      grid.line_height = log.line_height;
      grid.first_row = static_cast<std::size_t>(std::max(0, log.scroll.vertical_scroll));
      grid.visible_rows = static_cast<std::size_t>(std::max(0, log.scroll.visible_rows));
      grid.line_count = pane->frame_line_count;
      grid.lines = pane->visible_lines_snapshot.lines;
      grid.row_keys = pane->visible_row_keys;
      grid.underline_colors = pane->visible_lines_snapshot.underline_colors;
      grid.reverse_video = pane->frame_reverse_video;
      grid.selection = pane->frame_selection;
      grid.selection_live = pane->frame_selection_live;
      grid.hovered_link = pane->hovered_link;
      grid.caret_cell = TerminalCaretRectIn(log, pane->frame_cursor);
      grid.cursor = pane->frame_cursor;
      grid.caret_owned = index == tab->active_pane && frame_state_.terminal_owns_caret;
      if (index == tab->active_pane && panel.find_matches != nullptr) {
        grid.find_matches = *panel.find_matches;
        grid.find_selected = panel.find_selected_index;
      }
    }
  }
  PrepareTerminalGridFrame(frame_state_, inputs);
}

void WorkspaceShell::PrepareDebugPaneSurface(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  WorkspaceLayout& layout = pass.layout;
  DebugPaneInputs inputs{
      .renderer = renderer,
      .visible = prepare_cached_debug_pane_vm_.has_value() && prepare_cached_debug_pane_vm_->visible &&
                 layout.right_pane.w > 0.0f && layout.right_pane.h > 0.0f,
      .theme = &theme_,
      .text_renderer = &text_renderer_,
      .pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); },
      .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
  };
  if (inputs.visible) {
    ProjectWorkspaceState& project_state = *pass.project_state;
    inputs.pane = &*prepare_cached_debug_pane_vm_;
    inputs.line_height = text_renderer_.LineHeight();
    if (context_.interaction_state.window_has_input_focus && context_.text_input.composition.text.empty() &&
        project_state.surface.focus == FocusTarget::DebugPane) {
      inputs.caret_section = project_state.debug_pane.mode;
    }
    inputs.header = PlaceDebugToolbar(layout).pane_header;
    inputs.session_stopped = IsDebugSessionStopped();
    const DebugPaneSectionsLayout sections = DebugPaneSections(layout);
    for (std::size_t i = 0; i < kDebugPaneSectionCount; ++i) {
      const DebugPaneMode mode = DebugPaneSectionAt(i);
      DebugPaneSectionInputs& section = inputs.sections[i];
      section.header = sections.sections[i].header;
      section.collapsed = sections.sections[i].collapsed;
      if (section.collapsed) {
        section.item_count = DebugPaneSectionItemCount(project_state, mode);
        continue;
      }
      const LogSurfaceLayout list = ComputeDebugPaneListLayout(layout, mode);
      project_state.debug_pane.scroll_rows[i] = list.scroll.vertical_scroll;
      section.content = list.content_rect;
      section.text_x = list.text_x;
      section.text_y = list.text_y;
      section.text_width = list.text_width;
      section.first_row = list.scroll.vertical_scroll;
      section.visible_rows = list.scroll.visible_rows;
      section.line_count = DebugPaneSectionRowCount(project_state, mode);
      section.scrollbar = list.scroll.vertical_scrollbar;
      section.scrollbar_active = context_.interaction_state.drag_target == DragTarget::DebugPaneScrollbar &&
                                 project_state.debug_pane.mode == mode;
    }
  }
  PrepareDebugPaneFrame(frame_state_, inputs);
}

void WorkspaceShell::PrepareSidebarSurfaces(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::SidebarSurfaces");
  SDL_Renderer* const renderer = pass.renderer;
  const SidebarSurfaceViewModel& sidebar_vm = *pass.sidebar_vm;
  WorkspaceLayout& layout = pass.layout;
  PrepareGitPanelSurface(pass);
  const SidebarRailLayout rail = sidebar_vm.visible ? SidebarRail(layout) : SidebarRailLayout{};
  const PanelHeader header =
      sidebar_vm.visible && SidebarPanelShown(layout) ? SidebarPanelHeader(layout) : PanelHeader{};
  PrepareSidebarRailFrame(
      frame_state_,
      SidebarRailInputs{
          .renderer = renderer,
          .visible = sidebar_vm.visible,
          .rail = &rail,
          .header = &header,
          .header_menu_open = context_.menu_state.menu_bar_open &&
                              context_.menu_state.active_menu_id == MenuId::PanelHeaderOverflow,
          .title_detail = HostViewShown(sidebar_vm.project_state->sidebar) ? std::string_view(context_.live_dock.host)
                                                                           : std::string_view{},
          .active_view_id = sidebar_vm.project_state->sidebar.view_id,
          .badges =
              RailBadgeCounts{
                  .changes = sidebar_vm.project_state->sidebar.git.entries.size(),
                  .conflicts = sidebar_vm.project_state->sidebar.git.conflict_count > 0,
                  .errors = sidebar_vm.project_state->diagnostics_store.ErrorCount(),
                  .failed_tests = test_controller_.FailedCount(),
                  .needs_you = context_.agent_status.needs_you,
                  .notes_due = glue_->note_reminders != nullptr ? glue_->note_reminders->UnseenCount() : 0,
              },
          .overflow_menu_open = context_.menu_state.menu_bar_open &&
                                context_.menu_state.active_menu_id == MenuId::SidebarMode &&
                                context_.menu_state.active_menu_anchor_rect.has_value(),
          .theme = &theme_,
          .text_renderer = &text_renderer_,
          .pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); },
          .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
      });
  if (sidebar_vm.visible && LiveDockService::Expanded(context_) && context_.live_dock.wrap != nullptr) {
    LiveDockService(context_).FitScroll(
        SidebarDockList(layout.sidebar_dock, context_.live_dock.wrap, context_.live_dock.scroll_row));
  }
  const LiveDockState& dock = context_.live_dock;
  PrepareSidebarDockFrame(frame_state_,
                          SidebarDockInputs{
                              .renderer = renderer,
                              .dock = sidebar_vm.visible ? layout.sidebar_dock : SDL_FRect{},
                              .expanded = LiveDockService::Expanded(context_),
                              .attention = dock.attention,
                              .folded_text = dock.folded_text,
                              .rows = dock.rows,
                              .wrap = dock.wrap,
                              .selected_index = dock.selected_index,
                              .scroll_row = dock.scroll_row,
                              .scrollbar_active =
                                  context_.interaction_state.drag_target == DragTarget::SidebarDockScrollbar,
                              .theme = &theme_,
                              .text_renderer = &text_renderer_,
                              .pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); },
                              .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
                          });
  PrepareTreeSidebarSurface(pass);
  PrepareSidebarListSurface(pass);
  PrepareSearchSidebarSurface(pass);
  editor_blame_overlay_service_.ForgetVisibleOverlayIfStale(ActiveEditorViewport());
  if (last_mouse_position_valid_ || context_.interaction_state.caret_hover.active) {
    util::PerformanceTrace::Scope scope("WorkspaceShell::PrepareFrameOnce::RefreshHover");
    UpdateEditorHover(last_mouse_x_, last_mouse_y_);
  }
  editor_hover_refresh_pending_ = false;
  PrepareMenuBarSurface(pass);
  PrepareSettingsCardSurface(pass);
  PrepareShortcutsTabSurface(pass);
  PrepareMarkdownViewFrame(frame_state_,
                           MarkdownViewFrameInputs{
                               .renderer = pass.renderer,
                               .theme = &theme_,
                               .ui = &text_renderer_,
                               .code = &editor_text_renderer_,
                               .scale_x = presentation_scale_x_,
                               .scale_y = presentation_scale_y_,
                               .layout = &pass.layout,
                               .state = pass.project_state,
                               .service = AnyMarkdownViewTab(*pass.project_state) ? &MakeMarkdownViewService()
                                                                                  : glue_->markdown_view_service.get(),
                               .textures = &surface_texture_cache_,
                               .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
                           });
}

void WorkspaceShell::PrepareGitPanelSurface(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  const SidebarSurfaceViewModel& sidebar_vm = *pass.sidebar_vm;
  WorkspaceLayout& layout = pass.layout;
  const bool git_visible = sidebar_vm.visible && SidebarPanelShown(layout) && sidebar_vm.mode == SidebarMode::Git;
  ProjectWorkspaceState& project_state = *sidebar_vm.project_state;
  CommitWorkflowState& workflow = project_state.sidebar.git.commit_workflow;
  const bool draft_open = git_visible && workflow.open;
  GitPanelInputs inputs{
      .renderer = renderer,
      .visible = git_visible,
      .sidebar = layout.sidebar,
      .presentation = git_visible ? sidebar_vm.git_presentation : nullptr,
      .workflow = draft_open ? &workflow : nullptr,
      .subject = &workflow.subject,
      .repository = project_state.sidebar.git.repo_available,
      .commit_enabled = git_visible && GitCommitButtonEnabled(),
      .stage_all_enabled = git_visible && CanStageAllGitEntries(project_state.sidebar.git),
      .discard_all_enabled = git_visible && CanDiscardAllGitEntries(project_state.sidebar.git),
      .panel_focused = project_state.surface.focus == FocusTarget::Sidebar && git_visible,
      .caret_on = frame_state_.caret_visible && sidebar_vm.commit_field_owns_caret,
      .theme = &theme_,
      .text_renderer = &text_renderer_,
      .pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); },
      .entry_reviewed =
          [&git = project_state.sidebar.git, &review = project_state.branch_review](const int entry_index) {
            return entry_index >= 0 && static_cast<std::size_t>(entry_index) < git.entries.size() &&
                   GitSidebarEntryReviewed(git, review, git.entries[static_cast<std::size_t>(entry_index)]);
          },
      .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
  };
  if (git_visible && sidebar_vm.git_sidebar_lines != nullptr) {
    inputs.list = ComputeGitSidebarListLayout(layout.sidebar, sidebar_vm.git_sidebar_lines->size());
    project_state.sidebar.scroll_row = inputs.list.scroll_row;
    inputs.selected_entry = project_state.sidebar.git.selected_index;
    inputs.outgoing_base_button = GitSidebarOutgoingBaseButtonRect(layout.sidebar);
    if (auto section = GitSectionActionsOnScreen(layout.sidebar);
        section.has_value() && GitSectionActionsShown(project_state.sidebar.git, PointerOver(section->row))) {
      inputs.section_actions = section;
    }
    inputs.outgoing_base_menu_open = context_.menu_state.menu_bar_open &&
                                     context_.menu_state.active_menu_id == MenuId::GitOutgoingBase &&
                                     context_.menu_state.active_menu_anchor_rect.has_value();
    inputs.scrollbar_active = context_.interaction_state.drag_target == DragTarget::SidebarScrollbar;
  }
  PrepareGitPanelFrame(frame_state_, inputs);
  if (draft_open) {
    const PreparedFrameState::GitPanelPaint& head = frame_state_.git_panel;
    workflow.subject_field_rect = head.subject.frame;
    workflow.body_field_rect = head.body.frame;
    workflow.commit_button_rect = head.commit.rect;
    workflow.body_visible_rows = head.body_visible_rows;
  }
}

void WorkspaceShell::PrepareTreeSidebarSurface(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  const SidebarSurfaceViewModel& sidebar_vm = *pass.sidebar_vm;
  WorkspaceLayout& layout = pass.layout;
  const bool tree_visible = sidebar_vm.visible && SidebarPanelShown(layout) && sidebar_vm.mode == SidebarMode::Tree;
  ProjectWorkspaceState& project_state = *sidebar_vm.project_state;
  TreeSidebarInputs inputs{
      .renderer = renderer,
      .visible = tree_visible,
      .theme = &theme_,
      .text_renderer = &text_renderer_,
      .pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); },
      .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
  };
  if (tree_visible) {
    const auto& entries = project_state.directory_tree.entries();
    inputs.entries = entries;
    inputs.selected_index = project_state.directory_tree.selected_index();
    inputs.list = ComputeTreeSidebarListLayout(layout.sidebar, entries.size());
    inputs.scrollbar_active = context_.interaction_state.drag_target == DragTarget::SidebarScrollbar;
    auto& icon_cache = project_state.file_icon_cache;
    if (!file_icon_registry_.has_entries() && !SettingFlagEnabled(GetSettingValue("sidebar.file_icons"))) {
      if (!icon_cache.icons.empty()) {
        icon_cache.Reset();
      }
    } else {
      const std::uint64_t tree_revision = project_state.directory_tree.entries_revision();
      const std::uint32_t icon_revision = file_icon_registry_.revision();
      if (icon_cache.tree_revision != tree_revision || icon_cache.icon_revision != icon_revision) {
        icon_cache.icons.assign(entries.size(), std::nullopt);
        for (std::size_t i = 0; i < entries.size(); ++i) {
          if (!entries[i].is_directory) {
            icon_cache.icons[i] = file_icon_registry_.Resolve(entries[i].label);
          }
        }
        icon_cache.tree_revision = tree_revision;
        icon_cache.icon_revision = icon_revision;
      }
      inputs.icons = &icon_cache.icons;
    }
  }
  PrepareTreeSidebarFrame(frame_state_, inputs);
}

void WorkspaceShell::PrepareSidebarListSurface(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  const SidebarSurfaceViewModel& sidebar_vm = *pass.sidebar_vm;
  WorkspaceLayout& layout = pass.layout;
  const SidebarMode mode = sidebar_vm.mode;
  const bool list_visible = sidebar_vm.visible && SidebarPanelShown(layout) && SidebarViewUsesTheList(mode);
  ProjectWorkspaceState& project_state = *sidebar_vm.project_state;
  const auto& problems = project_state.sidebar.problems;
  const auto& tests = project_state.sidebar.tests;
  const auto& plugin = project_state.sidebar.plugin;
  std::optional<TextInputVisual> notes_filter_visual;
  SidebarListInputs inputs{
      .renderer = renderer,
      .visible = list_visible,
      .sidebar = layout.sidebar,
      .theme = &theme_,
      .text_renderer = &text_renderer_,
      .pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); },
      .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
  };
  if (list_visible) {
    if (mode == SidebarMode::Problems) {
      inputs.row_count = problems.entries.size();
      inputs.selected_index = problems.selected_index;
      inputs.row_at = [&problems](std::size_t i) { return ProblemsSidebarListRow(problems.entries[i]); };
      const float row_width = ComputeProblemsSidebarListLayout(layout.sidebar, 0).row_width;
      const std::uint64_t wrap_inputs = PaintFingerprint()
                                            .Add(problems.revision)
                                            .Add(row_width)
                                            .Add(text_renderer_.MetricsGeneration())
                                            .value();
      auto& mutable_problems = project_state.sidebar.problems;
      if (wrap_inputs != mutable_problems.wrap_inputs || mutable_problems.wrap == nullptr) {
        mutable_problems.wrap_inputs = wrap_inputs;
        mutable_problems.wrap =
            problems.entries.empty()
                ? nullptr
                : WrapSidebarListRows(wrap_inputs, inputs.row_count, inputs.row_at, row_width, text_renderer_);
      }
      inputs.list = ComputeProblemsSidebarListLayout(layout.sidebar, inputs.row_count);
      if (problems.entries.empty()) {
        inputs.empty_sentence = "No problems in this project.";
      }
    } else if (mode == SidebarMode::Tests) {
      inputs.row_count = tests.entries.size();
      inputs.selected_index = tests.selected_index;
      inputs.list = ComputeTestsSidebarListLayout(layout.sidebar, inputs.row_count);
      inputs.row_at = [&tests](std::size_t i) {
        return SidebarListRow{tests.entries[i].label, tests.entries[i].detail_label};
      };
      if (!tests.error.empty()) {
        inputs.empty_sentence = tests.error;
        inputs.empty_offer = EmptyStateOffer{.action = ActionId::TestsDiscover, .label = "Discover Tests"};
      } else if (tests.running) {
        inputs.empty_sentence = tests.entries.empty() ? "Discovering tests\xE2\x80\xA6" : "";
      } else if (tests.entries.empty()) {
        inputs.empty_sentence = "No tests discovered.";
        inputs.empty_offer = EmptyStateOffer{.action = ActionId::TestsDiscover, .label = "Discover Tests"};
      }
    } else {
      inputs.row_count = plugin.items.size();
      inputs.selected_index = plugin.selected_index;
      inputs.row_at = [&plugin, mode](std::size_t i) {
        SidebarListRow row = PluginSidebarListRow(plugin.items[i]);
        if (row.empty_state && mode == SidebarMode::Notes) {
          row.empty_offer = EmptyStateOffer{.action = ActionId::NewNote, .label = "New Note"};
        }
        return row;
      };
      auto& mutable_plugin = project_state.sidebar.plugin;
      const bool lines_under_names =
          mode == SidebarMode::Notes && std::ranges::any_of(plugin.items, [](const plugin::PluginHost::SidebarItem& item) {
            return !item.detail.empty() && !item.detail_trailing;
          });
      if (!lines_under_names) {
        mutable_plugin.wrap.reset();
      } else {
        const float row_width = ComputePluginSidebarListLayout(layout.sidebar, 0).row_width;
        const std::uint64_t wrap_inputs = SidebarListWrapKey(inputs.row_count, inputs.row_at, row_width, text_renderer_);
        if (wrap_inputs != mutable_plugin.wrap_inputs || mutable_plugin.wrap == nullptr) {
          mutable_plugin.wrap_inputs = wrap_inputs;
          mutable_plugin.wrap = WrapSidebarListRows(wrap_inputs, inputs.row_count, inputs.row_at, row_width, text_renderer_);
        }
      }
      inputs.list = ComputePluginSidebarListLayout(layout.sidebar, inputs.row_count);
      inputs.empty_sentence = plugin.placeholder;
      if (NotesFilterShown(mode, !project_state.root.empty())) {
        const std::string& query = project_state.sidebar.notes_filter.query.text();
        SidebarListFieldInputs field{.rect = NotesFilterRect(layout.sidebar),
                                     .text = query.empty() ? kNotesFilterPlaceholder : std::string_view(query),
                                     .placeholder = query.empty()};
        if (prepare_cached_text_input_vm_.has_value() &&
            prepare_cached_text_input_vm_->current_surface == TextInputSurface::NotesFilter) {
          field.focused = true;
          notes_filter_visual = BuildActiveTextInputVisual(layout, std::nullopt);
          if (notes_filter_visual.has_value()) {
            const TextInputVisual& visual = *notes_filter_visual;
            if (!visual.displayed_text.empty()) {
              field.text = visual.displayed_text;
              field.placeholder = false;
            }
            PaintFingerprint caret;
            caret.Add(visual.cursor_x).Add(visual.selection_bytes.has_value());
            if (visual.selection_bytes.has_value()) {
              caret.Add(visual.selection_bytes->first).Add(visual.selection_bytes->second);
            }
            field.caret_key = caret.value();
          }
        }
        inputs.field = field;
      }
    }
    inputs.scrollbar_active = context_.interaction_state.drag_target == DragTarget::SidebarScrollbar;
  }
  PrepareSidebarListFrame(frame_state_, inputs);
}

void WorkspaceShell::PrepareSearchSidebarSurface(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  const SidebarSurfaceViewModel& sidebar_vm = *pass.sidebar_vm;
  WorkspaceLayout& layout = pass.layout;
  ProjectWorkspaceState& project_state = *sidebar_vm.project_state;
  SearchSidebarInputs inputs{
      .renderer = renderer,
      .visible = sidebar_vm.visible && SidebarPanelShown(layout) && sidebar_vm.mode == SidebarMode::Search,
      .theme = &theme_,
      .text_renderer = &text_renderer_,
      .pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); },
      .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
  };
  std::optional<TextInputVisual> visual;
  if (inputs.visible) {
    const SDL_FRect& sidebar = layout.sidebar;
    const ProjectSearchState& search = project_state.overlay.workflow.project_search;
    const TextInputSurface current_surface = pass.text_input_vm->current_surface;
    if (IsSidebarSearchFieldSurface(current_surface)) {
      visual = BuildActiveTextInputVisual(layout, std::nullopt);
    }
    const std::string_view fallbacks[] = {
        sidebar_vm.query_fallback_text,
        sidebar_vm.replace_fallback_text,
        sidebar_vm.include_fallback_text,
        sidebar_vm.exclude_fallback_text,
    };
    const auto fields = project_search_panel::SidebarSearchFieldRects(sidebar, search.scope_expanded);
    for (std::size_t index = 0; index < fields.size(); ++index) {
      const project_search_panel::FieldSlot& slot = fields[index];
      SearchSidebarFieldInputs& field = inputs.fields[index];
      field.rect = slot.rect;
      field.text = fallbacks[index];
      field.focused = current_surface == slot.surface;
      field.editing = search.editing && search.edit_field == slot.field;
      if (visual.has_value() && visual->surface == slot.surface) {
        if (!visual->displayed_text.empty()) {
          field.text = visual->displayed_text;
        }
        PaintFingerprint caret;
        caret.Add(visual->cursor_x).Add(visual->selection_bytes.has_value());
        if (visual->selection_bytes.has_value()) {
          caret.Add(visual->selection_bytes->first).Add(visual->selection_bytes->second);
        }
        field.caret_key = caret.value();
      }
    }
    inputs.buttons = {
        SearchSidebarButtonPaint{.rect = project_search_panel::ModeButtonRect(sidebar),
                                 .label = project_search_panel::kModeButtonLabel,
                                 .active = search.options.pattern_mode == project::ProjectSearchPatternMode::Regex,
                                 .toggle = true},
        SearchSidebarButtonPaint{.rect = project_search_panel::CaseButtonRect(sidebar),
                                 .label = ProjectSearchCaseButtonLabel(),
                                 .active = search.options.case_mode != project::ProjectSearchCaseMode::Smart,
                                 .toggle = true},
        SearchSidebarButtonPaint{.rect = project_search_panel::HiddenButtonRect(sidebar),
                                 .label = project_search_panel::kHiddenButtonLabel,
                                 .active = search.options.show_hidden,
                                 .toggle = true},
        SearchSidebarButtonPaint{.rect = project_search_panel::ReplaceAllButtonRect(sidebar),
                                 .label = "All",
                                 .enabled = !search.query.text().empty()},
        SearchSidebarButtonPaint{.rect = project_search_panel::ScopeButtonRect(sidebar),
                                 .label = "\xE2\x80\xA6",
                                 .active = search.scope_expanded,
                                 .toggle = true},
    };
    inputs.status_rect =
        project_search_panel::StatusRect(sidebar, search.scope_expanded, text_renderer_.LineHeight());
    inputs.status = sidebar_vm.project_search_status_text;
    const std::vector<int>& line_map = BuildProjectSearchLineMap();
    inputs.results = search.results;
    inputs.line_map = line_map;
    inputs.selected_index = search.selected_index;
    inputs.list = ComputeProjectSearchSidebarListLayout(sidebar, line_map.size());
    project_state.sidebar.scroll_row = inputs.list.scroll_row;
    inputs.placeholder_rect = SidebarPlaceholderBox(sidebar, inputs.list);
    inputs.empty_text = sidebar_vm.project_search_empty_text;
    inputs.scrollbar_active = context_.interaction_state.drag_target == DragTarget::SidebarScrollbar;
  }
  PrepareSearchSidebarFrame(frame_state_, inputs);
}

void WorkspaceShell::PrepareMenuBarSurface(FramePrepPass& pass) {
  WorkspaceLayout& layout = pass.layout;
  const auto chrome_unit = [&pass](const std::optional<SDL_FRect>& rect, std::uint64_t key,
                                   ChromePainter painter) { pass.ChromeUnit(rect, key, painter); };
  PreparedFrameState::WindowChromePaint& chrome = frame_state_.window_chrome;
  chrome.menu_items.clear();
  for (const VisibleMenuBarItem& item : ComputeVisibleMenuBarItems(layout.menu_bar)) {
    if (const MenuSpec* menu = FindMenuSpec(item.id); menu != nullptr) {
      chrome.menu_items.push_back(PreparedFrameState::WindowChromePaint::MenuItem{
          .rect = item.rect, .label = menu->label, .active = item.active, .hovered = !item.active && PointerOver(item.rect)});
    }
  }
  for (std::size_t slot = 0; slot < kMaxMenuBarItems; ++slot) {
    chrome_unit(slot < chrome.menu_items.size() ? std::optional<SDL_FRect>(chrome.menu_items[slot].rect) : std::nullopt,
                slot < chrome.menu_items.size() ? FingerprintOf(chrome.menu_items[slot]) : 0, ChromePainter::WindowChrome);
  }
  chrome.chevron = MenuOverflowChevronRect(layout.menu_bar);
  chrome.chevron_hovered = chrome.chevron.has_value() && PointerOver(*chrome.chevron);
  chrome_unit(chrome.chevron, chrome.chevron_hovered ? 3u : 1u, ChromePainter::WindowChrome);
  chrome.window_buttons.clear();
  for (const VisibleWindowControlButton& button : ComputeVisibleWindowControlButtons(layout.menu_bar)) {
    chrome.window_buttons.push_back(PreparedFrameState::WindowChromePaint::WindowButton{
        .rect = button.rect, .id = static_cast<int>(button.id), .hovered = PointerOver(button.rect)});
  }
  chrome.expanded = CurrentWindowChromeState().Expanded();
  for (std::size_t slot = 0; slot < kWindowControlButtonCount; ++slot) {
    chrome_unit(slot < chrome.window_buttons.size() ? std::optional<SDL_FRect>(chrome.window_buttons[slot].rect)
                                                    : std::nullopt,
                slot < chrome.window_buttons.size() ? FingerprintOf(chrome.window_buttons[slot], chrome.expanded) : 0,
                ChromePainter::WindowChrome);
  }
}

void WorkspaceShell::PrepareSettingsCardSurface(FramePrepPass& pass) {
  SDL_Renderer* const renderer = pass.renderer;
  WorkspaceLayout& layout = pass.layout;
  const DragTarget drag = context_.interaction_state.drag_target;
  const RenderViewModelBuilder builder(context_);
  const std::optional<SDL_FRect> placement = builder.ToolTabSurface(layout, TabEntry::Kind::Settings);
  PreparedFrameState::SettingsCardPaint& card = frame_state_.settings_card;
  const std::uint64_t vm_key =
      SettingsViewModelKey(settings_view_service_, placement, text_renderer_.MetricsGeneration());
  if (!card.vm_built || card.vm_key != vm_key) {
    card.vm = builder.BuildSettingsOverlay(layout, settings_view_service_, text_renderer_);
    card.vm_key = vm_key;
    card.vm_service_generation = settings_view_service_.Generation();
    card.vm_built = true;
  }
  PrepareSettingsCardFrame(
      frame_state_, SettingsCardInputs{
                        .renderer = renderer,
                        .theme = &theme_,
                        .text_renderer = &text_renderer_,
                        .pointer_over = [this](const SDL_FRect& rect) { return PointerOver(rect); },
                        .scrollbar_dragged = drag == DragTarget::SettingsScrollbar,
                        .category_scrollbar_dragged = drag == DragTarget::SettingsCategoryScrollbar,
                        .picker_scrollbar_dragged = drag == DragTarget::SettingsPickerScrollbar,
                        .open_choice = context_.menu_state.menu_bar_open &&
                                               context_.menu_state.active_menu_id == MenuId::SettingChoice
                                           ? std::string_view(settings_view_service_.ChoiceMenuSetting())
                                           : std::string_view(),
                        .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
                    });
}

void WorkspaceShell::PrepareShortcutsTabSurface(FramePrepPass& pass) {
  const RenderViewModelBuilder builder(context_);
  const std::optional<SDL_FRect> rect = builder.ToolTabSurface(pass.layout, TabEntry::Kind::Shortcuts);
  if (rect.has_value()) {
    ResolvedKeybindings();
    if (!shortcuts_view_service_.RowsBuiltFrom(resolved_keybindings_.generation)) {
      shortcuts_view_service_.RebuildRows(BuildShortcutRows(resolved_keybindings_.bindings));
      shortcuts_view_service_.NoteRowsBuiltFrom(resolved_keybindings_.generation);
    }
  }
  PreparedFrameState::ShortcutsTabPaint& tab = frame_state_.shortcuts_tab;
  const std::uint64_t vm_key = ShortcutsViewModelKey(shortcuts_view_service_, rect, text_renderer_.MetricsGeneration());
  if (!tab.vm_built || tab.vm_key != vm_key) {
    tab.vm = builder.BuildShortcutsTab(pass.layout, shortcuts_view_service_, text_renderer_);
    tab.vm_key = vm_key;
    tab.vm_built = true;
  }
  shortcuts_view_service_.SetVisibleRows(tab.vm.visible_rows);
  PrepareShortcutsTabFrame(frame_state_,
                           ShortcutsTabInputs{
                               .renderer = pass.renderer,
                               .theme = &theme_,
                               .text_renderer = &text_renderer_,
                               .filter_focused = prepare_cached_text_input_vm_.has_value() &&
                                                 prepare_cached_text_input_vm_->current_surface ==
                                                     TextInputSurface::ShortcutsQuery,
                               .scrollbar_dragged = context_.interaction_state.drag_target == DragTarget::ShortcutsScrollbar,
                               .damage = [this](const SDL_FRect& rect) { RequestRedrawRect(rect); },
                           });
}

void WorkspaceShell::PrepareHoverFrame(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::HoverFrame");
  ProjectWorkspaceState& project_state = *pass.project_state;
  WorkspaceLayout& layout = pass.layout;
  const auto chrome_unit = [&pass](const std::optional<SDL_FRect>& rect, std::uint64_t key,
                                   ChromePainter painter) { pass.ChromeUnit(rect, key, painter); };
  {
    std::optional<SDL_FRect> hover_rect;
    if (last_mouse_position_valid_) {
      std::optional<SDL_FRect> rect = HoveredStatusBarSegmentRect(layout, last_mouse_x_, last_mouse_y_);
      if (!rect.has_value()) {
        rect = HoveredInteractiveRect(layout, last_mouse_x_, last_mouse_y_);
      }
      if (rect.has_value() && PointerOver(*rect)) {
        hover_rect = MakeRect(rect->x - 6.0f, rect->y - 1.0f, rect->w + 12.0f, rect->h + 2.0f);
      }
    }
    std::optional<SDL_FRect> tooltip_rect;
    CardPaint& tooltip_card = frame_state_.tooltip_card;
    tooltip_card.Clear();
    if (const auto tooltip = HoveredTooltip(layout); tooltip.has_value()) {
      tooltip_card.Tooltip(text_renderer_, theme_, tooltip->rect, tooltip->text);
      tooltip_rect = MakeRect(tooltip->rect.x - 1.0f, tooltip->rect.y - 1.0f, tooltip->rect.w + 2.0f,
                              tooltip->rect.h + 2.0f);
    }
    chrome_unit(hover_rect, 0, ChromePainter::Always);
    frame_state_.tooltip_card_extent = tooltip_rect.value_or(SDL_FRect{});
    chrome_unit(tooltip_rect, FingerprintOf(tooltip_card), ChromePainter::Always);
    {
      PreparedFrameState::EditorAreaChromePaint& area = frame_state_.editor_area_chrome;
      const FrameSurfaceViewModel& frame_vm = EnsureClipFrameAndOverlayViewModels(layout).frame;
      const auto prepare_banner = [&](PreparedFrameState::EditorAreaChromePaint::Banner& banner,
                                      const std::optional<EditorBannerViewModel>& banner_vm, const SDL_FRect& strip) {
        banner.shown = banner_vm.has_value() && strip.h > 0.0f;
        banner.hovered = {};
        banner.dismiss_hovered = false;
        if (banner.shown) {
          banner.strip = strip;
          banner.message = banner_vm->message;
          banner.tone = banner_vm->tone;
          banner.buttons = ComputeEditorBannerButtonRects(strip, banner_vm->buttons, banner_vm->dismissible);
          for (std::size_t i = 0; i < banner.buttons.buttons.size(); ++i) {
            banner.hovered[i] = PointerOver(banner.buttons.rects[i]);
          }
          banner.dismiss_hovered = PointerOver(banner.buttons.dismiss);
        }
        chrome_unit(banner.shown ? std::optional<SDL_FRect>(strip) : std::nullopt, FingerprintOf(banner),
                    ChromePainter::Editor);
      };
      const std::optional<EditorBannerViewModel>& banner_vm = frame_vm.editor_banner;
      prepare_banner(area.banner, banner_vm,
                     banner_vm.has_value() ? ActiveEditorBannerStripRect(project_state, ComputeEditorGroupRectsForState(layout))
                                           : SDL_FRect{});
      prepare_banner(area.host_banner, frame_vm.host_banner, layout.host_banner);
      area.focus_ring = project_state.surface.focus == FocusTarget::Editor;
    }
    {
      PreparedFrameState::WindowChromePaint& chrome = frame_state_.window_chrome;
      const PathDragState& path_drag = context_.interaction_state.path_drag;
      chrome.path_drop = path_drag.dragging && path_drag.target != PathDragState::Target::None
                             ? std::optional<SDL_FRect>(path_drag.drop_rect)
                             : std::nullopt;
      chrome.path_ghost = path_drag.dragging ? std::optional<SDL_FRect>(PathDragGhostRect(path_drag, text_renderer_))
                                             : std::nullopt;
      chrome.path_label = path_drag.dragging ? path_drag.label : std::string();
      chrome_unit(chrome.path_drop, 1u, ChromePainter::WindowChrome);
      chrome_unit(chrome.path_ghost, PaintFingerprint().Add(std::string_view(chrome.path_label)).value(),
                  ChromePainter::WindowChrome);
      const TabDragState& tab_drag = context_.interaction_state.tab_drag;
      chrome.tab_body_drop = tab_drag.dragging && tab_drag.body_drop()
                                 ? std::optional<SDL_FRect>(tab_drag.body_drop_rect)
                                 : std::nullopt;
      chrome_unit(chrome.tab_body_drop, 1u, ChromePainter::WindowChrome);
    }
    PrepareOverlayUnits(layout, project_state.overlay.visible);
    {
      PreparedFrameState::DebugToolbarPaint& toolbar = frame_state_.debug_toolbar;
      toolbar = {};
      if (const DebugToolbarLayout floating = PlaceDebugToolbar(layout).floating; floating.button_count > 0) {
        toolbar.visible = true;
        toolbar.stopped = IsDebugSessionStopped();
        toolbar.layout = floating;
        for (std::size_t i = 0; i < toolbar.layout.button_count; ++i) {
          toolbar.pointer_over[i] = PointerOver(toolbar.layout.buttons[i]);
        }
      }
      chrome_unit(toolbar.visible ? std::optional<SDL_FRect>(toolbar.layout.widget) : std::nullopt,
                  FingerprintOf(toolbar), ChromePainter::Editor);
    }
    {
      PreparedFrameState::PromptDialogPaint& dirty = frame_state_.dirty_prompt_dialog;
      dirty = {};
      std::optional<SDL_FRect> dirty_rect;
      if (context_.prompts.dirty_visible) {
        const SDL_FRect dialog = ComputeDirtyPromptRect(layout.full);
        dirty_rect = dialog;
        dirty.shown = true;
        dirty.title = DirtyPromptTitle();
        dirty.message = DirtyPromptMessage();
        dirty.selected = context_.prompts.dirty.selected_action;
        const auto labels = DirtyPromptActionLabels();
        const auto rects = ComputeDirtyPromptButtonRects(dialog);
        dirty.button_count = std::min({rects.size(), labels.size(), dirty.labels.size()});
        for (std::size_t i = 0; i < dirty.button_count; ++i) {
          dirty.labels[i] = labels[i];
          dirty.hovered[i] = PointerOver(rects[i]);
        }
      }
      chrome_unit(dirty_rect, FingerprintOf(dirty), ChromePainter::Always);
      PreparedFrameState::PromptDialogPaint& prompt = frame_state_.prompt_dialog;
      prompt = {};
      std::optional<SDL_FRect> prompt_rect;
      if (context_.prompts.surface_visible) {
        const PromptSurfaceState& surface = context_.prompts.surface;
        prompt.geometry = PromptGeometry(layout);
        prompt_rect = prompt.geometry.dialog;
        prompt.shown = true;
        prompt.title = PromptSurfaceTitle();
        prompt.message = PromptSurfaceMessage();
        prompt.detail = PromptSurfaceDetail();
        prompt.text_input = surface.kind == PromptSurfaceState::Kind::TextInput;
        if (prompt.text_input) {
          const std::optional<TextInputVisual>& visual = prepared_text_input_visual_;
          prompt.input_text = visual.has_value() && visual->surface == TextInputSurface::PromptInput &&
                                      !visual->displayed_text.empty()
                                  ? visual->displayed_text
                                  : std::string(surface.input.text());
          prompt.refusal = ShownPromptRefusal(surface);
        }
        prompt.selected = surface.selected_button;
        const auto labels = PromptSurfaceActionLabels();
        const std::vector<SDL_FRect>& rects = prompt.geometry.buttons;
        prompt.button_count = std::min({rects.size(), labels.size(), prompt.labels.size()});
        for (std::size_t i = 0; i < prompt.button_count; ++i) {
          prompt.labels[i] = labels[i];
          prompt.hovered[i] = PointerOver(rects[i]);
        }
      }
      chrome_unit(prompt_rect, FingerprintOf(prompt), ChromePainter::Always);
    }
    std::optional<SDL_FRect> card;
    CardPaint& hover_card = frame_state_.editor_hover_card;
    hover_card.Clear();
    if (const std::optional<EditorHoverPopupLayout> hover = ActiveEditorHoverPopupLayout(); hover.has_value()) {
      LayOutEditorHoverCard(*hover, hover_card);
      const SDL_FRect& popup = hover->rect;
      card = MakeRect(popup.x - 2.0f, popup.y - 2.0f, popup.w + 4.0f, popup.h + 4.0f);
    }
    frame_state_.editor_hover_card_extent = card.value_or(SDL_FRect{});
    chrome_unit(card, FingerprintOf(hover_card), ChromePainter::Editor);
    std::optional<SDL_FRect> signature_rect;
    CardPaint& signature_card = frame_state_.signature_card;
    signature_card.Clear();
    const SignatureHelpPopup* help = active_signature_help_.has_value() ? &*active_signature_help_ : nullptr;
    if (help != nullptr && !MenuSurfaceCapturingMouse()) {
      const editor::TextViewport* viewport = ActiveEditableViewport();
      if (const std::optional<SDL_FRect> caret = ActiveEditorCaretRect(layout); caret.has_value() && viewport != nullptr) {
        const HoverCardFonts fonts{.ui = text_renderer_, .code = editor_text_renderer_};
        const SDL_FRect anchor = CaretRectAt(*caret, *viewport, help->open_paren, editor_text_renderer_.CharWidth());
        const SDL_FPoint size = MeasureSignatureHelpCard(
            help->view, fonts, PopupMaxWidth(editor_text_renderer_.CharWidth(), layout.editor_surface));
        const SDL_FRect placed =
            PlacePopupClearOfAnchor(anchor, std::ceil(size.x), std::ceil(size.y), layout.editor_surface, PopupSide::Above)
                .rect;
        signature_rect = placed;
        LayOutSignatureHelpCard(help->view, fonts, theme_, placed, signature_card);
      }
    }
    frame_state_.signature_card_extent = signature_rect.value_or(SDL_FRect{});
    chrome_unit(signature_rect, FingerprintOf(signature_card), ChromePainter::Editor);
  }
}

void WorkspaceShell::PrepareTextInputOverlays(FramePrepPass& pass) {
  util::PerformanceTrace::Scope phase_scope("WorkspaceShell::PrepareFrameOnce::TextInputOverlays");
  const WorkspaceLayout& layout = pass.layout;
  std::optional<SDL_FRect> active_editor_pane;
  for (const EditorPaneLayout& pane : ComputeEditorPaneLayouts(layout)) {
    if (pane.active && pane.group_index < pass.project_state->editor_groups.size() &&
        GroupActiveEditorTab(pass.project_state->editor_groups[pane.group_index]) != nullptr) {
      active_editor_pane = pane.rect;
    }
  }
  prepared_text_input_visual_ = BuildActiveTextInputVisual(layout, active_editor_pane);
  UpdateTextInputArea(pass.renderer, SDL_GetRenderWindow(pass.renderer), prepared_text_input_visual_);
  LayOutTextInputMarks(prepared_text_input_visual_, frame_state_.text_input_marks);
  LayOutTextInputCaret(prepared_text_input_visual_, frame_state_.text_input_caret);
  for (const CardPaint* overlay : {&frame_state_.text_input_marks, &frame_state_.text_input_caret}) {
    pass.ChromeUnit(overlay->shown ? std::optional<SDL_FRect>(overlay->rect) : std::nullopt, FingerprintOf(*overlay),
                    ChromePainter::Always);
  }
}

void WorkspaceShell::PrepareRenderFrame(SDL_Renderer* renderer, int width, int height) {
  (void)PrepareFrameOnce(renderer, width, height);
}

void WorkspaceShell::PrepareOverlayUnits(const WorkspaceLayout& layout, bool overlay_visible) {
  std::vector<DerivedDamage::Unit>& units = frame_state_.derived_damage.Begin(DerivedSurface::Overlay);
  if (overlay_visible) {
    const OverlaySurfaceViewModel& vm = EnsureClipFrameAndOverlayViewModels(layout).overlay;
    const auto unit = [&](const SDL_FRect& rect, std::uint64_t key) {
      units.push_back(DerivedDamage::Unit{.rect = rect, .fingerprint = key | 1u});
    };
    PaintFingerprint style;
    style.Add(overview::ThemeMarkerToken(theme_)).Add(text_renderer_.MetricsGeneration());
    if (prepare_cached_text_input_vm_.has_value()) {
      const TextInputSurfaceViewModel& inputs = *prepare_cached_text_input_vm_;
      for (const editor::SingleLineEditor* input :
           {inputs.buffer_search_query, inputs.buffer_search_replace, inputs.commit_picker_query,
            inputs.quick_pick_query, inputs.command_palette_query, inputs.file_finder_query}) {
        if (input != nullptr) {
          style.Add(input->caret()).Add(input->selection_anchor().has_value() ? *input->selection_anchor() + 1 : 0);
        }
      }
      style.Add(static_cast<int>(inputs.current_surface));
    }
    PreparedFrameState::OverlayPointerPaint& pointer = frame_state_.overlay_pointer;
    pointer = {};
    const std::uint64_t card = PaintFingerprint().Add(style.value()).Add(FingerprintOfOverlayCard(vm)).value();
    if (vm.mode == OverlayMode::BufferSearch || vm.mode == OverlayMode::BufferReplace) {
      const OverlayFindWidgetViewModel& fw_vm = vm.find_widget;
      const FindWidgetLayout& fw = fw_vm.fw;
      unit(fw.widget, card);
      pointer.find_widget = FindWidgetPointer(fw, [this](const SDL_FRect& rect) { return PointerOver(rect); });
      const PreparedFrameState::FindWidgetPointerPaint& find_pointer = pointer.find_widget;
      for (std::size_t i = 0; i < fw.toggle_count && i < fw.toggle_buttons.size(); ++i) {
        unit(fw.toggle_buttons[i], PaintFingerprint()
                                       .Add(fw_vm.toggles[i].label)
                                       .Add(fw_vm.toggles[i].active)
                                       .Add(find_pointer.toggle_hovered[i])
                                       .value());
      }
      for (const auto& [button, hovered] :
           {std::pair{fw.prev_button, find_pointer.prev_hovered}, std::pair{fw.next_button, find_pointer.next_hovered},
            std::pair{fw.close_button, find_pointer.close_hovered},
            std::pair{fw.replace_button, find_pointer.replace_hovered},
            std::pair{fw.replace_all_button, find_pointer.replace_all_hovered},
            std::pair{fw.disclosure, find_pointer.disclosure_hovered}}) {
        unit(button, PaintFingerprint()
                         .Add(button)
                         .Add(hovered)
                         .Add(fw_vm.has_matches)
                         .Add(fw_vm.has_query)
                         .value());
      }
    } else {
      SDL_FRect backdrop_and_card = vm.overlay_rect;
      if (!vm.caret_anchored) {
        SDL_GetRectUnionFloat(&layout.overlay_anchor, &vm.overlay_rect, &backdrop_and_card);
      }
      unit(backdrop_and_card, card);
      for (std::size_t row = 0; row < vm.rows.size(); ++row) {
        const OverlayListRowViewModel& item = vm.rows[row];
        const SDL_FRect row_rect = ScrollableListRowRect(vm.list_layout, static_cast<int>(row));
        const bool selected = vm.scroll_row + static_cast<int>(row) == vm.selected_row;
        const bool hovered = PointerOver(row_rect);
        if (hovered) {
          pointer.hovered_row = row;
        }
        PaintFingerprint row_key;
        for (const OverlayMatchSpan& span : item.matches) {
          row_key.Add(span.start).Add(span.length).Add(span.x);
        }
        unit(row_rect, row_key
                           .Add(item.kind)
                           .Add(item.primary)
                           .Add(item.detail)
                           .Add(item.detail_offset)
                           .Add(item.secondary)
                           .Add(item.secondary_width)
                           .Add(selected)
                           .Add(hovered)
                           .value());
      }
      pointer.scrollbar_dragged = context_.interaction_state.drag_target == DragTarget::OverlayScrollbar;
      if (const auto geometry = MakeVerticalScrollbarGeometry(
              vm.list_layout.list_rect, static_cast<float>(vm.total_rows), vm.list_layout.visible_units,
              static_cast<float>(vm.scroll_row));
          geometry.has_value()) {
        unit(geometry->track, PaintFingerprint().Add(geometry->thumb).Add(pointer.scrollbar_dragged).value());
      }
    }
  }
  frame_state_.derived_damage.Commit(DerivedSurface::Overlay, [this](const SDL_FRect& rect) { RequestRedrawRect(rect); });
}

ClipViewModels WorkspaceShell::EnsureClipFrameAndOverlayViewModels(const WorkspaceLayout& layout) const {
  if (clip_frame_overlay_view_models_valid_ && clip_frame_overlay_view_models_frame_id_ == prepared_frame_id_ &&
      clip_frame_overlay_view_models_layout_ == layout && clip_cached_frame_vm_.has_value() &&
      clip_cached_overlay_vm_.has_value()) {
    return ClipViewModels{.frame = *clip_cached_frame_vm_, .overlay = *clip_cached_overlay_vm_};
  }
  const FrameSurfaceViewModel& frame =
      clip_cached_frame_vm_.emplace(RenderViewModelBuilder(context_).BuildFrameSurface(layout));
  util::AddPerformanceCounter(util::PerfCounterId::RenderViewModelBuildFrameSurfaceCalls, 1);
  OverlaySurfaceViewModel& overlay =
      clip_cached_overlay_vm_.has_value() ? *clip_cached_overlay_vm_ : clip_cached_overlay_vm_.emplace();
  RenderViewModelBuilder(context_).BuildOverlaySurfaceInto(overlay, layout, ComputeOverlayRect(layout.overlay_anchor),
                                                           text_renderer_);
  util::AddPerformanceCounter(util::PerfCounterId::RenderViewModelBuildOverlaySurfaceCalls, 1);
  clip_frame_overlay_view_models_layout_ = layout;
  clip_frame_overlay_view_models_frame_id_ = prepared_frame_id_;
  clip_frame_overlay_view_models_valid_ = true;
  return ClipViewModels{.frame = frame, .overlay = overlay};
}

void WorkspaceShell::RenderFrameBase(SDL_Renderer* renderer, const WorkspaceLayout& layout) const {
  DrawFilledRect(renderer, layout.full, theme_.window_background);
  DrawFilledRect(renderer, layout.menu_bar, theme_.chrome_background);
  render::FillHairline(renderer,
                 MakeRect(layout.menu_bar.x,
                          layout.menu_bar.y + layout.menu_bar.h - kWorkspaceDividerThickness,
                          layout.menu_bar.w, kWorkspaceDividerThickness),
                 theme_.border);
  if (layout.project_tab_strip.h > 0.0f) {
    DrawFilledRect(renderer, layout.project_tab_strip, theme_.chrome_background);
    render::FillHairline(renderer,
                   MakeRect(layout.project_tab_strip.x,
                            layout.project_tab_strip.y + layout.project_tab_strip.h -
                                kWorkspaceDividerThickness,
                            layout.project_tab_strip.w, kWorkspaceDividerThickness),
                   theme_.border);
  }
  const SDL_FRect tab_strip_band = TabStripBand(layout);
  DrawFilledRect(renderer, tab_strip_band, theme_.chrome_background);
  render::FillHairline(renderer,
                 MakeRect(tab_strip_band.x,
                          tab_strip_band.y + tab_strip_band.h - kWorkspaceDividerThickness,
                          tab_strip_band.w, kWorkspaceDividerThickness),
                 theme_.border);
  DrawFilledRect(renderer, layout.breadcrumb, theme_.chrome_background);
  render::FillHairline(renderer,
                 MakeRect(layout.breadcrumb.x,
                          layout.breadcrumb.y + layout.breadcrumb.h - kWorkspaceDividerThickness,
                          layout.breadcrumb.w, kWorkspaceDividerThickness),
                 theme_.border);

  if (frame_state_.frame_base.sidebar_visible) {
    DrawFilledRect(renderer, layout.sidebar_rail, theme_.chrome_background);
    if (layout.sidebar_floats) {
      render::FillHairline(renderer, SidebarRailEdge(layout), theme_.border);
    } else {
      PaintSidebarPanelBase(renderer, layout, theme_, frame_state_.frame_base.sidebar_divider_lit);
    }
  }

  if (layout.right_pane.w > 0.0f && layout.right_pane.h > 0.0f) {
    render::FillHairline(renderer,
                   MakeRect(layout.right_pane.x - kWorkspaceDividerThickness, layout.right_pane.y,
                            kWorkspaceDividerThickness, layout.right_pane.h),
                   theme_.border);
  }

  if (frame_state_.frame_base.bottom_panel_visible) {
    DrawFilledRect(renderer, layout.bottom_panel, theme_.surface_background);
    const SDL_FRect panel_header = BottomPanelHeaderRect(layout);
    DrawFilledRect(renderer, panel_header, theme_.chrome_background);
    render::FillHairline(renderer,
                   MakeRect(panel_header.x,
                            panel_header.y + panel_header.h - kWorkspaceDividerThickness,
                            panel_header.w, kWorkspaceDividerThickness),
                   theme_.border);
  }
}

void WorkspaceShell::PaintEditorPane(SDL_Renderer* renderer, std::size_t group_index, bool draw_caret) {
  const PreparedFrameState::EditorPanePaint& paint = frame_state_.editor_pane_paint[group_index];
  editor::TextViewport& viewport = *paint.viewport;
  const editor::EditorViewMetrics& metrics = paint.metrics;
  const render::ScopedRenderClip pane_clip(renderer, paint.rect);
  if (paint.welcome != nullptr) {
    editor_view_renderer_.Render(renderer, editor_text_renderer_, theme_, viewport, paint.rect, draw_caret, "",
                                 std::nullopt, std::nullopt, {}, &paint.view_model, paint.bracket_match,
                                 paint.indent_guides, paint.render_whitespace, paint.folding, paint.welcome);
    return;
  }
  util::PerformanceTrace::Scope pane_scope("WorkspaceShell::Render::EditorPane");
  editor_view_renderer_.Render(renderer, EditorRowsArgsOf(editor_text_renderer_, theme_, paint, draw_caret));
  {
    util::PerformanceTrace::Scope insets_scope("WorkspaceShell::Render::EditorPane::Insets");
    DrawEditorInsets(renderer, paint.rect, metrics, viewport.scroll_line(), paint.view_model);
  }
  if (paint.drop_indicator.has_value()) {
    const std::size_t visual_row = viewport.VisualRowForLine(paint.drop_indicator->line);
    if (visual_row >= viewport.scroll_line() && visual_row < viewport.scroll_line() + metrics.visible_rows) {
      const std::size_t visual_column = viewport.VisualColumnAt(paint.drop_indicator->line, paint.drop_indicator->column);
      const float x = metrics.text_x +
                      static_cast<float>(visual_column - std::min(visual_column, viewport.horizontal_scroll())) *
                          editor_text_renderer_.CharWidth();
      const float y =
          metrics.first_line_y + static_cast<float>(visual_row - viewport.scroll_line()) * metrics.line_height;
      if (x >= metrics.text_x && x < paint.rect.x + paint.rect.w) {
        DrawFilledRect(renderer, MakeRect(x, y, 2.0f, metrics.line_height), theme_.accent);
      }
    }
  }
  const EditorBarsPaint& bars = paint.bars;
  if (bars.vertical) {
    DrawScrollbar(renderer, theme_, bars.vertical_track, bars.vertical_thumb, bars.vertical_dragged);
    if (bars.ruler) {
      overview::DrawLane(renderer, theme_, bars.lane, bars.markers);
      if (bars.caret_marker_shown) {
        render::SetDrawColor(renderer, bars.caret_marker.color);
        render::FillRectInDrawColor(renderer, bars.caret_marker.rect);
      }
    }
  }
  if (bars.horizontal) {
    DrawScrollbar(renderer, theme_, bars.horizontal_track, bars.horizontal_thumb, bars.horizontal_dragged);
  }
}

void WorkspaceShell::RenderActiveWorkspaceSurface(SDL_Renderer* renderer,
                                                  const WorkspaceLayout& layout,
                                                  bool draw_editor_caret) {
  for (const PreparedFrameState::EditorPassPane& pane : frame_state_.editor_pass_panes) {
    if (pane.kind == PreparedFrameState::EditorPassPane::Kind::Editor) {
      PaintEditorPane(renderer, pane.group, pane.active && draw_editor_caret);
      continue;
    }
    const render::ScopedRenderClip surface_clip(renderer, pane.area);
    const DiffSurfacePaint& paint = frame_state_.diff_surface_paint[pane.group];
    if (pane.kind == PreparedFrameState::EditorPassPane::Kind::Compare) {
      CompareTabState& compare_tab = *pane.compare;
      const bool draw_compare_caret = pane.focused && compare_tab.right_view_active && draw_editor_caret;
      RenderCompareSurface(renderer, pane.area, compare_tab, draw_compare_caret,
                           CompareRenderProjectInputs{.paint = &paint});
      RenderCompareScrollbars(renderer, pane.area, compare_tab, paint);
    } else {
      RenderMergeSurface(renderer, pane.area, *pane.merge, pane.focused, paint);
      RenderMergeScrollbars(renderer, pane.area, *pane.merge, paint);
    }
  }
  PaintEditorAreaChrome(renderer, layout);
}

void WorkspaceShell::PaintEditorAreaChrome(SDL_Renderer* renderer, const WorkspaceLayout& layout) const {
  const PreparedFrameState::EditorAreaChromePaint& area = frame_state_.editor_area_chrome;
  for (const PreparedFrameState::EditorAreaChromePaint::Divider& divider : area.dividers) {
    const render::PaintElement element(renderer, divider.rect, "split-divider");
    DrawFilledRect(renderer, divider.rect, divider.lit ? theme_.accent : theme_.border);
  }

  PaintEditorBanner(renderer, area.banner, theme_, text_renderer_);
  PaintEditorBanner(renderer, area.host_banner, theme_, text_renderer_);

  if (area.focus_ring) {
    DrawSurfaceFocusRing(renderer, layout.editor_surface);
  }

  RenderDebugToolbar(renderer);
}

}
