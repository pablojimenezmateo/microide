#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/render/RenderViewModelBuilder.h"

namespace microide::workspace {

struct SettingsCardInputs {
  SDL_Renderer* renderer = nullptr;
  const render::Theme* theme = nullptr;
  const render::TextRenderer* text_renderer = nullptr;
  std::function<bool(const SDL_FRect&)> pointer_over;
  bool scrollbar_dragged = false;
  bool category_scrollbar_dragged = false;
  bool picker_scrollbar_dragged = false;
  std::string_view open_choice;
  std::function<void(const SDL_FRect&)> damage;
};

std::uint64_t SettingsViewModelKey(const SettingsViewService& service, const std::optional<SDL_FRect>& placement,
                                   std::uint64_t metrics_generation);
void PrepareSettingsCardFrame(PreparedFrameState& frame, SettingsCardInputs inputs);

std::optional<CutRowLabel> CutSettingsRowText(const PreparedFrameState::SettingsCardPaint& card,
                                              const SettingsViewService& service, SDL_FPoint point,
                                              const render::TextRenderer& text_renderer);

}
