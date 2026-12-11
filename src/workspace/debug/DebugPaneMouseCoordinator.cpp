#include "workspace/debug/DebugPaneMouseCoordinator.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "workspace/ListSelection.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {

namespace {

std::optional<std::size_t> DebugPaneLineIndexAtPoint(
    const WorkspaceShell::LogSurfaceLayout& panel_layout, float x, float y,
    std::size_t line_count) {
  const DebugPaneRowHit hit = DebugPaneRowAtPoint(
      panel_layout.content_rect, panel_layout.text_y, panel_layout.line_height,
      panel_layout.scroll.visible_rows, panel_layout.scroll.vertical_scroll, line_count, x, y);
  if (hit.row_index < 0) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(hit.row_index);
}

}

DebugPaneMouseCoordinator::DebugPaneMouseCoordinator(ProjectWorkspaceState& state,
                                                     InteractionState& interaction_state,
                                                     Operations operations)
    : state_(state), interaction_state_(interaction_state), operations_(std::move(operations)) {}

bool DebugPaneMouseCoordinator::HandleButtonDown(const SDL_Event& event,
                                                 const WorkspaceLayout& layout) {
  if (!state_.debug_pane.visible || layout.right_pane.w <= 0.0f || layout.right_pane.h <= 0.0f) {
    return false;
  }
  const bool is_right = event.button.button == SDL_BUTTON_RIGHT;
  if (event.button.button != SDL_BUTTON_LEFT && !is_right) {
    return false;
  }
  if (!Contains(layout.right_pane, static_cast<float>(event.button.x),
                static_cast<float>(event.button.y))) {
    return false;
  }

  const float x = static_cast<float>(event.button.x);
  const float y = static_cast<float>(event.button.y);
  const DebugPaneSectionsLayout sections = operations_.debug_pane_sections(layout);
  if (const std::optional<DebugPaneMode> header = sections.HeaderAt(x, y); header.has_value()) {
    if (!is_right) {
      util::InvokeIfSet(operations_.toggle_debug_pane_section, *header);
    }
    return true;
  }
  const std::optional<DebugPaneMode> section = sections.BodyAt(x, y);
  if (!section.has_value()) {
    return false;
  }
  state_.debug_pane.mode = *section;
  if (is_right) {
    return HandleRowContextMenu(event, layout, *section);
  }
  if (BeginScrollbarDrag(event, layout, *section)) {
    return true;
  }
  return HandleRowClick(event, layout, *section);
}

void DebugPaneMouseCoordinator::ActivateCallStackRow(std::size_t line_index,
                                                     bool move_focus_to_editor) {
  DebugExecutionView& exec = state_.debug_execution;
  if (line_index >= exec.PanelRowCount()) {
    return;
  }
  const auto row_ref = exec.PanelRowAt(line_index);
  if (row_ref.kind == DebugExecutionView::PanelRowRef::Kind::Session) {
    const int session_id = exec.sessions[row_ref.index].id;
    if (session_id != exec.focused_session_id && operations_.on_debug_session_focus_changed) {
      operations_.on_debug_session_focus_changed(session_id);
    }
    return;
  }
  if (row_ref.kind == DebugExecutionView::PanelRowRef::Kind::Thread) {
    const int thread_id = exec.threads[row_ref.index].id;
    if (thread_id != exec.focused_thread_id && operations_.on_debug_thread_focus_changed) {
      operations_.on_debug_thread_focus_changed(thread_id);
    }
    return;
  }
  exec.focused_frame_index = row_ref.index;
  const DebugStackFrameView& frame = exec.frames[row_ref.index];
  util::InvokeIfSet(operations_.on_debug_frame_focus_changed, frame.id);
  if (frame.source_path.empty()) {
    return;
  }
  operations_.open_file(frame.source_path);
  if (editor::TextViewport* viewport = operations_.active_editor_viewport();
      viewport != nullptr) {
    viewport->JumpCursorTo(frame.line, 0);
  }
  state_.surface.focus = move_focus_to_editor ? FocusTarget::Editor : FocusTarget::DebugPane;
}

void DebugPaneMouseCoordinator::ActivateBreakpointRow(std::size_t line_index, bool toggle,
                                                      bool move_focus_to_editor) {
  const std::vector<DebugBreakpointRowView>& rows = state_.debug_breakpoints_panel.Rows();
  if (line_index >= rows.size()) {
    return;
  }
  const DebugBreakpointRowView& row = rows[line_index];
  if (row.kind == DebugBreakpointRowView::Kind::ExceptionFilter) {
    util::InvokeIfSet(operations_.toggle_debug_exception_filter, row.filter_id);
    state_.surface.focus = FocusTarget::DebugPane;
    return;
  }
  if (row.kind == DebugBreakpointRowView::Kind::FunctionBreakpoint) {
    util::InvokeIfSet(operations_.toggle_debug_function_breakpoint_enabled, row.function_index);
    state_.surface.focus = FocusTarget::DebugPane;
    return;
  }
  if (row.kind != DebugBreakpointRowView::Kind::Breakpoint || row.path.empty()) {
    state_.surface.focus = FocusTarget::DebugPane;
    return;
  }
  if (toggle) {
    util::InvokeIfSet(operations_.toggle_debug_breakpoint_enabled, row.path, row.line);
    state_.surface.focus = FocusTarget::DebugPane;
    return;
  }
  operations_.open_file(row.path);
  if (editor::TextViewport* viewport = operations_.active_editor_viewport();
      viewport != nullptr) {
    viewport->JumpCursorTo(row.line, 0);
  }
  state_.surface.focus = move_focus_to_editor ? FocusTarget::Editor : FocusTarget::DebugPane;
}

bool DebugPaneMouseCoordinator::HandleRowClick(const SDL_Event& event, const WorkspaceLayout& layout,
                                               DebugPaneMode mode) {

  if (mode == DebugPaneMode::CallStack) {
    DebugExecutionView& exec = state_.debug_execution;
    const std::size_t row_count = exec.PanelRowCount();
    if (row_count == 0) {
      state_.surface.focus = FocusTarget::DebugPane;
      return true;
    }
    const auto panel_layout = operations_.compute_debug_pane_list_layout(layout, mode);
    if (!Contains(panel_layout.content_rect, static_cast<float>(event.button.x),
                  static_cast<float>(event.button.y))) {
      return false;
    }
    const auto line_index =
        DebugPaneLineIndexAtPoint(panel_layout, static_cast<float>(event.button.x),
                                  static_cast<float>(event.button.y), row_count);
    if (!line_index.has_value() || *line_index >= row_count) {
      state_.surface.focus = FocusTarget::DebugPane;
      return true;
    }
    ActivateCallStackRow(*line_index, true);
    return true;
  }

  if (mode == DebugPaneMode::Variables) {
    DebugVariablesModel& model = state_.debug_variables;
    const std::vector<DebugVariableRowView>& rows = model.Rows();
    if (rows.empty()) {
      state_.surface.focus = FocusTarget::DebugPane;
      return true;
    }
    const auto panel_layout = operations_.compute_debug_pane_list_layout(layout, mode);
    if (!Contains(panel_layout.content_rect, static_cast<float>(event.button.x),
                  static_cast<float>(event.button.y))) {
      return false;
    }
    const auto line_index =
        DebugPaneLineIndexAtPoint(panel_layout, static_cast<float>(event.button.x),
                                  static_cast<float>(event.button.y), rows.size());
    if (line_index.has_value() && *line_index < rows.size()) {
      model.SetSelectedRow(*line_index);
      const DebugVariableRowView& row = rows[*line_index];
      if (event.button.clicks >= 2 && row.editable && !row.has_children) {
        util::InvokeIfSet(operations_.begin_debug_variable_edit, *line_index);
      } else if (event.button.clicks == 1 && (row.has_children || row.is_show_more)) {
        util::InvokeIfSet(operations_.toggle_debug_variable_row, *line_index);
      }
    }
    state_.surface.focus = FocusTarget::DebugPane;
    return true;
  }

  if (mode == DebugPaneMode::Watch) {
    DebugWatchModel& model = state_.debug_watch;
    const std::vector<DebugVariableRowView>& rows = model.Rows();
    const auto panel_layout = operations_.compute_debug_pane_list_layout(layout, mode);
    if (!Contains(panel_layout.content_rect, static_cast<float>(event.button.x),
                  static_cast<float>(event.button.y))) {
      return false;
    }
    const auto line_index =
        DebugPaneLineIndexAtPoint(panel_layout, static_cast<float>(event.button.x),
                                  static_cast<float>(event.button.y), rows.size());
    if (line_index.has_value() && *line_index < rows.size()) {
      model.SetSelectedRow(*line_index);
      const DebugVariableRowView& row = rows[*line_index];
      const std::optional<std::size_t> expr_index = model.ExpressionIndexForRow(*line_index);
      if (event.button.clicks >= 2 && expr_index.has_value()) {
        util::InvokeIfSet(operations_.edit_debug_watch_expression, *expr_index);
      } else if (event.button.clicks >= 2 && row.editable && !row.has_children) {
        util::InvokeIfSet(operations_.begin_debug_watch_edit, *line_index);
      } else if (event.button.clicks == 1 && (row.has_children || row.is_show_more)) {
        util::InvokeIfSet(operations_.toggle_debug_watch_row, *line_index);
      }
    } else util::InvokeIfSet(operations_.add_debug_watch_expression);
    state_.surface.focus = FocusTarget::DebugPane;
    return true;
  }

  if (mode == DebugPaneMode::Breakpoints) {
    const DebugBreakpointsModel& model = state_.debug_breakpoints_panel;
    const std::vector<DebugBreakpointRowView>& rows = model.Rows();
    if (rows.empty()) {
      state_.surface.focus = FocusTarget::DebugPane;
      return true;
    }
    const auto panel_layout = operations_.compute_debug_pane_list_layout(layout, mode);
    if (!Contains(panel_layout.content_rect, static_cast<float>(event.button.x),
                  static_cast<float>(event.button.y))) {
      return false;
    }
    const auto line_index =
        DebugPaneLineIndexAtPoint(panel_layout, static_cast<float>(event.button.x),
                                  static_cast<float>(event.button.y), rows.size());
    if (line_index.has_value() && *line_index < rows.size()) {
      state_.debug_pane.breakpoints_selected_row = static_cast<int>(*line_index);
      ActivateBreakpointRow(*line_index, event.button.clicks >= 2,
                            true);
      return true;
    }
    state_.surface.focus = FocusTarget::DebugPane;
    return true;
  }

  return false;
}

bool DebugPaneMouseCoordinator::HandleRowContextMenu(const SDL_Event& event, const WorkspaceLayout& layout,
                                                     DebugPaneMode mode) {
  if (mode == DebugPaneMode::CallStack) {
    return true;
  }

  const std::size_t row_count = DebugPaneSectionRowCount(state_, mode);
  if (row_count == 0) {
    return true;
  }
  const auto panel_layout = operations_.compute_debug_pane_list_layout(layout, mode);
  const auto line_index =
      DebugPaneLineIndexAtPoint(panel_layout, static_cast<float>(event.button.x),
                                static_cast<float>(event.button.y), row_count);
  if (!line_index.has_value() || *line_index >= row_count) {
    return true;
  }

  const SDL_FRect anchor = MakeRect(static_cast<float>(event.button.x),
                                    static_cast<float>(event.button.y), 1.0f, 1.0f);
  state_.surface.focus = FocusTarget::DebugPane;

  if (mode == DebugPaneMode::Breakpoints) {
    const std::vector<DebugBreakpointRowView>& rows = state_.debug_breakpoints_panel.Rows();
    if (*line_index >= rows.size()) {
      return true;
    }
    const DebugBreakpointRowView& row = rows[*line_index];
    if (row.kind == DebugBreakpointRowView::Kind::Breakpoint && !row.path.empty() &&
        operations_.open_breakpoint_context_menu) {
      operations_.open_breakpoint_context_menu(row.path, row.line, anchor);
    }
    return true;
  }

  if (mode == DebugPaneMode::Variables) {
    state_.debug_variables.SetSelectedRow(*line_index);
  } else {
    state_.debug_watch.SetSelectedRow(*line_index);
  }
  util::InvokeIfSet(operations_.open_debug_value_context_menu, anchor);
  return true;
}

void DebugPaneMouseCoordinator::ScrollSection(DebugPaneMode section,
                                              const WorkspaceShell::LogSurfaceLayout& panel_layout,
                                              int scroll_row) {
  state_.debug_pane.scroll_rows[DebugPaneSectionIndex(section)] =
      std::clamp(scroll_row, 0, panel_layout.scroll.max_vertical_scroll);
}

bool DebugPaneMouseCoordinator::BeginScrollbarDrag(const SDL_Event& event, const WorkspaceLayout& layout,
                                                   DebugPaneMode section) {
  const auto panel_layout = operations_.compute_debug_pane_list_layout(layout, section);
  if (!panel_layout.scroll.vertical_scrollbar.has_value() ||
      !Contains(VerticalScrollbarHitRect(*panel_layout.scroll.vertical_scrollbar),
                static_cast<float>(event.button.x), static_cast<float>(event.button.y))) {
    return false;
  }

  interaction_state_.drag_target = DragTarget::DebugPaneScrollbar;
  interaction_state_.drag_scrollbar_offset =
      ScrollbarGrabOffset(*panel_layout.scroll.vertical_scrollbar,
                          static_cast<float>(event.button.y), true);
  ScrollSection(section, panel_layout,
                static_cast<int>(std::lround(ScrollUnitsForPointer(*panel_layout.scroll.vertical_scrollbar,
                                                                   static_cast<float>(event.button.y),
                                                                   interaction_state_.drag_scrollbar_offset))));
  state_.surface.focus = FocusTarget::DebugPane;
  return true;
}

bool DebugPaneMouseCoordinator::HandleDrag(const SDL_Event& event, const WorkspaceLayout& layout) {
  if (interaction_state_.drag_target != DragTarget::DebugPaneScrollbar ||
      !state_.debug_pane.visible) {
    return false;
  }

  const DebugPaneMode section = state_.debug_pane.mode;
  const auto panel_layout = operations_.compute_debug_pane_list_layout(layout, section);
  if (!panel_layout.scroll.vertical_scrollbar.has_value()) {
    interaction_state_.drag_target = DragTarget::None;
    return false;
  }

  ScrollSection(section, panel_layout,
                static_cast<int>(std::lround(ScrollUnitsForPointer(*panel_layout.scroll.vertical_scrollbar,
                                                                   static_cast<float>(event.motion.y),
                                                                   interaction_state_.drag_scrollbar_offset))));
  state_.surface.focus = FocusTarget::DebugPane;
  return true;
}

bool DebugPaneMouseCoordinator::HandleWheel(const SDL_Event& event, const WorkspaceLayout& layout,
                                            int vertical_ticks) {
  if (!state_.debug_pane.visible || layout.right_pane.w <= 0.0f ||
      !Contains(layout.right_pane, static_cast<float>(event.wheel.mouse_x),
                static_cast<float>(event.wheel.mouse_y))) {
    return false;
  }
  const std::optional<DebugPaneMode> section = operations_.debug_pane_sections(layout).BodyAt(
      static_cast<float>(event.wheel.mouse_x), static_cast<float>(event.wheel.mouse_y));
  if (section.has_value()) {
    const auto panel_layout = operations_.compute_debug_pane_list_layout(layout, *section);
    ScrollSection(*section, panel_layout, panel_layout.scroll.vertical_scroll - vertical_ticks * kWheelScrollRows);
  }
  return true;
}

}
