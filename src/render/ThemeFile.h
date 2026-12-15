#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "render/Theme.h"

namespace microide::render {

enum class ThemePolarity : std::uint8_t { Dark, Light, DarkContrast, LightContrast };

bool IsLightPolarity(ThemePolarity polarity);

struct ThemeDefinition {
  std::string display_name;
  ThemePolarity polarity = ThemePolarity::Dark;
  Theme theme{};
};

std::optional<SDL_Color> ParseHexColor(std::string_view text);
std::optional<ThemePolarity> ReadThemeFilePolarity(std::string_view text);
std::optional<ThemeDefinition> ParseThemeFile(std::string_view text, std::string* error);

}
