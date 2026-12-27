#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>

#include "render/SurfaceTextureCache.h"
#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/markdown/MarkdownScope.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

class MarkdownViewService;

struct MarkdownViewFrameInputs {
  SDL_Renderer* renderer = nullptr;
  const render::Theme* theme = nullptr;
  const render::TextRenderer* ui = nullptr;
  const render::TextRenderer* code = nullptr;
  float scale_x = 1.0f;
  float scale_y = 1.0f;
  const WorkspaceLayout* layout = nullptr;
  const ProjectWorkspaceState* state = nullptr;
  MarkdownViewService* service = nullptr;
  render::SurfaceTextureCache* textures = nullptr;
  std::optional<SDL_FPoint> pointer;
  std::function<void(const SDL_FRect&)> damage;
};

struct MarkdownViewHit {
  std::size_t group = 0;
  std::uint64_t id = 0;
  std::uint32_t link = 0;
  MarkdownCodeAction action;
};

bool AnyMarkdownViewTab(const ProjectWorkspaceState& state);
MarkdownScope MarkdownScopeOf(const ProjectWorkspaceState& state, const std::filesystem::path& document);
MarkdownLayoutMetrics MarkdownViewMetrics(const render::TextRenderer& ui, const render::TextRenderer& code,
                                          const MarkdownViewService& service, float content_width);
SDL_FRect MarkdownViewContentRect(const SDL_FRect& pane);
void PrepareMarkdownViewFrame(PreparedFrameState& frame, const MarkdownViewFrameInputs& inputs);
std::optional<MarkdownViewHit> HitMarkdownView(const PreparedFrameState& frame, float x, float y);
bool HoverMarkdownView(MarkdownViewService& service, const std::optional<MarkdownViewHit>& hit);

}
