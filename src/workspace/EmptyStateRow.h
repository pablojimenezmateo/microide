#pragma once

#include <SDL3/SDL.h>

#include "util/StaticText.h"
#include "workspace/actions/WorkspaceActionTypes.h"

#include <optional>
#include <string>
#include <string_view>

namespace microide::workspace {

struct EmptyStateAction {
  ActionId action{};
  util::StaticText label;
  float label_width = 0.0f;
};

struct EmptyStateRow {
  std::string_view sentence;
  float sentence_width = 0.0f;
  std::optional<EmptyStateAction> action;
  float line_height = 0.0f;
};

struct EmptyStateRowLayout {
  SDL_FRect row{};
  SDL_FRect sentence{};
  std::optional<SDL_FRect> action;
};

struct PreparedEmptyState {
  bool shown = false;
  EmptyStateRowLayout layout;
  std::string sentence;
  float sentence_width = 0.0f;
  std::optional<EmptyStateAction> action;
  float line_height = 0.0f;
  bool action_hovered = false;

  EmptyStateRow Row() const { return EmptyStateRow{sentence, sentence_width, action, line_height}; }
};

EmptyStateRowLayout LayOutEmptyStateRow(const SDL_FRect& area, const EmptyStateRow& row);

std::optional<ActionId> EmptyStateActionAt(const EmptyStateRowLayout& layout, const EmptyStateRow& row,
                                           SDL_FPoint point);

std::optional<ActionId> EmptyStateActionAt(const PreparedEmptyState& prepared, SDL_FPoint point);

}
