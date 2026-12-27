#include <optional>
#include "render/PaintElement.h"
#include "render/ScopedRenderClip.h"
#include "workspace/render/TonePaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <string_view>
#include <vector>

#include "editor/GutterIconRegistry.h"
#include "render/SurfacePrimitives.h"

namespace microide::workspace {

using namespace detail;

namespace {

struct ChromePaintPass {
  SDL_Renderer* renderer;
  const render::Theme& theme;
  const render::TextRenderer& text;
  const PreparedFrameState& frame;
};

StripTabPalette ChromeTabPalette(const render::Theme& theme) {
  return StripTabPalette{
      .active_fill = theme.chrome_active,
      .inactive_fill = theme.surface_raised,
      .hover_fill = theme.row_highlight,
      .active_text = theme.chrome_active_text,
      .inactive_text = theme.surface_text,
      .active_glyph = theme.chrome_text_secondary,
      .inactive_glyph = theme.text_disabled,
      .inactive_close_hover = theme.surface_text,
  };
}

void PaintMenuBar(const ChromePaintPass& pass) {
  const PreparedFrameState::WindowChromePaint& chrome = pass.frame.window_chrome;
  for (const PreparedFrameState::WindowChromePaint::MenuItem& item : chrome.menu_items) {
    const render::PaintElement element(pass.renderer, item.rect, "menu-bar-item");
    const bool hovered = item.hovered;
    const SDL_Color background = item.active ? pass.theme.chrome_active
                                : hovered    ? pass.theme.row_highlight
                                             : pass.theme.chrome_background;
    render::FillRect(pass.renderer, item.rect, background);
    if (item.active) {
      render::FillRect(pass.renderer,
                     MakeRect(item.rect.x, item.rect.y + item.rect.h - 2.0f, item.rect.w, 2.0f),
                     pass.theme.accent);
    }
    DrawVCenteredTextOn(pass.text, pass.renderer, item.rect, 10.0f,
                        item.active || hovered ? pass.theme.chrome_active_text : pass.theme.chrome_text,
                        background, item.label);
  }

  if (const std::optional<SDL_FRect>& chevron = chrome.chevron; chevron.has_value()) {
    const render::PaintElement element(pass.renderer, *chevron, "menu-bar-more");
    const bool hovered = chrome.chevron_hovered;
    const SDL_Color background = hovered ? pass.theme.row_highlight : pass.theme.chrome_background;
    const SDL_Color glyph = hovered ? pass.theme.text_primary : pass.theme.chrome_text_secondary;
    render::FillRect(pass.renderer, *chevron, background);
    DrawEllipsisGlyph(pass.renderer, *chevron, glyph);
  }
}

void PaintTitleBar(const ChromePaintPass& pass) {
  const PreparedFrameState::WindowChromePaint& chrome = pass.frame.window_chrome;
  if (chrome.title_rect.has_value()) {
    DrawVCenteredTextOn(pass.text, pass.renderer, *chrome.title_rect, 0.0f, pass.theme.chrome_text_secondary,
                        pass.theme.chrome_background,
                        std::string_view(pass.frame.window_title).substr(chrome.title_offset));
  }

  for (const PreparedFrameState::WindowChromePaint::WindowButton& button : chrome.window_buttons) {
    const render::PaintElement element(pass.renderer, button.rect, "window-button");
    const bool hovered = button.hovered;
    const auto id = static_cast<WorkspaceShell::WindowControlButtonId>(button.id);
    SDL_Color background = hovered ? pass.theme.row_highlight : pass.theme.chrome_background;
    SDL_Color glyph = hovered ? pass.theme.text_primary : pass.theme.chrome_text_secondary;
    if (id == WorkspaceShell::WindowControlButtonId::Close && hovered) {
      background = pass.theme.diff_deleted;
      glyph = pass.theme.text_primary;
    }

    render::FillRect(pass.renderer, button.rect, background);
    DrawWindowControlGlyph(pass.renderer, button.rect, id, glyph, chrome.expanded);
  }
}

void PaintProjectTabs(const ChromePaintPass& pass, const WorkspaceLayout& layout, const StripTabPalette& palette) {
  if (const PreparedFrameState::TabStripPaint& strip = pass.frame.project_strip; strip.shown) {
    DrawTabStripTabs(pass.text, pass.renderer, pass.theme, strip, layout.project_tab_strip, kProjectTabStyle,
                     palette, "project-tab");
    if (strip.dragging) {
      DrawTabDragFeedback(pass.text, pass.renderer, pass.theme, layout.project_tab_strip, strip.drag_tabs,
                          strip.drag_tabs_strip, strip.drag_source, strip.drag_pointer_x, strip.drag_grab_offset_x,
                          kProjectTabStyle, palette);
    }
  }
}

void PaintEditorTabStrips(const ChromePaintPass& pass, const StripTabPalette& palette) {
  const PreparedFrameState::WindowChromePaint& chrome = pass.frame.window_chrome;
  const StripTabPalette unfocused_palette{
      .active_fill = render::BlendColors(pass.theme.chrome_active, pass.theme.chrome_background, 0.55f),
      .inactive_fill = palette.inactive_fill,
      .hover_fill = palette.hover_fill,
      .active_text = render::BlendColors(pass.theme.chrome_active_text, pass.theme.text_muted, 0.55f),
      .inactive_text = palette.inactive_text,
      .active_glyph = palette.active_glyph,
      .inactive_glyph = palette.inactive_glyph,
      .active_accent = render::BlendColors(pass.theme.accent, pass.theme.chrome_background, 0.6f),
      .inactive_close_hover = palette.inactive_close_hover,
  };
  const std::size_t focused_group_index = chrome.focused_group;
  for (std::size_t gi = 0; gi < chrome.groups.size(); ++gi) {
    const SDL_FRect group_tab_strip = chrome.groups[gi].tab_strip;
    if (group_tab_strip.h <= 0.0f) {
      continue;
    }
    const StripTabPalette& group_palette =
        (chrome.groups.size() > 1 && gi != focused_group_index)
            ? unfocused_palette
            : palette;
    if (chrome.groups.size() > 1) {
      render::FillRect(pass.renderer, group_tab_strip, pass.theme.chrome_background);
      render::FillHairline(pass.renderer,
                     MakeRect(group_tab_strip.x,
                              group_tab_strip.y + group_tab_strip.h - kWorkspaceDividerThickness,
                              group_tab_strip.w, kWorkspaceDividerThickness),
                     pass.theme.border);
    }
    const PreparedFrameState::TabStripPaint& strip = pass.frame.editor_strips[gi];
    if (!strip.shown) {
      continue;
    }
    if (strip.placeholder) {
      const render::ScopedRenderClip in_strip(pass.renderer, group_tab_strip);
      DrawStripTab(pass.text, pass.renderer, pass.theme, EmptyTabStripPlaceholderRect(group_tab_strip), "Welcome", {}, {},
                   false, true,
                   StripTabStyle{
                       .text_left_padding = 10.0f,
                       .close_right_reserve = 0.0f,
                       .accent_edge = StripAccentEdge::Top,
                   },
                   group_palette);
      continue;
    }
    DrawTabStripTabs(pass.text, pass.renderer, pass.theme, strip, group_tab_strip, kEditorTabStyle, group_palette,
                     "tab");
    if (strip.dragging) {
      DrawTabDragFeedback(pass.text, pass.renderer, pass.theme, group_tab_strip, strip.drag_tabs, strip.drag_tabs_strip,
                          strip.drag_source, strip.drag_pointer_x, strip.drag_grab_offset_x, kEditorTabStyle,
                          palette);
    }
  }
}

void PaintStatusItem(const ChromePaintPass& pass, const PreparedFrameState::WindowChromePaint::StatusItem& item) {
  const render::PaintElement element(pass.renderer, item.rect, "status-item");
  const SDL_Color tone_fill = ToneForeground(pass.theme, item.tone, pass.theme.chrome_background);
  const bool has_tone = item.tone != StatusTone::Default;
  const bool hovered = item.hovered;
  const SDL_Color text_color = hovered ? pass.theme.text_primary : pass.theme.text_muted;
  if (hovered) {
    DrawSelectableRowBackground(pass.renderer, pass.theme, item.rect, pass.theme.chrome_background, true);
  } else if (has_tone) {
    const SDL_Color tinted = render::BlendColors(pass.theme.chrome_background, tone_fill, 0.28f);
    render::FillRect(pass.renderer, item.rect, SDL_Color{tinted.r, tinted.g, tinted.b, 0xff});
  }
  const SDL_Color row_bg = hovered ? pass.theme.row_highlight
                                        : (has_tone ? render::BlendColors(pass.theme.chrome_background,
                                                                  tone_fill, 0.28f)
                                                    : pass.theme.chrome_background);

  float text_x = item.rect.x + ui::kStatusItemPadding;
  if (!item.icon.empty()) {
    if (const auto shape = editor::GutterIconRegistry::ResolveShape(item.icon)) {
      const SDL_Color icon_color = has_tone ? tone_fill : pass.theme.accent;
      editor::GutterIconRegistry::Draw(pass.renderer, *shape, icon_color, text_x, item.rect.y, ui::kStatusItemIconSize,
                                       item.rect.h);
      text_x += ui::kStatusItemIconSlot;
    }
  }
  float text_right = item.rect.x + item.rect.w - ui::kStatusItemPadding;
  if (item.progress >= 0.0f) {
    constexpr float kBarW = 28.0f;
    const float bar_x = item.rect.x + item.rect.w - kBarW - 6.0f;
    const float bar_h = 4.0f;
    const float bar_y = item.rect.y + (item.rect.h - bar_h) * 0.5f;
    DrawMeterBar(pass.renderer, SDL_FRect{bar_x, bar_y, kBarW, bar_h}, item.progress,
                 MeterTrackColor(pass.theme, row_bg), has_tone ? tone_fill : pass.theme.accent);
    text_right = bar_x - 6.0f;
  }
  const SDL_FRect text_rect =
      MakeRect(text_x, item.rect.y, std::max(0.0f, text_right - text_x), item.rect.h);
  DrawVCenteredTextOn(pass.text, pass.renderer, text_rect, 0.0f, text_color, row_bg,
                      item.text);
}

void PaintBreadcrumbs(const ChromePaintPass& pass) {
  const PreparedFrameState::WindowChromePaint& chrome = pass.frame.window_chrome;
  for (std::size_t gi = 0; gi < chrome.groups.size(); ++gi) {
    const SDL_FRect band = chrome.groups[gi].breadcrumb;
    if (band.w <= 0.0f || band.h <= 0.0f) {
      continue;
    }
    const render::PaintElement element(pass.renderer, band, "breadcrumb");
    DrawVCenteredTextOn(pass.text, pass.renderer, band, chrome.groups[gi].breadcrumb_text_x - band.x,
                        pass.theme.chrome_text, pass.theme.chrome_background, chrome.groups[gi].breadcrumb_label);
  }
}

void PaintDropTarget(const ChromePaintPass& pass, const std::optional<SDL_FRect>& region, std::string_view name) {
  if (!region.has_value()) {
    return;
  }
  const render::PaintElement element(pass.renderer, *region, name);
  const SDL_Color accent = pass.theme.accent;
  render::FillRect(pass.renderer, *region, SDL_Color{accent.r, accent.g, accent.b, 64});
  render::OutlineRect(pass.renderer, *region, accent);
}

void PaintPathDrag(const ChromePaintPass& pass) {
  const PreparedFrameState::WindowChromePaint& chrome = pass.frame.window_chrome;
  PaintDropTarget(pass, chrome.path_drop, "path-drop");
  if (chrome.path_ghost.has_value()) {
    const SDL_FRect& ghost = *chrome.path_ghost;
    const render::PaintElement element(pass.renderer, ghost, "path-ghost");
    render::FillRect(pass.renderer, ghost, pass.theme.surface_raised);
    render::OutlineRect(pass.renderer, ghost, pass.theme.border);
    DrawVCenteredTextOn(pass.text, pass.renderer, ghost, kPathDragGhostPaddingPx, pass.theme.text_primary,
                        pass.theme.surface_raised,
                        pass.text.TruncateToWidthEphemeralView(chrome.path_label, ghost.w - 2.0f * kPathDragGhostPaddingPx));
  }
}

}

void WorkspaceShell::RenderWindowChrome(SDL_Renderer* renderer,
                                        const WorkspaceLayout& layout) const {
  const ChromePaintPass pass{
      .renderer = renderer, .theme = theme_, .text = text_renderer_, .frame = frame_state_};
  const StripTabPalette palette = ChromeTabPalette(theme_);
  PaintMenuBar(pass);
  PaintTitleBar(pass);
  PaintProjectTabs(pass, layout, palette);
  PaintDropTarget(pass, frame_state_.window_chrome.tab_body_drop, "tab-body-drop");
  PaintEditorTabStrips(pass, palette);
  for (const PreparedFrameState::WindowChromePaint::StatusItem& item : frame_state_.window_chrome.status_items) {
    PaintStatusItem(pass, item);
  }
  PaintBreadcrumbs(pass);
  PaintPathDrag(pass);
}

}
