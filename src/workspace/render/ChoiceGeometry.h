#pragma once

#include <algorithm>
#include <string_view>

#include "render/TextRenderer.h"
#include "workspace/UiMetrics.h"

namespace microide::workspace {

inline constexpr float kChoiceLabelInset = ui::kGapL;
inline constexpr float kChoiceChevronSlot = ui::kGlyphButtonWidth;

inline float ChoiceWidth(const render::TextRenderer& text_renderer, std::string_view label, float most) {
  return std::min(most, text_renderer.MeasureWidth(label) + kChoiceLabelInset + kChoiceChevronSlot);
}

inline float ChoiceLabelRoom(float choice_width) {
  return std::max(0.0f, choice_width - kChoiceLabelInset - kChoiceChevronSlot);
}

}
