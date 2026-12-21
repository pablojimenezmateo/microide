#include "workspace/render/SidebarRailPaint.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <string_view>

#include "render/DevicePixelSnap.h"
#include "render/PaintElement.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/render/TonePaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

namespace microide::workspace {

using namespace detail;

namespace {

constexpr float kGlyphSize = ui::kRowHeight - ui::kGapS;
constexpr float kPluginTileSize = ui::kRowHeight - ui::kGapXs;
constexpr std::uint32_t kBadgeCap = 99;
constexpr float kBadgeClearance = ui::kGapXs / 2.0f;
constexpr float kBadgeMaxHeight = ui::kGapL + ui::kGapXs;

SDL_FRect CenteredSquare(const SDL_FRect& rect, float size) {
  return SDL_FRect{rect.x + std::floor((rect.w - size) * 0.5f), rect.y + std::floor((rect.h - size) * 0.5f), size,
                   size};
}

void DrawPlaceGlyph(SDL_Renderer* renderer, SidebarMode mode, const SDL_FRect& icon, SDL_Color color) {
  switch (mode) {
    case SidebarMode::Tree:
      DrawFolderGlyph(renderer, icon, color);
      break;
    case SidebarMode::Search:
      DrawSearchGlyph(renderer, icon, color);
      break;
    case SidebarMode::Git:
      DrawBranchGlyph(renderer, icon, color);
      break;
    case SidebarMode::Outline:
      DrawOutlineGlyph(renderer, icon, color);
      break;
    case SidebarMode::Problems:
      DrawProblemsGlyph(renderer, icon, color);
      break;
    case SidebarMode::Tests:
      DrawCheckGlyph(renderer, icon, color);
      break;
    case SidebarMode::Notes:
      DrawNoteGlyph(renderer, icon, color);
      break;
    default:
      break;
  }
}

std::string_view BadgeText(std::uint32_t badge, std::array<char, 4>& buffer) {
  if (badge > kBadgeCap) {
    return "99+";
  }
  const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), badge);
  return std::string_view(buffer.data(), static_cast<std::size_t>(result.ptr - buffer.data()));
}

void DrawBadge(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text_renderer,
               const SidebarRailItemPaint& item) {
  std::array<char, 4> buffer{};
  const std::string_view text = BadgeText(item.badge, buffer);
  const SDL_FRect fill = RailBadgeFill(item, text_renderer.MeasureWidth(text));
  if (fill.w <= 0.0f || fill.h <= 0.0f) {
    return;
  }
  const SDL_Color color = ToneForeground(theme, item.badge_tone, theme.accent);
  FillRect(renderer, fill, color);
  const std::string_view shown = text_renderer.TruncateToWidthEphemeralView(text, fill.w);
  const float x = fill.x + std::floor(std::max(0.0f, fill.w - text_renderer.MeasureWidth(shown)) * 0.5f);
  text_renderer.DrawCountInBand(renderer, x, fill, theme.chrome_background, shown);
}

void DrawRailItem(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text_renderer,
                  const SidebarRailItemPaint& item) {
  const SDL_Color fill = item.active    ? theme.surface_background
                         : item.hovered ? theme.row_highlight
                                        : theme.chrome_background;
  FillRect(renderer, item.rect, fill);
  if (item.active) {
    FillRect(renderer,
             SDL_FRect{item.rect.x + item.rect.w - ui::kAccentBar, item.rect.y, ui::kAccentBar, item.rect.h},
             theme.accent);
  }
  const SDL_Color ink = item.active ? theme.text_primary : item.hovered ? theme.text_secondary : theme.text_muted;
  switch (item.kind) {
    case RailItemKind::Place:
      DrawPlaceGlyph(renderer, item.mode, RailGlyphBox(item), ink);
      break;
    case RailItemKind::Plugin: {
      const SDL_FRect tile = RailGlyphBox(item);
      OutlineRect(renderer, tile, ink);
      const char letter[1] = {item.letter};
      DrawCenteredTextOn(text_renderer, renderer, tile, ink, fill,
                         text_renderer.TruncateToWidthEphemeralView(std::string_view(letter, 1), tile.w));
      break;
    }
    case RailItemKind::Overflow:
      DrawEllipsisGlyph(renderer, RailGlyphBox(item), ink);
      break;
    case RailItemKind::Dock:
      DrawPromptGlyph(renderer, RailGlyphBox(item), ink);
      break;
    case RailItemKind::Settings:
      DrawSettingsGlyph(renderer, RailGlyphBox(item), ink);
      break;
  }
  if (item.badge > 0) {
    DrawBadge(renderer, theme, text_renderer, item);
  }
}

struct Badge {
  std::uint32_t value = 0;
  StatusTone tone = StatusTone::Default;
};

std::uint32_t Clamped(std::size_t count) {
  return static_cast<std::uint32_t>(std::min<std::size_t>(count, kBadgeCap + 1));
}

Badge BadgeFor(const RailItem& item, const RailBadgeCounts& counts) {
  if (item.kind == RailItemKind::Dock) {
    return Badge{.value = Clamped(counts.needs_you), .tone = StatusTone::Warning};
  }
  if (item.kind != RailItemKind::Place) {
    return {};
  }
  switch (item.mode) {
    case SidebarMode::Git:
      return Badge{.value = Clamped(counts.changes), .tone = counts.conflicts ? StatusTone::Error : StatusTone::Default};
    case SidebarMode::Problems:
      return Badge{.value = Clamped(counts.errors), .tone = StatusTone::Error};
    case SidebarMode::Tests:
      return Badge{.value = Clamped(counts.failed_tests), .tone = StatusTone::Error};
    case SidebarMode::Notes:
      return Badge{.value = Clamped(counts.notes_due), .tone = StatusTone::Accent};
    default:
      return {};
  }
}

char TileLetter(std::string_view label) {
  for (const char c : label) {
    if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
      return static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
  }
  return '?';
}

}

float RailGlyphEmptyTopRows(RailItemKind kind, SidebarMode mode) {
  switch (kind) {
    case RailItemKind::Plugin:
      return 0.0f;
    case RailItemKind::Overflow:
      return 7.0f;
    case RailItemKind::Dock:
      return 4.0f;
    case RailItemKind::Settings:
      return 3.0f;
    case RailItemKind::Place:
      break;
  }
  switch (mode) {
    case SidebarMode::Tree:
      return 4.0f;
    case SidebarMode::Search:
      return 3.0f;
    case SidebarMode::Git:
      return 2.0f;
    case SidebarMode::Outline:
      return 4.0f;
    case SidebarMode::Problems:
      return 3.0f;
    case SidebarMode::Tests:
      return 4.0f;
    case SidebarMode::Notes:
      return 3.0f;
    default:
      return 0.0f;
  }
}

SDL_FRect RailGlyphBox(const SidebarRailItemPaint& item) {
  return CenteredSquare(item.rect, item.kind == RailItemKind::Plugin ? kPluginTileSize : kGlyphSize);
}

float RailItemInkTop(const SidebarRailItemPaint& item) {
  return RailGlyphBox(item).y + RailGlyphEmptyTopRows(item.kind, item.mode);
}

SDL_FRect RailBadgeFill(const SidebarRailItemPaint& item, float text_width) {
  const float top = item.rect.y + kBadgeClearance;
  const float height = std::min(kBadgeMaxHeight, std::max(0.0f, RailItemInkTop(item) - kBadgeClearance - top));
  const float width = std::min(item.rect.w - ui::kAccentBar, text_width + 2.0f * ui::kGapXs);
  return SDL_FRect{item.rect.x + item.rect.w - ui::kAccentBar - width, top, width, height};
}

void PrepareSidebarRailFrame(PreparedFrameState& frame, const SidebarRailInputs& inputs) {
  PreparedFrameState::SidebarRailPaint& paint = frame.sidebar_rail;
  paint = PreparedFrameState::SidebarRailPaint{};
  std::vector<DerivedDamage::Unit>& units = frame.derived_damage.Begin(DerivedSurface::SidebarRail);
  if (inputs.visible && inputs.rail != nullptr) {
    const SidebarRailLayout& rail = *inputs.rail;
    paint.visible = true;
    const bool active_is_shown = rail.FindView(inputs.active_view_id) != nullptr;
    for (const RailItem& item : rail.items) {
      const bool active = item.kind == RailItemKind::Overflow
                              ? inputs.overflow_menu_open || !active_is_shown
                              : !item.view_id.empty() && item.view_id == inputs.active_view_id;
      const Badge badge = BadgeFor(item, inputs.badges);
      paint.items.push_back(SidebarRailItemPaint{
          .rect = item.rect,
          .kind = item.kind,
          .mode = item.mode,
          .letter = item.kind == RailItemKind::Plugin ? TileLetter(item.label) : '\0',
          .hovered = inputs.pointer_over(item.rect),
          .active = active,
          .badge = badge.value,
          .badge_tone = badge.tone,
      });
    }
    paint.divider = rail.divider;
    if (inputs.header != nullptr) {
      paint.title_rect = inputs.header->title;
      PrepareToolbarPaint(paint.header_buttons, inputs.header->toolbar, inputs.header->items, inputs.pointer_over,
                          inputs.header_menu_open);
      if (const SDL_FRect& back = inputs.header->back; back.w > 0.0f && paint.header_buttons.size() < kMaxToolbarButtons) {
        paint.header_buttons.push_back(
            ToolbarButtonPaint{.rect = back, .glyph = ToolbarGlyph::Back, .hovered = inputs.pointer_over(back)});
      }
    }
    const auto append_title = [&paint](std::string_view text) {
      for (const char c : text) {
        if (paint.title.size() == paint.title.capacity()) {
          return;
        }
        paint.title.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
      }
    };
    append_title(rail.title);
    if (!inputs.title_detail.empty()) {
      append_title(kFactSeparator);
      append_title(inputs.title_detail);
    }

    const render::Theme& theme = *inputs.theme;
    const std::uint64_t style = PaintFingerprint()
                                    .Add(theme.chrome_background)
                                    .Add(theme.surface_background)
                                    .Add(theme.row_highlight)
                                    .Add(theme.accent)
                                    .Add(theme.border)
                                    .Add(theme.text_primary)
                                    .Add(theme.text_secondary)
                                    .Add(theme.text_muted)
                                    .Add(theme.text_disabled)
                                    .Add(theme.chrome_text_secondary)
                                    .Add(theme.diagnostic_error)
                                    .Add(theme.diagnostic_warning)
                                    .Add(inputs.text_renderer->MetricsGeneration())
                                    .value();
    const auto unit = [&](const SDL_FRect& rect, std::uint64_t fingerprint) {
      units.push_back(DerivedDamage::Unit{.rect = render::SnapToDevicePixelsF(inputs.renderer, rect),
                                          .fingerprint = fingerprint});
    };
    for (const SidebarRailItemPaint& item : paint.items) {
      unit(item.rect, PaintFingerprint()
                          .Add(style)
                          .Add(item.rect)
                          .Add(item.kind)
                          .Add(item.mode)
                          .Add(item.letter)
                          .Add(item.hovered)
                          .Add(item.active)
                          .Add(item.badge)
                          .Add(item.badge_tone)
                          .value());
    }
    unit(paint.divider, PaintFingerprint().Add(style).Add(paint.divider).value());
    unit(paint.title_rect,
         PaintFingerprint().Add(style).Add(paint.title_rect).Add(std::string_view(paint.title.data(), paint.title.size())).value());
    for (const ToolbarButtonPaint& button : paint.header_buttons) {
      unit(button.rect, ToolbarButtonFingerprint(button, style));
    }
  }
  frame.derived_damage.Commit(DerivedSurface::SidebarRail, inputs.damage);
}

void PaintSidebarPanelBase(SDL_Renderer* renderer, const WorkspaceLayout& layout, const render::Theme& theme,
                           bool divider_lit) {
  FillRect(renderer, layout.sidebar, theme.surface_background);
  FillRect(renderer, layout.sidebar_dock, theme.surface_background);
  render::FillHairline(renderer,
           SDL_FRect{layout.sidebar.x + layout.sidebar.w, layout.sidebar.y, kWorkspaceDividerThickness,
                     layout.sidebar.h + layout.sidebar_dock.h},
           divider_lit ? theme.accent : theme.border);
  const SDL_FRect header{layout.sidebar.x, layout.sidebar.y, layout.sidebar.w, ui::kHeaderHeight};
  FillRect(renderer, header, theme.chrome_background);
  render::FillHairline(renderer,
           SDL_FRect{header.x, header.y + header.h - kWorkspaceDividerThickness, header.w, kWorkspaceDividerThickness},
           theme.border);
}

void PaintSidebarRail(SDL_Renderer* renderer, const PreparedFrameState& frame, const render::Theme& theme,
                      const render::TextRenderer& text_renderer) {
  const PreparedFrameState::SidebarRailPaint& paint = frame.sidebar_rail;
  if (!paint.visible) {
    return;
  }
  for (const SidebarRailItemPaint& item : paint.items) {
    if (item.rect.w <= 0.0f || item.rect.h <= 0.0f) {
      continue;
    }
    const render::PaintElement element(renderer, item.rect, "sidebar-rail-item");
    DrawRailItem(renderer, theme, text_renderer, item);
  }
  if (paint.divider.w > 0.0f && paint.divider.h > 0.0f) {
    const render::PaintElement element(renderer, paint.divider, "sidebar-rail-divider");
    render::FillHairline(renderer, paint.divider, theme.border);
  }
  if (paint.title_rect.w > 0.0f && paint.title_rect.h > 0.0f && !paint.title.empty()) {
    const render::PaintElement element(renderer, paint.title_rect, "sidebar-title");
    const std::string_view title = text_renderer.TruncateToWidthEphemeralView(
        std::string_view(paint.title.data(), paint.title.size()), paint.title_rect.w);
    const float y =
        paint.title_rect.y + std::floor(std::max(0.0f, paint.title_rect.h - text_renderer.LineHeight()) * 0.5f);
    DrawText(text_renderer, renderer, paint.title_rect.x, y, theme.chrome_text_secondary, title);
  }
  for (const ToolbarButtonPaint& button : paint.header_buttons) {
    PaintToolbarButton(renderer, button, theme, text_renderer);
  }
}

}
