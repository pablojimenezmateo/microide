#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstddef>
#include <optional>
#include <span>

#include "render/TextRenderer.h"
#include "workspace/ToolbarLayout.h"

namespace microide::workspace {

struct MergeHeaderState {
  bool has_conflicts = false;
  bool base_visible = false;
  bool marked_resolved = false;
};

inline constexpr std::size_t kMergeHeaderItemCount = 6;

struct MergeHeader {
  SDL_FRect row{};
  SDL_FRect status{};
  std::array<ToolbarItem, kMergeHeaderItemCount> items{};
  ToolbarLayout toolbar;

  std::span<const ToolbarItem> Items() const { return items; }
  std::optional<ActionId> HitTest(float x, float y) const { return toolbar.HitTest(items, x, y); }
  std::optional<SDL_FRect> ControlAt(float x, float y) const { return toolbar.ControlAt(items, x, y); }
};

MergeHeader LayOutMergeHeader(const SDL_FRect& surface,
                              const MergeHeaderState& state,
                              const render::TextRenderer& text_renderer);

}
