#pragma once

#include <span>
#include <string_view>

namespace microide::render {

struct BuiltinThemeText {
  std::string_view id;
  std::string_view text;
};

std::span<const BuiltinThemeText> BuiltinThemeTexts();

}
