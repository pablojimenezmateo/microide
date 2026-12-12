#include "workspace/render/HoverCardPaint.h"

#include "render/PaintElement.h"
#include "workspace/render/DerivedDamage.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

namespace microide::workspace {

std::uint64_t FingerprintOf(const CardPaint& card) {
  const auto& [shown, framed, style, rect, fills, texts, button] = card;
  PaintFingerprint key;
  key.Add(shown);
  if (!shown) {
    return key.value();
  }
  key.Add(framed).Add(style).Add(rect).Add(fills.size()).Add(texts.size());
  for (const CardFillPaint& fill : fills) {
    const auto& [fill_rect, color, hairline] = fill;
    key.Add(fill_rect).Add(color).Add(hairline);
  }
  for (const CardTextPaint& text : texts) {
    const auto& [x, y, color, string, on_card, font] = text;
    key.Add(x).Add(y).Add(color).Add(std::string_view(string)).Add(on_card).Add(font);
  }
  key.Add(button.has_value());
  if (button.has_value()) {
    const auto& [button_rect, label, hovered] = *button;
    key.Add(button_rect).Add(label).Add(hovered);
  }
  return key.value();
}

void PaintCard(SDL_Renderer* renderer, const CardPaint& card, const SDL_FRect& extent, const render::Theme& theme,
               const render::TextRenderer& text_renderer, const render::TextRenderer& code_renderer) {
  if (!card.shown) {
    return;
  }
  const render::PaintElement element(renderer, extent, "card");
  if (card.framed) {
    render::DrawCardFrame(renderer, theme, card.rect, card.style);
  }
  for (const CardFillPaint& fill : card.fills) {
    if (fill.hairline) {
      render::FillHairline(renderer, fill.rect, fill.color);
    } else {
      render::FillRect(renderer, fill.rect, fill.color);
    }
  }
  const SDL_Color background = render::CardBackground(theme, card.style);
  for (const CardTextPaint& text : card.texts) {
    const render::TextRenderer& font = text.font == CardFont::Ui     ? text_renderer
                                       : text.font == CardFont::Code ? code_renderer
                                                                     : code_renderer.Face(render::FontStyle::Bold);
    if (text.on_card) {
      font.DrawStringOn(renderer, text.x, text.y, text.color, background, text.text);
    } else {
      font.DrawString(renderer, text.x, text.y, text.color, text.text);
    }
  }
  if (card.button.has_value()) {
    detail::DrawButtonCentered(text_renderer, renderer, theme, card.button->rect, card.button->label,
                               detail::ButtonTone::Accent,
                               detail::ButtonVisualState{.enabled = true, .hovered = card.button->hovered, .active = false});
  }
}

}
