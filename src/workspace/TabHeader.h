#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstddef>
#include <optional>
#include <span>

#include "render/TextRenderer.h"
#include "workspace/ToolbarLayout.h"

namespace microide::workspace {

template <std::size_t N>
struct TabHeader {
  SDL_FRect row{};
  SDL_FRect status{};
  std::array<ToolbarItem, N> slots{};
  std::size_t item_count = 0;
  ToolbarLayout toolbar;

  std::span<const ToolbarItem> Items() const { return std::span<const ToolbarItem>(slots).first(item_count); }
  std::optional<ActionId> HitTest(float x, float y) const { return toolbar.HitTest(Items(), x, y); }
  std::optional<SDL_FRect> ControlAt(float x, float y) const { return toolbar.ControlAt(Items(), x, y); }
};

struct MergeHeaderState {
  bool has_conflicts = false;
  bool base_visible = false;
  bool marked_resolved = false;
};

using MergeHeader = TabHeader<6>;

MergeHeader LayOutMergeHeader(const SDL_FRect& surface,
                              const MergeHeaderState& state,
                              const render::TextRenderer& text_renderer);

struct CompareHeaderState {
  bool has_changes = false;
  bool takes_review_marks = false;
  bool file_reviewed = false;
  bool note_version = false;
};

using CompareHeader = TabHeader<4>;

CompareHeader LayOutCompareHeader(const SDL_FRect& surface,
                                  const CompareHeaderState& state,
                                  const render::TextRenderer& text_renderer);

}
