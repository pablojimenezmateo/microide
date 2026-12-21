#include "workspace/TabHeader.h"

#include <algorithm>
#include <string_view>

#include "workspace/UiMetrics.h"

namespace microide::workspace {

namespace {

ToolbarItem TextItem(const render::TextRenderer& text_renderer,
                     ActionId action,
                     std::string_view label,
                     ToolbarItemKind kind,
                     std::uint8_t rank,
                     bool toggled) {
  return ToolbarItem{.action = action,
                     .label = label,
                     .label_width = text_renderer.MeasureWidth(label),
                     .rank = rank,
                     .kind = kind,
                     .toggled = toggled};
}

ToolbarItem ArrowItem(ActionId action, ToolbarGlyph glyph, std::string_view label, bool enabled) {
  return ToolbarItem{.action = action, .glyph = glyph, .label = label, .rank = 3, .enabled = enabled};
}

template <std::size_t N>
void LayOutTabHeader(TabHeader<N>& header, const SDL_FRect& surface) {
  header.row = SDL_FRect{surface.x + ui::kGapL, surface.y, std::max(0.0f, surface.w - 2.0f * ui::kGapL),
                         std::clamp(ui::kHeaderHeight, 0.0f, std::max(0.0f, surface.h))};
  header.status = header.row;
  if (header.row.w <= 0.0f || header.row.h <= 0.0f) {
    header.item_count = 0;
    return;
  }
  header.toolbar = LayoutToolbar(header.row, header.Items());
  header.status.w = std::max(0.0f, header.toolbar.LeftEdge(header.row.x + header.row.w) - ui::kGapM -
                                       header.status.x);
}

}

MergeHeader LayOutMergeHeader(const SDL_FRect& surface,
                              const MergeHeaderState& state,
                              const render::TextRenderer& text_renderer) {
  MergeHeader header;
  header.slots = {
      ArrowItem(ActionId::MergePreviousConflict, ToolbarGlyph::ChevronUp, "Previous Conflict", state.has_conflicts),
      ArrowItem(ActionId::MergeNextConflict, ToolbarGlyph::ChevronDown, "Next Conflict", state.has_conflicts),
      TextItem(text_renderer, ActionId::MergeToggleBase, "Base", ToolbarItemKind::Toggle, 1, state.base_visible),
      TextItem(text_renderer, ActionId::MergeMarkResolved, "Resolved", ToolbarItemKind::Toggle, 2,
               state.marked_resolved),
      ToolbarItem{.action = ActionId::MergeOpenResult, .label = "Open Result File", .menu_only = true},
      TextItem(text_renderer, ActionId::Save, "Save", ToolbarItemKind::Primary, 4, false),
  };
  header.item_count = header.slots.size();
  LayOutTabHeader(header, surface);
  return header;
}

CompareHeader LayOutCompareHeader(const SDL_FRect& surface,
                                  const CompareHeaderState& state,
                                  const render::TextRenderer& text_renderer) {
  CompareHeader header;
  header.slots[0] =
      ArrowItem(ActionId::ComparePreviousChange, ToolbarGlyph::ChevronUp, "Previous Change", state.has_changes);
  header.slots[1] = ArrowItem(ActionId::CompareNextChange, ToolbarGlyph::ChevronDown, "Next Change", state.has_changes);
  header.item_count = 2;
  if (state.takes_review_marks && state.has_changes) {
    header.slots[header.item_count++] =
        TextItem(text_renderer,
                 state.file_reviewed ? ActionId::UnmarkBranchFileReviewed : ActionId::MarkBranchFileReviewed,
                 "Reviewed", ToolbarItemKind::Toggle, 1, state.file_reviewed);
  }
  if (state.note_version) {
    header.slots[header.item_count++] =
        TextItem(text_renderer, ActionId::ReplaceNoteWithVersion, "Replace With This Version", ToolbarItemKind::Text, 1, false);
    header.slots[header.item_count++] =
        TextItem(text_renderer, ActionId::RestoreNoteVersion, "Restore as a Copy", ToolbarItemKind::Text, 2, false);
  }
  LayOutTabHeader(header, surface);
  return header;
}

}
