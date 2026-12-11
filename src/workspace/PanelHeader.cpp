#include "workspace/PanelHeader.h"

#include <algorithm>

#include "workspace/SidebarMetrics.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

namespace {

constexpr ToolbarItem FilesCollapse(bool enabled) {
  return ToolbarItem{.action = ActionId::TreeCollapseAll,
                     .glyph = ToolbarGlyph::Collapse,
                     .label = "Collapse Folders",
                     .rank = 2,
                     .enabled = enabled};
}

constexpr ToolbarItem MenuOnly(ActionId action, std::string_view label) {
  return ToolbarItem{.action = action, .label = label, .menu_only = true};
}

constexpr ToolbarItem kFilesItems[2][2] = {
    {FilesCollapse(false), MenuOnly(ActionId::TreeRefresh, "Refresh")},
    {FilesCollapse(true), MenuOnly(ActionId::TreeRefresh, "Refresh")},
};

constexpr ToolbarItem kChangesItems[] = {
    ToolbarItem{.action = ActionId::GitSync, .glyph = ToolbarGlyph::Sync, .label = "Sync", .rank = 2},
    MenuOnly(ActionId::GitRefresh, "Refresh"),
    MenuOnly(ActionId::GitFetch, "Fetch"),
    MenuOnly(ActionId::GitPull, "Pull"),
    MenuOnly(ActionId::GitPush, "Push"),
};

std::span<const ToolbarItem> ItemsFor(SidebarMode mode, bool can_collapse_tree) {
  switch (mode) {
    case SidebarMode::Tree:
      return kFilesItems[can_collapse_tree ? 1 : 0];
    case SidebarMode::Git:
      return kChangesItems;
    default:
      return {};
  }
}

}

PanelHeader LayOutPanelHeader(SidebarMode mode, const SDL_FRect& sidebar, bool can_collapse_tree) {
  PanelHeader header;
  header.row = SDL_FRect{sidebar.x + kSidebarInset, sidebar.y, std::max(0.0f, sidebar.w - 2.0f * kSidebarInset),
                         std::clamp(kWorkspaceHeaderHeight - kWorkspaceDividerThickness, 0.0f, sidebar.h)};
  header.title = header.row;
  if (header.row.w <= 0.0f || header.row.h <= 0.0f) {
    return header;
  }
  header.items = ItemsFor(mode, can_collapse_tree);
  if (header.items.empty()) {
    return header;
  }
  header.toolbar = LayoutToolbar(header.row, header.items);
  float left = header.row.x + header.row.w;
  for (const PlacedToolbarItem& placed : header.toolbar.placed) {
    left = std::min(left, placed.rect.x);
  }
  if (header.toolbar.overflow_button.w > 0.0f) {
    left = std::min(left, header.toolbar.overflow_button.x);
  }
  if (left < header.row.x + header.row.w) {
    header.title.w = std::max(0.0f, left - ui::kGapM - header.row.x);
  }
  return header;
}

std::optional<SDL_FRect> PanelHeader::ControlAt(float x, float y) const {
  if (toolbar.OverflowButtonContains(x, y)) {
    return toolbar.overflow_button;
  }
  if (const std::optional<std::size_t> item = toolbar.ItemAt(x, y); item.has_value() && items[*item].enabled) {
    return toolbar.RectOf(*item);
  }
  return std::nullopt;
}

}
