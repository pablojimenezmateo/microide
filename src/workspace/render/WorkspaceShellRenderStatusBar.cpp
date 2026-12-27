#include "workspace/render/StatusBarPaint.h"
#include "workspace/UiMetrics.h"

#include "workspace/shell/WorkspaceShell.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "render/ScopedRenderClip.h"
#include "workspace/render/NotificationLayout.h"
#include "workspace/render/TonePaint.h"
#include "workspace/services/StatusBarService.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string_view>

namespace microide::workspace {

using namespace detail;

namespace {

SDL_FRect StatusBarHoverRect(const SDL_FRect& row) {
  return MakeRect(row.x - ui::kGapS, row.y, row.w + 2.0f * ui::kGapS, row.h);
}

void DrawStatusGlyph(SDL_Renderer* renderer, StatusGlyph glyph, const SDL_FRect& rect, SDL_Color color) {
  switch (glyph) {
    case StatusGlyph::Host:
      DrawHostGlyph(renderer, rect, color);
      return;
    case StatusGlyph::Branch:
      DrawBranchGlyph(renderer, rect, color);
      return;
    case StatusGlyph::Error:
      DrawErrorGlyph(renderer, rect, color);
      return;
    case StatusGlyph::Warning:
      DrawProblemsGlyph(renderer, rect, color);
      return;
    case StatusGlyph::None:
      return;
  }
}

}

void SettleStatusBarSegments(PreparedFrameState& frame, const render::Theme& theme,
                             const render::TextRenderer& text_renderer,
                             const std::function<bool(const SDL_FRect&)>& pointer_over) {
  frame.status_bar_segments.clear();
  if (!frame.status_bar.visible) {
    return;
  }
  const auto segment_color = [&](const StatusBarSegmentViewModel& seg) -> SDL_Color {
    switch (seg.id) {
      case StatusBarSegmentId::Problems:
        return theme.chrome_text_secondary;
      case StatusBarSegmentId::Lsp:
        return ToneForeground(theme, seg.tone, theme.chrome_text_secondary);
      default:
        break;
    }
    if (seg.clickable) {
      return theme.accent;
    }
    switch (seg.id) {
      case StatusBarSegmentId::Branch:
      case StatusBarSegmentId::LineColumn:
        return theme.chrome_text;
      default:
        return theme.chrome_text_secondary;
    }
  };
  ForEachStatusBarSegmentRect(frame.status_bar, text_renderer,
                              [&](const StatusBarSegmentViewModel& seg, const SDL_FRect& row) {
    const bool hovered = seg.clickable && pointer_over(row);
    const SDL_Color color = hovered ? theme.text_primary : segment_color(seg);
    const StatusSegmentPlacement placement = PlaceStatusSegment(seg, row, text_renderer);
    PreparedFrameState::StatusBarSegmentPaint& segment =
        frame.status_bar_segments.emplace_back(PreparedFrameState::StatusBarSegmentPaint{
            .row = row,
            .color = color,
            .hovered = hovered,
            .dirty_dot = placement.dirty_dot,
            .dirty_dot_color = theme.chrome_text_secondary});
    for (std::size_t i = 0; i < seg.runs.size(); ++i) {
      const StatusRunView& run = seg.runs[i];
      segment.runs.push_back(StatusRunPaint{
          .glyph_rect = placement.runs[i].glyph,
          .glyph = run.glyph,
          .glyph_color = ToneForeground(theme, run.tone, color),
          .text_x = placement.runs[i].text_x,
          .text = run.text,
      });
    }
  });
}

void WorkspaceShell::PrepareStatusBarFrame(const WorkspaceLayout& layout) {
  PreparedFrameState& frame = frame_state_;
  frame.status_bar = RenderViewModelBuilder(context_).BuildStatusBar(layout, status_bar_service_);
  SettleStatusBarSegments(frame, theme_, text_renderer_, [this](const SDL_FRect& row) { return PointerOver(row); });
  std::vector<DerivedDamage::Unit>& units = frame.derived_damage.Begin(DerivedSurface::StatusBar);
  if (frame.status_bar.visible) {
    units.push_back(DerivedDamage::Unit{
        .rect = frame.status_bar.rect,
        .fingerprint = PaintFingerprint()
                           .Add(frame.status_bar.rect)
                           .Add(theme_.chrome_background)
                           .Add(theme_.border)
                           .value()});
    for (const PreparedFrameState::StatusBarSegmentPaint& segment : frame.status_bar_segments) {
      units.push_back(DerivedDamage::Unit{
          .rect = StatusBarHoverRect(segment.row),
          .fingerprint =
              FingerprintOf(segment, segment.hovered ? theme_.row_highlight : theme_.chrome_background)});
    }
  }
  frame.derived_damage.Commit(DerivedSurface::StatusBar,
                              [this](const SDL_FRect& rect) { RequestRedrawRect(rect); });
}

void PaintStatusBar(SDL_Renderer* renderer, const PreparedFrameState& frame, const render::Theme& theme,
                    const render::TextRenderer& text_renderer) {
  if (!frame.status_bar.visible) {
    return;
  }
  const SDL_FRect& bar = frame.status_bar.rect;
  render::FillRect(renderer, bar, theme.chrome_background);
  render::FillHairline(renderer, MakeRect(bar.x, bar.y, bar.w, 1.0f), theme.border);
  for (const PreparedFrameState::StatusBarSegmentPaint& segment : frame.status_bar_segments) {
    const render::PaintElement element(renderer, StatusBarHoverRect(segment.row), "status-segment");
    SDL_Color text_bg = theme.chrome_background;
    if (segment.hovered) {
      DrawSelectableRowBackground(renderer, theme, StatusBarHoverRect(segment.row), theme.chrome_background,
                                  true);
      text_bg = theme.row_highlight;
    }
    for (const StatusRunPaint& run : segment.runs) {
      DrawStatusGlyph(renderer, run.glyph, run.glyph_rect, run.glyph_color);
      DrawVCenteredTextOn(text_renderer, renderer, segment.row, run.text_x - segment.row.x, segment.color, text_bg,
                          run.text);
    }
    if (segment.dirty_dot.w > 0.0f) {
      DrawDirtyDotGlyph(renderer, segment.dirty_dot, segment.dirty_dot_color);
    }
  }
}

}
