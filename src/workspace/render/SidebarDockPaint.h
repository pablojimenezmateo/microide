#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include "plugin/PluginHost.h"
#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/render/PreparedFrameState.h"

namespace microide::workspace {

SDL_FRect SidebarDockLineRect(const SDL_FRect& dock);
ScrollableListLayout SidebarDockList(const SDL_FRect& dock, const std::shared_ptr<const ScrollableListWrap>& wrap,
                                     int scroll_row);
std::shared_ptr<const ScrollableListWrap> WrapSidebarDockRows(
    const std::vector<plugin::PluginHost::SidebarItem>* rows, float dock_width, float max_height,
    const render::TextRenderer& text_renderer, std::shared_ptr<const ScrollableListWrap> previous);

struct SidebarDockInputs {
  SDL_Renderer* renderer = nullptr;
  SDL_FRect dock{};
  bool expanded = false;
  bool attention = false;
  std::string_view folded_text;
  std::shared_ptr<const std::vector<plugin::PluginHost::SidebarItem>> rows;
  std::shared_ptr<const ScrollableListWrap> wrap;
  std::size_t selected_index = static_cast<std::size_t>(-1);
  int scroll_row = 0;
  bool scrollbar_active = false;
  const render::Theme* theme = nullptr;
  const render::TextRenderer* text_renderer = nullptr;
  std::function<bool(const SDL_FRect&)> pointer_over;
  std::function<void(const SDL_FRect&)> damage;
};

void PrepareSidebarDockFrame(PreparedFrameState& frame, const SidebarDockInputs& inputs);

void PaintSidebarDock(SDL_Renderer* renderer, const PreparedFrameState& frame, const render::Theme& theme,
                      const render::TextRenderer& text_renderer);

}
