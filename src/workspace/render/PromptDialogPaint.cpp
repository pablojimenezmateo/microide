#include "workspace/render/PromptDialogPaint.h"
#include "workspace/TextFieldMetrics.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string_view>

#include "render/PaintElement.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/render/TonePaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

namespace microide::workspace {

using namespace detail;

namespace {

void PaintInPlacePrompt(SDL_Renderer* renderer, const PreparedFrameState::PromptDialogPaint& prompt,
                        const render::Theme& theme, const render::TextRenderer& text_renderer) {
  const PromptSurfaceGeometry& geometry = prompt.geometry;
  const render::PaintElement element(renderer, geometry.dialog, "prompt");
  const SDL_FRect& input = geometry.input;
  DrawTextFieldFrame(renderer, theme, input, true);
  const float text_y = input.y + std::floor((input.h - text_renderer.LineHeight()) * 0.5f);
  DrawSingleLineTextTail(text_renderer, renderer, input.x + ui::kGapM, text_y,
                         std::max(1.0f, input.w - 2.0f * ui::kGapM), theme.surface_text, prompt.input_text);
  if (geometry.reach.has_value()) {
    const SDL_FRect& reach = *geometry.reach;
    FillRect(renderer, reach, theme.overlay_background);
    OutlineRect(renderer, reach, theme.border);
    DrawVCenteredTextOn(text_renderer, renderer, reach, ui::kGapM, theme.text_muted, theme.overlay_background,
                        text_renderer.TruncateToWidthEphemeralView(prompt.detail, reach.w - 2.0f * ui::kGapM));
  }
}

void DrawPromptActions(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text_renderer,
                       const PreparedFrameState::PromptDialogPaint& prompt, std::span<const SDL_FRect> buttons) {
  for (std::size_t i = 0; i < std::min(buttons.size(), prompt.button_count); ++i) {
    const TextActionState state{.enabled = true, .hovered = prompt.hovered[i]};
    if (prompt.selected == static_cast<int>(i)) {
      DrawPrimaryAction(text_renderer, renderer, theme, buttons[i], prompt.labels[i], state);
    } else {
      DrawTextAction(text_renderer, renderer, theme, buttons[i], prompt.labels[i], state);
    }
  }
}

}

void PaintPromptDialog(SDL_Renderer* renderer, const SDL_FRect& full,
                       const PreparedFrameState::PromptDialogPaint& prompt, const render::Theme& theme,
                       const render::TextRenderer& text_renderer) {
  if (!prompt.shown) {
    return;
  }
  if (prompt.geometry.in_place) {
    PaintInPlacePrompt(renderer, prompt, theme, text_renderer);
    return;
  }

  FillRect(renderer, full, theme.overlay_backdrop);

  const SDL_FRect dialog = prompt.geometry.dialog;
  const render::PaintElement element(renderer, dialog, "prompt");
  const SDL_FRect header = DrawTitledCardFrame(renderer, theme, dialog, 32.0f, CardStyle::Overlay);
  const SDL_FRect message_rect =
      MakeRect(dialog.x + kPromptDialogInset, dialog.y + 50.0f, dialog.w - 2.0f * kPromptDialogInset, 36.0f);
  const std::vector<SDL_FRect>& buttons = prompt.geometry.buttons;
  DrawVCenteredTextOn(text_renderer, renderer, header, kPromptDialogInset, theme.chrome_text,
                      theme.chrome_background,
                      text_renderer.TruncateToWidthEphemeralView(prompt.title, header.w - 2.0f * kPromptDialogInset));
  const std::string_view detail = prompt.detail;
  const float line_height = text_renderer.LineHeight();
  const float content_bottom =
      (prompt.text_input ? prompt.geometry.input.y : buttons.front().y) -
      6.0f;
  const float room = std::max(line_height, content_bottom - message_rect.y -
                                               (detail.empty() ? 0.0f : line_height + 4.0f));
  const std::size_t message_lines = DrawWrappedPlaceholderIn(
      text_renderer, renderer, MakeRect(message_rect.x, message_rect.y, message_rect.w, room),
      theme.text_muted, theme.overlay_background, prompt.message, kWrapAsTheBoxHolds);
  if (!detail.empty()) {
    const float detail_y = message_rect.y +
                           static_cast<float>(std::max<std::size_t>(1, message_lines)) * line_height + 4.0f;
    DrawTextOn(text_renderer, renderer, message_rect.x, detail_y, theme.text_secondary,
               theme.overlay_background, text_renderer.TruncateToWidthEphemeralView(detail, message_rect.w));
  }

  if (prompt.text_input) {
    const SDL_FRect input_rect = prompt.geometry.input;
    const SDL_Color refused = ToneForeground(theme, StatusTone::Error, theme.accent);
    FillRect(renderer, input_rect, theme.surface_background);
    OutlineRect(renderer, input_rect, prompt.refusal.empty() ? theme.accent : refused);
    DrawSingleLineTextTail(text_renderer, renderer, input_rect.x + kTextFieldTextInset, input_rect.y + 4.0f,
                           TextFieldTextWidth(input_rect.w), theme.surface_text, prompt.input_text);
    if (!prompt.refusal.empty()) {
      DrawTextOn(text_renderer, renderer, input_rect.x, input_rect.y + input_rect.h + ui::kGapS, refused,
                 theme.overlay_background, text_renderer.TruncateToWidthEphemeralView(prompt.refusal, input_rect.w));
    }
  }

  DrawPromptActions(renderer, theme, text_renderer, prompt, buttons);
}

void PaintDirtyPromptDialog(SDL_Renderer* renderer, const SDL_FRect& full,
                            const PreparedFrameState::PromptDialogPaint& dirty, const render::Theme& theme,
                            const render::TextRenderer& text_renderer) {
  if (!dirty.shown) {
    return;
  }

  FillRect(renderer, full, theme.overlay_backdrop);

  const SDL_FRect dialog = ComputeDirtyPromptRect(full);
  const render::PaintElement element(renderer, dialog, "dirty-prompt");
  const SDL_FRect header = DrawTitledCardFrame(renderer, theme, dialog, 32.0f, CardStyle::Overlay);
  const SDL_FRect message_rect =
      MakeRect(dialog.x + kPromptDialogInset, dialog.y + 50.0f, dialog.w - 2.0f * kPromptDialogInset, 54.0f);

  DrawVCenteredTextOn(text_renderer, renderer, header, kPromptDialogInset, theme.chrome_text,
                      theme.chrome_background,
                      text_renderer.TruncateToWidthEphemeralView(dirty.title, header.w - 2.0f * kPromptDialogInset));
  const auto buttons = ComputeDirtyPromptButtonRects(dialog);
  const float line_height = text_renderer.LineHeight();
  const float room =
      std::max(line_height, buttons.front().y - 6.0f - message_rect.y - (line_height + 4.0f));
  const std::size_t message_lines = DrawWrappedPlaceholderIn(
      text_renderer, renderer, MakeRect(message_rect.x, message_rect.y, message_rect.w, room),
      theme.text_secondary, theme.overlay_background, dirty.message, kWrapAsTheBoxHolds);
  const float hint_y =
      message_rect.y + static_cast<float>(std::max<std::size_t>(1, message_lines)) * line_height + 4.0f;
  DrawTextOn(text_renderer, renderer, message_rect.x, hint_y, theme.text_muted,
             theme.overlay_background,
             text_renderer.TruncateToWidthEphemeralView("Enter confirm · Left/Right choose · Esc cancel",
                                                        message_rect.w));

  DrawPromptActions(renderer, theme, text_renderer, dirty, buttons);
}

}
