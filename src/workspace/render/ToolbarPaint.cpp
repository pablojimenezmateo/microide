#include "workspace/render/ToolbarPaint.h"

#include "render/PaintElement.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

namespace microide::workspace {

using namespace detail;

namespace {

void DrawToolbarGlyph(SDL_Renderer* renderer, ToolbarGlyph glyph, const SDL_FRect& rect, SDL_Color color) {
  switch (glyph) {
    case ToolbarGlyph::Back:
      DrawChevronGlyph(renderer, rect, GlyphDirection::Left, color);
      break;
    case ToolbarGlyph::ChevronUp:
      DrawChevronGlyph(renderer, rect, GlyphDirection::Up, color);
      break;
    case ToolbarGlyph::ChevronDown:
      DrawChevronGlyph(renderer, rect, GlyphDirection::Down, color);
      break;
    case ToolbarGlyph::ChevronRight:
      DrawChevronGlyph(renderer, rect, GlyphDirection::Right, color);
      break;
    case ToolbarGlyph::Check:
      DrawCheckGlyph(renderer, rect, color);
      break;
    case ToolbarGlyph::Close:
      DrawCloseGlyph(renderer, rect, color);
      break;
    case ToolbarGlyph::Collapse:
      DrawCollapseGlyph(renderer, rect, color);
      break;
    case ToolbarGlyph::Comment:
      DrawCommentGlyph(renderer, rect, color);
      break;
    case ToolbarGlyph::Discard:
      DrawDiscardGlyph(renderer, rect, color);
      break;
    case ToolbarGlyph::Ellipsis:
      DrawEllipsisGlyph(renderer, rect, color);
      break;
    case ToolbarGlyph::Plus:
      DrawPlusGlyph(renderer, rect, color);
      break;
    case ToolbarGlyph::Replace:
      DrawReplaceGlyph(renderer, rect, color);
      break;
    case ToolbarGlyph::ReplaceAll:
      DrawReplaceAllGlyph(renderer, rect, color);
      break;
    case ToolbarGlyph::Sync:
      DrawSyncGlyph(renderer, rect, color);
      break;
    case ToolbarGlyph::None:
      break;
  }
}

bool HoldsItsGlyph(const ToolbarButtonPaint& button) {
  const SDL_FPoint smallest = SmallestButtonHolding(button.glyph);
  return button.rect.w >= smallest.x && button.rect.h >= smallest.y;
}

bool PaintsAsGlyph(const ToolbarButtonPaint& button) {
  return button.glyph != ToolbarGlyph::None && button.kind != ToolbarItemKind::Primary;
}

}

void PrepareToolbarPaint(util::InlineVector<ToolbarButtonPaint, kMaxToolbarButtons>& paint,
                         const ToolbarLayout& layout,
                         std::span<const ToolbarItem> items,
                         const std::function<bool(const SDL_FRect&)>& pointer_over,
                         bool overflow_menu_open) {
  paint.clear();
  for (const PlacedToolbarItem& placed : layout.placed) {
    const ToolbarItem& item = items[placed.item];
    paint.push_back(ToolbarButtonPaint{
        .rect = placed.rect,
        .glyph = item.glyph,
        .kind = item.kind,
        .label = item.label,
        .enabled = item.enabled,
        .hovered = item.enabled && pointer_over(placed.rect),
        .active = item.toggled,
    });
  }
  if (layout.overflow_button.w > 0.0f) {
    paint.push_back(ToolbarButtonPaint{
        .rect = layout.overflow_button,
        .glyph = layout.menu_button.glyph,
        .hovered = pointer_over(layout.overflow_button),
        .active = overflow_menu_open,
    });
  }
}

SDL_FPoint SmallestButtonHolding(ToolbarGlyph glyph) {
  switch (glyph) {
    case ToolbarGlyph::Back:
    case ToolbarGlyph::ChevronRight:
      return SDL_FPoint{5.0f, 9.0f};
    case ToolbarGlyph::ChevronUp:
    case ToolbarGlyph::ChevronDown:
      return SDL_FPoint{7.0f, 5.0f};
    case ToolbarGlyph::Close:
      return SDL_FPoint{7.0f, 7.0f};
    case ToolbarGlyph::Collapse:
    case ToolbarGlyph::Plus:
    case ToolbarGlyph::Sync:
      return SDL_FPoint{9.0f, 9.0f};
    case ToolbarGlyph::Comment:
      return SDL_FPoint{11.0f, 10.0f};
    case ToolbarGlyph::Discard:
      return SDL_FPoint{11.0f, 9.0f};
    case ToolbarGlyph::Ellipsis:
      return SDL_FPoint{10.0f, 2.0f};
    case ToolbarGlyph::Replace:
      return SDL_FPoint{11.0f, 11.0f};
    case ToolbarGlyph::ReplaceAll:
      return SDL_FPoint{10.0f, 13.0f};
    case ToolbarGlyph::Check:
    case ToolbarGlyph::None:
      return SDL_FPoint{};
  }
  return SDL_FPoint{};
}

std::uint64_t ToolbarButtonFingerprint(const ToolbarButtonPaint& button, std::uint64_t style) {
  return PaintFingerprint()
      .Add(style)
      .Add(button.rect)
      .Add(button.glyph)
      .Add(button.kind)
      .Add(button.label)
      .Add(button.enabled)
      .Add(button.hovered)
      .Add(button.active)
      .value();
}

void PaintToolbarButton(SDL_Renderer* renderer,
                        const ToolbarButtonPaint& button,
                        const render::Theme& theme,
                        const render::TextRenderer& text_renderer) {
  if (button.rect.w <= 0.0f || button.rect.h <= 0.0f) {
    return;
  }
  const render::PaintElement element(renderer, button.rect, "toolbar-button");
  if (!PaintsAsGlyph(button)) {
    const TextActionState state{.enabled = button.enabled, .hovered = button.hovered, .on = button.active};
    switch (button.kind) {
      case ToolbarItemKind::Primary:
        DrawPrimaryAction(text_renderer, renderer, theme, button.rect, button.label, state);
        break;
      case ToolbarItemKind::Toggle:
        DrawTextToggle(text_renderer, renderer, theme, button.rect, button.label, state);
        break;
      case ToolbarItemKind::Text:
      case ToolbarItemKind::Glyph:
        DrawTextAction(text_renderer, renderer, theme, button.rect, button.label, state);
        break;
    }
    return;
  }
  if (button.hovered || button.active) {
    FillRect(renderer, button.rect, theme.row_highlight);
  }
  const bool toggle = button.kind == ToolbarItemKind::Toggle;
  const SDL_Color ink = !button.enabled                              ? theme.text_disabled
                        : button.active || (toggle && button.hovered) ? theme.text_primary
                        : toggle                                      ? theme.text_muted
                                                                      : theme.text_secondary;
  if (HoldsItsGlyph(button)) {
    DrawToolbarGlyph(renderer, button.glyph, button.rect, ink);
  }
}

void PrepareToolbarPaint(util::InlineVector<ToolbarButtonPaint, kMaxToolbarButtons>& paint,
                         const ToolbarLayout& layout,
                         std::span<const ToolbarItem> items,
                         const std::optional<SDL_FPoint>& pointer,
                         bool overflow_menu_open) {
  PrepareToolbarPaint(
      paint, layout, items,
      [&pointer](const SDL_FRect& button) { return pointer.has_value() && Contains(button, pointer->x, pointer->y); },
      overflow_menu_open);
}

void AppendToolbarUnits(std::vector<DerivedDamage::Unit>& units,
                        const ToolbarLayout& layout,
                        std::span<const ToolbarItem> items,
                        const std::optional<SDL_FPoint>& pointer,
                        bool overflow_menu_open,
                        std::uint64_t style) {
  util::InlineVector<ToolbarButtonPaint, kMaxToolbarButtons> buttons;
  PrepareToolbarPaint(buttons, layout, items, pointer, overflow_menu_open);
  for (const ToolbarButtonPaint& button : buttons) {
    units.push_back({button.rect, ToolbarButtonFingerprint(button, style)});
  }
}

void PaintToolbar(SDL_Renderer* renderer,
                  const ToolbarLayout& layout,
                  std::span<const ToolbarItem> items,
                  const std::optional<SDL_FPoint>& pointer,
                  bool overflow_menu_open,
                  const render::Theme& theme,
                  const render::TextRenderer& text_renderer) {
  util::InlineVector<ToolbarButtonPaint, kMaxToolbarButtons> buttons;
  PrepareToolbarPaint(buttons, layout, items, pointer, overflow_menu_open);
  for (const ToolbarButtonPaint& button : buttons) {
    PaintToolbarButton(renderer, button, theme, text_renderer);
  }
}

}
