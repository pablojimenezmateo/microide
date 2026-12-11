#pragma once

#include <SDL3/SDL.h>

#include "workspace/actions/WorkspaceActionTypes.h"

#include <optional>
#include <string_view>

namespace microide::workspace {

struct EmptyStateAction {
  ActionId action{};
  std::string_view label;
  float label_width = 0.0f;
};

struct EmptyStateRow {
  std::string_view sentence;
  float sentence_width = 0.0f;
  std::optional<EmptyStateAction> action;
};

struct EmptyStateRowLayout {
  SDL_FRect row{};
  SDL_FRect sentence{};
  std::optional<SDL_FRect> action;
};

EmptyStateRowLayout LayOutEmptyStateRow(const SDL_FRect& area, const EmptyStateRow& row);

std::optional<ActionId> EmptyStateActionAt(const EmptyStateRowLayout& layout, const EmptyStateRow& row,
                                           SDL_FPoint point);

}
