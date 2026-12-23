#include "workspace/debug/DebugPaneSections.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

namespace {

template <typename Pane, typename State>
Pane* EditedValueIn(State& state) {
  Pane* pane = nullptr;
  if (state.debug_pane.mode == DebugPaneMode::Variables) {
    pane = &state.debug_variables;
  } else if (state.debug_pane.mode == DebugPaneMode::Watch) {
    pane = &state.debug_watch;
  }
  return pane != nullptr && pane->IsEditing() ? pane : nullptr;
}

}

namespace {

std::optional<DebugPaneMode> SectionAt(const DebugPaneSectionsLayout& layout, float x, float y,
                                       SDL_FRect DebugPaneSectionLayout::* rect) {
  for (std::size_t i = 0; i < kDebugPaneSectionCount; ++i) {
    if (Contains(layout.sections[i].*rect, x, y)) {
      return DebugPaneSectionAt(i);
    }
  }
  return std::nullopt;
}

}

std::optional<DebugPaneMode> DebugPaneSectionsLayout::HeaderAt(float x, float y) const {
  return SectionAt(*this, x, y, &DebugPaneSectionLayout::header);
}

std::optional<DebugPaneMode> DebugPaneSectionsLayout::BodyAt(float x, float y) const {
  return SectionAt(*this, x, y, &DebugPaneSectionLayout::body);
}

std::optional<DebugPaneMode> DebugPaneFillSection(
    const std::array<DebugPaneSectionContent, kDebugPaneSectionCount>& content) {
  if (!content[DebugPaneSectionIndex(DebugPaneMode::Variables)].collapsed) {
    return DebugPaneMode::Variables;
  }
  for (std::size_t i = kDebugPaneSectionCount; i-- > 0;) {
    if (!content[i].collapsed) {
      return DebugPaneSectionAt(i);
    }
  }
  return std::nullopt;
}

DebugPaneSectionsLayout ComputeDebugPaneSections(
    const SDL_FRect& area, float line_height,
    const std::array<DebugPaneSectionContent, kDebugPaneSectionCount>& content) {
  DebugPaneSectionsLayout layout;
  for (std::size_t i = 0; i < kDebugPaneSectionCount; ++i) {
    layout.sections[i].collapsed = content[i].collapsed;
  }
  if (area.w <= 0.0f || area.h <= 0.0f) {
    return layout;
  }

  std::array<float, kDebugPaneSectionCount> body_heights{};
  const float bodies = std::max(0.0f, area.h - ui::kControlHeight * static_cast<float>(kDebugPaneSectionCount));
  const std::optional<DebugPaneMode> fill = DebugPaneFillSection(content);
  if (line_height > 0.0f && fill.has_value()) {
    const auto whole_rows = [line_height](float height) { return std::floor(height / line_height) * line_height; };
    const auto wanted = [&](std::size_t i) { return static_cast<float>(content[i].rows) * line_height; };
    const std::size_t fill_index = DebugPaneSectionIndex(*fill);
    const float reserved = std::min(
        {wanted(fill_index), static_cast<float>(kDebugPaneFillSectionReservedRows) * line_height, bodies});
    const float bound = whole_rows(area.h * kDebugPaneBoundedSectionShare);
    float bounded_room = bodies - reserved;
    float bounded_total = 0.0f;
    for (std::size_t i = 0; i < kDebugPaneSectionCount; ++i) {
      if (i == fill_index || content[i].collapsed) {
        continue;
      }
      body_heights[i] = std::max(0.0f, std::min({wanted(i), bound, whole_rows(bounded_room)}));
      bounded_room -= body_heights[i];
      bounded_total += body_heights[i];
    }
    body_heights[fill_index] = bodies - bounded_total;
  }

  const float bottom = area.y + area.h;
  float y = area.y;
  for (std::size_t i = 0; i < kDebugPaneSectionCount; ++i) {
    const float header_height = bottom - y >= ui::kControlHeight ? ui::kControlHeight : 0.0f;
    layout.sections[i].header = MakeRect(area.x, y, area.w, header_height);
    y += header_height;
    const float body_height = std::clamp(bottom - y, 0.0f, body_heights[i]);
    layout.sections[i].body = MakeRect(area.x, y, area.w, body_height);
    y += body_height;
  }
  return layout;
}

std::size_t DebugPaneSectionRowCount(const ProjectWorkspaceState& state, DebugPaneMode section) {
  switch (section) {
    case DebugPaneMode::CallStack:
      return state.debug_execution.PanelRowCount();
    case DebugPaneMode::Variables:
      return state.debug_variables.Rows().size();
    case DebugPaneMode::Watch:
      return state.debug_watch.Rows().size();
    case DebugPaneMode::Breakpoints:
      return state.debug_breakpoints_panel.RowCount();
  }
  return 0;
}

std::size_t DebugPaneSectionItemCount(const ProjectWorkspaceState& state, DebugPaneMode section) {
  switch (section) {
    case DebugPaneMode::CallStack:
      return state.debug_execution.frames.size();
    case DebugPaneMode::Variables:
      return state.debug_variables.Rows().size();
    case DebugPaneMode::Watch:
      return state.debug_watch.Expressions().size();
    case DebugPaneMode::Breakpoints: {
      const std::vector<DebugBreakpointRowView>& rows = state.debug_breakpoints_panel.Rows();
      return static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(), [](const DebugBreakpointRowView& row) {
        return row.kind == DebugBreakpointRowView::Kind::Breakpoint ||
               row.kind == DebugBreakpointRowView::Kind::FunctionBreakpoint;
      }));
    }
  }
  return 0;
}

std::array<DebugPaneSectionContent, kDebugPaneSectionCount> DebugPaneSectionContents(
    const ProjectWorkspaceState& state) {
  std::array<DebugPaneSectionContent, kDebugPaneSectionCount> content{};
  for (std::size_t i = 0; i < kDebugPaneSectionCount; ++i) {
    const DebugPaneMode section = DebugPaneSectionAt(i);
    const std::size_t rows = DebugPaneSectionRowCount(state, section);
    const std::size_t room_to_add = section == DebugPaneMode::Watch ? 1 : 0;
    content[i] = DebugPaneSectionContent{
        .rows = rows == 0 ? kDebugPaneEmptySectionRows : rows + room_to_add,
        .collapsed = state.debug_pane.Collapsed(section),
    };
  }
  return content;
}

bool DebugPaneRowIsActionable(const ProjectWorkspaceState& state, DebugPaneMode section, std::size_t row) {
  switch (section) {
    case DebugPaneMode::CallStack:
      return row < state.debug_execution.PanelRowCount();
    case DebugPaneMode::Variables: {
      const std::vector<DebugVariableRowView>& rows = state.debug_variables.Rows();
      if (row >= rows.size()) {
        return false;
      }
      const DebugVariableRowView& r = rows[row];
      return !r.is_placeholder && (r.has_children || r.is_show_more || r.editable);
    }
    case DebugPaneMode::Watch: {
      const std::vector<DebugVariableRowView>& rows = state.debug_watch.Rows();
      if (row >= rows.size()) {
        return false;
      }
      const DebugVariableRowView& r = rows[row];
      return !r.is_placeholder && (r.has_children || r.is_show_more || r.editable ||
                                   state.debug_watch.ExpressionIndexForRow(row).has_value());
    }
    case DebugPaneMode::Breakpoints: {
      const std::vector<DebugBreakpointRowView>& rows = state.debug_breakpoints_panel.Rows();
      if (row >= rows.size()) {
        return false;
      }
      const DebugBreakpointRowView& r = rows[row];
      switch (r.kind) {
        case DebugBreakpointRowView::Kind::Header:
          return false;
        case DebugBreakpointRowView::Kind::Breakpoint:
          return !r.path.empty();
        case DebugBreakpointRowView::Kind::ExceptionFilter:
        case DebugBreakpointRowView::Kind::FunctionBreakpoint:
          return true;
      }
      return false;
    }
  }
  return false;
}

const DebugValueTreePane* EditedDebugValue(const ProjectWorkspaceState& state) {
  return EditedValueIn<const DebugValueTreePane>(state);
}

DebugValueTreePane* EditedDebugValue(ProjectWorkspaceState& state) { return EditedValueIn<DebugValueTreePane>(state); }

int DebugPaneSelectedRow(const ProjectWorkspaceState& state, DebugPaneMode section) {
  switch (section) {
    case DebugPaneMode::CallStack:
      return static_cast<int>(state.debug_execution.FocusedPanelRow());
    case DebugPaneMode::Variables:
      return static_cast<int>(state.debug_variables.SelectedRow());
    case DebugPaneMode::Watch:
      return static_cast<int>(state.debug_watch.SelectedRow());
    case DebugPaneMode::Breakpoints:
      return state.debug_pane.breakpoints_selected_row;
  }
  return -1;
}

std::string_view DebugPaneSectionDetail(const DebugExecutionView& execution, DebugPaneMode section) {
  if (section != DebugPaneMode::Variables || execution.focused_frame_index >= execution.frames.size()) {
    return {};
  }
  return execution.frames[execution.focused_frame_index].display_primary;
}

DebugPaneStatusText DebugPaneStatus(const DebugExecutionView& execution, bool session_stopped) {
  if (!session_stopped) {
    return DebugPaneStatusText{.state = "Running", .reason = {}, .location = {}};
  }
  return DebugPaneStatusText{
      .state = "Paused",
      .reason = execution.stop_reason,
      .location = execution.frames.empty() ? std::string_view{} : std::string_view(execution.frames.front().display_secondary),
  };
}

}
