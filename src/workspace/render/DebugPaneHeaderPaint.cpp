#include "workspace/render/DebugPaneHeaderPaint.h"

#include <algorithm>
#include <initializer_list>
#include <string_view>

#include "render/PaintElement.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/debug/DebugToolbarPaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

namespace microide::workspace {

using namespace detail;

namespace {

constexpr float kSectionHeaderGlyphSlot = ui::kRowHeight - ui::kGapS;

void DrawModeGlyph(SDL_Renderer* renderer, DebugPaneMode mode, const SDL_FRect& icon, SDL_Color color) {
  const float cx = icon.x + icon.w * 0.5f;
  const float cy = icon.y + icon.h * 0.5f;
  switch (mode) {
    case DebugPaneMode::CallStack: {
      const float bar_w = std::min(10.0f, icon.w - 4.0f);
      for (int i = -1; i <= 1; ++i) {
        FillRect(renderer, MakeRect(cx - bar_w * 0.5f, cy + static_cast<float>(i) * 3.0f - 0.5f, bar_w, 1.5f),
                 color);
      }
      break;
    }
    case DebugPaneMode::Variables: {
      const float bar_w = std::min(9.0f, icon.w - 4.0f);
      FillRect(renderer, MakeRect(cx - bar_w * 0.5f, cy - 2.5f, bar_w, 1.5f), color);
      FillRect(renderer, MakeRect(cx - bar_w * 0.5f, cy + 1.0f, bar_w, 1.5f), color);
      break;
    }
    case DebugPaneMode::Watch:
      DrawWatchGlyph(renderer, icon, color);
      break;
    case DebugPaneMode::Breakpoints:
      DrawBreakpointGlyph(renderer, icon, color);
      break;
  }
}

struct FactSegment {
  std::string_view text;
  SDL_Color color;
};

void DrawFacts(SDL_Renderer* renderer, const render::TextRenderer& text_renderer, const SDL_FRect& row, float x,
               float right, SDL_Color separator_color, SDL_Color background,
               std::initializer_list<FactSegment> segments) {
  const float separator_width = text_renderer.MeasureWidth(kFactSeparator);
  bool first = true;
  for (const FactSegment& segment : segments) {
    if (segment.text.empty()) {
      continue;
    }
    if (!first) {
      if (right - x <= separator_width) {
        return;
      }
      DrawVCenteredTextOn(text_renderer, renderer, MakeRect(x, row.y, separator_width, row.h), 0.0f, separator_color,
                          background, kFactSeparator);
      x += separator_width;
    }
    first = false;
    const float room = right - x;
    if (room <= 0.0f) {
      return;
    }
    const float natural = text_renderer.MeasureWidth(segment.text);
    if (natural > room) {
      DrawVCenteredTextOn(text_renderer, renderer, MakeRect(x, row.y, room, row.h), 0.0f, segment.color, background,
                          text_renderer.TruncateToWidthEphemeralView(segment.text, room));
      return;
    }
    DrawVCenteredTextOn(text_renderer, renderer, MakeRect(x, row.y, natural, row.h), 0.0f, segment.color, background,
                        segment.text);
    x += natural;
  }
}

}

SDL_FRect DebugSectionHeaderGlyphRect(const SDL_FRect& header) {
  return MakeRect(header.x + ui::kGapM + ui::kGapL + ui::kGapS, header.y, kSectionHeaderGlyphSlot, header.h);
}

void PaintDebugSectionHeader(SDL_Renderer* renderer, const render::Theme& theme,
                             const render::TextRenderer& text_renderer, const DebugSectionHeaderPaint& header) {
  if (header.rect.w <= 0.0f || header.rect.h <= 0.0f) {
    return;
  }
  const render::PaintElement element(renderer, header.rect, "debug-section-header");
  const SDL_Color background = header.hovered ? theme.row_highlight : theme.surface_raised;
  FillRect(renderer, header.rect, background);
  render::FillHairline(renderer, MakeRect(header.rect.x, header.rect.y, header.rect.w, 1.0f), theme.border);
  const float center_y = header.rect.y + header.rect.h * 0.5f;
  DrawChevron(renderer, header.rect.x + ui::kGapM, center_y, !header.collapsed, theme.text_muted);
  const SDL_Color foreground = header.focused ? theme.text_primary : theme.text_secondary;
  const SDL_FRect glyph = DebugSectionHeaderGlyphRect(header.rect);
  DrawModeGlyph(renderer, header.mode, glyph, foreground);
  float x = glyph.x + glyph.w + ui::kGapS;
  const std::string_view count(header.count.data(), header.count_length);
  const float count_width = count.empty() ? 0.0f : text_renderer.MeasureWidth(count) + ui::kGapL;
  const float right = header.rect.x + header.rect.w - ui::kGapL;
  DrawFacts(renderer, text_renderer, header.rect, x, right - count_width, theme.text_muted, background,
            {{header.label, foreground}, {header.detail, theme.text_muted}});
  if (!count.empty() && right - count_width > x) {
    DrawVCenteredTextOn(text_renderer, renderer,
                        MakeRect(right - count_width + ui::kGapL, header.rect.y, count_width, header.rect.h), 0.0f,
                        theme.text_muted, background, count);
  }
}

void PaintDebugPaneHeader(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text_renderer,
                          const PreparedFrameState::DebugToolbarPaint& toolbar, const DebugPaneStatusPaint& status) {
  if (toolbar.visible) {
    const render::PaintElement element(renderer, toolbar.layout.widget, "debug-pane-toolbar");
    FillRect(renderer, toolbar.layout.widget, theme.surface_background);
    PaintDebugToolbarButtons(renderer, theme, toolbar);
  }
  if (status.rect.h > 0.0f) {
    const render::PaintElement element(renderer, status.rect, "debug-pane-status");
    FillRect(renderer, status.rect, theme.surface_background);
    DrawFacts(renderer, text_renderer, status.rect, status.rect.x + ui::kGapL, status.rect.x + status.rect.w - ui::kGapL,
              theme.text_muted, theme.surface_background,
              {{status.state, theme.text_primary},
               {status.reason, theme.text_secondary},
               {status.location, theme.text_secondary}});
  }
}

}
