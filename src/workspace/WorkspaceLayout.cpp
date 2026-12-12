#include "workspace/WorkspaceLayout.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "util/PerformanceCounters.h"
#include "workspace/UiMetrics.h"
#include "workspace/state/WorkspaceInteractionState.h"

namespace microide::workspace {

namespace {

constexpr float kDivider = kWorkspaceDividerThickness;
constexpr float kResizeHandleThickness = kWorkspaceResizeHandleThickness;
constexpr float kScrollbarThickness = kWorkspaceScrollbarThickness;
constexpr float kScrollbarInset = kWorkspaceScrollbarInset;
constexpr float kScrollbarMinThumbLength = kWorkspaceScrollbarMinThumbLength;
constexpr float kOverlayMinWidth = 520.0f;
constexpr float kOverlayMaxWidth = 840.0f;
constexpr float kOverlayMinHeight = 220.0f;
constexpr float kOverlayMaxHeight = kWorkspaceOverlayMaxHeight;
constexpr float kDirtyPromptWidth = 460.0f;
constexpr float kDirtyPromptHeight = 176.0f;
constexpr float kDirtyPromptButtonWidth = 96.0f;
constexpr float kDirtyPromptButtonHeight = 28.0f;
constexpr float kDirtyPromptButtonGap = ui::kGapL;
constexpr float kPromptSurfaceWidth = 520.0f;
constexpr float kPromptSurfaceHeight = 216.0f;
constexpr float kPromptSurfaceInputHeight = 24.0f;
constexpr float kPromptSurfaceButtonWidth = 108.0f;
constexpr float kPromptSurfaceButtonHeight = 28.0f;
constexpr float kPromptSurfaceButtonGap = ui::kGapL;
constexpr float kEditorSplitDividerThickness = kWorkspaceEditorSplitDividerThickness;

}

SDL_FRect MakeRect(float x, float y, float w, float h) {
  return SDL_FRect{x, y, w, h};
}

WorkspaceLayout ComputeLayout(const WorkspaceLayoutInputs& inputs) {
  util::AddPerformanceCounter(util::PerfCounterId::WorkspaceLayoutComputes);
  const float window_width = inputs.window_width;
  const float window_height = inputs.window_height;
  const bool sidebar_visible = inputs.sidebar_visible;
  const bool bottom_panel_visible = inputs.bottom_panel_visible;
  const float sidebar_width = inputs.sidebar_width;
  const float bottom_panel_height = inputs.bottom_panel_height;
  const LayoutModeInputs& layout_mode_inputs = inputs.layout_mode;
  const bool reserve_status_bar = inputs.reserve_status_bar;
  const bool right_pane_visible = inputs.right_pane_visible;
  const float right_pane_width = inputs.right_pane_width;
  const bool project_tab_strip_visible = inputs.project_tab_strip_visible;
  const bool panel_maximized = bottom_panel_visible && inputs.bottom_panel_maximized;
  const LayoutMode layout_mode = ResolveLayoutMode(window_width, layout_mode_inputs);
  const float chrome_top = ui::kHeaderHeight + (project_tab_strip_visible ? ui::kTabStripHeight : 0.0f);
  const float status_bar_height = reserve_status_bar ? ui::kControlHeight : 0.0f;
  const float resolved_bottom_panel_height =
      panel_maximized         ? std::max(0.0f, window_height - chrome_top - status_bar_height)
      : bottom_panel_visible
          ? ClampBottomPanelHeight(bottom_panel_height, window_height,
                                   inputs.editor_area_min_height + (inputs.host_banner ? ui::kHeaderHeight : 0.0f))
          : 0.0f;
  const bool sidebar_floats = sidebar_visible && layout_mode == LayoutMode::Compact;
  const float sidebar_span =
      sidebar_visible ? ClampSidebarWidth(sidebar_width, window_width, inputs.editor_area_min_width) : 0.0f;
  const float resolved_sidebar_width = sidebar_floats ? std::min(ui::kRailWidth, sidebar_span) : sidebar_span;
  const bool right_pane_effective_visible =
      right_pane_visible && layout_mode != LayoutMode::Compact &&
      RightPaneFits(window_width, resolved_sidebar_width, inputs.editor_area_min_width);
  const float resolved_right_pane_width =
      right_pane_effective_visible
          ? ClampRightPaneWidth(right_pane_width, window_width, resolved_sidebar_width,
                                inputs.editor_area_min_width)
          : 0.0f;
  WorkspaceLayout layout;
  layout.layout_mode = layout_mode;
  layout.panel_maximized = panel_maximized;
  layout.full = MakeRect(0.0f, 0.0f, window_width, window_height);
  layout.menu_bar = MakeRect(0.0f, 0.0f, window_width, ui::kHeaderHeight);
  const float project_tab_strip_height =
      project_tab_strip_visible ? ui::kTabStripHeight : 0.0f;
  layout.project_tab_strip =
      MakeRect(0.0f, ui::kHeaderHeight, window_width, project_tab_strip_height);
  const float editor_area_x = resolved_sidebar_width + (sidebar_visible ? kDivider : 0.0f);
  const float right_pane_reserve =
      resolved_right_pane_width + (right_pane_effective_visible ? kDivider : 0.0f);
  const float editor_area_width =
      std::max(0.0f, window_width - editor_area_x - right_pane_reserve);
  const float tab_strip_height = panel_maximized ? 0.0f : ui::kTabStripHeight;
  const float host_banner_height = inputs.host_banner && !panel_maximized ? ui::kHeaderHeight : 0.0f;
  layout.host_banner = MakeRect(editor_area_x, ui::kHeaderHeight + project_tab_strip_height, editor_area_width,
                                host_banner_height);
  layout.tab_strip = MakeRect(editor_area_x, layout.host_banner.y + host_banner_height, editor_area_width,
                              tab_strip_height);
  const float content_top = layout.tab_strip.y + tab_strip_height;
  const float content_bottom_reserved = resolved_bottom_panel_height + status_bar_height;
  layout.bottom_panel = MakeRect(editor_area_x, window_height - content_bottom_reserved, editor_area_width,
                                 resolved_bottom_panel_height);
  layout.status_bar =
      reserve_status_bar
          ? MakeRect(0.0f, window_height - status_bar_height, window_width, status_bar_height)
          : MakeRect(0.0f, window_height, window_width, 0.0f);
  layout.content =
      MakeRect(0.0f, content_top, window_width,
               std::max(0.0f, window_height - content_top - content_bottom_reserved));
  const float sidebar_top = ui::kHeaderHeight + project_tab_strip_height;
  const float side_pane_bottom = window_height - status_bar_height;
  const float side_pane_height = std::max(0.0f, side_pane_bottom - sidebar_top);
  const float rail_width = std::min(ui::kRailWidth, resolved_sidebar_width);
  layout.sidebar_rail = MakeRect(0.0f, sidebar_top, rail_width, sidebar_visible ? side_pane_height : 0.0f);
  layout.sidebar_floats = sidebar_floats;
  const bool panel_shown = sidebar_visible && (!sidebar_floats || inputs.compact_sidebar_panel_open);
  const float panel_width = !panel_shown    ? 0.0f
                            : sidebar_floats ? std::min(sidebar_span - rail_width,
                                                        std::max(0.0f, window_width - rail_width - kDivider))
                                             : sidebar_span - rail_width;
  const float dock_height =
      panel_shown ? std::clamp(std::min(inputs.sidebar_dock_height, side_pane_height * kSidebarDockMaxShare), 0.0f,
                               side_pane_height)
                  : 0.0f;
  layout.sidebar = MakeRect(rail_width, sidebar_top, panel_width, side_pane_height - dock_height);
  layout.sidebar_dock = MakeRect(rail_width, side_pane_bottom - dock_height, panel_width, dock_height);
  layout.editor_area = MakeRect(editor_area_x, layout.content.y, editor_area_width,
                                layout.content.h);
  layout.right_pane =
      right_pane_effective_visible
          ? MakeRect(layout.editor_area.x + layout.editor_area.w + kDivider, layout.sidebar.y,
                     resolved_right_pane_width, side_pane_height)
          : MakeRect(0.0f, 0.0f, 0.0f, 0.0f);
  layout.breadcrumb =
      MakeRect(layout.editor_area.x, layout.editor_area.y, layout.editor_area.w, ui::kHeaderHeight);
  layout.editor_surface =
      MakeRect(layout.editor_area.x, layout.editor_area.y + ui::kHeaderHeight + kDivider,
               layout.editor_area.w, layout.editor_area.h - ui::kHeaderHeight - kDivider);
  if (panel_maximized) {
    layout.breadcrumb.h = 0.0f;
    layout.editor_surface = MakeRect(layout.editor_area.x, layout.editor_area.y,
                                     layout.editor_area.w, 0.0f);
  }
  layout.overlay_anchor = panel_maximized ? layout.bottom_panel : layout.editor_area;
  return layout;
}

namespace {

EditorGroupRects ChromeForRegion(const WorkspaceLayout& layout, const SDL_FRect& region) {
  const SDL_FRect ts = layout.tab_strip;
  const SDL_FRect bc = layout.breadcrumb;
  const SDL_FRect es = layout.editor_surface;
  const SDL_FRect ea = layout.editor_area;
  const bool top_row = region.y <= ea.y + 0.5f;
  if (top_row) {
    const float band = std::max(0.0f, es.y - ea.y);
    return EditorGroupRects{
        MakeRect(region.x, ts.y, region.w, ts.h),
        MakeRect(region.x, bc.y, region.w, bc.h),
        MakeRect(region.x, es.y, region.w, std::max(0.0f, region.h - band))};
  }
  const float strip_h = std::min(ui::kTabStripHeight, region.h);
  return EditorGroupRects{
      MakeRect(region.x, region.y, region.w, strip_h),
      MakeRect(0.0f, 0.0f, 0.0f, 0.0f),
      MakeRect(region.x, region.y + strip_h, region.w,
               std::max(0.0f, region.h - strip_h))};
}

}

SDL_FRect FocusedGroupSurface(const EditorGroupRectsLayout& rects,
                              std::size_t focused_group,
                              const WorkspaceLayout& layout) {
  return focused_group < rects.groups.size() ? rects.groups[focused_group].editor_surface
                                             : layout.editor_surface;
}

SDL_FRect FocusedGroupSurface(const WorkspaceLayout& layout,
                              const EditorSplitTree& split,
                              std::size_t focused_group) {
  if (!split.is_split()) {
    return layout.editor_surface;
  }
  return FocusedGroupSurface(ComputeEditorGroupRects(layout, split), focused_group, layout);
}

namespace {

using PaneMinimums = std::array<EditorAreaMinimum, EditorSplitTree::kMaxNodes>;

EditorAreaMinimum FillPaneMinimums(const EditorSplitTree& split, std::uint8_t index, PaneMinimums& minimums) {
  const EditorSplitTree::Node& node = split.node(index);
  EditorAreaMinimum minimum{kWorkspaceMinEditorPaneWidth, kWorkspaceMinEditorPaneHeight};
  if (!node.leaf()) {
    const bool vertical = node.orientation == EditorSplitOrientation::Vertical;
    const float dividers = kEditorSplitDividerThickness * static_cast<float>(node.children.size() - 1);
    minimum = vertical ? EditorAreaMinimum{dividers, 0.0f} : EditorAreaMinimum{0.0f, dividers};
    for (const std::uint8_t child : node.children) {
      const EditorAreaMinimum of_child = FillPaneMinimums(split, child, minimums);
      if (vertical) {
        minimum.width += of_child.width;
        minimum.height = std::max(minimum.height, of_child.height);
      } else {
        minimum.width = std::max(minimum.width, of_child.width);
        minimum.height += of_child.height;
      }
    }
  }
  minimums[index] = minimum;
  return minimum;
}

void GiveEachChildItsMinimum(std::span<float> extents, std::span<const float> minimums, float available) {
  float needed = 0.0f;
  for (const float minimum : minimums) {
    needed += minimum;
  }
  if (needed > available) {
    return;
  }
  float deficit = 0.0f;
  float slack = 0.0f;
  for (std::size_t i = 0; i < extents.size(); ++i) {
    deficit += std::max(0.0f, minimums[i] - extents[i]);
    slack += std::max(0.0f, extents[i] - minimums[i]);
  }
  if (deficit <= 0.0f || slack <= 0.0f) {
    return;
  }
  float given = 0.0f;
  for (std::size_t i = 0; i + 1 < extents.size(); ++i) {
    extents[i] = extents[i] < minimums[i]
                     ? minimums[i]
                     : std::max(minimums[i], std::floor(extents[i] - deficit * (extents[i] - minimums[i]) / slack));
    given += extents[i];
  }
  extents.back() = std::max(0.0f, available - given);
}

}

EditorAreaMinimum EditorSplitMinimumSize(const EditorSplitTree& split) {
  PaneMinimums minimums{};
  return FillPaneMinimums(split, split.root(), minimums);
}

EditorAreaMinimum EditorAreaMinimumSize(const EditorSplitTree& split) {
  const EditorAreaMinimum panes = EditorSplitMinimumSize(split);
  return EditorAreaMinimum{std::max(kWorkspaceMinEditorAreaWidth, panes.width),
                           std::max(kWorkspaceMinEditorAreaHeight, panes.height)};
}

bool EditorSplitFitsArea(const EditorSplitTree& split, const SDL_FRect& area) {
  if (area.w <= 0.0f || area.h <= 0.0f) {
    return true;
  }
  const EditorAreaMinimum minimum = EditorSplitMinimumSize(split);
  return minimum.width <= area.w && minimum.height <= area.h;
}

EditorSplitRoom EditorSplitRoomAt(const EditorSplitTree& split, std::size_t leaf, const SDL_FRect& area) {
  const auto fits = [&](EditorSplitOrientation orientation) {
    EditorSplitTree with_another_pane = split;
    return with_another_pane.InsertLeaf(leaf, orientation, false) != EditorSplitTree::kNoLeaf &&
           EditorSplitFitsArea(with_another_pane, area);
  };
  return EditorSplitRoom{.beside = fits(EditorSplitOrientation::Vertical),
                         .stacked = fits(EditorSplitOrientation::Horizontal)};
}

float EditorSplitDividerShare(const EditorSplitDividerRect& divider, float pointer) {
  const float share = (pointer - divider.pair_start) / divider.pair_extent;
  const float least = divider.first_min / divider.pair_extent;
  const float most = 1.0f - divider.second_min / divider.pair_extent;
  return least <= most ? std::clamp(share, least, most) : share;
}

EditorGroupRectsLayout ComputeEditorGroupRects(const WorkspaceLayout& layout,
                                               const EditorSplitTree& split) {
  util::AddPerformanceCounter(util::PerfCounterId::WorkspaceEditorGroupRectBuilds);
  EditorGroupRectsLayout result;
  result.area = layout.editor_area;
  if (!split.is_split()) {
    result.groups.push_back(
        EditorGroupRects{layout.tab_strip, layout.breadcrumb, layout.editor_surface});
    return result;
  }
  util::AddPerformanceCounter(util::PerfCounterId::WorkspaceEditorGroupRectTreeWalks);

  struct Frame {
    std::uint8_t node = 0;
    SDL_FRect rect{};
  };
  PaneMinimums minimums{};
  FillPaneMinimums(split, split.root(), minimums);
  util::InlineVector<Frame, EditorSplitTree::kMaxNodes> stack;
  stack.push_back(Frame{split.root(), layout.editor_area});
  while (!stack.empty()) {
    const Frame frame = stack.back();
    stack.pop_back();
    const EditorSplitTree::Node& node = split.node(frame.node);
    if (node.leaf()) {
      if (result.groups.size() < result.groups.capacity()) {
        result.groups.push_back(ChromeForRegion(layout, frame.rect));
      }
      continue;
    }

    const bool vertical = node.orientation == EditorSplitOrientation::Vertical;
    const std::size_t count = node.children.size();
    const float span = vertical ? frame.rect.w : frame.rect.h;
    const float divider = std::min(kEditorSplitDividerThickness,
                                   std::max(0.0f, span) / static_cast<float>(count - 1));
    const float avail = std::max(0.0f, span - divider * static_cast<float>(count - 1));
    util::InlineVector<float, kMaxEditorGroups> extents;
    float remaining = avail;
    for (std::size_t i = 0; i < count; ++i) {
      const float extent = i + 1 == count
                               ? remaining
                               : std::clamp(std::floor(avail * node.weights[i]), 0.0f, remaining);
      extents.push_back(extent);
      remaining = std::max(0.0f, remaining - extent);
    }
    util::InlineVector<float, kMaxEditorGroups> child_minimums;
    for (const std::uint8_t child : node.children) {
      child_minimums.push_back(vertical ? minimums[child].width : minimums[child].height);
    }
    GiveEachChildItsMinimum({extents.data(), extents.size()}, {child_minimums.data(), child_minimums.size()}, avail);

    float cursor = vertical ? frame.rect.x : frame.rect.y;
    util::InlineVector<Frame, kMaxEditorGroups> children;
    for (std::size_t i = 0; i < count; ++i) {
      const SDL_FRect child = vertical
                                  ? MakeRect(cursor, frame.rect.y, extents[i], frame.rect.h)
                                  : MakeRect(frame.rect.x, cursor, frame.rect.w, extents[i]);
      children.push_back(Frame{node.children[i], child});
      cursor += extents[i];
      if (i + 1 < count && result.dividers.size() < result.dividers.capacity()) {
        result.dividers.push_back(EditorSplitDividerRect{
            .rect = vertical ? MakeRect(cursor, frame.rect.y, divider, frame.rect.h)
                             : MakeRect(frame.rect.x, cursor, frame.rect.w, divider),
            .node = frame.node,
            .boundary = static_cast<std::uint8_t>(i),
            .vertical = vertical,
            .pair_start = cursor - extents[i],
            .pair_extent = extents[i] + extents[i + 1],
            .first_min = child_minimums[i],
            .second_min = child_minimums[i + 1],
        });
        cursor += divider;
      }
    }
    for (std::size_t i = children.size(); i > 0; --i) {
      stack.push_back(children[i - 1]);
    }
  }
  return result;
}

std::size_t AdjacentEditorGroup(const EditorGroupRectsLayout& rects,
                                std::size_t from,
                                EditorGroupDirection direction) {
  if (from >= rects.groups.size() || rects.groups.size() < 2) {
    return kNoEditorGroup;
  }
  constexpr float kEdgeSlack = kEditorSplitDividerThickness + 1.0f;
  const SDL_FRect& self = rects.groups[from].editor_surface;
  const bool horizontal =
      direction == EditorGroupDirection::Left || direction == EditorGroupDirection::Right;

  std::size_t best = kNoEditorGroup;
  float best_gap = 0.0f;
  float best_overlap = 0.0f;
  for (std::size_t i = 0; i < rects.groups.size(); ++i) {
    if (i == from) {
      continue;
    }
    const SDL_FRect& other = rects.groups[i].editor_surface;
    if (other.w <= 0.0f || other.h <= 0.0f) {
      continue;
    }
    float gap = 0.0f;
    switch (direction) {
      case EditorGroupDirection::Left:
        gap = self.x - (other.x + other.w);
        break;
      case EditorGroupDirection::Right:
        gap = other.x - (self.x + self.w);
        break;
      case EditorGroupDirection::Up:
        gap = self.y - (other.y + other.h);
        break;
      case EditorGroupDirection::Down:
        gap = other.y - (self.y + self.h);
        break;
    }
    if (gap < -kEdgeSlack) {
      continue;
    }
    const float overlap =
        horizontal ? std::max(0.0f, std::min(self.y + self.h, other.y + other.h) -
                                        std::max(self.y, other.y))
                   : std::max(0.0f, std::min(self.x + self.w, other.x + other.w) -
                                        std::max(self.x, other.x));
    if (overlap <= 0.0f) {
      continue;
    }
    if (best == kNoEditorGroup || gap < best_gap - kEdgeSlack ||
        (gap < best_gap + kEdgeSlack && overlap > best_overlap)) {
      best = i;
      best_gap = gap;
      best_overlap = overlap;
    }
  }
  return best;
}

std::optional<SDL_FRect> UnionOptionalRects(std::optional<SDL_FRect> lhs,
                                            const SDL_FRect& rhs) {
  if (!lhs.has_value()) {
    return rhs;
  }
  const float x = std::min(lhs->x, rhs.x);
  const float y = std::min(lhs->y, rhs.y);
  const float right = std::max(lhs->x + lhs->w, rhs.x + rhs.w);
  const float bottom = std::max(lhs->y + lhs->h, rhs.y + rhs.h);
  return MakeRect(x, y, right - x, bottom - y);
}

namespace {
constexpr float kSideSurfaceMinWidth = 120.0f;
constexpr float kSidebarMinWidth = kSideSurfaceMinWidth + ui::kRailWidth;
}

float ClampSidebarWidth(float width, float window_width, float editor_area_min_width) {
  const float viable_min_width = kSidebarMinWidth;
  const float max_width = std::max(viable_min_width, window_width - editor_area_min_width - kDivider);
  return std::clamp(width, viable_min_width, max_width);
}

namespace {

float RightPaneAvailableWidth(float window_width, float sidebar_width, float editor_area_min_width) {
  const float sidebar_reserve = sidebar_width > 0.0f ? sidebar_width + kDivider : 0.0f;
  return window_width - sidebar_reserve - editor_area_min_width - kDivider;
}

}

bool RightPaneFits(float window_width, float sidebar_width, float editor_area_min_width) {
  return RightPaneAvailableWidth(window_width, sidebar_width, editor_area_min_width) >= kSideSurfaceMinWidth;
}

float ClampRightPaneWidth(float width, float window_width, float sidebar_width, float editor_area_min_width) {
  const float viable_min_width = kSideSurfaceMinWidth;
  const float available = RightPaneAvailableWidth(window_width, sidebar_width, editor_area_min_width);
  const float max_width =
      std::min(kWorkspaceMaxRightPaneWidth, std::max(viable_min_width, available));
  return std::clamp(width, viable_min_width, max_width);
}

float ClampBottomPanelHeight(float height, float window_height, float editor_area_min_height) {
  const float content_height =
      std::max(0.0f, window_height - ui::kHeaderHeight - ui::kTabStripHeight - ui::kTabStripHeight);
  const float viable_min_height = ui::kHeaderHeight + kScrollbarThickness + 14.0f;
  const float min_height = std::min(viable_min_height, content_height);
  const float max_height = std::max(min_height, content_height - editor_area_min_height);
  return std::clamp(height, min_height, max_height);
}

int BottomPanelVisibleRowsForHeight(float panel_height, float line_height) {
  const float available_height = panel_height - ui::kHeaderHeight - 18.0f;
  if (line_height <= 0.0f) {
    return 1;
  }
  return std::max(1, static_cast<int>(available_height / line_height));
}

int TailScrollRowForContent(std::size_t line_count, int visible_rows) {
  return std::max(0, static_cast<int>(line_count) - visible_rows);
}

int ClampScrollRowToContent(int scroll_row, std::size_t line_count, int visible_rows) {
  return std::clamp(scroll_row, 0, TailScrollRowForContent(line_count, visible_rows));
}

SDL_FRect SidebarRailEdge(const WorkspaceLayout& layout) {
  return MakeRect(layout.sidebar_rail.x + layout.sidebar_rail.w, layout.sidebar_rail.y, kDivider, layout.sidebar_rail.h);
}

std::optional<SDL_FRect> FloatingSidebarPanelRect(const WorkspaceLayout& layout) {
  if (!layout.sidebar_floats || layout.sidebar.w <= 0.0f) {
    return std::nullopt;
  }
  return MakeRect(layout.sidebar.x, layout.sidebar.y, layout.sidebar.w + kDivider,
                  layout.sidebar.h + layout.sidebar_dock.h);
}

bool OverFloatingSidebarPanel(const WorkspaceLayout& layout, float x, float y) {
  const std::optional<SDL_FRect> floating = FloatingSidebarPanelRect(layout);
  return floating.has_value() && Contains(*floating, x, y);
}

SDL_FRect SidebarResizeHandleRect(const WorkspaceLayout& layout) {
  if (layout.sidebar.w <= 0.0f || layout.sidebar.h <= 0.0f) {
    return MakeRect(0.0f, 0.0f, 0.0f, 0.0f);
  }
  const float top = std::max(layout.sidebar.y, layout.content.y);
  const float bottom = layout.sidebar.y + layout.sidebar.h + layout.sidebar_dock.h;
  if (bottom <= top) {
    return MakeRect(0.0f, 0.0f, 0.0f, 0.0f);
  }
  return MakeRect(layout.sidebar.x + layout.sidebar.w - kResizeHandleThickness * 0.5f, top,
                  kResizeHandleThickness + kDivider, bottom - top);
}

SDL_FRect BottomPanelResizeHandleRect(const WorkspaceLayout& layout) {
  if (layout.bottom_panel.w <= 0.0f || layout.bottom_panel.h <= 0.0f || layout.panel_maximized) {
    return MakeRect(0.0f, 0.0f, 0.0f, 0.0f);
  }
  return MakeRect(layout.bottom_panel.x,
                  layout.bottom_panel.y - kResizeHandleThickness * 0.5f, layout.bottom_panel.w,
                  kResizeHandleThickness + kDivider);
}

SDL_FRect RightPaneResizeHandleRect(const WorkspaceLayout& layout) {
  if (layout.right_pane.w <= 0.0f || layout.right_pane.h <= 0.0f) {
    return MakeRect(0.0f, 0.0f, 0.0f, 0.0f);
  }
  const float top = std::max(layout.right_pane.y, layout.content.y);
  const float bottom = layout.right_pane.y + layout.right_pane.h;
  if (bottom <= top) {
    return MakeRect(0.0f, 0.0f, 0.0f, 0.0f);
  }
  return MakeRect(layout.right_pane.x - kResizeHandleThickness * 0.5f - kDivider, top,
                  kResizeHandleThickness + kDivider, bottom - top);
}

SDL_FRect SidebarResizeCursorRect(const WorkspaceLayout& layout) {
  const SDL_FRect visual = SidebarResizeHandleRect(layout);
  if (visual.w <= 0.0f || visual.h <= 0.0f) {
    return visual;
  }
  return MakeRect(visual.x - kWorkspaceResizeHandleCursorInflate, visual.y,
                  visual.w + kWorkspaceResizeHandleCursorInflate * 2.0f, visual.h);
}

SDL_FRect BottomPanelResizeCursorRect(const WorkspaceLayout& layout) {
  const SDL_FRect visual = BottomPanelResizeHandleRect(layout);
  if (visual.w <= 0.0f || visual.h <= 0.0f) {
    return visual;
  }
  return MakeRect(visual.x, visual.y - kWorkspaceResizeHandleCursorInflate, visual.w,
                  visual.h + kWorkspaceResizeHandleCursorInflate * 2.0f);
}

SDL_FRect RightPaneResizeCursorRect(const WorkspaceLayout& layout) {
  const SDL_FRect visual = RightPaneResizeHandleRect(layout);
  if (visual.w <= 0.0f || visual.h <= 0.0f) {
    return visual;
  }
  return MakeRect(visual.x - kWorkspaceResizeHandleCursorInflate, visual.y,
                  visual.w + kWorkspaceResizeHandleCursorInflate * 2.0f, visual.h);
}

SDL_FRect SidebarResizeHitRect(const WorkspaceLayout& layout) {
  return SidebarResizeCursorRect(layout);
}

SDL_FRect RightPaneResizeHitRect(const WorkspaceLayout& layout) {
  return RightPaneResizeCursorRect(layout);
}

SDL_FRect BottomPanelResizeHitRect(const WorkspaceLayout& layout) {
  return BottomPanelResizeCursorRect(layout);
}

SDL_FRect WindowControlButtonHitRect(const SDL_FRect& button_rect) {
  if (button_rect.w <= 0.0f || button_rect.h <= 0.0f) {
    return button_rect;
  }
  return MakeRect(button_rect.x - kWorkspaceWindowControlButtonHitInflate,
                  button_rect.y - kWorkspaceWindowControlButtonHitInflate,
                  button_rect.w + kWorkspaceWindowControlButtonHitInflate * 2.0f,
                  button_rect.h + kWorkspaceWindowControlButtonHitInflate * 2.0f);
}

SDL_FRect VerticalScrollbarHitRect(const ScrollbarGeometry& geometry) {
  if (geometry.track.w <= 0.0f || geometry.track.h <= 0.0f) {
    return geometry.track;
  }
  return MakeRect(geometry.track.x - kWorkspaceScrollbarHitInflate, geometry.track.y,
                  geometry.track.w + kWorkspaceScrollbarHitInflate * 2.0f, geometry.track.h);
}

SDL_FRect TabCloseHitRect(const SDL_FRect& close_visual_rect, const SDL_FRect& tab_rect) {
  if (close_visual_rect.w <= 0.0f || close_visual_rect.h <= 0.0f) {
    return close_visual_rect;
  }
  const float inflate = kWorkspaceTabCloseHitInflate;
  const float left = std::max(tab_rect.x, close_visual_rect.x - inflate);
  const float top = std::max(tab_rect.y, close_visual_rect.y - inflate);
  const float right = std::min(tab_rect.x + tab_rect.w, close_visual_rect.x + close_visual_rect.w + inflate);
  const float bottom = std::min(tab_rect.y + tab_rect.h, close_visual_rect.y + close_visual_rect.h + inflate);
  return MakeRect(left, top, std::max(0.0f, right - left), std::max(0.0f, bottom - top));
}

SDL_FRect EmptyTabStripPlaceholderRect(const SDL_FRect& tab_strip) {
  return MakeRect(tab_strip.x, tab_strip.y + 2.0f, 220.0f, std::max(22.0f, tab_strip.h - 2.0f));
}

std::optional<std::size_t> BottomPanelLineIndexAtY(float text_y,
                                                   float line_height,
                                                   int visible_rows,
                                                   int vertical_scroll,
                                                   float y,
                                                   std::size_t line_count) {
  if (y < text_y || line_height <= 0.0f) {
    return std::nullopt;
  }
  const int row = static_cast<int>(std::floor((y - text_y) / line_height));
  if (row < 0 || row >= visible_rows) {
    return std::nullopt;
  }
  const int absolute_index = vertical_scroll + row;
  if (absolute_index < 0 || absolute_index >= static_cast<int>(line_count)) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(absolute_index);
}

SDL_FRect ComputeMenuOverflowPopupRect(const SDL_FRect& chevron_rect, std::size_t item_count) {
  const float resolved_count = std::max<std::size_t>(1, item_count);
  const float height = 8.0f + kWorkspaceMenuPopupItemHeight * static_cast<float>(resolved_count);
  const float width = std::max(160.0f, chevron_rect.w + 132.0f);
  return MakeRect(chevron_rect.x + chevron_rect.w - width, chevron_rect.y + chevron_rect.h, width,
                  height);
}

SDL_FRect MenuOverflowPopupRowRect(const SDL_FRect& popup, std::size_t index) {
  return MakeRect(popup.x + 4.0f,
                  popup.y + 4.0f + static_cast<float>(index) * kWorkspaceMenuPopupItemHeight,
                  popup.w - 8.0f, kWorkspaceMenuPopupItemHeight);
}

std::optional<std::size_t> MenuOverflowPopupRowAt(const SDL_FRect& popup,
                                                  std::size_t item_count,
                                                  float x,
                                                  float y) {
  if (item_count == 0 || x < popup.x || x > popup.x + popup.w) {
    return std::nullopt;
  }
  const float offset = y - popup.y - 4.0f;
  if (offset < 0.0f) {
    return std::nullopt;
  }
  const auto row = static_cast<std::size_t>(std::floor(offset / kWorkspaceMenuPopupItemHeight));
  if (row >= item_count) {
    return std::nullopt;
  }
  return row;
}

LayoutMode ResolveLayoutMode(float window_width, const LayoutModeInputs& inputs) {
  if (inputs.user_override == LayoutModeInputs::Override::Regular) {
    return LayoutMode::Regular;
  }
  if (inputs.user_override == LayoutModeInputs::Override::Compact) {
    return LayoutMode::Compact;
  }
  const float upper = inputs.compact_breakpoint_px + kWorkspaceLayoutCompactHysteresis;
  const float lower = inputs.compact_breakpoint_px - kWorkspaceLayoutCompactHysteresis;
  if (inputs.previous_mode == LayoutMode::Compact) {
    return window_width >= upper ? LayoutMode::Regular : LayoutMode::Compact;
  }
  return window_width <= lower ? LayoutMode::Compact : LayoutMode::Regular;
}

SDL_FRect BottomPanelHeaderRect(const WorkspaceLayout& layout) {
  return MakeRect(layout.bottom_panel.x, layout.bottom_panel.y, layout.bottom_panel.w,
                  std::min(ui::kHeaderHeight, layout.bottom_panel.h));
}

SDL_FRect BottomPanelContentRect(const WorkspaceLayout& layout) {
  return MakeRect(layout.bottom_panel.x, layout.bottom_panel.y + ui::kHeaderHeight,
                  layout.bottom_panel.w,
                  std::max(0.0f, layout.bottom_panel.h - ui::kHeaderHeight));
}

SDL_FRect ComputeDirtyPromptRect(const SDL_FRect& full) {
  const float width = std::min(kDirtyPromptWidth, full.w - 32.0f);
  const float height = std::min(kDirtyPromptHeight, full.h - 32.0f);
  return MakeRect(full.x + std::floor((full.w - width) * 0.5f),
                  full.y + std::floor((full.h - height) * 0.5f), width, height);
}

namespace {

constexpr float kDialogFooterPadding = ui::kGapL + ui::kGapM;

template <typename Emit>
void LayOutDialogFooter(const SDL_FRect& dialog, int count, float width, float height, float gap,
                        Emit emit) {
  const float n = static_cast<float>(count);
  const float inner = std::max(0.0f, dialog.w - kDialogFooterPadding * 2.0f);
  const float button_gap = std::min(gap, inner / std::max(1.0f, n * 4.0f));
  const float button_width =
      std::min(width, std::floor(std::max(0.0f, inner - button_gap * (n - 1.0f)) / n));
  const float total_width = button_width * n + button_gap * (n - 1.0f);
  const float start_x = dialog.x + dialog.w - kDialogFooterPadding - total_width;
  const float y = dialog.y + dialog.h - height - kDialogFooterPadding;
  for (int i = 0; i < count; ++i) {
    emit(MakeRect(start_x + static_cast<float>(i) * (button_width + button_gap), y, button_width, height));
  }
}

}

std::array<SDL_FRect, 3> ComputeDirtyPromptButtonRects(const SDL_FRect& dialog) {
  std::array<SDL_FRect, 3> rects{};
  std::size_t next = 0;
  LayOutDialogFooter(dialog, static_cast<int>(rects.size()), kDirtyPromptButtonWidth,
                     kDirtyPromptButtonHeight, kDirtyPromptButtonGap,
                     [&](const SDL_FRect& rect) { rects[next++] = rect; });
  return rects;
}

SDL_FRect ComputeEditorBannerStripRect(const SDL_FRect& editor_surface) {
  if (editor_surface.h < ui::kHeaderHeight) {
    return MakeRect(editor_surface.x, editor_surface.y, 0.0f, 0.0f);
  }
  return MakeRect(editor_surface.x, editor_surface.y, editor_surface.w, ui::kHeaderHeight);
}

EditorBannerButtonLayout ComputeEditorBannerButtonRects(const SDL_FRect& strip,
                                                        std::span<const EditorBannerButton> buttons,
                                                        bool dismissible) {
  constexpr float kButtonHeight = ui::kControlHeight;
  constexpr float kButtonGap = ui::kGapM;
  constexpr float kEdgePad = ui::kGapL;
  constexpr float kDismissSize = 18.0f;
  const float y = strip.y + (strip.h - kButtonHeight) * 0.5f;

  EditorBannerButtonLayout layout;
  if (strip.w <= 0.0f || strip.h <= 0.0f) {
    layout.dismiss = MakeRect(strip.x, strip.y, 0.0f, 0.0f);
    return layout;
  }
  const std::span<const EditorBannerButton> wanted =
      buttons.first(std::min(buttons.size(), kMaxEditorBannerButtons));
  const float dismiss_size = std::min(kDismissSize, strip.w);
  const float dismiss_pad = std::clamp(strip.w - dismiss_size, 0.0f, kEdgePad);
  layout.dismiss = dismissible ? MakeRect(strip.x + strip.w - dismiss_pad - dismiss_size,
                                          strip.y + (strip.h - dismiss_size) * 0.5f, dismiss_size, dismiss_size)
                               : MakeRect(strip.x + strip.w - dismiss_pad + kButtonGap, strip.y, 0.0f, 0.0f);
  const float min_x = strip.x + kEdgePad;
  std::size_t fit = 0;
  float x = layout.dismiss.x;
  for (std::size_t i = wanted.size(); i-- > 0;) {
    x -= kButtonGap + wanted[i].width;
    if (x < min_x) {
      break;
    }
    ++fit;
  }
  layout.buttons = wanted.last(fit);
  x = layout.dismiss.x;
  for (std::size_t i = layout.buttons.size(); i-- > 0;) {
    x -= kButtonGap + layout.buttons[i].width;
    layout.rects[i] = MakeRect(x, y, layout.buttons[i].width, kButtonHeight);
  }
  return layout;
}

PromptSurfaceGeometry CenteredPromptGeometry(const SDL_FRect& full, int button_count) {
  PromptSurfaceGeometry geometry;
  const float width = std::min(kPromptSurfaceWidth, full.w - 32.0f);
  const float height = std::min(kPromptSurfaceHeight, full.h - 32.0f);
  geometry.dialog = MakeRect(full.x + std::floor((full.w - width) * 0.5f),
                             full.y + std::floor((full.h - height) * 0.5f), width, height);
  geometry.input =
      MakeRect(geometry.dialog.x + 16.0f, geometry.dialog.y + 98.0f, geometry.dialog.w - 32.0f, kPromptSurfaceInputHeight);
  const int resolved_count = std::max(1, button_count);
  geometry.buttons.reserve(static_cast<std::size_t>(resolved_count));
  LayOutDialogFooter(geometry.dialog, resolved_count, kPromptSurfaceButtonWidth, kPromptSurfaceButtonHeight,
                     kPromptSurfaceButtonGap, [&](const SDL_FRect& rect) { geometry.buttons.push_back(rect); });
  return geometry;
}

PromptSurfaceGeometry InPlacePromptGeometry(const SDL_FRect& symbol, float input_text_width, float reach_text_width,
                                            const SDL_FRect& bounds) {
  PromptSurfaceGeometry geometry;
  geometry.in_place = true;
  const float width = std::min(
      bounds.w, std::ceil(std::max({symbol.w, input_text_width, reach_text_width, ui::kPickerMinWidth * 0.25f}) +
                          2.0f * ui::kGapM));
  const float x = std::clamp(symbol.x - ui::kGapM, bounds.x, std::max(bounds.x, bounds.x + bounds.w - width));
  geometry.input = MakeRect(x, symbol.y, width, symbol.h);
  geometry.dialog = geometry.input;
  if (reach_text_width > 0.0f) {
    const bool room_below = symbol.y + 2.0f * symbol.h <= bounds.y + bounds.h;
    const SDL_FRect reach = MakeRect(x, room_below ? symbol.y + symbol.h : symbol.y - symbol.h, width, symbol.h);
    geometry.reach = reach;
    geometry.dialog = MakeRect(x, std::min(reach.y, symbol.y), width, 2.0f * symbol.h);
  }
  return geometry;
}

TextGridInteractionLayout ComputeTextGridInteractionLayout(const SDL_FRect& rect,
                                                           float text_x,
                                                           float first_line_y,
                                                           float line_height,
                                                           float char_width,
                                                           std::size_t scroll_line,
                                                           std::size_t line_count,
                                                           std::size_t horizontal_scroll,
                                                           std::size_t visible_rows,
                                                           std::size_t visible_columns) {
  TextGridInteractionLayout layout;
  layout.rect = rect;
  layout.text_x = text_x;
  layout.first_line_y = first_line_y;
  layout.line_height = std::max(1.0f, line_height);
  layout.char_width = std::max(1.0f, char_width);
  layout.line_count = line_count;
  layout.visible_rows = std::max<std::size_t>(1, visible_rows);
  layout.visible_columns = std::max<std::size_t>(1, visible_columns);
  const std::size_t max_scroll_line =
      line_count > layout.visible_rows ? line_count - layout.visible_rows : 0;
  layout.scroll_line = std::min(scroll_line, max_scroll_line);
  layout.horizontal_scroll = horizontal_scroll;
  return layout;
}

std::optional<std::size_t> VisibleTextGridLineAtY(const TextGridInteractionLayout& layout,
                                                  float y) {
  if (layout.line_count == 0 || layout.line_height <= 0.0f || y < layout.first_line_y) {
    return std::nullopt;
  }

  const std::size_t row = static_cast<std::size_t>(
      std::floor((y - layout.first_line_y) / layout.line_height));
  if (row >= layout.visible_rows) {
    return std::nullopt;
  }

  const std::size_t line = layout.scroll_line + row;
  if (line >= layout.line_count) {
    return std::nullopt;
  }
  return line;
}

std::size_t ClampTextGridLineAtY(const TextGridInteractionLayout& layout, float y) {
  if (layout.line_count == 0) {
    return 0;
  }

  const float local_y = std::max(0.0f, y - layout.first_line_y);
  std::size_t row =
      static_cast<std::size_t>(std::floor(local_y / std::max(1.0f, layout.line_height)));
  if (layout.visible_rows > 0) {
    row = std::min(row, layout.visible_rows - 1);
  }
  return std::min(layout.scroll_line + row, layout.line_count - 1);
}

std::size_t TextGridVisualColumnAtX(const TextGridInteractionLayout& layout, float x) {
  const float local_x = std::max(0.0f, x - layout.text_x);
  return layout.horizontal_scroll +
         static_cast<std::size_t>(
             std::max(0L, std::lround(local_x / std::max(1.0f, layout.char_width))));
}

float TextGridCursorX(const TextGridInteractionLayout& layout, std::size_t visual_column) {
  const std::size_t visible_column =
      visual_column > layout.horizontal_scroll ? visual_column - layout.horizontal_scroll : 0;
  return layout.text_x + static_cast<float>(visible_column) * layout.char_width;
}

float TextGridLineY(const TextGridInteractionLayout& layout, std::size_t line_index) {
  const long long relative_line = static_cast<long long>(line_index) -
                                  static_cast<long long>(layout.scroll_line);
  return layout.first_line_y + static_cast<float>(relative_line) * layout.line_height;
}

ScrollSurfaceLayout ComputeScrollSurfaceLayout(const SDL_FRect& area,
                                               std::size_t total_rows,
                                               int visible_rows,
                                               int requested_vertical_scroll,
                                               std::size_t total_columns,
                                               std::size_t visible_columns,
                                               std::size_t requested_horizontal_scroll) {
  ScrollSurfaceLayout layout;
  layout.visible_rows = std::max(1, visible_rows);
  layout.max_vertical_scroll = TailScrollRowForContent(total_rows, layout.visible_rows);
  layout.vertical_scroll =
      ClampScrollRowToContent(requested_vertical_scroll, total_rows, layout.visible_rows);
  layout.visible_columns = std::max<std::size_t>(1, visible_columns);
  layout.max_horizontal_scroll =
      total_columns > layout.visible_columns ? total_columns - layout.visible_columns : 0;
  layout.horizontal_scroll = std::min(requested_horizontal_scroll, layout.max_horizontal_scroll);
  layout.show_vertical = layout.max_vertical_scroll > 0;
  layout.show_horizontal = layout.max_horizontal_scroll > 0;

  const float reserved_width =
      layout.show_vertical ? (kScrollbarThickness + kScrollbarInset) : 0.0f;
  const float reserved_height =
      layout.show_horizontal ? (kScrollbarThickness + kScrollbarInset) : 0.0f;
  layout.content_rect =
      MakeRect(area.x, area.y, std::max(0.0f, area.w - reserved_width),
               std::max(0.0f, area.h - reserved_height));
  layout.vertical_scrollbar = MakeVerticalScrollbarGeometry(
      area, static_cast<float>(total_rows), static_cast<float>(layout.visible_rows),
      static_cast<float>(layout.vertical_scroll), layout.show_horizontal);
  layout.horizontal_scrollbar = MakeHorizontalScrollbarGeometry(
      area, static_cast<float>(total_columns), static_cast<float>(layout.visible_columns),
      static_cast<float>(layout.horizontal_scroll), layout.show_vertical);
  return layout;
}

ScrollableListLayout ComputeScrollableListLayout(const SDL_FRect& container,
                                                 float list_y,
                                                 std::size_t item_count,
                                                 int requested_scroll_row,
                                                 float horizontal_inset,
                                                 float row_step,
                                                 float row_height,
                                                 float list_bottom_padding,
                                                 float scrollbar_bottom_padding,
                                                 bool fractional_visible_units) {
  ScrollableListLayout layout;
  layout.row_x = container.x + horizontal_inset;
  layout.row_y = list_y;
  layout.row_step = row_step;
  layout.row_height = row_height;

  const float available_height =
      std::max(0.0f, container.y + container.h - list_y - list_bottom_padding);
  const float raw_visible_units = row_step > 0.0f ? available_height / row_step : 0.0f;
  layout.visible_units = fractional_visible_units ? raw_visible_units : std::floor(raw_visible_units);
  layout.visible_rows = static_cast<int>(std::floor(layout.visible_units));
  layout.max_scroll = std::max(
      0, static_cast<int>(std::ceil(static_cast<float>(item_count) - layout.visible_units)));
  layout.scroll_row = std::clamp(requested_scroll_row, 0, layout.max_scroll);
  layout.row_width =
      std::max(0.0f, container.w - horizontal_inset * 2.0f -
                         (layout.max_scroll > 0 ? kScrollbarThickness + 6.0f : 0.0f));
  layout.list_rect =
      MakeRect(container.x, list_y, container.w,
               std::max(0.0f, container.y + container.h - list_y - scrollbar_bottom_padding));
  layout.scrollbar =
      MakeVerticalScrollbarGeometry(layout.list_rect, static_cast<float>(item_count),
                                    layout.visible_units, static_cast<float>(layout.scroll_row));
  return layout;
}

int RevealedScrollRow(int scroll_row, int visible_rows, int selected_index) {
  if (selected_index < 0) {
    return scroll_row;
  }
  if (selected_index < scroll_row) {
    return selected_index;
  }
  if (selected_index >= scroll_row + visible_rows) {
    return selected_index - visible_rows + 1;
  }
  return scroll_row;
}

int RevealScrollableListIndex(const ScrollableListLayout& layout, int selected_index) {
  if (layout.wrap != nullptr && selected_index >= 0 &&
      static_cast<std::size_t>(selected_index) + 1 < layout.wrap->item_first_line.size()) {
    const auto& starts = layout.wrap->item_first_line;
    const int first = static_cast<int>(starts[static_cast<std::size_t>(selected_index)]);
    const int last = static_cast<int>(starts[static_cast<std::size_t>(selected_index) + 1]) - 1;
    int scroll_row = layout.scroll_row;
    if (last >= scroll_row + layout.visible_rows) {
      scroll_row = last - layout.visible_rows + 1;
    }
    scroll_row = std::min(scroll_row, first);
    return std::clamp(scroll_row, 0, layout.max_scroll);
  }
  return std::clamp(RevealedScrollRow(layout.scroll_row, layout.visible_rows, selected_index), 0,
                    layout.max_scroll);
}

int ScrollableListIndexAtTop(const ScrollableListLayout& layout, int index) {
  const bool wrapped = layout.wrap != nullptr && index >= 0 &&
                       static_cast<std::size_t>(index) < layout.wrap->item_first_line.size();
  const int first = wrapped ? static_cast<int>(layout.wrap->item_first_line[static_cast<std::size_t>(index)]) : index;
  return std::clamp(first, 0, layout.max_scroll);
}

namespace {

std::size_t WrappedItemOfLine(const ScrollableListWrap& wrap, std::size_t line) {
  const auto& starts = wrap.item_first_line;
  const auto after = std::upper_bound(starts.begin(), starts.end(), static_cast<std::uint32_t>(line));
  return static_cast<std::size_t>(after - starts.begin()) - 1;
}

}

std::optional<int> ScrollableListIndexAtY(const ScrollableListLayout& layout, float y) {
  if (layout.row_step <= 0.0f || y < layout.row_y ||
      y >= layout.row_y + static_cast<float>(layout.visible_rows) * layout.row_step) {
    return std::nullopt;
  }

  const int row = static_cast<int>(std::floor((y - layout.row_y) / layout.row_step));
  return layout.scroll_row + row;
}

SDL_FRect ScrollableListRowRect(const ScrollableListLayout& layout, int visible_row) {
  return MakeRect(layout.row_x, layout.row_y + static_cast<float>(visible_row) * layout.row_step,
                  layout.row_width, layout.row_height);
}

std::optional<std::size_t> ScrollableListItemAtY(const ScrollableListLayout& layout, float y,
                                                 std::size_t item_count) {
  const std::optional<int> index = ScrollableListIndexAtY(layout, y);
  if (!index.has_value() || *index < 0 || static_cast<std::size_t>(*index) >= ScrollableListUnitCount(layout, item_count)) {
    return std::nullopt;
  }
  const std::size_t item =
      layout.wrap != nullptr ? WrappedItemOfLine(*layout.wrap, static_cast<std::size_t>(*index))
                             : static_cast<std::size_t>(*index);
  return item < item_count ? std::optional<std::size_t>(item) : std::nullopt;
}

std::optional<std::size_t> ScrollableListItemAt(const ScrollableListLayout& layout, float x,
                                                float y, std::size_t item_count) {
  const std::optional<std::size_t> index = ScrollableListItemAtY(layout, y, item_count);
  if (!index.has_value() || !Contains(ScrollableListItemRect(layout, *index), x, y)) {
    return std::nullopt;
  }
  return index;
}

SDL_FRect ScrollableListItemRect(const ScrollableListLayout& layout, std::size_t item_index) {
  if (layout.wrap == nullptr || item_index + 1 >= layout.wrap->item_first_line.size()) {
    return ScrollableListRowRect(layout, static_cast<int>(item_index) - layout.scroll_row);
  }
  const auto& starts = layout.wrap->item_first_line;
  const int first = std::max(static_cast<int>(starts[item_index]), layout.scroll_row);
  const int end = std::min(static_cast<int>(starts[item_index + 1]), layout.scroll_row + layout.visible_rows);
  if (end <= first) {
    return MakeRect(layout.row_x, layout.row_y, layout.row_width, 0.0f);
  }
  const SDL_FRect top = ScrollableListRowRect(layout, first - layout.scroll_row);
  return MakeRect(top.x, top.y, top.w,
                  static_cast<float>(end - first - 1) * layout.row_step + layout.row_height);
}

std::size_t ScrollableListUnitCount(const ScrollableListLayout& layout, std::size_t item_count) {
  return layout.wrap != nullptr ? layout.wrap->lines.size() : item_count;
}

std::pair<std::size_t, std::size_t> ScrollableListVisibleItems(const ScrollableListLayout& layout,
                                                               std::size_t item_count) {
  const std::size_t first_line = static_cast<std::size_t>(std::max(0, layout.scroll_row));
  const std::size_t end_line =
      std::min(ScrollableListUnitCount(layout, item_count),
               first_line + static_cast<std::size_t>(std::max(0, layout.visible_rows)));
  if (end_line <= first_line) {
    return {0, 0};
  }
  if (layout.wrap == nullptr) {
    return {first_line, end_line};
  }
  return {WrappedItemOfLine(*layout.wrap, first_line),
          std::min(item_count, WrappedItemOfLine(*layout.wrap, end_line - 1) + 1)};
}

std::optional<SDL_FRect> ComputeScrollbarThumb(const SDL_FRect& track,
                                               float total_units,
                                               float visible_units,
                                               float scroll_units,
                                               bool vertical) {
  if (track.w <= 0.0f || track.h <= 0.0f || total_units <= visible_units ||
      visible_units <= 0.0f) {
    return std::nullopt;
  }

  const float track_length = vertical ? track.h : track.w;
  if (track_length <= 0.0f) {
    return std::nullopt;
  }

  const float max_scroll = std::max(0.0f, total_units - visible_units);
  const float clamped_scroll = std::clamp(scroll_units, 0.0f, max_scroll);
  const float thumb_length =
      std::min(track_length,
               std::max(kScrollbarMinThumbLength, track_length * (visible_units / total_units)));
  const float travel = std::max(0.0f, track_length - thumb_length);
  const float offset =
      (travel <= 0.0f || max_scroll <= 0.0f) ? 0.0f : (clamped_scroll / max_scroll) * travel;

  if (vertical) {
    return MakeRect(track.x, track.y + offset, track.w, thumb_length);
  }
  return MakeRect(track.x + offset, track.y, thumb_length, track.h);
}

std::optional<ScrollbarGeometry> MakeVerticalScrollbarGeometry(const SDL_FRect& area,
                                                              float total_units,
                                                              float visible_units,
                                                              float scroll_units,
                                                              bool reserve_horizontal) {
  if (area.w < kScrollbarThickness + kScrollbarInset) {
    return std::nullopt;
  }
  const SDL_FRect track = MakeRect(
      area.x + area.w - kScrollbarThickness - kScrollbarInset, area.y + kScrollbarInset,
      kScrollbarThickness,
      std::max(0.0f, area.h - kScrollbarInset * 2.0f -
                           (reserve_horizontal ? kScrollbarThickness + kScrollbarInset : 0.0f)));
  const auto thumb = ComputeScrollbarThumb(track, total_units, visible_units, scroll_units, true);
  if (!thumb.has_value()) {
    return std::nullopt;
  }
  return ScrollbarGeometry{
      .track = track,
      .thumb = *thumb,
      .total_units = total_units,
      .visible_units = visible_units,
      .scroll_units = scroll_units,
      .vertical = true,
  };
}

std::optional<ScrollbarGeometry> MakeHorizontalScrollbarGeometry(const SDL_FRect& area,
                                                                float total_units,
                                                                float visible_units,
                                                                float scroll_units,
                                                                bool reserve_vertical) {
  if (area.h < kScrollbarThickness + kScrollbarInset) {
    return std::nullopt;
  }
  const SDL_FRect track = MakeRect(
      area.x + kScrollbarInset, area.y + area.h - kScrollbarThickness - kScrollbarInset,
      std::max(0.0f, area.w - kScrollbarInset * 2.0f -
                           (reserve_vertical ? kScrollbarThickness + kScrollbarInset : 0.0f)),
      kScrollbarThickness);
  const auto thumb = ComputeScrollbarThumb(track, total_units, visible_units, scroll_units, false);
  if (!thumb.has_value()) {
    return std::nullopt;
  }
  return ScrollbarGeometry{
      .track = track,
      .thumb = *thumb,
      .total_units = total_units,
      .visible_units = visible_units,
      .scroll_units = scroll_units,
      .vertical = false,
  };
}

float ScrollbarGrabOffset(const ScrollbarGeometry& geometry,
                          float pointer_coordinate,
                          bool vertical) {
  const SDL_FRect& thumb = geometry.thumb;
  const bool on_thumb = vertical
                            ? pointer_coordinate >= thumb.y && pointer_coordinate < thumb.y + thumb.h
                            : pointer_coordinate >= thumb.x && pointer_coordinate < thumb.x + thumb.w;
  if (on_thumb) {
    return pointer_coordinate - (vertical ? thumb.y : thumb.x);
  }
  return (vertical ? thumb.h : thumb.w) * 0.5f;
}

float ScrollUnitsForPointer(const ScrollbarGeometry& geometry,
                            float pointer_coordinate,
                            float grab_offset) {
  const float track_start = geometry.vertical ? geometry.track.y : geometry.track.x;
  const float track_length = geometry.vertical ? geometry.track.h : geometry.track.w;
  const float thumb_length = geometry.vertical ? geometry.thumb.h : geometry.thumb.w;
  const float max_scroll = std::max(0.0f, geometry.total_units - geometry.visible_units);
  const float travel = std::max(0.0f, track_length - thumb_length);
  if (travel <= 0.0f || max_scroll <= 0.0f) {
    return 0.0f;
  }

  const float thumb_start = std::clamp(pointer_coordinate - grab_offset, track_start,
                                       track_start + travel);
  return ((thumb_start - track_start) / travel) * max_scroll;
}

void BuildCompareScrollbarRunsInto(const compare::ComparePresentationModel& presentation,
                                   const compare::CompareModel& model,
                                   std::vector<CompareScrollbarRun>& runs) {
  runs.clear();
  if (presentation.rows.empty() || model.rows.empty()) {
    return;
  }

  auto push_run = [&](int start_row, int end_row, compare::CompareRowKind kind, bool layout_only,
                      bool moved) {
    if (kind == compare::CompareRowKind::Unchanged || start_row < 0 || end_row <= start_row) {
      return;
    }
    runs.push_back(CompareScrollbarRun{.kind = kind,
                                       .layout_only = layout_only,
                                       .moved = moved,
                                       .start_row = start_row,
                                       .end_row = end_row});
  };

  int run_start = -1;
  compare::CompareRowKind run_kind = compare::CompareRowKind::Unchanged;
  bool run_layout_only = false;
  bool run_moved = false;
  const auto close_run = [&](std::size_t end) {
    push_run(run_start, static_cast<int>(end), run_kind, run_layout_only, run_moved);
    run_start = -1;
    run_kind = compare::CompareRowKind::Unchanged;
  };
  for (std::size_t i = 0; i < presentation.rows.size(); ++i) {
    const compare::ComparePresentationRow& presentation_row = presentation.rows[i];
    if (presentation_row.kind != compare::ComparePresentationRowKind::Model ||
        presentation_row.model_row_index >= model.rows.size()) {
      close_run(i);
      continue;
    }

    const compare::CompareRow& row = model.rows[presentation_row.model_row_index];
    if (row.kind == compare::CompareRowKind::Unchanged) {
      close_run(i);
      continue;
    }

    const bool layout_only = compare::CompareRowIsLayoutOnly(row);
    const bool moved = row.left_moved || row.right_moved;
    if (run_start >= 0 && row.kind == run_kind && layout_only == run_layout_only &&
        moved == run_moved) {
      continue;
    }

    close_run(i);
    run_start = static_cast<int>(i);
    run_kind = row.kind;
    run_layout_only = layout_only;
    run_moved = moved;
  }
  close_run(presentation.rows.size());
}

namespace {
struct OverlaySurfaceParams {
  float width_frac;
  float height_frac;
  float vertical_frac;
  float min_width;
  float min_height;
};

SDL_FRect ComputeOverlaySurfaceRectImpl(const SDL_FRect& editor_area,
                                        const OverlaySurfaceParams& params,
                                        const SDL_FRect& bounds) {
  const float overlay_width =
      std::clamp(editor_area.w * params.width_frac, kOverlayMinWidth, kOverlayMaxWidth);
  const float overlay_height =
      std::clamp(editor_area.h * params.height_frac, kOverlayMinHeight, kOverlayMaxHeight);
  const float final_width =
      std::min(overlay_width, std::max(params.min_width, editor_area.w - 56.0f));
  const float final_height =
      std::min(overlay_height, std::max(params.min_height, editor_area.h - 48.0f));
  constexpr float kWindowMargin = ui::kGapM;
  const float max_width = std::max(0.0f, bounds.w - 2.0f * kWindowMargin);
  const float max_height = std::max(0.0f, bounds.h - 2.0f * kWindowMargin);
  const float width = std::min(final_width, max_width);
  const float height = std::min(final_height, max_height);
  const float x = std::clamp(editor_area.x + (editor_area.w - width) * 0.5f, bounds.x + kWindowMargin,
                             std::max(bounds.x + kWindowMargin, bounds.x + bounds.w - kWindowMargin - width));
  const float y = std::clamp(editor_area.y + (editor_area.h - height) * params.vertical_frac,
                             bounds.y + kWindowMargin,
                             std::max(bounds.y + kWindowMargin, bounds.y + bounds.h - kWindowMargin - height));
  return MakeRect(x, y, width, height);
}
}

SDL_FRect ComputeHelpAboutSurfaceRect(const SDL_FRect& editor_area, const SDL_FRect& bounds) {
  return ComputeOverlaySurfaceRectImpl(editor_area, {0.72f, 0.66f, 0.14f, 420.0f, 220.0f}, bounds);
}

namespace {
constexpr float kFindWidgetMargin = ui::kGapL;
constexpr float kFindWidgetPad = ui::kGapM;
constexpr float kFindWidgetControlInset = (ui::kHeaderHeight - ui::kControlHeight) / 2.0f;
constexpr float kFindWidgetButton = 22.0f;
constexpr float kFindWidgetButtonGap = ui::kGapS;
constexpr float kFindWidgetCountWidth = 56.0f;
constexpr float kFindWidgetReplaceButtonWidth = 70.0f;
constexpr float kFindWidgetReplaceAllWidth = 40.0f;
constexpr float kFindWidgetMinWidth = 280.0f;
constexpr float kFindWidgetMaxWidth = 460.0f;

constexpr float kDebugToolbarMargin = ui::kGapL;
constexpr float kDebugToolbarPad = ui::kGapM;
constexpr float kDebugToolbarButton = 26.0f;
constexpr float kDebugToolbarButtonGap = ui::kGapS;
constexpr float kDebugToolbarStackGap = ui::kGapM;
}

SDL_FRect ComputeFindWidgetRect(const SDL_FRect& editor_area,
                                bool replace_mode,
                                std::optional<SDL_FRect> bounds) {
  const float available =
      std::max(kFindWidgetMinWidth, editor_area.w - 2.0f * kFindWidgetMargin);
  const float width = std::min({kFindWidgetMaxWidth, available, std::max(0.0f, editor_area.w)});
  const float rows = replace_mode ? 2.0f : 1.0f;
  const float height = rows * ui::kHeaderHeight;
  const float x =
      std::max(editor_area.x, editor_area.x + editor_area.w - width - kFindWidgetMargin);
  const SDL_FRect limit = bounds.value_or(editor_area);
  const float y = std::max(
      limit.y, std::min(editor_area.y + kFindWidgetMargin, editor_area.y + editor_area.h - height));
  return MakeRect(std::floor(x), std::floor(y), std::floor(width), std::floor(height));
}

FindWidgetLayout ComputeTerminalFindWidgetLayout(const SDL_FRect& terminal_body,
                                                 const WorkspaceLayout& layout) {
  const SDL_FRect panel_body = BottomPanelContentRect(layout);
  FindWidgetLayout fw =
      ComputeFindWidgetLayout(terminal_body, false, kTerminalFindToggleCount, panel_body);
  if (fw.widget.y + fw.widget.h > panel_body.y + panel_body.h) {
    FindWidgetLayout none;
    none.toggle_count = fw.toggle_count;
    return none;
  }
  return fw;
}

FindWidgetLayout ComputeFindWidgetLayout(const SDL_FRect& editor_area,
                                         bool replace_mode,
                                         std::size_t toggle_count,
                                         std::optional<SDL_FRect> bounds) {
  FindWidgetLayout layout;
  layout.replace_mode = replace_mode;
  layout.toggle_count = std::min(toggle_count, kFindWidgetMaxToggles);
  const SDL_FRect r = ComputeFindWidgetRect(editor_area, replace_mode, bounds);
  layout.widget = r;

  const float field_x = r.x + kFindWidgetPad;
  const float row1_y = r.y + kFindWidgetControlInset;
  layout.close_button =
      MakeRect(r.x + r.w - kFindWidgetPad - kFindWidgetButton, row1_y, kFindWidgetButton,
               ui::kControlHeight);
  layout.next_button = MakeRect(layout.close_button.x - kFindWidgetButtonGap - kFindWidgetButton,
                                row1_y, kFindWidgetButton, ui::kControlHeight);
  layout.prev_button = MakeRect(layout.next_button.x - kFindWidgetButtonGap - kFindWidgetButton,
                                row1_y, kFindWidgetButton, ui::kControlHeight);
  const float count_x = layout.prev_button.x - kFindWidgetButtonGap - kFindWidgetCountWidth;
  layout.count_rect = MakeRect(count_x, row1_y, kFindWidgetCountWidth, ui::kControlHeight);
  float toggles_x = count_x;
  for (std::size_t index = layout.toggle_count; index-- > 0;) {
    toggles_x -= kFindWidgetButtonGap + kFindWidgetButton;
    layout.toggle_buttons[index] =
        MakeRect(toggles_x, row1_y, kFindWidgetButton, ui::kControlHeight);
  }
  float row_start = r.x + r.w - kFindWidgetPad;
  const auto keep = [&](SDL_FRect& control) {
    if (control.w > 0.0f && control.x < field_x) {
      control = SDL_FRect{};
    } else if (control.w > 0.0f) {
      row_start = std::min(row_start, control.x);
    }
  };
  keep(layout.close_button);
  keep(layout.next_button);
  keep(layout.prev_button);
  keep(layout.count_rect);
  for (std::size_t index = layout.toggle_count; index-- > 0;) {
    keep(layout.toggle_buttons[index]);
  }
  const auto field_rect = [field_x](float y, float right) {
    const float width = right - kFindWidgetButtonGap - field_x;
    return width > 0.0f ? MakeRect(field_x, y, width, ui::kControlHeight) : SDL_FRect{};
  };
  layout.search_field = field_rect(row1_y, row_start);

  if (replace_mode) {
    const float row2_y = row1_y + ui::kHeaderHeight;
    layout.replace_all_button =
        MakeRect(r.x + r.w - kFindWidgetPad - kFindWidgetReplaceAllWidth, row2_y,
                 kFindWidgetReplaceAllWidth, ui::kControlHeight);
    layout.replace_button =
        MakeRect(layout.replace_all_button.x - kFindWidgetButtonGap - kFindWidgetReplaceButtonWidth,
                 row2_y, kFindWidgetReplaceButtonWidth, ui::kControlHeight);
    row_start = r.x + r.w - kFindWidgetPad;
    keep(layout.replace_all_button);
    keep(layout.replace_button);
    layout.replace_field = field_rect(row2_y, row_start);
  }
  return layout;
}

namespace {

DebugToolbarLayout DebugToolbarButtons(bool include_reverse) {
  DebugToolbarLayout layout;
  layout.kinds[layout.button_count++] = DebugToolbarButton::ContinuePause;
  layout.kinds[layout.button_count++] = DebugToolbarButton::StepOver;
  layout.kinds[layout.button_count++] = DebugToolbarButton::StepInto;
  layout.kinds[layout.button_count++] = DebugToolbarButton::StepOut;
  if (include_reverse) {
    layout.kinds[layout.button_count++] = DebugToolbarButton::ReverseContinue;
    layout.kinds[layout.button_count++] = DebugToolbarButton::StepBack;
  }
  layout.kinds[layout.button_count++] = DebugToolbarButton::Restart;
  layout.kinds[layout.button_count++] = DebugToolbarButton::Stop;
  return layout;
}

}

std::optional<std::size_t> DebugToolbarLayout::ButtonAt(float x, float y) const {
  for (std::size_t i = 0; i < button_count; ++i) {
    if (Contains(buttons[i], x, y)) {
      return i;
    }
  }
  return std::nullopt;
}

DebugToolbarLayout ComputeDebugToolbarLayout(const SDL_FRect& editor_area,
                                             std::optional<float> avoid_below_y,
                                             bool include_reverse) {
  DebugToolbarLayout layout = DebugToolbarButtons(include_reverse);

  const auto count = static_cast<float>(layout.button_count);
  const float width = 2.0f * kDebugToolbarPad + count * kDebugToolbarButton +
                      (count - 1.0f) * kDebugToolbarButtonGap;
  const float height = 2.0f * kDebugToolbarPad + kDebugToolbarButton;
  const float x = editor_area.x + editor_area.w - width - kDebugToolbarMargin;
  const float y = avoid_below_y.has_value() ? *avoid_below_y + kDebugToolbarStackGap
                                            : editor_area.y + kDebugToolbarMargin;
  if (x < editor_area.x || y + height > editor_area.y + editor_area.h) {
    layout.button_count = 0;
    return layout;
  }
  layout.widget = MakeRect(std::floor(x), std::floor(y), std::floor(width), std::floor(height));

  float bx = layout.widget.x + kDebugToolbarPad;
  const float by = layout.widget.y + kDebugToolbarPad;
  for (std::size_t i = 0; i < layout.button_count; ++i) {
    layout.buttons[i] = MakeRect(bx, by, kDebugToolbarButton, kDebugToolbarButton);
    bx += kDebugToolbarButton + kDebugToolbarButtonGap;
  }
  return layout;
}

DebugPaneHeaderLayout ComputeDebugPaneHeaderLayout(const SDL_FRect& pane, bool include_reverse) {
  DebugPaneHeaderLayout header;
  const float pitch = kDebugToolbarButton + kDebugToolbarButtonGap;
  const auto per_row = static_cast<std::size_t>((pane.w - 2.0f * kDebugToolbarPad + kDebugToolbarButtonGap) / pitch);
  if (pane.w <= 0.0f || pane.h <= 0.0f || per_row == 0) {
    return header;
  }
  const DebugToolbarLayout buttons = DebugToolbarButtons(include_reverse);
  const std::size_t wanted_rows = (buttons.button_count + per_row - 1) / per_row;
  const auto rows_that_fit = static_cast<std::size_t>(
      std::max(0.0f, (pane.h - 2.0f * kDebugToolbarPad + kDebugToolbarButtonGap) / pitch));
  const std::size_t rows = std::min(wanted_rows, rows_that_fit);
  if (rows == 0) {
    return header;
  }
  header.toolbar.widget =
      MakeRect(pane.x, pane.y, pane.w, 2.0f * kDebugToolbarPad + static_cast<float>(rows) * pitch - kDebugToolbarButtonGap);
  header.toolbar.button_count = std::min(buttons.button_count, rows * per_row);
  for (std::size_t i = 0; i < header.toolbar.button_count; ++i) {
    header.toolbar.kinds[i] = buttons.kinds[i];
    header.toolbar.buttons[i] =
        MakeRect(pane.x + kDebugToolbarPad + static_cast<float>(i % per_row) * pitch,
                 pane.y + kDebugToolbarPad + static_cast<float>(i / per_row) * pitch, kDebugToolbarButton,
                 kDebugToolbarButton);
  }
  const float status_y = header.toolbar.widget.y + header.toolbar.widget.h;
  if (status_y + ui::kControlHeight <= pane.y + pane.h) {
    header.status = MakeRect(pane.x, status_y, pane.w, ui::kControlHeight);
  }
  header.rect = MakeRect(pane.x, pane.y, pane.w, header.toolbar.widget.h + header.status.h);
  return header;
}

bool operator==(const WorkspaceLayout& lhs, const WorkspaceLayout& rhs) noexcept {
  return lhs.layout_mode == rhs.layout_mode && RectsEqual(lhs.full, rhs.full) &&
         RectsEqual(lhs.menu_bar, rhs.menu_bar) && RectsEqual(lhs.project_tab_strip, rhs.project_tab_strip) &&
         RectsEqual(lhs.host_banner, rhs.host_banner) && RectsEqual(lhs.tab_strip, rhs.tab_strip) &&
         RectsEqual(lhs.bottom_panel, rhs.bottom_panel) &&
         RectsEqual(lhs.content, rhs.content) && RectsEqual(lhs.sidebar_rail, rhs.sidebar_rail) && RectsEqual(lhs.sidebar_dock, rhs.sidebar_dock) && lhs.sidebar_floats == rhs.sidebar_floats &&
         RectsEqual(lhs.sidebar, rhs.sidebar) &&
         RectsEqual(lhs.editor_area, rhs.editor_area) && RectsEqual(lhs.right_pane, rhs.right_pane) &&
         RectsEqual(lhs.breadcrumb, rhs.breadcrumb) && RectsEqual(lhs.editor_surface, rhs.editor_surface) &&
         RectsEqual(lhs.status_bar, rhs.status_bar) && RectsEqual(lhs.overlay_anchor, rhs.overlay_anchor) &&
         lhs.panel_maximized == rhs.panel_maximized;
}

}
