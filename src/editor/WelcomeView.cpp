#include "editor/WelcomeView.h"

#include <algorithm>
#include <cmath>

namespace microide::editor {

WelcomeLayout ComputeWelcomeLayout(const SDL_FRect& rect, const WelcomeViewModel& model, float line_height) {
  constexpr float kMargin = 24.0f;
  constexpr float kMaxWidth = 560.0f;
  constexpr float kSectionGap = 24.0f;
  constexpr float kHeadingGap = 8.0f;
  WelcomeLayout layout;
  layout.width = std::clamp(rect.w - kMargin * 2.0f, 0.0f, kMaxWidth);
  if (layout.width <= 0.0f || rect.h <= kMargin * 2.0f) {
    return layout;
  }
  layout.x = rect.x + std::floor(std::max(kMargin, (rect.w - layout.width) * 0.5f));
  const float bottom = rect.y + rect.h - kMargin;
  const auto fits = [bottom](float y, float h) { return y + h <= bottom; };
  const float row_step = line_height + 8.0f;
  const float row_h = row_step - 2.0f;
  float y = rect.y + std::floor(std::max(kMargin, rect.h * 0.15f));

  if (fits(y, line_height)) {
    layout.title_y = y;
  }
  y += line_height + 4.0f;
  if (!model.detail.empty() && fits(y, line_height)) {
    layout.detail_y = y;
  }
  y += line_height + kSectionGap;

  layout.hit_regions.reserve(model.start_links.size() + model.recents.size());
  const auto push_section = [&](std::optional<float>& heading_y, WelcomeHitRegion::Kind kind, std::size_t count) {
    if (!fits(y, line_height)) {
      return;
    }
    heading_y = y;
    y += line_height + kHeadingGap;
    for (std::size_t i = 0; i < count && fits(y, row_h); ++i) {
      layout.hit_regions.push_back(
          WelcomeHitRegion{.rect = SDL_FRect{layout.x, y, layout.width, row_h}, .kind = kind, .index = i});
      y += row_step;
    }
    y += kSectionGap - 8.0f;
  };
  push_section(layout.start_heading_y, WelcomeHitRegion::Kind::StartLink, model.start_links.size());
  if (!model.recents.empty()) {
    push_section(layout.recent_heading_y, WelcomeHitRegion::Kind::Recent, model.recents.size());
  }
  return layout;
}

}
