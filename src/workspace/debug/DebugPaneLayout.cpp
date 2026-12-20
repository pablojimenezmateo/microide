#include <memory>

#include "workspace/shell/WorkspaceShell.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "render/DevicePixelSnap.h"
#include "workspace/debug/DebugPaneMouseCoordinator.h"
#include "workspace/debug/DebugPaneRegistry.h"
#include "workspace/debug/DebugPaneSections.h"
#include "workspace/debug/DebugPaneService.h"
#include "workspace/debug/DebugService.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

namespace {

constexpr float kDebugPaneTextInset = ui::kGapL;
constexpr float kDebugPaneScrollbarTextReserve = ui::kGapL + ui::kGapM;

}

DebugPaneRowHit DebugPaneRowAtPoint(const SDL_FRect& content_rect, float text_y, float line_height,
                                    int visible_rows, int vertical_scroll, std::size_t line_count,
                                    float x, float y) {
  DebugPaneRowHit hit;
  if (line_height <= 0.0f || !Contains(content_rect, x, y)) {
    return hit;
  }
  hit.in_content = true;
  int relative = 0;
  const float band_top = DebugPaneRowBandTop(text_y, line_height, 0);
  if (y > band_top) {
    relative = static_cast<int>(std::floor((y - band_top) / line_height));
  }
  if (relative < 0 || relative >= visible_rows) {
    return hit;
  }
  const int absolute = vertical_scroll + relative;
  if (absolute < 0 || static_cast<std::size_t>(absolute) >= line_count) {
    return hit;
  }
  hit.row_index = absolute;
  return hit;
}

DebugPaneSectionsLayout WorkspaceShell::DebugPaneSections(const WorkspaceLayout& layout) const {
  const float header = PlaceDebugToolbar(layout).pane_header.rect.h;
  const SDL_FRect& pane = layout.right_pane;
  return ComputeDebugPaneSections(MakeRect(pane.x, pane.y + header, pane.w, std::max(0.0f, pane.h - header)),
                                  text_renderer_.LineHeight(),
                                  DebugPaneSectionContents(context_.current_project_state));
}

void WorkspaceShell::RevealDebugPaneSelection() {
  const auto layout_state = CurrentWorkspaceLayout();
  if (!layout_state.has_value()) {
    return;
  }
  ProjectWorkspaceState& ps = context_.current_project_state;
  const DebugPaneMode section = ps.debug_pane.mode;
  const LogSurfaceLayout panel_layout = ComputeDebugPaneListLayout(*layout_state, section);
  const int page = std::max(1, panel_layout.scroll.visible_rows);
  ps.debug_pane.scroll_rows[DebugPaneSectionIndex(section)] = ClampScrollRowToContent(
      RevealedScrollRow(panel_layout.scroll.vertical_scroll, page, DebugPaneSelectedRow(ps, section)),
      DebugPaneSectionRowCount(ps, section), page);
}

void WorkspaceShell::FocusDebugCallStackRow(std::size_t row) {
  MakeDebugPaneMouseCoordinator().ActivateCallStackRow(row, false);
}

void WorkspaceShell::ActivateDebugBreakpointRow(std::size_t row, bool toggle) {
  MakeDebugPaneMouseCoordinator().ActivateBreakpointRow(row, toggle,
                                                        false);
}

DebugPaneService& WorkspaceShell::MakeDebugPaneService() {
  if (glue_->debug_pane_service != nullptr) {
    return *glue_->debug_pane_service;
  }
  glue_->debug_pane_service = std::make_unique<DebugPaneService>(context_.current_project_state,
                          DebugPaneService::Operations{
                              .request_frame = [this]() { RequestPreparedFrame(); },
                              .note_layout_inputs_changed = [this]() { NoteLayoutInputsChanged(); },
                          });
  return *glue_->debug_pane_service;
}

DebugPaneMouseCoordinator& WorkspaceShell::MakeDebugPaneMouseCoordinator() {
  if (glue_->debug_pane_mouse_coordinator != nullptr) {
    return *glue_->debug_pane_mouse_coordinator;
  }
  glue_->debug_pane_mouse_coordinator = std::make_unique<DebugPaneMouseCoordinator>(
      context_.current_project_state, context_.interaction_state,
      DebugPaneMouseCoordinator::Operations{
          .debug_pane_sections = [this](const WorkspaceLayout& layout) { return DebugPaneSections(layout); },
          .compute_debug_pane_list_layout =
              [this](const WorkspaceLayout& layout, DebugPaneMode section) {
                return ComputeDebugPaneListLayout(layout, section);
              },
          .toggle_debug_pane_section =
              [this](DebugPaneMode section) { MakeDebugPaneService().ToggleSection(section); },
          .open_file = [this](const std::filesystem::path& path) { OpenFile(path); },
          .active_editor_viewport = [this]() { return ActiveEditorViewport(); },
          .on_debug_frame_focus_changed =
              [this](int frame_id) { debug_service_.FocusFrame(frame_id); },
          .on_debug_thread_focus_changed =
              [this](int thread_id) { debug_service_.FocusThread(thread_id); },
          .on_debug_session_focus_changed =
              [this](int session_id) { debug_service_.FocusSession(session_id); },
          .toggle_debug_variable_row =
              [this](std::size_t row) { debug_service_.ToggleVariableRow(row); },
          .begin_debug_variable_edit =
              [this](std::size_t row) { debug_service_.BeginVariableEdit(row); },
          .toggle_debug_watch_row =
              [this](std::size_t row) { debug_service_.ToggleWatchRow(row); },
          .begin_debug_watch_edit =
              [this](std::size_t row) { debug_service_.BeginWatchEdit(row); },
          .add_debug_watch_expression = [this]() { OpenWatchExpressionPrompt(std::nullopt); },
          .edit_debug_watch_expression =
              [this](std::size_t index) { OpenWatchExpressionPrompt(index); },
          .toggle_debug_exception_filter =
              [this](const std::string& filter_id) {
                debug_service_.ToggleExceptionFilter(filter_id);
              },
          .toggle_debug_breakpoint_enabled =
              [this](const std::filesystem::path& path, std::size_t line) {
                if (context_.current_project_state.breakpoint_store.ToggleEnabled(path, line)) {
                  debug_service_.ResendBreakpointsForFile(path);
                  RequestPreparedFrame();
                }
              },
          .toggle_debug_function_breakpoint_enabled =
              [this](std::size_t index) {
                debug_service_.ToggleFunctionBreakpointEnabled(index);
              },
          .open_debug_value_context_menu =
              [this](const SDL_FRect& anchor) {
                MakeMenuCoordinator().OpenTreeContextMenu(TreeContextTargetKind::DebugValueRow, {},
                                                          anchor);
              },
          .open_breakpoint_context_menu =
              [this](const std::filesystem::path& path, std::size_t line,
                     const SDL_FRect& anchor) { OpenBreakpointContextMenu(path, line, anchor); },
      });
  return *glue_->debug_pane_mouse_coordinator;
}

WorkspaceShell::LogSurfaceLayout WorkspaceShell::ComputeDebugPaneListLayout(const WorkspaceLayout& layout,
                                                                           DebugPaneMode section) const {
  const ProjectWorkspaceState& ps = context_.current_project_state;
  LogSurfaceLayout panel_layout;
  panel_layout.content_rect = DebugPaneSections(layout).Of(section).body;
  panel_layout.text_x = panel_layout.content_rect.x + kDebugPaneTextInset;
  panel_layout.text_y = panel_layout.content_rect.y + kDebugPaneRowBandLift;
  panel_layout.line_height = text_renderer_.LineHeight();

  const int whole_rows = panel_layout.line_height > 0.0f
                             ? static_cast<int>((panel_layout.content_rect.h + render::kSnapEdgeNoise) /
                                                panel_layout.line_height)
                             : 0;
  const std::size_t line_count = DebugPaneSectionRowCount(ps, section);
  panel_layout.scroll = ComputeScrollSurfaceLayout(panel_layout.content_rect, line_count, whole_rows,
                                                   ps.debug_pane.ScrollRow(section));
  panel_layout.scroll.visible_rows = whole_rows;
  panel_layout.text_width =
      std::max(0.0f, panel_layout.content_rect.w - kDebugPaneTextInset * 2.0f -
                         (panel_layout.scroll.show_vertical ? kDebugPaneScrollbarTextReserve : 0.0f));
  return panel_layout;
}

}
