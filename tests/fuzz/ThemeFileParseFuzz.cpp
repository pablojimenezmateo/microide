#include "render/ThemeFile.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace {

void Require(bool condition) {
  if (!condition) {
    __builtin_trap();
  }
}

bool Opaque(SDL_Color color) {
  return color.a == SDL_ALPHA_OPAQUE;
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (data == nullptr) {
    return 0;
  }
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  std::string error;
  const std::optional<microide::render::ThemeDefinition> parsed = microide::render::ParseThemeFile(input, &error);
  const std::optional<microide::render::ThemePolarity> header = microide::render::ReadThemeFilePolarity(input);
  if (!parsed.has_value()) {
    Require(!error.empty());
    Require(error.size() <= 2 * size + 256);
    return 0;
  }
  Require(error.empty());
  Require(!parsed->display_name.empty() && parsed->display_name.size() <= size);
  Require(header.has_value() && *header == parsed->polarity);
  const microide::render::Theme& theme = parsed->theme;
  Require(Opaque(theme.terminal_foreground) && Opaque(theme.terminal_background));
  for (const microide::util::Rgba8 entry : theme.terminal_ansi) {
    Require(entry.a == 0xff);
  }
  for (const SDL_Color color : theme.project_colors) {
    Require(Opaque(color));
  }
  return 0;
}
