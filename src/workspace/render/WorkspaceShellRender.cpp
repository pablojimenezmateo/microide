#include "workspace/render/StatusBarPaint.h"
#include "workspace/render/OverlayPaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"
#include "workspace/render/NotificationToastPaint.h"
#include "workspace/render/PromptDialogPaint.h"
#include "workspace/render/ShortcutsTabPaint.h"
#include "workspace/render/MarkdownViewPaint.h"
#include "workspace/shell/WorkspaceShell.h"

#include <SDL3/SDL.h>

#include <algorithm>

#include "render/PaintElement.h"
#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"
#include "workspace/shell/WorkspaceShellBootstrapper.h"

namespace microide::workspace {

namespace {

bool RectContains(const SDL_FRect& outer, const SDL_FRect& inner) {
  return outer.w > 0.0f && outer.h > 0.0f &&
         inner.x >= outer.x && inner.y >= outer.y &&
         inner.x + inner.w <= outer.x + outer.w &&
         inner.y + inner.h <= outer.y + outer.h;
}

}

void WorkspaceShell::RenderClip(const FrameToken& frame_token,
                                SDL_Renderer* renderer,
                                int width,
                                int height,
                                std::optional<SDL_FRect> dirty_rect_hint) {
  if (renderer == nullptr || width <= 0 || height <= 0 || prepared_frame_layout_ == std::nullopt ||
      frame_token.frame_id() == 0 || frame_token.frame_id() != prepared_frame_id_) {
    return;
  }

  static const bool menu_hover_trace =
      util::PerformanceTrace::FlagEnabled("MICROIDE_TRACE_MENU_HOVER");
  const Uint64 trace_start_ns =
      menu_hover_trace && frame_state_.menu_popups[static_cast<std::size_t>(MenuPopupSlot::Popup)].visible
          ? SDL_GetTicksNS()
          : 0;

  util::PerformanceTrace::Scope trace_scope("WorkspaceRootView::Render");
  util::AddPerformanceCounter(util::PerfCounterId::RenderClipInvocations);
  const WorkspaceLayout& layout = *prepared_frame_layout_;

  const ClipViewModels clip_view_models = EnsureClipFrameAndOverlayViewModels(layout);
  const PaintPassExtents& passes = frame_state_.paint_pass_extents;
  bool skip_editor_surface = !passes.Runs(PaintPass::Editor, dirty_rect_hint);
  const bool skip_window_chrome = !passes.Runs(PaintPass::WindowChrome, dirty_rect_hint);
  bool skip_sidebar = !passes.Runs(PaintPass::Sidebar, dirty_rect_hint);
  bool skip_right_pane = !passes.Runs(PaintPass::RightPane, dirty_rect_hint);
  bool skip_bottom_panel = !passes.Runs(PaintPass::BottomPanel, dirty_rect_hint);
  bool contained_in_chrome_union = false;
  std::optional<SDL_FRect> traced_chrome_union;
  if (dirty_rect_hint.has_value()) {
    for (const MenuPopupPaint& popup : frame_state_.menu_popups) {
      if (popup.visible && RectContains(popup.rect, *dirty_rect_hint)) {
        skip_editor_surface = true;
        skip_sidebar = true;
        skip_right_pane = true;
        skip_bottom_panel = true;
        contained_in_chrome_union = true;
        traced_chrome_union = popup.rect;
        break;
      }
    }
  }

  {
    util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::FrameBase");
    RenderFrameBase(renderer, layout);
  }
  const auto pass_scope = [&](PaintPass paint_pass, std::string_view name) {
    return render::PaintPassScope(renderer, name, &PaintPassExtent::CoversThunk,
                                  &passes.extents[static_cast<std::size_t>(paint_pass)], &PaintPassExtent::DescribeThunk);
  };
  if (!skip_editor_surface) {
    const render::PaintPassScope pass = pass_scope(PaintPass::Editor, "editor");
    {
      util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::EditorSurface");
      RenderActiveWorkspaceSurface(renderer, layout, prepared_frame_draw_editor_caret_);
    }
    PaintCard(renderer, frame_state_.editor_hover_card, frame_state_.editor_hover_card_extent, theme_, text_renderer_, editor_text_renderer_);
    PaintCard(renderer, frame_state_.signature_card, frame_state_.signature_card_extent, theme_, text_renderer_, editor_text_renderer_);
  }
  {
    util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::SettingsTab");
    RenderSettingsOverlay(renderer);
  }
  PaintShortcutsTab(renderer, frame_state_.shortcuts_tab, theme_, text_renderer_);
  PaintMarkdownViews(renderer, frame_state_.markdown_views, theme_, text_renderer_, editor_text_renderer_);
  if (!skip_window_chrome) {
    const render::PaintPassScope pass = pass_scope(PaintPass::WindowChrome, "window-chrome");
    util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::WindowChrome");
    RenderWindowChrome(renderer, layout);
  }
  if (!skip_right_pane) {
    const render::PaintPassScope pass = pass_scope(PaintPass::RightPane, "right-pane");
    util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::DebugPane");
    RenderDebugPaneSurface(renderer, layout);
  }
  if (!skip_bottom_panel) {
    const render::PaintPassScope pass = pass_scope(PaintPass::BottomPanel, "bottom-panel");
    util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::BottomPanel");
    RenderBottomPanelSurface(renderer, layout);
  }
  if (!skip_sidebar) {
    const render::PaintPassScope pass = pass_scope(PaintPass::Sidebar, "sidebar");
    util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::Sidebar");
    RenderSidebarSurface(renderer, layout);
  }
  {
    util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::Overlay");
    PaintOverlaySurface(renderer, layout.overlay_anchor, clip_view_models.overlay, frame_state_.overlay_pointer, theme_,
                        text_renderer_);
  }
  {
    util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::TooltipAndMenus");
    RenderMenuPopups(renderer, layout);
    PaintCard(renderer, frame_state_.tooltip_card, frame_state_.tooltip_card_extent, theme_, text_renderer_, editor_text_renderer_);
  }
  {
    util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::StatusBar");
    PaintStatusBar(renderer, frame_state_, theme_, text_renderer_);
  }

  {
    util::PerformanceTrace::Scope scope("WorkspaceRootView::Render::TextInputAndNotifications");
    PaintPromptDialog(renderer, layout.full, frame_state_.prompt_dialog, theme_, text_renderer_);
    PaintCard(renderer, frame_state_.text_input_marks, frame_state_.text_input_marks.rect, theme_, text_renderer_, editor_text_renderer_);
    PaintCard(renderer, frame_state_.text_input_caret, frame_state_.text_input_caret.rect, theme_, text_renderer_, editor_text_renderer_);
    PaintDirtyPromptDialog(renderer, layout.full, frame_state_.dirty_prompt_dialog, theme_, text_renderer_);
    PaintNotificationToasts(renderer, frame_state_, theme_, text_renderer_);
  }

  if (trace_start_ns != 0) {
    const double elapsed_ms =
        static_cast<double>(SDL_GetTicksNS() - trace_start_ns) / 1'000'000.0;
    char hint_buf[96] = "(none)";
    if (dirty_rect_hint.has_value()) {
      SDL_snprintf(hint_buf, sizeof(hint_buf), "(%.0f,%.0f %.0fx%.0f)",
                   dirty_rect_hint->x, dirty_rect_hint->y, dirty_rect_hint->w,
                   dirty_rect_hint->h);
    }
    char chrome_buf[96] = "(none)";
    if (traced_chrome_union.has_value()) {
      SDL_snprintf(chrome_buf, sizeof(chrome_buf), "(%.0f,%.0f %.0fx%.0f)",
                   traced_chrome_union->x, traced_chrome_union->y, traced_chrome_union->w,
                   traced_chrome_union->h);
    }
    SDL_Log("MICROIDE_MENU_HOVER render %.2fms hint=%s chrome=%s contained=%d "
            "skip[editor=%d chrome=%d sidebar=%d panel=%d]",
            elapsed_ms, hint_buf, chrome_buf, contained_in_chrome_union ? 1 : 0,
            skip_editor_surface ? 1 : 0, skip_window_chrome ? 1 : 0,
            skip_sidebar ? 1 : 0, skip_bottom_panel ? 1 : 0);
  }

}

void WorkspaceShell::Render(SDL_Renderer* renderer, int width, int height) {
  const FrameToken frame_token = PrepareFrameOnce(renderer, width, height);
  RenderClip(frame_token, renderer, width, height);
}

void WorkspaceShell::RenderPrepared(SDL_Renderer* renderer, int width, int height) {
  const FrameToken frame_token = FrameToken{prepared_frame_id_, FrameToken::VisibleLineRange{}};
  if (prepared_frame_layout_ == std::nullopt || prepared_frame_id_ == 0) {
    Render(renderer, width, height);
    return;
  }
  RenderClip(frame_token, renderer, width, height);
}

}
