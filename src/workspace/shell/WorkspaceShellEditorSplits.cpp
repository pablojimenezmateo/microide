#include "workspace/shell/WorkspaceShell.h"

#include <algorithm>
#include <optional>
#include <vector>

#include "editor/EditorViewRenderer.h"
#include "workspace/render/EditorTextRow.h"
#include "workspace/services/EditorTabService.h"

namespace microide::workspace {

std::size_t WorkspaceShell::FocusedEditorGroupIndex() const {
  return context_.current_project_state.clamped_focused_group_index();
}

editor::TextViewport* WorkspaceShell::ViewportForPane(const EditorPaneLayout& pane) {
  std::vector<EditorGroup>& groups = context_.current_project_state.editor_groups;
  if (pane.group_index >= groups.size()) {
    return nullptr;
  }
  return GroupActiveViewport(groups[pane.group_index]);
}

const editor::TextViewport* WorkspaceShell::ViewportForPane(const EditorPaneLayout& pane) const {
  const std::vector<EditorGroup>& groups = context_.current_project_state.editor_groups;
  if (pane.group_index >= groups.size()) {
    return nullptr;
  }
  return GroupActiveViewport(groups[pane.group_index]);
}

EditorGroupRectsLayout WorkspaceShell::ComputeEditorGroupRectsForState(
    const WorkspaceLayout& layout) const {
  const EditorSplitTree& split = context_.current_project_state.editor_split;
  if (editor_group_rects_memo_layout_.has_value() &&
      editor_group_rects_memo_tree_revision_ == split.revision() &&
      *editor_group_rects_memo_layout_ == layout) {
    util::AddPerformanceCounter(util::PerfCounterId::WorkspaceEditorGroupRectMemoHits);
    return editor_group_rects_memo_;
  }
  editor_group_rects_memo_ = ComputeEditorGroupRects(layout, split);
  editor_group_rects_memo_layout_ = layout;
  editor_group_rects_memo_tree_revision_ = split.revision();
  return editor_group_rects_memo_;
}

SDL_FRect WorkspaceShell::ActiveTabSurface(const WorkspaceLayout& layout, const void* shown) const {
  const ProjectWorkspaceState& state = context_.current_project_state;
  const EditorGroup& focused = state.focused_group();
  const bool merge_under_a_banner = focused.has_active_tab() && focused.active_tab().merge.has_value() &&
                                    (shown == nullptr || shown == &*focused.active_tab().merge) &&
                                    ActiveEditorBannerForTab(state).has_value();
  if (merge_under_a_banner) {
    const EditorGroupRectsLayout rects = ComputeEditorGroupRectsForState(layout);
    SDL_FRect surface = FocusedGroupSurface(rects, state.clamped_focused_group_index(), layout);
    const float banner = ActiveEditorBannerStripRect(state, rects).h;
    surface.y += banner;
    surface.h = std::max(0.0f, surface.h - banner);
    return surface;
  }
  if (state.editor_groups.size() < 2) {
    return layout.editor_surface;
  }
  const EditorGroupRectsLayout rects = ComputeEditorGroupRectsForState(layout);
  if (shown != nullptr) {
    for (std::size_t gi = 0; gi < rects.groups.size() && gi < state.editor_groups.size(); ++gi) {
      const EditorGroup& group = state.editor_groups[gi];
      if (!group.has_active_tab()) {
        continue;
      }
      const TabEntry& tab = group.active_tab();
      if ((tab.compare.has_value() && &*tab.compare == shown) ||
          (tab.merge.has_value() && &*tab.merge == shown)) {
        return rects.groups[gi].editor_surface;
      }
    }
  }
  return FocusedGroupSurface(rects, state.clamped_focused_group_index(), layout);
}

WorkspaceShell::EditorPaneLayouts WorkspaceShell::EditorPaneLayoutsFromGroupRects(
    const EditorGroupRectsLayout& group_rects) const {
  EditorPaneLayouts panes;
  const ProjectWorkspaceState& state = context_.current_project_state;
  if (state.editor_groups.empty()) {
    return panes;
  }
  const std::size_t focused = state.clamped_focused_group_index();
  const float banner_height = ActiveEditorBannerStripRect(state, group_rects).h;
  for (std::size_t i = 0; i < group_rects.groups.size(); ++i) {
    const bool active = i == focused;
    SDL_FRect surface = group_rects.groups[i].editor_surface;
    if (active) {
      surface.y += banner_height;
      surface.h = std::max(0.0f, surface.h - banner_height);
    }
    panes.push_back(EditorPaneLayout{.group_index = i, .rect = surface, .active = active});
  }
  return panes;
}

float WorkspaceShell::EditorGroupTabStripWidth(std::size_t group_index) const {
  const auto window_rect = CurrentWindowRect();
  const float window_width = window_rect.has_value() ? window_rect->w : 1440.0f;
  const auto layout = CurrentWorkspaceLayout();
  if (!layout.has_value()) {
    return window_width;
  }
  const EditorGroupRectsLayout rects = ComputeEditorGroupRectsForState(*layout);
  if (group_index >= rects.groups.size()) {
    return layout->tab_strip.w > 0.0f ? layout->tab_strip.w : window_width;
  }
  const float width = rects.groups[group_index].tab_strip.w;
  return width > 0.0f ? width : window_width;
}

WorkspaceShell::EditorPaneLayouts WorkspaceShell::ComputeEditorPaneLayouts(
    const WorkspaceLayout& layout) const {
  if (context_.current_project_state.editor_groups.empty()) {
    return {};
  }
  return EditorPaneLayoutsFromGroupRects(ComputeEditorGroupRectsForState(layout));
}

editor::TextViewport* WorkspaceShell::ShownViewportOf(const std::filesystem::path& path) {
  if (editor::TextViewport* const active = ActiveEditorViewport(); active != nullptr && active->path() == path) {
    return active;
  }
  for (EditorGroup& group : context_.current_project_state.editor_groups) {
    if (editor::TextViewport* const shown = GroupActiveViewport(group); shown->path() == path) {
      return shown;
    }
  }
  return nullptr;
}

std::optional<HoverRow> WorkspaceShell::HoverRowAtPosition(float x, float y) const {
  const auto layout_state = CurrentWorkspaceLayout();
  if (!layout_state.has_value()) {
    return std::nullopt;
  }
  const WorkspaceLayout& layout = *layout_state;
  const SDL_FRect surface = ActiveTabSurface(layout);
  const bool over_surface = Contains(surface, x, y);
  if (const CompareTabState* compare = ActiveCompareTab(); compare != nullptr && over_surface) {
    return compare->right_editable && !compare->right_viewport.path().empty()
               ? CompareHoverRowAt(editor_text_renderer_, ComputeCompareSurfaceLayout(surface, *compare), *compare, x, y)
               : std::nullopt;
  }
  if (const MergeTabState* merge = ActiveMergeTab(); merge != nullptr && over_surface) {
    const MergeSurfaceLayout merge_layout = ComputeMergeSurfaceLayout(surface, *merge);
    const MergeResultInteractionLayout result = BuildMergeResultInteractionLayout(surface, merge_layout, *merge);
    const std::optional<std::size_t> visual_row = VisibleTextGridLineAtY(result.text, y);
    if (!Contains(result.rect, x, y) || !visual_row.has_value() || merge->result_viewport.path().empty()) {
      return std::nullopt;
    }
    HoverRow hover{.viewport = &merge->result_viewport,
                   .text = {},
                   .row = PlaceEditorTextRow(editor_text_renderer_, merge->result_viewport, result.metrics, nullptr,
                                             *visual_row, TextGridLineY(result.text, *visual_row)),
                   .surface = TabEntry::Kind::Merge};
    hover.text = merge->result_viewport.lines().LineView(hover.row.line);
    return hover;
  }
  for (const EditorPaneLayout& pane : ComputeEditorPaneLayouts(layout)) {
    const editor::TextViewport* viewport = Contains(pane.rect, x, y) ? ViewportForPane(pane) : nullptr;
    if (viewport == nullptr || viewport->path().empty()) {
      continue;
    }
    const editor::EditorViewMetrics metrics = editor::EditorViewRenderer::ComputeMetrics(
        editor_text_renderer_, *viewport, pane.rect, viewport->sticky_band_rows(), LineNumbersEnabled());
    std::optional<EditorTextRow> row = EditorTextRowAtY(
        editor_text_renderer_, *viewport, metrics, context_.current_project_state,
        [this](std::string_view id) { return GetSettingValue(id); }, y);
    if (!row.has_value() || row->line >= viewport->lines().size()) {
      return std::nullopt;
    }
    const std::string_view text = viewport->lines().LineView(row->line);
    return HoverRow{.viewport = viewport,
                    .text = text,
                    .row = std::move(*row),
                    .surface = TabEntry::Kind::Editor,
                    .pane = pane.rect,
                    .decorations = DrawnEditorDecorations(context_.current_project_state, *viewport)};
  }
  return std::nullopt;
}

}
