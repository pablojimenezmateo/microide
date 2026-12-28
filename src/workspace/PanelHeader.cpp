#include "workspace/PanelHeader.h"

#include <algorithm>

#include "workspace/SidebarMetrics.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/services/NotesService.h"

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
    MenuOnly(ActionId::GitCommitAmend, "Amend Last Commit…"),
    MenuOnly(ActionId::GitCommitWithoutHooks, "Commit without Hooks…"),
};

constexpr ToolbarItem kNotesItems[] = {
    ToolbarItem{.action = ActionId::NewNote, .label = "New Note…", .arg = NotesService::kRootFolderArgument, .menu_only = true},
    ToolbarItem{.action = ActionId::NewNoteFolder, .label = "New Folder…", .arg = NotesService::kRootFolderArgument, .menu_only = true},
};

constexpr ToolbarItem kChangesOutsideARepositoryItems[] = {
    MenuOnly(ActionId::GitRefresh, "Refresh"),
};

std::span<const ToolbarItem> ItemsFor(SidebarMode mode, bool can_collapse_tree, bool repository) {
  switch (mode) {
    case SidebarMode::Tree:
      return kFilesItems[can_collapse_tree ? 1 : 0];
    case SidebarMode::Git:
      return repository ? std::span<const ToolbarItem>(kChangesItems) : kChangesOutsideARepositoryItems;
    case SidebarMode::Notes:
      return kNotesItems;
    default:
      return {};
  }
}

}

PanelHeader LayOutPanelHeader(SidebarMode mode, const SDL_FRect& sidebar, bool can_collapse_tree, bool detail,
                              bool repository) {
  PanelHeader header;
  header.row = SDL_FRect{sidebar.x + kSidebarInset, sidebar.y, std::max(0.0f, sidebar.w - 2.0f * kSidebarInset),
                         std::clamp(ui::kHeaderHeight - kWorkspaceDividerThickness, 0.0f, sidebar.h)};
  header.title = header.row;
  if (header.row.w <= 0.0f || header.row.h <= 0.0f) {
    return header;
  }
  if (detail && header.row.w > ui::kGlyphButtonWidth + ui::kGapS) {
    const float height = std::min(ui::kControlHeight, header.row.h);
    header.back = SDL_FRect{header.row.x, header.row.y + (header.row.h - height) * 0.5f, ui::kGlyphButtonWidth, height};
    const float shift = ui::kGlyphButtonWidth + ui::kGapS;
    header.title.x += shift;
    header.title.w -= shift;
  }
  header.items = ItemsFor(mode, can_collapse_tree, repository);
  if (header.items.empty()) {
    return header;
  }
  header.toolbar = LayoutToolbar(header.row, header.items);
  if (mode == SidebarMode::Notes) {
    header.toolbar.menu_button = ToolbarMenuButton{.glyph = ToolbarGlyph::Plus, .tooltip = "New Note or Folder"};
  }
  const float left = header.toolbar.LeftEdge(header.row.x + header.row.w);
  if (left < header.row.x + header.row.w) {
    header.title.w = std::max(0.0f, left - ui::kGapM - header.title.x);
  }
  return header;
}

std::optional<ActionId> PanelHeader::HitTest(float x, float y) const {
  if (Contains(back, x, y)) {
    return ActionId::SidebarBack;
  }
  return toolbar.HitTest(items, x, y);
}

std::optional<SDL_FRect> PanelHeader::ControlAt(float x, float y) const {
  if (Contains(back, x, y)) {
    return back;
  }
  return toolbar.ControlAt(items, x, y);
}

}
