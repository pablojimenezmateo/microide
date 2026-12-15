#include "render/Theme.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "render/BuiltinThemeText.h"
#include "render/ThemeFile.h"

namespace microide::render {

namespace {

Theme ParseBuiltinTheme(std::string_view id) {
  for (const BuiltinThemeText& builtin : BuiltinThemeTexts()) {
    if (builtin.id != id) {
      continue;
    }
    std::string error;
    if (std::optional<ThemeDefinition> definition = ParseThemeFile(builtin.text, &error)) {
      return definition->theme;
    }
    std::fprintf(stderr, "built-in theme %.*s does not parse: %s\n", static_cast<int>(id.size()), id.data(),
                 error.c_str());
    std::abort();
  }
  std::fprintf(stderr, "no built-in theme %.*s\n", static_cast<int>(id.size()), id.data());
  std::abort();
}

}

const Theme& MakeDefaultTheme() {
  static const Theme theme = ParseBuiltinTheme(kDefaultThemeId);
  return theme;
}

const Theme& MakeLightTheme() {
  static const Theme theme = ParseBuiltinTheme("light");
  return theme;
}

}
