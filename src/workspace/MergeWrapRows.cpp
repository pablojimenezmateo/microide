#include "workspace/MergeWrapRows.h"

#include <algorithm>

namespace microide::workspace {

namespace {

DiffWrapLayout::UnitText MergeWrapUnitText(const MergeTabState& merge_tab, std::size_t unit) {
  DiffWrapLayout::UnitText text;
  if (unit < merge_tab.model.incoming_lines.size()) {
    text.has_left = true;
    text.left = merge_tab.model.incoming_lines[unit];
  }
  if (unit < merge_tab.model.current_lines.size()) {
    text.has_right = true;
    text.right = merge_tab.model.current_lines[unit];
  }
  return text;
}

std::size_t FirstResultRowPastLines(const MergeTabState& merge_tab, std::size_t end_line, std::size_t result_rows) {
  return end_line >= merge_tab.result_viewport.line_count() ? result_rows
                                                            : MergeResultVisualRowForLine(merge_tab, end_line);
}

}

void EnsureMergeWrapLayout(const MergeTabState& merge_tab,
                           bool soft_wrap,
                           std::size_t pane_columns) {
  const std::size_t unit_count =
      std::max(merge_tab.model.incoming_lines.size(), merge_tab.model.current_lines.size());
  merge_tab.wrap_layout.Ensure(
      merge_tab.model_revision, soft_wrap, pane_columns, pane_columns,
      merge_tab.result_viewport.tab_size(), unit_count,
      [&merge_tab](std::size_t unit) { return MergeWrapUnitText(merge_tab, unit); });
}

std::size_t MergeSourceVisualRowCount(const MergeTabState& merge_tab) {
  return merge_tab.wrap_layout.RowCount(
      std::max(merge_tab.model.incoming_lines.size(), merge_tab.model.current_lines.size()));
}

std::size_t MergeTotalVisualRowCount(const MergeTabState& merge_tab) {
  const std::size_t result_rows =
      merge_tab.wrap_layout.active()
          ? static_cast<std::size_t>(std::max(0, merge_tab.result_viewport.VisualRowCount()))
          : merge_tab.result_viewport.line_count();
  return std::max({MergeSourceVisualRowCount(merge_tab), result_rows, std::size_t{1}});
}

void ScrollMergePanesTogether(MergeTabState& merge_tab) {
  editor::TextViewport& result = merge_tab.result_viewport;
  result.SetScrollExtent(MergeSourceVisualRowCount(merge_tab), merge_tab.max_visual_columns);
  result.SetScrollLine(static_cast<std::size_t>(std::max(0, merge_tab.scroll_row)));
  result.SetHorizontalScroll(merge_tab.horizontal_scroll);
  merge_tab.scroll_row = static_cast<int>(result.scroll_line());
  merge_tab.horizontal_scroll = result.horizontal_scroll();
}

std::size_t MergeSourceVisualRowForLine(const MergeTabState& merge_tab, std::size_t line) {
  return merge_tab.wrap_layout.FirstRowForUnit(line);
}

std::size_t MergeResultVisualRowForLine(const MergeTabState& merge_tab, std::size_t line) {
  if (!merge_tab.wrap_layout.active()) {
    return line;
  }
  return merge_tab.result_viewport.VisualRowForLine(line);
}

std::span<const MergeTrackedConflict> MergeVisualConflicts(const MergeTabState& merge_tab) {
  if (!merge_tab.wrap_layout.active()) {
    return std::span<const MergeTrackedConflict>(merge_tab.conflicts);
  }
  const std::size_t result_rows =
      static_cast<std::size_t>(std::max(0, merge_tab.result_viewport.VisualRowCount()));
  merge_tab.visual_conflicts.assign(merge_tab.conflicts.begin(), merge_tab.conflicts.end());
  for (MergeTrackedConflict& conflict : merge_tab.visual_conflicts) {
    conflict.incoming_start_line =
        MergeSourceVisualRowForLine(merge_tab, conflict.incoming_start_line);
    conflict.incoming_end_line = merge_tab.wrap_layout.FirstRowPastUnits(conflict.incoming_end_line);
    conflict.current_start_line =
        MergeSourceVisualRowForLine(merge_tab, conflict.current_start_line);
    conflict.current_end_line = merge_tab.wrap_layout.FirstRowPastUnits(conflict.current_end_line);
    conflict.start_line = MergeResultVisualRowForLine(merge_tab, conflict.start_line);
    conflict.end_line = FirstResultRowPastLines(merge_tab, conflict.end_line, result_rows);
  }
  return std::span<const MergeTrackedConflict>(merge_tab.visual_conflicts);
}

}
