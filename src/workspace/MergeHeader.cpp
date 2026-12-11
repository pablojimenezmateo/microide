#include "workspace/MergeHeader.h"

#include <algorithm>

#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

MergeHeader LayOutMergeHeader(const SDL_FRect& surface,
                              const MergeHeaderState& state,
                              const render::TextRenderer& text_renderer) {
  MergeHeader header;
  header.row = SDL_FRect{surface.x + ui::kGapL, surface.y, std::max(0.0f, surface.w - 2.0f * ui::kGapL),
                         std::clamp(ui::kHeaderHeight, 0.0f, surface.h)};
  header.status = header.row;
  if (header.row.w <= 0.0f || header.row.h <= 0.0f) {
    return header;
  }
  const auto text_item = [&](ActionId action, std::string_view label, ToolbarItemKind kind, std::uint8_t rank,
                             bool toggled) {
    return ToolbarItem{.action = action,
                       .label = label,
                       .label_width = text_renderer.MeasureWidth(label),
                       .rank = rank,
                       .kind = kind,
                       .toggled = toggled};
  };
  header.items = {
      ToolbarItem{.action = ActionId::MergePreviousConflict,
                  .glyph = ToolbarGlyph::ChevronUp,
                  .label = "Previous Conflict",
                  .rank = 3,
                  .enabled = state.has_conflicts},
      ToolbarItem{.action = ActionId::MergeNextConflict,
                  .glyph = ToolbarGlyph::ChevronDown,
                  .label = "Next Conflict",
                  .rank = 3,
                  .enabled = state.has_conflicts},
      text_item(ActionId::MergeToggleBase, "Base", ToolbarItemKind::Toggle, 1, state.base_visible),
      text_item(ActionId::MergeMarkResolved, "Resolved", ToolbarItemKind::Toggle, 2, state.marked_resolved),
      ToolbarItem{.action = ActionId::MergeOpenResult, .label = "Open Result File", .menu_only = true},
      text_item(ActionId::Save, "Save", ToolbarItemKind::Primary, 4, false),
  };
  header.toolbar = LayoutToolbar(header.row, header.items);
  float left = header.row.x + header.row.w;
  for (const PlacedToolbarItem& placed : header.toolbar.placed) {
    left = std::min(left, placed.rect.x);
  }
  if (header.toolbar.overflow_button.w > 0.0f) {
    left = std::min(left, header.toolbar.overflow_button.x);
  }
  header.status.w = std::max(0.0f, left - ui::kGapM - header.status.x);
  return header;
}

}
