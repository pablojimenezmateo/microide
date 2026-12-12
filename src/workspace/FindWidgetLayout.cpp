#include "workspace/FindWidgetLayout.h"

#include <algorithm>
#include <cmath>

#include "util/StringUtil.h"
#include "workspace/ToolbarLayout.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

namespace {

constexpr float kFindWidgetMargin = ui::kGapL;
constexpr float kFindWidgetPad = ui::kGapM;
constexpr float kFindWidgetControlInset = (ui::kHeaderHeight - ui::kControlHeight) / 2.0f;
constexpr float kFindWidgetToggleWidth = ui::kGlyphButtonWidth - ui::kGapS;
constexpr float kFindWidgetCountWidth = 4.0f * ui::kGlyphButtonWidth;
constexpr float kFindWidgetMinWidth = 280.0f;
constexpr float kFindWidgetMaxWidth = 460.0f;

enum FindRowItem : std::size_t { kCountItem, kPreviousItem, kNextItem, kCloseItem };
enum ReplaceRowItem : std::size_t { kReplaceItem, kReplaceAllItem };

constexpr std::array<ToolbarItem, 4> kFindRowItems{{
    {.label_width = kFindWidgetCountWidth - 2.0f * ui::kGapL, .rank = 0, .kind = ToolbarItemKind::Text},
    {.action = ActionId::FindPrevious, .glyph = ToolbarGlyph::ChevronUp, .rank = 1},
    {.action = ActionId::FindNext, .glyph = ToolbarGlyph::ChevronDown, .rank = 2},
    {.glyph = ToolbarGlyph::Close, .rank = 3},
}};

constexpr std::array<ToolbarItem, 2> kReplaceRowItems{{
    {.glyph = ToolbarGlyph::Replace, .rank = 0},
    {.glyph = ToolbarGlyph::ReplaceAll, .rank = 1},
}};

SDL_FRect PlacedRect(const ToolbarLayout& toolbar, std::size_t item) {
  return toolbar.RectOf(item).value_or(SDL_FRect{});
}

SDL_FRect ControlRow(float left, float right, float row_y) {
  return SDL_FRect{left, row_y, std::max(0.0f, right - left), ui::kHeaderHeight};
}

SDL_FRect FieldBefore(const ToolbarLayout& toolbar, float left, float right, float row_y) {
  const float field_right = toolbar.LeftEdge(right + ui::kGapS) - ui::kGapS;
  return field_right > left ? MakeRect(left, row_y + kFindWidgetControlInset, field_right - left, ui::kControlHeight)
                            : SDL_FRect{};
}

void PlaceTogglesInside(FindWidgetLayout& layout) {
  const SDL_FRect& frame = layout.search_frame;
  float x = frame.x + frame.w - ui::kGapXs;
  float text_right = frame.x + frame.w;
  for (std::size_t index = layout.toggle_count; index-- > 0;) {
    x -= kFindWidgetToggleWidth;
    if (frame.w <= 0.0f || x < frame.x + ui::kGapS) {
      layout.toggle_buttons[index] = SDL_FRect{};
      continue;
    }
    layout.toggle_buttons[index] =
        MakeRect(x, frame.y + ui::kGapXs, kFindWidgetToggleWidth, std::max(0.0f, frame.h - 2.0f * ui::kGapXs));
    text_right = x;
  }
  layout.search_field =
      frame.w > 0.0f ? MakeRect(frame.x, frame.y, std::max(0.0f, text_right - frame.x), frame.h) : SDL_FRect{};
}

}

SDL_FRect ComputeFindWidgetRect(const SDL_FRect& area, bool replace_mode, std::optional<SDL_FRect> bounds) {
  const float available = std::max(kFindWidgetMinWidth, area.w - 2.0f * kFindWidgetMargin);
  const float width = std::min({kFindWidgetMaxWidth, available, std::max(0.0f, area.w)});
  const float rows = replace_mode ? 2.0f : 1.0f;
  const float height = rows * ui::kHeaderHeight;
  const float x = std::max(area.x, area.x + area.w - width - kFindWidgetMargin);
  const SDL_FRect limit = bounds.value_or(area);
  const float y = std::max(limit.y, std::min(area.y + kFindWidgetMargin, area.y + area.h - height));
  return MakeRect(std::floor(x), std::floor(y), std::floor(width), std::floor(height));
}

FindWidgetLayout ComputeFindWidgetLayout(const SDL_FRect& area,
                                         FindWidgetKind kind,
                                         bool replace_mode,
                                         std::optional<SDL_FRect> bounds) {
  const bool buffer = kind == FindWidgetKind::Buffer;
  FindWidgetLayout layout;
  layout.replace_mode = buffer && replace_mode;
  layout.toggle_count = buffer ? kBufferFindToggleCount : kTerminalFindToggleCount;
  const SDL_FRect r = ComputeFindWidgetRect(area, layout.replace_mode, bounds);
  layout.widget = r;

  const float left = r.x + kFindWidgetPad;
  const float right = r.x + r.w - kFindWidgetPad;
  float field_x = left;
  if (buffer && left + ui::kGlyphButtonWidth <= right) {
    layout.disclosure = MakeRect(left, r.y + kFindWidgetControlInset, ui::kGlyphButtonWidth, ui::kControlHeight);
    field_x = left + ui::kGlyphButtonWidth + ui::kGapS;
  }

  const ToolbarLayout find_row = LayoutToolbar(ControlRow(field_x, right, r.y), kFindRowItems);
  layout.count_rect = PlacedRect(find_row, kCountItem);
  layout.prev_button = PlacedRect(find_row, kPreviousItem);
  layout.next_button = PlacedRect(find_row, kNextItem);
  layout.close_button = PlacedRect(find_row, kCloseItem);
  layout.search_frame = FieldBefore(find_row, field_x, right, r.y);
  PlaceTogglesInside(layout);

  if (layout.replace_mode) {
    const float row2_y = r.y + ui::kHeaderHeight;
    const ToolbarLayout replace_row = LayoutToolbar(ControlRow(field_x, right, row2_y), kReplaceRowItems);
    layout.replace_button = PlacedRect(replace_row, kReplaceItem);
    layout.replace_all_button = PlacedRect(replace_row, kReplaceAllItem);
    layout.replace_field = FieldBefore(replace_row, field_x, right, row2_y);
  }
  return layout;
}

FindWidgetLayout ComputeBufferFindWidgetLayout(const SDL_FRect& editor_area, bool replace_mode) {
  FindWidgetLayout fw = ComputeFindWidgetLayout(editor_area, FindWidgetKind::Buffer, replace_mode);
  if (fw.widget.y + fw.widget.h > editor_area.y + editor_area.h) {
    FindWidgetLayout none;
    none.replace_mode = fw.replace_mode;
    none.toggle_count = fw.toggle_count;
    return none;
  }
  return fw;
}

void AppendFindCountText(std::string& out, std::size_t selected_index, std::size_t match_count, bool more) {
  if (match_count == 0) {
    out += "No results";
    return;
  }
  util::AppendUnsigned(out, selected_index + 1);
  out += " of ";
  util::AppendUnsigned(out, match_count);
  if (more) {
    out += '+';
  }
}

}
