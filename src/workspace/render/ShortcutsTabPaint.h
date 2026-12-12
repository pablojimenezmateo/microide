#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <functional>
#include <optional>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/render/PreparedFrameState.h"

namespace microide::workspace {

class ShortcutsViewService;

struct ShortcutsTabInputs {
  SDL_Renderer* renderer = nullptr;
  const render::Theme* theme = nullptr;
  const render::TextRenderer* text_renderer = nullptr;
  bool filter_focused = false;
  bool scrollbar_dragged = false;
  std::function<void(const SDL_FRect&)> damage;
};

std::uint64_t ShortcutsViewModelKey(const ShortcutsViewService& service, const std::optional<SDL_FRect>& rect,
                                    std::uint64_t metrics_generation);
void PrepareShortcutsTabFrame(PreparedFrameState& frame, ShortcutsTabInputs inputs);
void PaintShortcutsTab(SDL_Renderer* renderer, const PreparedFrameState::ShortcutsTabPaint& tab,
                       const render::Theme& theme, const render::TextRenderer& text);

}
