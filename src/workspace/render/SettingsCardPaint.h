#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <functional>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/render/RenderViewModelBuilder.h"

namespace microide::workspace {

struct SettingsCardInputs {
  SDL_Renderer* renderer = nullptr;
  const render::Theme* theme = nullptr;
  const render::TextRenderer* text_renderer = nullptr;
  SDL_FRect backdrop{};
  std::function<bool(const SDL_FRect&)> pointer_over;
  bool scrollbar_dragged = false;
  bool category_scrollbar_dragged = false;
  bool picker_scrollbar_dragged = false;
  std::function<void(const SDL_FRect&)> damage;
};

std::uint64_t SettingsViewModelKey(const SettingsViewService& service, const SettingsViewPlacement& placement,
                                   std::uint64_t metrics_generation);
void PrepareSettingsCardFrame(PreparedFrameState& frame, SettingsCardInputs inputs);

}
