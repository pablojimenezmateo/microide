#include "workspace/render/OverlayPaint.h"
#include "workspace/TextFieldMetrics.h"

#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include "workspace/PickerLayout.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "workspace/render/TonePaint.h"
#include "workspace/render/ToolbarPaint.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string_view>

namespace microide::workspace {

using namespace detail;

namespace {

void DrawMatchedLabel(const render::TextRenderer& text_renderer, SDL_Renderer* renderer, const SDL_FRect& rect,
                      SDL_Color text, SDL_Color matched, SDL_Color background, std::string_view label,
                      std::span<const OverlayMatchSpan> spans) {
  const auto draw = [&](float x, SDL_Color color, std::string_view part) {
    DrawVCenteredTextOn(text_renderer, renderer, MakeRect(rect.x + x, rect.y, std::max(0.0f, rect.w - x), rect.h),
                        0.0f, color, background, part);
  };
  std::size_t at = 0;
  float x = 0.0f;
  for (const OverlayMatchSpan& span : spans) {
    if (span.start > at) {
      draw(x, text, label.substr(at, span.start - at));
    }
    draw(span.x, matched, label.substr(span.start, span.length));
    at = span.start + span.length;
    x = span.x + span.width;
  }
  if (at < label.size()) {
    draw(x, text, label.substr(at));
  }
}

}

void PaintOverlaySurface(SDL_Renderer* renderer, const SDL_FRect& backdrop, const OverlaySurfaceViewModel& overlay_vm,
                         const PreparedFrameState::OverlayPointerPaint& pointer, const render::Theme& theme,
                         const render::TextRenderer& text_renderer) {
  if (!overlay_vm.visible) {
    return;
  }

  if (overlay_vm.mode == OverlayMode::BufferSearch ||
      overlay_vm.mode == OverlayMode::BufferReplace) {
    PaintFindWidget(renderer, overlay_vm.find_widget, pointer.find_widget, theme, text_renderer);
    return;
  }

  if (!overlay_vm.caret_anchored) {
    render::FillRect(renderer, backdrop, theme.overlay_backdrop);
  }
  const SDL_FRect overlay = overlay_vm.overlay_rect;
  const render::PaintElement card(renderer, overlay, "overlay-card");
  if (overlay_vm.caret_anchored || OverlayIsQuickOpen(overlay_vm.mode)) {
    render::DrawCardFrame(renderer, theme, overlay, render::CardStyle::Overlay);
  } else {
    DrawTitledCardFrame(renderer, theme, overlay, 32.0f, CardStyle::Overlay);
  }

  if (!overlay_vm.title.empty()) {
    DrawTextOn(text_renderer, renderer, overlay.x + kOverlayInset, overlay.y + ui::kGapM,
               theme.text_primary, theme.chrome_background, overlay_vm.title);
  }
  if (overlay_vm.has_query_field) {
    const SDL_FRect field = overlay_vm.query_field;
    DrawTextFieldFrame(renderer, theme, field,
                       overlay_vm.current_surface == overlay_vm.query_surface);
    const float text_x = field.x + kPickerQueryTextInset;
    const float text_y = field.y + std::floor((field.h - text_renderer.LineHeight()) * 0.5f);
    const float text_width = std::max(1.0f, field.w - 2.0f * kPickerQueryTextInset);
    if (!overlay_vm.query_display_text.empty()) {
      DrawSingleLineTextTail(text_renderer, renderer, text_x, text_y, text_width,
                             theme.text_secondary, overlay_vm.query_display_text);
    }
    if (!overlay_vm.query_placeholder.empty()) {
      const float offset = overlay_vm.query_placeholder_offset;
      DrawSingleLineTextTail(text_renderer, renderer, text_x + offset, text_y, std::max(1.0f, text_width - offset),
                             theme.text_disabled, overlay_vm.query_placeholder);
    }
  }
  if (!overlay_vm.count_text.empty()) {
    DrawVCenteredTextOn(text_renderer, renderer, overlay_vm.count_rect, 0.0f, theme.text_muted,
                        theme.overlay_background, overlay_vm.count_text);
  }
  const ScrollableListLayout& list_layout = overlay_vm.list_layout;
  if (!overlay_vm.error_line.empty()) {
    if (overlay_vm.error_at_title_row) {
      DrawTextOn(text_renderer, renderer, overlay.x + kOverlayInset, overlay.y + ui::kGapM,
                 theme.diff_deleted, theme.overlay_background, overlay_vm.error_line);
    } else {
      DrawTextOn(text_renderer, renderer, overlay.x + kOverlayInset,
                 list_layout.list_rect.y + 6.0f, theme.text_muted, theme.overlay_background,
                 overlay_vm.error_line);
    }
  }
  if (!overlay_vm.empty_label.empty()) {
    DrawTextOn(text_renderer, renderer, overlay.x + kOverlayInset,
               list_layout.list_rect.y + 6.0f, theme.text_muted, theme.overlay_background,
               overlay_vm.empty_label);
  }

  for (std::size_t row = 0; row < overlay_vm.rows.size(); ++row) {
    const OverlayListRowViewModel& item = overlay_vm.rows[row];
    const bool selected =
        overlay_vm.scroll_row + static_cast<int>(row) == overlay_vm.selected_row;
    SDL_FRect row_rect = ScrollableListRowRect(list_layout, static_cast<int>(row));
    const render::PaintElement element(renderer, row_rect, "overlay-row");
    const bool emphasized =
        selected || pointer.hovered_row == row;
    DrawSelectableRowBackground(renderer, theme, row_rect, theme.surface_raised, emphasized,
                                selected);
    if (selected) {
      render::FillRect(renderer, MakeRect(row_rect.x, row_rect.y + 2.0f, 3.0f, row_rect.h - 4.0f),
                     theme.accent);
    }
    const SDL_Color row_bg = emphasized ? theme.row_highlight : theme.surface_raised;
    if (!item.secondary.empty()) {
      DrawVCenteredTextOn(
          text_renderer, renderer,
          MakeRect(row_rect.x + row_rect.w - item.secondary_width, row_rect.y,
                   item.secondary_width, row_rect.h),
          0.0f, theme.text_muted, row_bg, item.secondary);
    }
    if (!item.kind.empty()) {
      DrawVCenteredTextOn(text_renderer, renderer, MakeRect(row_rect.x + 10.0f, row_rect.y, overlay_vm.kind_width, row_rect.h),
                          0.0f, theme.text_muted, row_bg, item.kind);
    }
    const float primary_width =
        std::max(20.0f, row_rect.w - (ui::kGapL + ui::kGapXs) - item.secondary_width - overlay_vm.kind_width);
    const SDL_FRect label_rect =
        MakeRect(row_rect.x + 10.0f + overlay_vm.kind_width, row_rect.y, primary_width, row_rect.h);
    DrawMatchedLabel(text_renderer, renderer, label_rect, emphasized ? theme.text_primary : theme.text_secondary,
                     theme.accent, row_bg, item.primary, item.matches);
    if (!item.detail.empty()) {
      DrawVCenteredTextOn(text_renderer, renderer, label_rect, item.detail_offset, theme.text_muted, row_bg,
                          item.detail);
    }
  }

  if (!overlay_vm.footer.empty()) {
    const SDL_FRect footer = overlay_vm.footer_rect;
    render::FillRect(renderer, MakeRect(footer.x + 1.0f, footer.y, footer.w - 2.0f, 1.0f), theme.border);
    DrawVCenteredTextOn(text_renderer, renderer, footer, kOverlayInset, theme.text_muted,
                        theme.overlay_background, overlay_vm.footer);
  }
  if (const auto geometry = MakeVerticalScrollbarGeometry(
          list_layout.list_rect, static_cast<float>(overlay_vm.total_rows),
          list_layout.visible_units, static_cast<float>(overlay_vm.scroll_row));
      geometry.has_value()) {
    DrawScrollbar(renderer, theme, geometry->track, geometry->thumb,
                  pointer.scrollbar_dragged);
  }
}

void PaintFindWidget(SDL_Renderer* renderer, const OverlayFindWidgetViewModel& fw_vm,
                     const PreparedFrameState::FindWidgetPointerPaint& pointer, const render::Theme& theme,
                     const render::TextRenderer& text_renderer) {
  const FindWidgetLayout& fw = fw_vm.fw;
  if (fw.widget.w <= 0.0f || fw.widget.h <= 0.0f) {
    return;
  }

  const render::PaintElement widget(renderer, fw.widget, "find-widget");
  render::DrawCardFrame(renderer, theme, fw.widget, render::CardStyle::Overlay);
  const bool no_results = fw_vm.has_query && !fw_vm.has_matches;
  const SDL_Color error = ToneForeground(theme, StatusTone::Error, theme.text_secondary);

  const auto draw_text = [&](const SDL_FRect& field, bool focused, std::string_view text) {
    if (field.w <= 0.0f || field.h <= 0.0f) {
      return;
    }
    const float text_y = field.y + std::floor((field.h - text_renderer.LineHeight()) * 0.5f);
    DrawSingleLineTextTail(text_renderer, renderer, field.x + kTextFieldTextInset, text_y, TextFieldTextWidth(field.w),
                           focused ? theme.text_primary : theme.text_secondary, text);
  };
  const auto glyph_button = [&](const SDL_FRect& rect, ToolbarGlyph glyph, bool enabled, bool hovered) {
    PaintToolbarButton(renderer,
                       ToolbarButtonPaint{.rect = rect, .glyph = glyph, .enabled = enabled, .hovered = enabled && hovered},
                       theme, text_renderer);
  };

  if (fw.disclosure.w > 0.0f) {
    glyph_button(fw.disclosure, fw_vm.replace_mode ? ToolbarGlyph::ChevronDown : ToolbarGlyph::ChevronRight, true,
                 pointer.disclosure_hovered);
  }
  if (fw.search_frame.w > 0.0f && fw.search_frame.h > 0.0f) {
    FillRect(renderer, fw.search_frame, theme.surface_background);
    OutlineRect(renderer, fw.search_frame,
                no_results ? error : fw_vm.search_focused ? theme.accent : theme.border);
  }
  draw_text(fw.search_field, fw_vm.search_focused, fw_vm.search_display_text);

  for (std::size_t index = 0; index < fw.toggle_count; ++index) {
    const SDL_FRect& rect = fw.toggle_buttons[index];
    if (rect.w <= 0.0f) {
      continue;
    }
    const TextActionState state{.enabled = true, .hovered = pointer.toggle_hovered[index],
                                .on = fw_vm.toggles[index].active};
    if (!fw_vm.toggles[index].label.empty()) {
      DrawTextToggle(text_renderer, renderer, theme, rect, fw_vm.toggles[index].label, state);
      continue;
    }
    FillUnboxedAction(renderer, theme, rect, state);
    DrawInSelectionGlyph(renderer, rect, state.on || state.hovered ? theme.text_primary : theme.text_secondary);
  }

  if (!fw_vm.count_text.empty() && fw.count_rect.w > 0.0f) {
    DrawCenteredTextOn(text_renderer, renderer, fw.count_rect,
                       no_results ? error : theme.text_secondary, theme.overlay_background,
                       text_renderer.TruncateToWidthEphemeralView(fw_vm.count_text, fw.count_rect.w));
  }

  glyph_button(fw.prev_button, ToolbarGlyph::ChevronUp, fw_vm.has_matches, pointer.prev_hovered);
  glyph_button(fw.next_button, ToolbarGlyph::ChevronDown, fw_vm.has_matches, pointer.next_hovered);
  glyph_button(fw.close_button, ToolbarGlyph::Close, true, pointer.close_hovered);

  if (fw_vm.replace_mode) {
    if (fw.replace_field.w > 0.0f && fw.replace_field.h > 0.0f) {
      DrawTextFieldFrame(renderer, theme, fw.replace_field, fw_vm.replace_focused);
    }
    draw_text(fw.replace_field, fw_vm.replace_focused, fw_vm.replace_display_text);
    glyph_button(fw.replace_button, ToolbarGlyph::Replace, fw_vm.has_matches, pointer.replace_hovered);
    glyph_button(fw.replace_all_button, ToolbarGlyph::ReplaceAll, fw_vm.has_query, pointer.replace_all_hovered);
  }
}

}
