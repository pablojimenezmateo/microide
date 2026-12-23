#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "editor/PluginDecorationStore.h"
#include "render/TextRenderer.h"

namespace microide::editor {

struct EolDecorationSegment {
  enum class Kind : std::uint8_t { CodeLens, InlineText };
  Kind kind = Kind::InlineText;
  std::uint32_t index = 0;
  SDL_FRect rect{};
};

struct EolDecorationRow {
  float text_x = 0.0f;
  std::size_t line_cells = 0;
  std::size_t first_visible_cell = 0;
  float y = 0.0f;
  float line_height = 0.0f;
  float right_limit = 0.0f;
};

void BuildEolDecorationSegments(const render::TextRenderer& text_renderer,
                                std::span<const InlineTextDecoration> inline_texts,
                                std::span<const CodeLensDecoration> code_lenses,
                                const EolDecorationRow& row,
                                std::vector<EolDecorationSegment>& out);

}
