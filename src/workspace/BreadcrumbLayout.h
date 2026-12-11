#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "workspace/UiMetrics.h"

namespace microide::workspace {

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
std::optional<std::string> BreadcrumbFolderAt(std::string_view path_label, float text_x, float x, WidthOf&& width_of) {
  if (path_label.empty() || x < text_x || x > text_x + width_of(path_label)) {
    return std::nullopt;
  }
  std::size_t segment_end = 0;
  for (;;) {
    const std::size_t slash = path_label.find('/', segment_end);
    if (slash == std::string_view::npos) {
      const std::size_t last = path_label.rfind('/');
      return std::string(last == std::string_view::npos ? std::string_view{} : path_label.substr(0, last));
    }
    if (x <= text_x + width_of(path_label.substr(0, slash))) {
      return std::string(path_label.substr(0, slash));
    }
    segment_end = slash + 1;
  }
}

}
