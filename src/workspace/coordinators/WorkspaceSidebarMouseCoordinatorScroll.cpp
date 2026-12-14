#include "workspace/coordinators/WorkspaceSidebarMouseCoordinator.h"

#include <algorithm>
#include <cmath>

#include "workspace/ListSelection.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

namespace {

int& ActiveSidebarScrollRow(ProjectWorkspaceState& state, SidebarMode sidebar_mode) {
  (void)sidebar_mode;
  return state.sidebar.scroll_row;
}

int ScrollRowForPointer(const ScrollableListLayout& list, float y, float grab_offset) {
  return std::clamp(static_cast<int>(std::lround(ScrollUnitsForPointer(*list.scrollbar, y, grab_offset))), 0,
                    list.max_scroll);
}

}

bool SidebarMouseCoordinator::HandleDrag(const SDL_Event& event,
                                         const WorkspaceLayout& layout) {
  const DragTarget target = interaction_state_.drag_target;
  if ((target != DragTarget::SidebarScrollbar && target != DragTarget::SidebarDockScrollbar) ||
      !state_.sidebar.visible) {
    return false;
  }

  const bool dock = target == DragTarget::SidebarDockScrollbar;
  const auto list_layout = dock ? operations_.sidebar_dock_list(layout.sidebar_dock) : CurrentListLayout(layout);
  if (!list_layout.scrollbar.has_value()) {
    interaction_state_.drag_target = DragTarget::None;
    return false;
  }

  const int scroll_row = ScrollRowForPointer(list_layout, static_cast<float>(event.motion.y),
                                             interaction_state_.drag_scrollbar_offset);
  if (dock) {
    dock_.scroll_row = scroll_row;
    return true;
  }
  ActiveSidebarScrollRow(state_, operations_.active_sidebar_mode()) = scroll_row;
  state_.surface.focus = FocusTarget::Sidebar;
  return true;
}

bool SidebarMouseCoordinator::HandleWheel(const SDL_Event& event,
                                          const WorkspaceLayout& layout,
                                          int vertical_ticks) {
  if (state_.sidebar.visible && Contains(layout.sidebar_dock, event.wheel.mouse_x, event.wheel.mouse_y)) {
    const ScrollableListLayout list = operations_.sidebar_dock_list(layout.sidebar_dock);
    dock_.scroll_row = std::clamp(dock_.scroll_row - vertical_ticks * kWheelScrollRows, 0, list.max_scroll);
    return true;
  }
  if (!state_.sidebar.visible ||
      !Contains(layout.sidebar, event.wheel.mouse_x, event.wheel.mouse_y)) {
    return false;
  }

  const auto list_layout = CurrentListLayout(layout);
  const SidebarMode sidebar_mode = operations_.active_sidebar_mode();
  int& scroll_row = ActiveSidebarScrollRow(state_, sidebar_mode);
  scroll_row =
      std::clamp(scroll_row - vertical_ticks * kWheelScrollRows, 0, list_layout.max_scroll);
  return true;
}

bool SidebarMouseCoordinator::BeginScrollbarDrag(const SDL_Event& event,
                                                 const WorkspaceLayout& layout) {
  if (!state_.sidebar.visible) {
    return false;
  }

  const auto list_layout = CurrentListLayout(layout);
  if (!list_layout.scrollbar.has_value() ||
      !Contains(VerticalScrollbarHitRect(*list_layout.scrollbar), event.button.x,
                event.button.y)) {
    return false;
  }

  interaction_state_.drag_target = DragTarget::SidebarScrollbar;
  interaction_state_.drag_scrollbar_offset = ScrollbarGrabOffset(
      *list_layout.scrollbar, static_cast<float>(event.button.y), true);
  ActiveSidebarScrollRow(state_, operations_.active_sidebar_mode()) = ScrollRowForPointer(
      list_layout, static_cast<float>(event.button.y), interaction_state_.drag_scrollbar_offset);
  state_.surface.focus = FocusTarget::Sidebar;
  return true;
}

bool SidebarMouseCoordinator::BeginDockScrollbarDrag(const WorkspaceLayout& layout, float x, float y) {
  if (!state_.sidebar.visible) {
    return false;
  }
  const ScrollableListLayout list = operations_.sidebar_dock_list(layout.sidebar_dock);
  if (!list.scrollbar.has_value() || !Contains(VerticalScrollbarHitRect(*list.scrollbar), x, y)) {
    return false;
  }
  interaction_state_.drag_target = DragTarget::SidebarDockScrollbar;
  interaction_state_.drag_scrollbar_offset = ScrollbarGrabOffset(*list.scrollbar, y, true);
  dock_.scroll_row = ScrollRowForPointer(list, y, interaction_state_.drag_scrollbar_offset);
  return true;
}

ScrollableListLayout SidebarMouseCoordinator::CurrentListLayout(const WorkspaceLayout& layout) const {
  const SidebarMode sidebar_mode = operations_.active_sidebar_mode();
  if (sidebar_mode == SidebarMode::Search) {
    const auto line_map = operations_.build_project_search_line_map();
    return operations_.compute_project_search_sidebar_list_layout(layout.sidebar, line_map.size());
  }
  if (sidebar_mode == SidebarMode::Git) {
    const auto& lines = operations_.build_git_sidebar_lines();
    return operations_.compute_git_sidebar_list_layout(layout.sidebar, lines.size());
  }
  if (sidebar_mode == SidebarMode::Problems) {
    return operations_.compute_problems_sidebar_list_layout(layout.sidebar,
                                                            state_.sidebar.problems.entries.size());
  }
  if (sidebar_mode == SidebarMode::Tests) {
    return operations_.compute_tests_sidebar_list_layout(layout.sidebar,
                                                         state_.sidebar.tests.entries.size());
  }
  if (UsesPluginItemSurface(sidebar_mode)) {
    return operations_.compute_plugin_sidebar_list_layout(layout.sidebar,
                                                          state_.sidebar.plugin.items.size());
  }
  return operations_.compute_tree_sidebar_list_layout(layout.sidebar,
                                                    state_.directory_tree.entries().size());
}

}
