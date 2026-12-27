#pragma once

#include <algorithm>

#include "workspace/UiMetrics.h"

namespace microide::workspace {

inline constexpr float kTextFieldTextInset = ui::kGapM;

inline float TextFieldTextWidth(float field_width) {
  return std::max(1.0f, field_width - 2.0f * kTextFieldTextInset);
}

}
