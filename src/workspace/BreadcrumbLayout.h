#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "workspace/UiMetrics.h"

namespace microide::workspace {

struct BreadcrumbText {
  std::string path;
  std::string sides;
  std::string label;
  std::string_view level_separator = "/";
};

template <typename Items, typename IsLeft>
std::pair<float, float> BreadcrumbTextSpan(const SDL_FRect& band, const Items& status_items, IsLeft&& is_left) {
  float start = band.x + ui::kGapL;
  float end = band.x + band.w - ui::kGapL;
  for (const auto& item : status_items) {
    if (item.rect.x + item.rect.w <= band.x || item.rect.x >= band.x + band.w) {
      continue;
    }
    if (is_left(item)) {
      start = std::max(start, item.rect.x + item.rect.w + ui::kGapM);
    } else {
      end = std::min(end, item.rect.x - ui::kGapM);
    }
  }
  return {start, std::max(start, end)};
}

template <typename WidthOf>
std::optional<std::string> BreadcrumbFolderAt(std::string_view path, std::string_view level_separator, float text_x,
                                              float x, WidthOf&& width_of) {
  if (path.empty() || x < text_x) {
    return std::nullopt;
  }
  std::string shown;
  for (std::size_t level_start = 0;;) {
    const std::size_t slash = path.find('/', level_start);
    const bool is_file = slash == std::string_view::npos;
    shown.append(path.substr(level_start, is_file ? slash : slash - level_start));
    if (x <= text_x + width_of(std::string_view(shown))) {
      return std::string(path.substr(0, is_file ? (level_start == 0 ? 0 : level_start - 1) : slash));
    }
    if (is_file) {
      return std::nullopt;
    }
    shown.append(level_separator);
    level_start = slash + 1;
  }
}

}
