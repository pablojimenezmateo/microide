#pragma once

#include "render/DevicePixelSnap.h"
#include "render/PaintElement.h"
#include "render/ClipStableLine.h"
#include "render/GlyphPen.h"
#include "render/ColorMath.h"
#include "render/ScopedRenderClip.h"
#include "render/SurfacePrimitives.h"
#include "util/StringUtil.h"
#include "workspace/StatusTone.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/render/ChoiceGeometry.h"
#include "workspace/render/SingleLineViewMetrics.h"
#include "workspace/render/TabStripAnimation.h"
#include "workspace/render/TonePaint.h"
#include "workspace/services/TabStripService.h"
#include "workspace/shell/WorkspaceShell.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microide::workspace::detail {

using render::CardBackground;
using render::CardStyle;
using render::DrawCardFrame;
using render::DrawTitledCardFrame;

struct TooltipLayout {
  SDL_FRect rect{};
  std::string text;
};

enum class StripAccentEdge {
  Top,
  Bottom,
};

struct StripTabPalette {
  SDL_Color active_fill{};
  SDL_Color inactive_fill{};
  SDL_Color hover_fill{};
  SDL_Color active_text{};
  SDL_Color inactive_text{};
  SDL_Color active_glyph{};
  SDL_Color inactive_glyph{};
  SDL_Color active_accent{};
  SDL_Color inactive_close_hover{};
};

struct StripTabStyle {
  float text_left_padding = 8.0f;
  float badge_size = 0.0f;
  float badge_gap = 0.0f;
  float close_right_reserve = 40.0f;
  StripAccentEdge accent_edge = StripAccentEdge::Top;
};

inline constexpr StripTabStyle kProjectTabStyle{
    .text_left_padding = 10.0f,
    .badge_size = 16.0f,
    .badge_gap = 8.0f,
    .close_right_reserve = 46.0f,
    .accent_edge = StripAccentEdge::Top,
};

inline constexpr StripTabStyle kEditorTabStyle{
    .text_left_padding = 10.0f,
    .close_right_reserve = 46.0f,
    .accent_edge = StripAccentEdge::Top,
};

inline void FillRect(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  render::FillRect(renderer, rect, color);
}

inline void OutlineRect(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  render::OutlineRect(renderer, rect, color);
}

inline void DrawActionLabel(const render::TextRenderer& text_renderer,
                            SDL_Renderer* renderer,
                            const SDL_FRect& rect,
                            SDL_Color ink,
                            std::string_view label) {
  const float line_height = text_renderer.LineHeight();
  if (rect.h + render::kSnapEdgeNoise < line_height) {
    return;
  }
  const std::string_view fitted = text_renderer.TruncateToWidthEphemeralView(label, rect.w);
  const float x = rect.x + std::floor(std::max(0.0f, rect.w - text_renderer.MeasureWidth(fitted)) * 0.5f);
  const float y = rect.y + std::floor(std::max(0.0f, rect.h - line_height) * 0.5f);
  text_renderer.DrawString(renderer, x, y, ink, fitted);
}

struct TextActionState {
  bool enabled = true;
  bool hovered = false;
  bool on = false;
};

inline void DrawPrimaryAction(const render::TextRenderer& text_renderer,
                              SDL_Renderer* renderer,
                              const render::Theme& theme,
                              const SDL_FRect& rect,
                              std::string_view label,
                              const TextActionState& state) {
  if (rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  FillRect(renderer, rect,
           !state.enabled  ? theme.surface_raised
           : state.hovered ? render::PrimaryActionHoverFill(theme.accent, theme.text_primary)
                           : theme.accent);
  DrawActionLabel(text_renderer, renderer, rect, state.enabled ? theme.chrome_background : theme.text_muted, label);
}

inline void FillUnboxedAction(SDL_Renderer* renderer, const render::Theme& theme, const SDL_FRect& rect,
                              const TextActionState& state) {
  if (state.enabled && (state.hovered || state.on)) {
    FillRect(renderer, rect, theme.row_highlight);
  }
}

inline void DrawTextAction(const render::TextRenderer& text_renderer,
                           SDL_Renderer* renderer,
                           const render::Theme& theme,
                           const SDL_FRect& rect,
                           std::string_view label,
                           const TextActionState& state) {
  if (rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  FillUnboxedAction(renderer, theme, rect, state);
  DrawActionLabel(text_renderer, renderer, rect, state.enabled ? theme.accent : theme.text_disabled, label);
}

inline void DrawTextToggle(const render::TextRenderer& text_renderer,
                           SDL_Renderer* renderer,
                           const render::Theme& theme,
                           const SDL_FRect& rect,
                           std::string_view label,
                           const TextActionState& state) {
  if (rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  FillUnboxedAction(renderer, theme, rect, state);
  DrawActionLabel(text_renderer, renderer, rect,
                  !state.enabled                  ? theme.text_disabled
                  : (state.on || state.hovered) ? theme.text_primary
                                                : theme.text_secondary,
                  label);
}

inline void DrawPickOneSegment(const render::TextRenderer& text_renderer,
                               SDL_Renderer* renderer,
                               const render::Theme& theme,
                               const SDL_FRect& rect,
                               std::string_view label,
                               const TextActionState& state) {
  if (rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  FillUnboxedAction(renderer, theme, rect, TextActionState{.enabled = state.enabled, .hovered = state.hovered});
  DrawActionLabel(text_renderer, renderer, rect,
                  !state.enabled                ? theme.text_disabled
                  : (state.on || state.hovered) ? theme.text_primary
                                                : theme.text_secondary,
                  label);
  if (state.on) {
    FillRect(renderer, SDL_FRect{rect.x, rect.y + rect.h - ui::kAccentBar, rect.w, ui::kAccentBar}, theme.accent);
  }
}

inline void DrawSelectableRowBackground(SDL_Renderer* renderer,
                                        const render::Theme& theme,
                                        const SDL_FRect& rect,
                                        SDL_Color base_fill,
                                        bool emphasized,
                                        bool accent_strip = false,
                                        SDL_Color accent_color = SDL_Color{}) {
  const SDL_Color fill = emphasized ? theme.row_highlight : base_fill;
  FillRect(renderer, rect, fill);
  if (emphasized && accent_strip) {
    const SDL_Color strip = accent_color.a == 0 ? theme.accent : accent_color;
    FillRect(renderer, SDL_FRect{rect.x, rect.y, 2.0f, rect.h}, strip);
  }
}

inline void DrawSingleLineTextTail(const render::TextRenderer& text_renderer, SDL_Renderer* renderer, float x,
                                   float y, float available_width, SDL_Color foreground, std::string_view text) {
  if (available_width <= 0.0f || text.empty()) {
    return;
  }
  const std::size_t start = FittingTailStart(
      text, available_width, [&text_renderer](std::string_view tail) { return text_renderer.MeasureWidth(tail); });
  if (start < text.size()) {
    text_renderer.DrawString(renderer, x, y, foreground, text.substr(start));
  }
}

inline void DrawTextFieldFrame(SDL_Renderer* renderer,
                               const render::Theme& theme,
                               const SDL_FRect& rect,
                               bool active) {
  FillRect(renderer, rect, theme.surface_background);
  OutlineRect(renderer, rect, active ? theme.accent : theme.border);
}

inline std::string_view DiagnosticSeverityLabel(editor::DiagnosticSeverity severity) {
  switch (severity) {
    case editor::DiagnosticSeverity::Error:
      return "Error";
    case editor::DiagnosticSeverity::Warning:
      return "Warning";
    case editor::DiagnosticSeverity::Info:
      return "Info";
    case editor::DiagnosticSeverity::Hint:
      return "Hint";
  }
  return "Diagnostic";
}

inline void DrawScrollbarTrack(SDL_Renderer* renderer,
                               const render::Theme& theme,
                               const SDL_FRect& track) {
  if (renderer == nullptr || track.w <= 0.0f || track.h <= 0.0f) {
    return;
  }

  FillRect(renderer, track, theme.surface_raised);
}

inline void DrawScrollbarThumb(SDL_Renderer* renderer,
                               const render::Theme& theme,
                               const SDL_FRect& thumb,
                               bool active = false) {
  if (renderer == nullptr || thumb.w <= 0.0f || thumb.h <= 0.0f) {
    return;
  }

  const SDL_Color thumb_color =
      active ? theme.accent : render::BlendColors(theme.text_muted, theme.surface_raised, 0.6f);
  FillRect(renderer, thumb, thumb_color);
}

inline void DrawScrollbar(SDL_Renderer* renderer,
                          const render::Theme& theme,
                          const SDL_FRect& track,
                          const SDL_FRect& thumb,
                          bool active = false) {
  DrawScrollbarTrack(renderer, theme, track);
  DrawScrollbarThumb(renderer, theme, thumb, active);
}

inline char GitMarker(project::GitFileStatus status) {
  switch (status) {
    case project::GitFileStatus::Conflicted:
      return '!';
    case project::GitFileStatus::Modified:
      return 'M';
    case project::GitFileStatus::Added:
      return 'A';
    case project::GitFileStatus::Deleted:
      return 'D';
    case project::GitFileStatus::Untracked:
      return 'U';
    case project::GitFileStatus::Clean:
    default:
      return ' ';
  }
}

inline SDL_Color GitMarkerColor(const render::Theme& theme, project::GitFileStatus status) {
  switch (status) {
    case project::GitFileStatus::Conflicted:
      return theme.accent;
    case project::GitFileStatus::Modified:
      return theme.diff_modified;
    case project::GitFileStatus::Added:
      return theme.diff_added;
    case project::GitFileStatus::Deleted:
      return theme.diff_deleted;
    case project::GitFileStatus::Untracked:
      return theme.accent;
    case project::GitFileStatus::Clean:
    default:
      return theme.text_disabled;
  }
}

inline void DrawChevron(SDL_Renderer* renderer,
                        float x,
                        float center_y,
                        bool expanded,
                        SDL_Color color) {
  render::GlyphPen pen(renderer, color);
  if (expanded) {
    pen.Line(x, center_y - 2.0f, x + ui::kChevronWidth * 0.5f, center_y + 2.0f);
    pen.Line(x + ui::kChevronWidth, center_y - 2.0f, x + ui::kChevronWidth * 0.5f, center_y + 2.0f);
    return;
  }

  pen.Line(x + 2.0f, center_y - 4.0f, x + 6.0f, center_y);
  pen.Line(x + 2.0f, center_y + 4.0f, x + 6.0f, center_y);
}

inline void DrawCloseGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr || rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  render::GlyphPen pen(renderer, color);

  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  pen.Line(cx - 3.0f, cy - 3.0f, cx + 3.0f, cy + 3.0f);
  pen.Line(cx + 3.0f, cy - 3.0f, cx - 3.0f, cy + 3.0f);
}

inline void DrawPlayGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  const float base_x = std::floor(rect.x + rect.w * 0.38f);
  const float tip_x = std::floor(rect.x + rect.w * 0.66f);
  const float half_h = std::floor(rect.h * 0.22f);
  const int rows = static_cast<int>(half_h * 2.0f);
  for (int i = 0; i <= rows; ++i) {
    const float row_y = cy - half_h + static_cast<float>(i);
    const float t = half_h > 0.0f ? std::fabs(row_y - cy) / half_h : 0.0f;
    const float right = tip_x - (tip_x - base_x) * t;
    if (right <= base_x) {
      continue;
    }
    const SDL_FRect span{base_x, row_y, right - base_x, 1.0f};
    pen.Fill(span);
  }
}

inline void DrawPauseGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  const float bar_h = std::floor(rect.h * 0.34f);
  const SDL_FRect left{cx - 4.0f, cy - bar_h * 0.5f, 2.0f, bar_h};
  const SDL_FRect right{cx + 2.0f, cy - bar_h * 0.5f, 2.0f, bar_h};
  pen.Fill(left);
  pen.Fill(right);
}

inline void DrawStopGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float side = std::floor(rect.h * 0.34f);
  const SDL_FRect square{std::floor(rect.x + (rect.w - side) * 0.5f),
                         std::floor(rect.y + (rect.h - side) * 0.5f), side, side};
  pen.Fill(square);
}

inline void DrawStepOverGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  constexpr float kPi = 3.14159265f;
  const float cx = std::floor(rect.x + rect.w * 0.5f) + 0.5f;
  const float cy = std::floor(rect.y + rect.h * 0.52f) + 0.5f;
  const float r = std::max(3.0f, rect.w * 0.26f);
  pen.Arc(cx, cy, r, kPi, 2.0f * kPi);
  const float tip_x = std::floor(cx + r);
  pen.Line(tip_x - 3.0f, cy - 3.0f, tip_x, cy);
  pen.Line(tip_x + 3.0f, cy - 3.0f, tip_x, cy);
  pen.Dot(cx, cy + 4.0f);
}

inline void DrawStepIntoGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float top = std::floor(rect.y + rect.h * 0.30f);
  const float tip = std::floor(rect.y + rect.h * 0.58f);
  pen.Line(cx, top, cx, tip);
  pen.Line(cx - 3.0f, tip - 3.0f, cx, tip);
  pen.Line(cx + 3.0f, tip - 3.0f, cx, tip);
  pen.Dot(cx, std::floor(rect.y + rect.h * 0.76f));
}

inline void DrawStepOutGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float bottom = std::floor(rect.y + rect.h * 0.56f);
  const float tip = std::floor(rect.y + rect.h * 0.28f);
  pen.Line(cx, bottom, cx, tip);
  pen.Line(cx - 3.0f, tip + 3.0f, cx, tip);
  pen.Line(cx + 3.0f, tip + 3.0f, cx, tip);
  pen.Dot(cx, std::floor(rect.y + rect.h * 0.76f));
}

inline void DrawRestartGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  constexpr float kPi = 3.14159265f;
  const float cx = std::floor(rect.x + rect.w * 0.5f) + 0.5f;
  const float cy = std::floor(rect.y + rect.h * 0.5f) + 0.5f;
  const float r = std::max(3.0f, rect.h * 0.28f);
  constexpr float kStart = -0.30f * kPi;
  pen.Arc(cx, cy, r, kStart, kStart + 1.62f * kPi);
  const float hx = std::floor(cx + r * std::cos(kStart));
  const float hy = std::floor(cy + r * std::sin(kStart));
  pen.Line(hx, hy, hx - 4.0f, hy - 1.0f);
  pen.Line(hx, hy, hx - 1.0f, hy + 4.0f);
}

inline void DrawReverseContinueGlyph(SDL_Renderer* renderer, const SDL_FRect& rect,
                                     SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  const float base_x = std::floor(rect.x + rect.w * 0.62f);
  const float tip_x = std::floor(rect.x + rect.w * 0.34f);
  const float half_h = std::floor(rect.h * 0.22f);
  const int rows = static_cast<int>(half_h * 2.0f);
  for (int i = 0; i <= rows; ++i) {
    const float row_y = cy - half_h + static_cast<float>(i);
    const float t = half_h > 0.0f ? std::fabs(row_y - cy) / half_h : 0.0f;
    const float left = tip_x + (base_x - tip_x) * t;
    if (left >= base_x) {
      continue;
    }
    const SDL_FRect span{left, row_y, base_x - left, 1.0f};
    pen.Fill(span);
  }
}

inline void DrawStepBackGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  constexpr float kPi = 3.14159265f;
  const float cx = std::floor(rect.x + rect.w * 0.5f) + 0.5f;
  const float cy = std::floor(rect.y + rect.h * 0.52f) + 0.5f;
  const float r = std::max(3.0f, rect.w * 0.26f);
  pen.Arc(cx, cy, r, kPi, 2.0f * kPi);
  const float tip_x = std::floor(cx - r);
  pen.Line(tip_x - 3.0f, cy - 3.0f, tip_x, cy);
  pen.Line(tip_x + 3.0f, cy - 3.0f, tip_x, cy);
  pen.Dot(cx, cy + 4.0f);
}

inline void DrawCheckGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);

  const float left = std::floor(rect.x + rect.w * 0.22f);
  const float mid_x = std::floor(rect.x + rect.w * 0.43f);
  const float right = std::floor(rect.x + rect.w * 0.82f);
  const float mid_y = std::floor(rect.y + rect.h * 0.50f);
  const float low_y = std::floor(rect.y + rect.h * 0.70f);
  const float top_y = std::floor(rect.y + rect.h * 0.30f);
  pen.Line(left, mid_y, mid_x, low_y);
  pen.Line(mid_x, low_y, right, top_y);
}

inline void DrawPlusGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);

  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  pen.Line(cx - 4.0f, cy, cx + 4.0f, cy);
  pen.Line(cx, cy - 4.0f, cx, cy + 4.0f);
}

inline void DrawGlyphDot(SDL_Renderer* renderer, float cx, float cy, SDL_Color color) {
  render::GlyphPen pen(renderer, color);
  pen.Dot(cx, cy);
}

inline void DrawFolderGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  const SDL_FRect body{cx - 5.0f, cy - 2.0f, 10.0f, 7.0f};
  pen.Outline(body);
  pen.Line(cx - 5.0f, cy - 2.0f, cx - 3.0f, cy - 4.0f);
  pen.Line(cx - 3.0f, cy - 4.0f, cx, cy - 4.0f);
  pen.Line(cx, cy - 4.0f, cx, cy - 2.0f);
}

inline void DrawSearchGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  const float lx = cx - 1.0f;
  const float ly = cy - 1.0f;
  pen.Line(lx, ly - 4.0f, lx + 4.0f, ly);
  pen.Line(lx + 4.0f, ly, lx, ly + 4.0f);
  pen.Line(lx, ly + 4.0f, lx - 4.0f, ly);
  pen.Line(lx - 4.0f, ly, lx, ly - 4.0f);
  pen.Line(lx + 2.0f, ly + 2.0f, cx + 5.0f, cy + 5.0f);
}

inline void DrawBranchGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  const float trunk_x = cx - 3.0f;
  pen.Line(trunk_x, cy - 5.0f, trunk_x, cy + 5.0f);
  pen.Line(trunk_x, cy + 1.0f, cx + 3.0f, cy - 3.0f);
  pen.Dot(trunk_x, cy - 5.0f);
  pen.Dot(trunk_x, cy + 5.0f);
  pen.Dot(cx + 3.0f, cy - 4.0f);
}

inline void DrawPromptGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  pen.Line(cx - 5.0f, cy - 4.0f, cx - 1.0f, cy);
  pen.Line(cx - 1.0f, cy, cx - 5.0f, cy + 4.0f);
  pen.Line(cx + 1.0f, cy + 4.0f, cx + 5.0f, cy + 4.0f);
}

inline void DrawEllipsisGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  pen.Dot(cx - 4.0f, cy);
  pen.Dot(cx, cy);
  pen.Dot(cx + 4.0f, cy);
}

struct GlyphCenter {
  float x = 0.0f;
  float y = 0.0f;
};

inline GlyphCenter CenterOfGlyph(const SDL_FRect& rect) {
  return GlyphCenter{std::floor(rect.x + rect.w * 0.5f), std::floor(rect.y + rect.h * 0.5f)};
}

enum class GlyphDirection : std::uint8_t {
  Up,
  Down,
  Left,
  Right,
};

inline void DrawChevronGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, GlyphDirection direction,
                             SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  if (direction == GlyphDirection::Up || direction == GlyphDirection::Down) {
    const float toward = direction == GlyphDirection::Up ? -2.0f : 2.0f;
    pen.Line(c.x - 3.0f, c.y - toward, c.x, c.y + toward);
    pen.Line(c.x + 3.0f, c.y - toward, c.x, c.y + toward);
    return;
  }
  const float toward = direction == GlyphDirection::Left ? -2.0f : 2.0f;
  pen.Line(c.x - toward, c.y - 4.0f, c.x + toward, c.y);
  pen.Line(c.x - toward, c.y + 4.0f, c.x + toward, c.y);
}

inline SDL_Color InRowControlHoverFill(const render::Theme& theme, SDL_Color row_background) {
  return render::BlendColors(row_background, theme.text_primary, 0.1f);
}

inline void DrawInRowChevronButton(SDL_Renderer* renderer,
                                   const render::Theme& theme,
                                   const SDL_FRect& rect,
                                   GlyphDirection direction,
                                   bool hovered,
                                   SDL_Color row_background) {
  if (rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  if (hovered) {
    FillRect(renderer, rect, InRowControlHoverFill(theme, row_background));
  }
  DrawChevronGlyph(renderer, rect, direction, hovered ? theme.text_primary : theme.text_secondary);
}

struct StepperPaint {
  SDL_FRect decrease{};
  SDL_FRect value{};
  SDL_FRect increase{};
  std::string_view shown;
  bool decrease_hovered = false;
  bool increase_hovered = false;
};

inline void DrawStepper(const render::TextRenderer& text_renderer,
                        SDL_Renderer* renderer,
                        const render::Theme& theme,
                        const StepperPaint& stepper,
                        SDL_Color row_background) {
  DrawInRowChevronButton(renderer, theme, stepper.decrease, GlyphDirection::Left, stepper.decrease_hovered,
                         row_background);
  DrawActionLabel(text_renderer, renderer, stepper.value, theme.text_primary, stepper.shown);
  DrawInRowChevronButton(renderer, theme, stepper.increase, GlyphDirection::Right, stepper.increase_hovered,
                         row_background);
}

inline void DrawChoice(const render::TextRenderer& text_renderer,
                       SDL_Renderer* renderer,
                       const render::Theme& theme,
                       const SDL_FRect& rect,
                       std::string_view label,
                       bool hovered,
                       SDL_Color row_background) {
  if (rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  if (hovered) {
    FillRect(renderer, rect, InRowControlHoverFill(theme, row_background));
  }
  const float chevron_w = std::min(kChoiceChevronSlot, rect.w);
  const std::string_view fitted = text_renderer.TruncateToWidthEphemeralView(label, ChoiceLabelRoom(rect.w));
  const float y = rect.y + std::floor(std::max(0.0f, rect.h - text_renderer.LineHeight()) * 0.5f);
  text_renderer.DrawString(renderer, rect.x + kChoiceLabelInset, y, theme.accent, fitted);
  DrawChevronGlyph(renderer, SDL_FRect{rect.x + rect.w - chevron_w, rect.y, chevron_w, rect.h}, GlyphDirection::Down,
                   hovered ? theme.text_primary : theme.text_secondary);
}

inline void DrawErrorGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Fill(SDL_FRect{c.x - 4.0f, c.y - 4.0f, 8.0f, 8.0f});
}

inline void DrawDirtyDotGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Fill(SDL_FRect{c.x - 3.0f, c.y - 3.0f, 6.0f, 6.0f});
}

inline void DrawClockGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Span(c.x - 2.0f, c.x + 2.0f, c.y - 5.0f);
  pen.Span(c.x - 2.0f, c.x + 2.0f, c.y + 5.0f);
  pen.Line(c.x - 5.0f, c.y - 2.0f, c.x - 5.0f, c.y + 2.0f);
  pen.Line(c.x + 5.0f, c.y - 2.0f, c.x + 5.0f, c.y + 2.0f);
  pen.Line(c.x - 4.0f, c.y - 3.0f, c.x - 3.0f, c.y - 4.0f);
  pen.Line(c.x + 3.0f, c.y - 4.0f, c.x + 4.0f, c.y - 3.0f);
  pen.Line(c.x - 4.0f, c.y + 3.0f, c.x - 3.0f, c.y + 4.0f);
  pen.Line(c.x + 3.0f, c.y + 4.0f, c.x + 4.0f, c.y + 3.0f);
  pen.Line(c.x, c.y - 3.0f, c.x, c.y);
  pen.Line(c.x, c.y, c.x + 2.0f, c.y);
}

inline void DrawHostGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Outline(SDL_FRect{c.x - 5.0f, c.y - 5.0f, 11.0f, 8.0f});
  pen.Line(c.x, c.y + 3.0f, c.x, c.y + 5.0f);
  pen.Span(c.x - 2.0f, c.x + 2.0f, c.y + 5.0f);
}

inline void DrawInSelectionGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Span(c.x - 5.0f, c.x + 4.0f, c.y - 4.0f);
  pen.Span(c.x - 5.0f, c.x + 4.0f, c.y + 4.0f);
  pen.Fill(SDL_FRect{c.x - 3.0f, c.y - 1.0f, 7.0f, 2.0f});
}

inline void DrawReplaceGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Span(c.x - 5.0f, c.x + 3.0f, c.y - 3.0f);
  pen.Line(c.x + 1.0f, c.y - 5.0f, c.x + 3.0f, c.y - 3.0f);
  pen.Line(c.x + 3.0f, c.y - 3.0f, c.x + 1.0f, c.y - 1.0f);
  pen.Span(c.x - 3.0f, c.x + 5.0f, c.y + 3.0f);
  pen.Line(c.x - 1.0f, c.y + 1.0f, c.x - 3.0f, c.y + 3.0f);
  pen.Line(c.x - 3.0f, c.y + 3.0f, c.x - 1.0f, c.y + 5.0f);
}

inline void DrawReplaceAllGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Span(c.x - 5.0f, c.x + 4.0f, c.y - 4.0f);
  pen.Span(c.x - 5.0f, c.x + 4.0f, c.y);
  pen.Span(c.x - 5.0f, c.x + 4.0f, c.y + 4.0f);
  pen.Line(c.x + 2.0f, c.y + 2.0f, c.x + 4.0f, c.y + 4.0f);
  pen.Line(c.x + 4.0f, c.y + 4.0f, c.x + 2.0f, c.y + 6.0f);
}

inline void DrawKeyboardGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Outline(SDL_FRect{c.x - 6.0f, c.y - 4.0f, 13.0f, 9.0f});
  for (float key = -4.0f; key <= 4.0f; key += 2.0f) {
    pen.Point(c.x + key, c.y - 2.0f);
  }
  pen.Span(c.x - 3.0f, c.x + 3.0f, c.y + 2.0f);
}

inline void DrawOutlineGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Line(c.x - 5.0f, c.y - 4.0f, c.x + 4.0f, c.y - 4.0f);
  pen.Line(c.x - 4.0f, c.y - 3.0f, c.x - 4.0f, c.y + 4.0f);
  pen.Line(c.x - 3.0f, c.y, c.x - 2.0f, c.y);
  pen.Line(c.x - 3.0f, c.y + 4.0f, c.x - 2.0f, c.y + 4.0f);
  pen.Line(c.x, c.y, c.x + 5.0f, c.y);
  pen.Line(c.x, c.y + 4.0f, c.x + 5.0f, c.y + 4.0f);
}

inline void DrawNoteGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Line(c.x - 4.0f, c.y - 5.0f, c.x + 1.0f, c.y - 5.0f);
  pen.Line(c.x + 1.0f, c.y - 5.0f, c.x + 4.0f, c.y - 2.0f);
  pen.Line(c.x + 4.0f, c.y - 2.0f, c.x + 4.0f, c.y + 5.0f);
  pen.Line(c.x - 4.0f, c.y + 5.0f, c.x + 4.0f, c.y + 5.0f);
  pen.Line(c.x - 4.0f, c.y - 5.0f, c.x - 4.0f, c.y + 5.0f);
  pen.Line(c.x - 2.0f, c.y, c.x + 2.0f, c.y);
  pen.Line(c.x - 2.0f, c.y + 2.0f, c.x + 2.0f, c.y + 2.0f);
}

inline void DrawListGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  for (const float y : {c.y - 4.0f, c.y, c.y + 4.0f}) {
    pen.Dot(c.x - 4.0f, y);
    pen.Line(c.x - 1.0f, y, c.x + 5.0f, y);
  }
}

inline void DrawReadingViewGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  for (const float side : {-1.0f, 1.0f}) {
    pen.Line(c.x + side * 5.0f, c.y - 4.0f, c.x + side * 1.0f, c.y - 3.0f);
    pen.Line(c.x + side * 5.0f, c.y + 4.0f, c.x + side * 1.0f, c.y + 5.0f);
    pen.Line(c.x + side * 5.0f, c.y - 4.0f, c.x + side * 5.0f, c.y + 4.0f);
    pen.Line(c.x + side * 3.0f, c.y - 1.0f, c.x + side * 2.0f, c.y - 1.0f);
    pen.Line(c.x + side * 3.0f, c.y + 2.0f, c.x + side * 2.0f, c.y + 2.0f);
  }
  pen.Line(c.x, c.y - 3.0f, c.x, c.y + 5.0f);
}

inline void DrawProblemsGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Line(c.x, c.y - 5.0f, c.x - 5.0f, c.y + 4.0f);
  pen.Line(c.x, c.y - 5.0f, c.x + 5.0f, c.y + 4.0f);
  pen.Line(c.x - 5.0f, c.y + 4.0f, c.x + 5.0f, c.y + 4.0f);
  pen.Line(c.x, c.y - 2.0f, c.x, c.y + 1.0f);
  pen.Point(c.x, c.y + 3.0f);
}

inline void DrawSettingsGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Arc(c.x, c.y, 3.0f, 0.0f, 6.2832f);
  pen.Line(c.x, c.y - 5.0f, c.x, c.y - 4.0f);
  pen.Line(c.x, c.y + 4.0f, c.x, c.y + 5.0f);
  pen.Line(c.x - 5.0f, c.y, c.x - 4.0f, c.y);
  pen.Line(c.x + 4.0f, c.y, c.x + 5.0f, c.y);
  pen.Line(c.x - 4.0f, c.y - 4.0f, c.x - 3.0f, c.y - 3.0f);
  pen.Line(c.x + 4.0f, c.y - 4.0f, c.x + 3.0f, c.y - 3.0f);
  pen.Line(c.x - 4.0f, c.y + 4.0f, c.x - 3.0f, c.y + 3.0f);
  pen.Line(c.x + 4.0f, c.y + 4.0f, c.x + 3.0f, c.y + 3.0f);
}

inline void DrawWatchGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  for (const float side : {-1.0f, 1.0f}) {
    pen.Line(c.x - 5.0f, c.y, c.x - 2.0f, c.y + side * 3.0f);
    pen.Line(c.x - 2.0f, c.y + side * 3.0f, c.x + 2.0f, c.y + side * 3.0f);
    pen.Line(c.x + 2.0f, c.y + side * 3.0f, c.x + 5.0f, c.y);
  }
  pen.Dot(c.x + 1.0f, c.y + 1.0f);
}

inline void DrawBreakpointGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  for (int dy = -4; dy <= 4; ++dy) {
    const int distance = dy < 0 ? -dy : dy;
    const float half = distance <= 2 ? 4.0f : 6.0f - static_cast<float>(distance);
    pen.FillRow(c.x - half, c.x + half, c.y + static_cast<float>(dy));
  }
}

inline void DrawCollapseGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Outline(SDL_FRect{c.x - 4.0f, c.y - 4.0f, 9.0f, 9.0f});
  pen.Line(c.x - 2.0f, c.y, c.x + 2.0f, c.y);
}

inline void DrawDiscardGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Arc(c.x + 1.0f, c.y + 1.0f, 4.0f, 3.1416f, 6.2832f);
  pen.Line(c.x + 5.0f, c.y + 1.0f, c.x + 5.0f, c.y + 4.0f);
  pen.Line(c.x - 3.0f, c.y + 2.0f, c.x - 5.0f, c.y);
  pen.Line(c.x - 3.0f, c.y + 2.0f, c.x - 1.0f, c.y);
}

inline void DrawCommentGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Outline(SDL_FRect{c.x - 5.0f, c.y - 5.0f, 11.0f, 7.0f});
  pen.Line(c.x - 2.0f, c.y + 2.0f, c.x - 4.0f, c.y + 4.0f);
  pen.Line(c.x - 2.0f, c.y - 2.0f, c.x + 2.0f, c.y - 2.0f);
}

inline void DrawSyncGlyph(SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);
  const GlyphCenter c = CenterOfGlyph(rect);
  pen.Arc(c.x, c.y, 4.0f, 3.4558f, 5.9690f);
  pen.Arc(c.x, c.y, 4.0f, 0.3142f, 2.8274f);
  pen.Line(c.x + 4.0f, c.y - 1.0f, c.x + 4.0f, c.y - 4.0f);
  pen.Line(c.x + 4.0f, c.y - 1.0f, c.x + 1.0f, c.y - 1.0f);
  pen.Line(c.x - 4.0f, c.y + 1.0f, c.x - 4.0f, c.y + 4.0f);
  pen.Line(c.x - 4.0f, c.y + 1.0f, c.x - 1.0f, c.y + 1.0f);
}

inline bool StripTabCloseGlyphFits(const SDL_FRect& tab, const SDL_FRect& close) {
  if (close.w <= 0.0f || close.h <= 0.0f) {
    return false;
  }
  const float cx = std::floor(close.x + close.w * 0.5f);
  const float cy = std::floor(close.y + close.h * 0.5f);
  return cx - 3.0f >= tab.x && cx + 4.0f <= tab.x + tab.w && cy - 3.0f >= tab.y && cy + 4.0f <= tab.y + tab.h;
}

inline void DrawHoverableCloseGlyph(SDL_Renderer* renderer,
                                    const SDL_FRect& rect,
                                    bool hovered,
                                    SDL_Color color,
                                    SDL_Color hover_color) {
  DrawCloseGlyph(renderer, rect, hovered ? hover_color : color);
}

inline void DrawStripTabCloseGlyph(SDL_Renderer* renderer, const SDL_FRect& tab, const SDL_FRect& close,
                                   bool hovered, SDL_Color color, SDL_Color hover_color) {
  if (StripTabCloseGlyphFits(tab, close)) {
    DrawHoverableCloseGlyph(renderer, close, hovered, color, hover_color);
  }
}


inline void DrawWindowControlGlyph(SDL_Renderer* renderer,
                                   const SDL_FRect& rect,
                                   WorkspaceShell::WindowControlButtonId id,
                                   SDL_Color color,
                                   bool expanded) {
  if (renderer == nullptr) {
    return;
  }
  render::GlyphPen pen(renderer, color);

  const float left = rect.x + 4.0f;
  const float right = rect.x + rect.w - 4.0f;
  const float top = rect.y + 4.0f;
  const float bottom = rect.y + rect.h - 4.0f;
  const float center_y = rect.y + rect.h * 0.5f;

  switch (id) {
    case WorkspaceShell::WindowControlButtonId::Minimize:
      pen.Line(left, center_y + 2.0f, right, center_y + 2.0f);
      return;
    case WorkspaceShell::WindowControlButtonId::Maximize:
      if (expanded) {
        const SDL_FRect back = SDL_FRect{left + 1.5f, top + 3.0f, rect.w - 9.0f, rect.h - 9.0f};
        const SDL_FRect front = SDL_FRect{left - 1.0f, top + 1.0f, rect.w - 9.0f, rect.h - 9.0f};
        pen.Outline(back);
        pen.Outline(front);
      } else {
        const SDL_FRect outline = SDL_FRect{left, top + 1.0f, rect.w - 2.0f * ui::kGapS, rect.h - 2.0f * ui::kGapS};
        pen.Outline(outline);
      }
      return;
    case WorkspaceShell::WindowControlButtonId::Close:
      pen.Line(left, top, right, bottom);
      pen.Line(right, top, left, bottom);
      return;
  }
}

inline void DrawText(const render::TextRenderer& text_renderer,
                     SDL_Renderer* renderer,
                     float x,
                     float y,
                     SDL_Color foreground,
                     std::string_view text) {
  text_renderer.DrawString(renderer, x, y, foreground, text);
}

inline void DrawTextOn(const render::TextRenderer& text_renderer,
                       SDL_Renderer* renderer,
                       float x,
                       float y,
                       SDL_Color foreground,
                       SDL_Color background,
                       std::string_view text) {
  text_renderer.DrawStringOn(renderer, x, y, foreground, background, text);
}

template <typename EmitFn>
inline std::size_t ForEachWrappedLabelLine(const render::TextRenderer& text_renderer,
                                           std::string_view text,
                                           float max_width,
                                           std::size_t max_lines,
                                           EmitFn&& emit) {
  if (text.empty() || max_width <= 0.0f || max_lines == 0) {
    return 0;
  }

  std::size_t emitted = 0;
  std::size_t line_start = 0;
  std::size_t line_end = 0;
  std::size_t word_start = 0;
  const auto push = [&](std::string_view line) {
    emit(emitted, line);
    ++emitted;
  };

  while (word_start < text.size()) {
    const std::size_t space = text.find(' ', word_start);
    const std::size_t word_end = space == std::string_view::npos ? text.size() : space;
    const std::string_view candidate = text.substr(line_start, word_end - line_start);
    if (line_start != word_start && text_renderer.MeasureWidth(candidate) > max_width) {
      if (emitted + 1 == max_lines) {
        push(text_renderer.TruncateToWidthEphemeralView(text.substr(line_start), max_width));
        return emitted;
      }
      push(text_renderer.TruncateToWidthEphemeralView(text.substr(line_start, line_end - line_start), max_width));
      line_start = word_start;
    }
    line_end = word_end;
    word_start = space == std::string_view::npos ? text.size() : space + 1;
  }
  push(text_renderer.TruncateToWidthEphemeralView(text.substr(line_start), max_width));
  return emitted;
}

inline constexpr std::size_t kWrapAsTheBoxHolds = static_cast<std::size_t>(-1);

inline TooltipLayout BuildTooltipLayout(const render::TextRenderer& text_renderer,
                                        std::string_view label,
                                        float max_width,
                                        float min_width = 160.0f) {
  const float clamped_max = std::max(min_width, max_width);
  std::string text;
  float widest = 0.0f;
  std::size_t lines = 0;
  const auto emit = [&](std::size_t, std::string_view line) {
    widest = std::max(widest, text_renderer.MeasureWidth(line));
    if (lines++ > 0) {
      text.push_back('\n');
    }
    text.append(line);
  };
  util::ForEachLine(label, [&](std::string_view line) {
    if (line.empty()) {
      emit(0, line);
      return;
    }
    ForEachWrappedLabelLine(text_renderer, line, clamped_max - 2.0f * ui::kGapM, kWrapAsTheBoxHolds, emit);
  });
  return TooltipLayout{
      .rect = SDL_FRect{0.0f, 0.0f, std::clamp(widest + 2.0f * ui::kGapM, min_width, clamped_max),
                        text_renderer.LineHeight() * static_cast<float>(std::max<std::size_t>(lines, 1)) + 10.0f},
      .text = std::move(text),
  };
}

inline std::size_t DrawWrappedPlaceholderIn(const render::TextRenderer& text_renderer,
                                            SDL_Renderer* renderer,
                                            const SDL_FRect& box,
                                            SDL_Color foreground,
                                            SDL_Color background,
                                            std::string_view text,
                                            std::size_t max_lines = 3) {
  const float line_height = text_renderer.LineHeight();
  if (line_height <= 0.0f) {
    return 0;
  }
  const float whole_lines = std::floor((box.h + render::kSnapEdgeNoise) / line_height);
  const std::size_t fit = whole_lines <= 0.0f ? 0 : static_cast<std::size_t>(whole_lines);
  return ForEachWrappedLabelLine(
      text_renderer, text, box.w, std::min(max_lines, fit),
      [&](std::size_t index, std::string_view line) {
        text_renderer.DrawStringOn(renderer, box.x, box.y + static_cast<float>(index) * line_height,
                                   foreground, background, line);
      });
}

inline void DrawVCenteredTextOn(const render::TextRenderer& text_renderer,
                                SDL_Renderer* renderer,
                                const SDL_FRect& rect,
                                float left_padding,
                                SDL_Color foreground,
                                SDL_Color background,
                                std::string_view text) {
  (void)background;
  const float y =
      rect.y + std::floor(std::max(0.0f, rect.h - text_renderer.LineHeight()) * 0.5f);
  DrawText(text_renderer, renderer, rect.x + left_padding, y, foreground, text);
}

inline void DrawCenteredTextOn(const render::TextRenderer& text_renderer,
                               SDL_Renderer* renderer,
                               const SDL_FRect& rect,
                               SDL_Color foreground,
                               SDL_Color background,
                               std::string_view text) {
  (void)background;
  const float text_width = text_renderer.MeasureWidth(text);
  const float x = rect.x + std::floor(std::max(0.0f, rect.w - text_width) * 0.5f);
  const float y =
      rect.y + std::floor(std::max(0.0f, rect.h - text_renderer.LineHeight()) * 0.5f);
  DrawText(text_renderer, renderer, x, y, foreground, text);
}

inline constexpr float kPrimaryShareBesideSecondary = 0.62f;

inline float PrimaryRowTextWidth(float text_x, float right_edge, bool has_secondary, float primary_width_fraction) {
  const float max_width = std::max(0.0f, right_edge - text_x);
  return has_secondary ? max_width * primary_width_fraction : max_width;
}

inline bool TrailingTextSaysSomething(const render::TextRenderer& text_renderer, std::string_view text, float room) {
  if (text_renderer.MeasureWidth(text) <= room) {
    return true;
  }
  const std::string_view first_word = text.substr(0, text.find(' '));
  return first_word.size() < text.size() &&
         text_renderer.MeasureWidth(first_word) + text_renderer.MeasureWidth("\xE2\x80\xA6") <= room;
}

inline float TrailingRowTextRoom(const render::TextRenderer& text_renderer, float text_x, float right_edge,
                                 std::string_view primary, std::string_view secondary, bool label_first,
                                 float gap = 8.0f) {
  const float width = std::max(0.0f, right_edge - text_x);
  if (!label_first || secondary.empty()) {
    return width;
  }
  const float kept = std::min(text_renderer.MeasureWidth(primary), std::floor(width * 0.5f));
  const float room = width - kept - gap - 1.0f;
  return room > 0.0f && TrailingTextSaysSomething(text_renderer, secondary, room) ? room : 0.0f;
}

inline float TrailingRowTextPrimaryWidth(const render::TextRenderer& text_renderer, float text_x, float right_edge,
                                         std::string_view secondary, float trailing_room, float gap = 8.0f) {
  const std::string_view trailing =
      text_renderer.TruncateToWidthEphemeralView(secondary, std::min(trailing_room, std::max(0.0f, right_edge - text_x)));
  return trailing.empty() ? right_edge - text_x
                          : std::floor(right_edge - text_renderer.MeasureWidth(trailing)) - gap - text_x;
}

inline bool SecondaryRowTextCut(const render::TextRenderer& text_renderer, float text_x, float right_edge,
                                float shown_primary_width, std::string_view secondary, bool trailing,
                                float gap = 8.0f) {
  if (secondary.empty()) {
    return false;
  }
  const float secondary_width = trailing ? std::max(0.0f, right_edge - text_x)
                                         : std::max(0.0f, right_edge - (text_x + shown_primary_width + gap));
  return (!trailing && secondary_width <= 24.0f) || text_renderer.MeasureWidth(secondary) > secondary_width;
}

inline void DrawPrimarySecondaryRowText(const render::TextRenderer& text_renderer,
                                        SDL_Renderer* renderer,
                                        const SDL_FRect& rect,
                                        float text_x,
                                        float right_edge,
                                        SDL_Color primary_color,
                                        SDL_Color secondary_color,
                                        SDL_Color background,
                                        std::string_view primary,
                                        std::string_view secondary,
                                        float primary_width_fraction = 0.62f,
                                        float gap = 8.0f) {
  const float text_y =
      rect.y + std::floor(std::max(0.0f, rect.h - text_renderer.LineHeight()) * 0.5f);
  const std::string_view primary_text = text_renderer.TruncateToWidthEphemeralView(
      primary, PrimaryRowTextWidth(text_x, right_edge, !secondary.empty(), primary_width_fraction));
  DrawTextOn(text_renderer, renderer, text_x, text_y, primary_color, background, primary_text);
  if (secondary.empty()) {
    return;
  }
  const float secondary_x = text_x + text_renderer.MeasureWidth(primary_text) + gap;
  const float secondary_width = std::max(0.0f, right_edge - secondary_x);
  if (secondary_width <= 24.0f) {
    return;
  }
  DrawTextOn(text_renderer, renderer, secondary_x, text_y, secondary_color, background,
             text_renderer.TruncateToWidthEphemeralView(secondary, secondary_width));
}

struct RowTextGap {
  float left = 0.0f;
  float right = 0.0f;
};

inline RowTextGap DrawTrailingRowText(const render::TextRenderer& text_renderer,
                                      SDL_Renderer* renderer,
                                      const SDL_FRect& rect,
                                      float text_x,
                                      float right_edge,
                                      SDL_Color primary_color,
                                      SDL_Color secondary_color,
                                      SDL_Color background,
                                      std::string_view primary,
                                      std::string_view secondary,
                                      bool label_first,
                                      float gap = 8.0f) {
  const float text_y =
      rect.y + std::floor(std::max(0.0f, rect.h - text_renderer.LineHeight()) * 0.5f);
  RowTextGap free{.left = text_x, .right = right_edge};
  const float room = TrailingRowTextRoom(text_renderer, text_x, right_edge, primary, secondary, label_first, gap);
  const std::string_view trailing = text_renderer.TruncateToWidthEphemeralView(secondary, room);
  if (!trailing.empty()) {
    free.right = std::floor(right_edge - text_renderer.MeasureWidth(trailing));
    DrawTextOn(text_renderer, renderer, free.right, text_y, secondary_color, background, trailing);
  }
  const std::string_view leading = text_renderer.TruncateToWidthEphemeralView(
      primary, TrailingRowTextPrimaryWidth(text_renderer, text_x, right_edge, secondary, room, gap));
  if (!leading.empty()) {
    free.left = text_x + text_renderer.MeasureWidth(leading);
    DrawTextOn(text_renderer, renderer, text_x, text_y, primary_color, background, leading);
  }
  return free;
}

inline SDL_Color MeterTrackColor(const render::Theme& theme, SDL_Color background) {
  const SDL_Color track = render::BlendColors(background, theme.border, 0.6f);
  return SDL_Color{track.r, track.g, track.b, 0xff};
}

inline void DrawMeterBar(SDL_Renderer* renderer, const SDL_FRect& track, float fraction, SDL_Color track_color,
                         SDL_Color fill_color) {
  FillRect(renderer, track, track_color);
  FillRect(renderer, MakeRect(track.x, track.y, track.w * std::clamp(fraction, 0.0f, 1.0f), track.h),
           SDL_Color{fill_color.r, fill_color.g, fill_color.b, 0xff});
}

inline void DrawRemoteCorner(SDL_Renderer* renderer, float left, float top, int size, SDL_Color color) {
  render::GlyphPen pen(renderer, color);
  const float x = std::floor(left);
  const float y = std::floor(top);
  for (int row = 0; row < size; ++row) {
    pen.FillRow(x, x + static_cast<float>(size - 1 - row), y + static_cast<float>(row));
  }
}

struct StripTabRemoteMark {
  std::string_view secondary_label;
  std::optional<editor::WelcomeStageState> state;
  bool dimmed = false;
};

inline StripTabRemoteMark RemoteMarkOf(const VisibleStripTab& tab) {
  return StripTabRemoteMark{.secondary_label = tab.secondary_title, .state = tab.remote_state, .dimmed = tab.dimmed};
}

inline SDL_Color StripTabBackground(const StripTabPalette& palette, bool active, bool hovered) {
  if (active) {
    return palette.active_fill;
  }
  return (hovered && palette.hover_fill.a != 0) ? palette.hover_fill : palette.inactive_fill;
}

inline float StripTabMarksWidthOf(const render::TextRenderer& text_renderer, bool attention, int failed_exit_code) {
  ExitCodeTextBuffer buffer;
  const std::string_view code = failed_exit_code > 0 ? ExitCodeText(failed_exit_code, buffer) : std::string_view{};
  return StripTabMarksWidth(attention, code.empty() ? 0.0f : text_renderer.MeasureWidth(code));
}

inline void DrawStripTabMarks(const render::TextRenderer& text_renderer, SDL_Renderer* renderer,
                              const render::Theme& theme, const SDL_FRect& tab, const SDL_FRect& close,
                              SDL_Color background, bool attention, int failed_exit_code) {
  if (!StripTabCloseGlyphFits(tab, close)) {
    return;
  }
  float right = close.x;
  if (attention) {
    const SDL_FRect cell = MakeRect(right - kStripTabAttentionDotCell, tab.y, kStripTabAttentionDotCell, tab.h);
    if (cell.x < tab.x) {
      return;
    }
    DrawDirtyDotGlyph(renderer, cell, theme.accent);
    right = cell.x;
  }
  ExitCodeTextBuffer buffer;
  const std::string_view code = failed_exit_code > 0 ? ExitCodeText(failed_exit_code, buffer) : std::string_view{};
  if (code.empty() || tab.h < text_renderer.LineHeight()) {
    return;
  }
  const float text_x = right - text_renderer.MeasureWidth(code);
  const SDL_FRect glyph = MakeRect(text_x - kStripTabGlyphCell, tab.y, kStripTabGlyphCell, tab.h);
  if (glyph.x < tab.x) {
    return;
  }
  const SDL_Color error = ToneForeground(theme, StatusTone::Error, theme.text_primary);
  DrawPromptGlyph(renderer, glyph, error);
  DrawVCenteredTextOn(text_renderer, renderer, tab, text_x - tab.x, error, background, code);
}

struct SectionHeaderText {
  std::string_view label;
  std::string_view count;
  std::string_view detail;
};

inline void DrawSectionHeaderText(const render::TextRenderer& text_renderer,
                                  SDL_Renderer* renderer,
                                  const render::Theme& theme,
                                  const SDL_FRect& area,
                                  const SectionHeaderText& header,
                                  SDL_Color background) {
  const float count_w = header.count.empty() ? 0.0f : text_renderer.MeasureWidth(header.count);
  const float count_room = count_w > 0.0f ? count_w + ui::kGapS : 0.0f;
  const std::string_view label =
      text_renderer.TruncateToWidthEphemeralView(header.label, std::max(0.0f, area.w - count_room));
  const float label_w = text_renderer.MeasureWidth(label);
  DrawVCenteredTextOn(text_renderer, renderer, area, 0.0f, theme.text_secondary, background, label);
  float x = area.x + label_w;
  if (count_w > 0.0f && x + ui::kGapS + count_w <= area.x + area.w) {
    x += ui::kGapS;
    DrawVCenteredTextOn(text_renderer, renderer, MakeRect(x, area.y, count_w, area.h), 0.0f, theme.text_muted,
                        background, header.count);
    x += count_w;
  }
  const float detail_room = area.x + area.w - x - ui::kGapL;
  if (!header.detail.empty() && detail_room > 0.0f) {
    DrawVCenteredTextOn(text_renderer, renderer, MakeRect(x + ui::kGapL, area.y, detail_room, area.h), 0.0f,
                        theme.text_muted, background,
                        text_renderer.TruncateToWidthEphemeralView(header.detail, detail_room));
  }
}

struct StripTabTextLayout {
  bool badge = false;
  bool leading_glyph = false;
  float glyph_padding = 0.0f;
  float label_padding = 0.0f;
  float label_width = 0.0f;
};

inline StripTabTextLayout LayOutStripTabText(const render::TextRenderer& text_renderer, const SDL_FRect& rect,
                                             const StripTabStyle& style, bool has_badge, StripTabGlyph leading_glyph,
                                             float marks_width) {
  StripTabTextLayout layout{.label_padding = style.text_left_padding};
  if (rect.h < text_renderer.LineHeight()) {
    return layout;
  }
  const auto fits_from_left = [&rect, &layout](float width) { return layout.label_padding + width <= rect.w; };
  if (has_badge && style.badge_size > 0.0f && style.badge_size <= rect.h && fits_from_left(style.badge_size)) {
    layout.badge = true;
    layout.label_padding += style.badge_size + style.badge_gap;
  }
  if (leading_glyph != StripTabGlyph::None && fits_from_left(kStripTabGlyphCell)) {
    layout.leading_glyph = true;
    layout.glyph_padding = layout.label_padding;
    layout.label_padding += kStripTabLeadingGlyphAdvance;
  }
  layout.label_width = std::max(0.0f, rect.w - layout.label_padding - style.close_right_reserve - marks_width);
  return layout;
}

inline void DrawStripTab(const render::TextRenderer& text_renderer,
                         SDL_Renderer* renderer,
                         const render::Theme& theme,
                         const SDL_FRect& rect,
                         std::string_view label,
                         std::string_view badge_text,
                         SDL_Color badge_color,
                         bool show_badge,
                         bool active,
                         const StripTabStyle& style,
                         const StripTabPalette& palette,
                         bool hovered = false,
                         const StripTabRemoteMark& remote = {},
                         float marks_width = 0.0f,
                         StripTabGlyph leading_glyph = StripTabGlyph::None) {
  const SDL_Color background = StripTabBackground(palette, active, hovered);
  FillRect(renderer, rect, background);
  constexpr float kAccentThickness = 2.0f;
  const bool accent_on_top = active && style.accent_edge == StripAccentEdge::Top;
  if (active) {
    const float thickness = std::min(kAccentThickness, rect.h);
    const SDL_FRect accent =
        accent_on_top ? SDL_FRect{rect.x, rect.y, rect.w, thickness}
                      : SDL_FRect{rect.x, rect.y + rect.h - thickness, rect.w, thickness};
    FillRect(renderer, accent,
             palette.active_accent.a != 0 ? palette.active_accent : theme.accent);
  }
  const StripTabTextLayout text =
      LayOutStripTabText(text_renderer, rect, style, show_badge && !badge_text.empty(), leading_glyph, marks_width);
  if (text.badge) {
    const float badge_y =
        rect.y + std::floor(std::max(0.0f, rect.h - style.badge_size) * 0.5f);
    const SDL_FRect badge_rect{rect.x + style.text_left_padding, badge_y, style.badge_size,
                               style.badge_size};
    FillRect(renderer, badge_rect, badge_color);
    OutlineRect(renderer, badge_rect, background);
    const SDL_Color badge_text_color =
        render::RelativeLuminance(badge_color) > 0.45f ? theme.chrome_background
                                                       : theme.text_primary;
    const float badge_text_width = text_renderer.MeasureWidth(badge_text);
    const float badge_text_x =
        badge_rect.x + std::floor(std::max(0.0f, badge_rect.w - badge_text_width) * 0.5f);
    const float badge_text_y =
        badge_rect.y + std::floor(std::max(0.0f, badge_rect.h - text_renderer.LineHeight()) * 0.5f);
    text_renderer.DrawStringOn(renderer, badge_text_x, badge_text_y, badge_text_color,
                               badge_color, badge_text);
  }
  if (text.leading_glyph) {
    const SDL_FRect glyph = MakeRect(rect.x + text.glyph_padding, rect.y, kStripTabGlyphCell, rect.h);
    const SDL_Color color = active ? palette.active_glyph : palette.inactive_glyph;
    if (leading_glyph == StripTabGlyph::List) {
      DrawListGlyph(renderer, glyph, color);
    } else if (leading_glyph == StripTabGlyph::Changes) {
      DrawBranchGlyph(renderer, glyph, color);
    } else if (leading_glyph == StripTabGlyph::Note) {
      DrawNoteGlyph(renderer, glyph, color);
    } else if (leading_glyph == StripTabGlyph::Reviewed) {
      DrawCheckGlyph(renderer, glyph, color);
    } else {
      DrawReadingViewGlyph(renderer, glyph, color);
    }
  }
  const std::string_view title = text_renderer.TruncateToWidthEphemeralView(label, text.label_width);
  DrawVCenteredTextOn(text_renderer, renderer, rect, text.label_padding,
                      remote.dimmed ? theme.chrome_text_secondary
                      : active      ? palette.active_text
                                    : palette.inactive_text,
                      background, title);
  if (!remote.secondary_label.empty()) {
    const float title_width = text_renderer.MeasureWidth(title);
    if (const float room = text.label_width - title_width; room > 24.0f) {
      DrawVCenteredTextOn(text_renderer, renderer, rect, text.label_padding + title_width,
                          theme.chrome_text_secondary, background,
                          text_renderer.TruncateToWidthEphemeralView(remote.secondary_label, room));
    }
  }
  if (remote.state.has_value() &&
      rect.h >= 8.0f + (accent_on_top ? kAccentThickness : 0.0f) && rect.w >= 8.0f) {
    DrawRemoteCorner(renderer, rect.x, rect.y + (accent_on_top ? kAccentThickness : 0.0f), 8,
                     editor::WelcomeStageColor(theme, *remote.state));
  }
}

inline void DrawTabStripOverflowButton(const render::TextRenderer& text_renderer,
                                       SDL_Renderer* renderer,
                                       const render::Theme& theme,
                                       const SDL_FRect& rect,
                                       std::size_t hidden_count,
                                       bool hovered) {
  if (rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  const render::PaintElement element(renderer, rect, "tab-overflow");
  const SDL_Color background = hovered ? theme.row_highlight : theme.surface_raised;
  const SDL_Color foreground = hovered ? theme.text_primary : theme.text_secondary;
  FillRect(renderer, rect, background);
  const float chevron_w = 2.0f * ui::kGapS + ui::kGapXs;
  const SDL_FRect chevron{rect.x + rect.w - chevron_w, rect.y, chevron_w, rect.h};
  if (chevron.x > rect.x && rect.h >= 2.0f * ui::kGapS) {
    DrawChevronGlyph(renderer, chevron, GlyphDirection::Down, foreground);
  }
  if (hidden_count > 0 && rect.h >= text_renderer.LineHeight()) {
    std::array<char, 24> count_buffer{};
    const auto conv = std::to_chars(count_buffer.data(), count_buffer.data() + count_buffer.size(), hidden_count);
    const std::string_view count_text(count_buffer.data(), static_cast<std::size_t>(conv.ptr - count_buffer.data()));
    const SDL_FRect count_rect{rect.x + ui::kGapS, rect.y, std::max(0.0f, chevron.x - rect.x - ui::kGapS), rect.h};
    DrawVCenteredTextOn(text_renderer, renderer, count_rect, 0.0f, foreground, background,
                        text_renderer.TruncateToWidthEphemeralView(count_text, count_rect.w));
  }
}

inline void DrawTabDragFeedback(const render::TextRenderer& text_renderer,
                                SDL_Renderer* renderer,
                                const render::Theme& theme,
                                const SDL_FRect& strip,
                                const std::vector<VisibleStripTab>& tabs,
                                const SDL_FRect& tabs_strip,
                                std::size_t source_index,
                                float pointer_x,
                                float grab_offset_x,
                                const StripTabStyle& style,
                                const StripTabPalette& palette) {
  if (tabs.empty()) {
    return;
  }

  const VisibleStripTab* ghost = DraggedStripTab(tabs, source_index);
  if (ghost == nullptr) {
    return;
  }
  const float ghost_w = std::min(ghost->rect.w, std::max(0.0f, strip.w));
  const float ghost_x = ClampedGhostX(strip.x, strip.w, ghost_w, pointer_x, grab_offset_x);
  const SDL_FRect lifted = MakeRect(ghost_x, strip.y + (ghost->rect.y - tabs_strip.y), ghost_w, ghost->rect.h);
  SDL_FRect ghost_rect{};
  if (!SDL_GetRectIntersectionFloat(&lifted, &strip, &ghost_rect)) {
    return;
  }
  const render::PaintElement in_strip(renderer, strip, "tab-drag-ghost");
  const SDL_FRect shadow = MakeRect(ghost_rect.x + 1.0f, ghost_rect.y + 2.0f, ghost_rect.w, ghost_rect.h);
  if (SDL_FRect shadow_in_strip{}; SDL_GetRectIntersectionFloat(&shadow, &strip, &shadow_in_strip)) {
    FillRect(renderer, shadow_in_strip, render::BlendColors(theme.surface_background, SDL_Color{0, 0, 0, 255}, 0.5f));
  }
  DrawStripTab(text_renderer, renderer, theme, ghost_rect, ghost->display_title, ghost->badge_text,
               ghost->badge_color, ghost->show_badge, true, style, palette,
               false, RemoteMarkOf(*ghost), 0.0f, ghost->leading_glyph);
  OutlineRect(renderer, ghost_rect, theme.accent);
}

inline void DrawStripGroupDivider(SDL_Renderer* renderer, const render::Theme& theme, const SDL_FRect& cell) {
  const render::PaintElement element(renderer, cell, "tab-group-divider");
  const float rule_h = std::floor(cell.h * 0.5f);
  FillRect(renderer,
           MakeRect(std::floor(cell.x + cell.w * 0.5f), cell.y + std::floor((cell.h - rule_h) * 0.5f),
                    kWorkspaceDividerThickness, rule_h),
           theme.border);
}

inline std::string_view FittedStripTabTitle(const render::TextRenderer& text_renderer, const VisibleStripTab& tab,
                                            const SDL_FRect& rect, const StripTabStyle& style) {
  const StripTabTextLayout text =
      LayOutStripTabText(text_renderer, rect, style, tab.show_badge && !tab.badge_text.empty(), tab.leading_glyph,
                         StripTabMarksWidthOf(text_renderer, tab.attention, tab.failed_exit_code));
  return text_renderer.TruncateToWidthEphemeralView(tab.display_title, text.label_width);
}

inline void DrawTabStripTabs(const render::TextRenderer& text_renderer,
                             SDL_Renderer* renderer,
                             const render::Theme& theme,
                             const PreparedFrameState::TabStripPaint& strip,
                             const SDL_FRect& strip_rect,
                             const StripTabStyle& style,
                             const StripTabPalette& palette,
                             std::string_view element_name) {
  const render::ScopedRenderClip in_strip(renderer, strip_rect);
  for (const PreparedFrameState::PanelTabPaint& tab : strip.tabs) {
    const render::PaintElement element(renderer, tab.rect, element_name);
    DrawStripTab(text_renderer, renderer, theme, tab.rect, tab.title, tab.badge_text, tab.badge_color, tab.show_badge,
                 tab.active, style, palette, tab.hovered,
                 StripTabRemoteMark{
                     .secondary_label = tab.secondary_title, .state = tab.remote_state, .dimmed = tab.dimmed},
                 StripTabMarksWidthOf(text_renderer, tab.attention, tab.failed_exit_code), tab.leading_glyph);
    switch (tab.close_slot) {
      case TabCloseSlot::Close:
        DrawStripTabCloseGlyph(renderer, tab.rect, tab.close_rect, tab.close_hovered,
                               tab.active ? palette.active_glyph : palette.inactive_glyph,
                               tab.active ? palette.active_text : palette.inactive_close_hover);
        break;
      case TabCloseSlot::DirtyDot:
        if (StripTabCloseGlyphFits(tab.rect, tab.close_rect)) {
          DrawDirtyDotGlyph(renderer, tab.close_rect, tab.active ? palette.active_glyph : palette.inactive_glyph);
        }
        break;
      case TabCloseSlot::Empty:
        break;
    }
    DrawStripTabMarks(text_renderer, renderer, theme, tab.rect, tab.close_rect,
                      StripTabBackground(palette, tab.active, tab.hovered), tab.attention, tab.failed_exit_code);
  }
  if (strip.group_divider.w > 0.0f) {
    DrawStripGroupDivider(renderer, theme, strip.group_divider);
  }
  DrawTabStripOverflowButton(text_renderer, renderer, theme, strip.overflow.rect, strip.overflow.hidden,
                             strip.overflow.hovered);
}

inline void DrawMenuRow(const render::TextRenderer& text_renderer,
                        SDL_Renderer* renderer,
                        const render::Theme& theme,
                        const SDL_FRect& rect,
                        std::string_view label,
                        std::string_view accelerator,
                        bool enabled,
                        bool hovered,
                        bool checked) {
  const SDL_Color background = hovered ? theme.row_highlight : theme.overlay_background;
  const SDL_Color text_color =
      !enabled ? theme.text_disabled : hovered ? theme.text_primary : theme.text_secondary;
  const SDL_Color accel_color = !enabled ? theme.text_disabled : theme.text_muted;
  DrawSelectableRowBackground(renderer, theme, rect, theme.overlay_background, hovered);
  if (checked) {
    DrawCheckGlyph(renderer, MakeRect(rect.x + ui::kGapM, rect.y + 3.0f, 10.0f, rect.h - 6.0f),
                   enabled ? theme.accent : theme.text_disabled);
  }
  float accelerator_width = accelerator.empty() ? 0.0f : text_renderer.MeasureWidth(accelerator);
  if (accelerator_width > 0.0f && rect.w - 42.0f - accelerator_width < text_renderer.MeasureWidth(label)) {
    accelerator = {};
    accelerator_width = 0.0f;
  }
  const float label_width = std::max(0.0f, rect.w - 42.0f - accelerator_width);
  DrawVCenteredTextOn(text_renderer, renderer,
                      MakeRect(rect.x + 24.0f, rect.y, label_width, rect.h), 0.0f, text_color,
                      background, text_renderer.TruncateToWidthEphemeralView(label, label_width));
  if (!accelerator.empty()) {
    DrawVCenteredTextOn(
        text_renderer, renderer,
        MakeRect(rect.x + rect.w - accelerator_width - 10.0f, rect.y, accelerator_width, rect.h),
        0.0f, accel_color, background, accelerator);
  }
}

inline constexpr float kPathDragGhostPaddingPx = ui::kGapM;
inline SDL_FRect PathDragGhostRect(const PathDragState& drag, const render::TextRenderer& text_renderer) {
  const float height = text_renderer.LineHeight() + 6.0f;
  const float width = std::min(280.0f, text_renderer.MeasureWidth(drag.label) + 2.0f * kPathDragGhostPaddingPx);
  return MakeRect(drag.pointer_x + ui::kGapL + ui::kGapS, drag.pointer_y + 10.0f, width, height);
}

template <typename MenuItems, typename WindowButtons>
std::optional<SDL_FRect> WindowTitleRect(const SDL_FRect& menu_bar, const MenuItems& menu_items,
                                         const std::optional<SDL_FRect>& more_button,
                                         const WindowButtons& window_buttons, float title_width) {
  float left_limit = menu_items.empty() ? menu_bar.x + ui::kGapL
                                        : menu_items.back().rect.x + menu_items.back().rect.w + ui::kGapL + ui::kGapM;
  float right_limit =
      window_buttons.empty() ? menu_bar.x + menu_bar.w - ui::kGapL : window_buttons.front().rect.x - (ui::kGapL + ui::kGapM);
  if (more_button.has_value()) {
    if (more_button->x + more_button->w * 0.5f < menu_bar.x + menu_bar.w * 0.5f) {
      left_limit = std::max(left_limit, more_button->x + more_button->w + ui::kGapL + ui::kGapM);
    } else {
      right_limit = std::min(right_limit, more_button->x - (ui::kGapL + ui::kGapM));
    }
  }
  const float title_x = std::floor(menu_bar.x + (menu_bar.w - title_width) * 0.5f);
  if (title_x < left_limit || title_x + title_width > right_limit) {
    return std::nullopt;
  }
  return MakeRect(title_x, menu_bar.y, title_width, menu_bar.h);
}

}
