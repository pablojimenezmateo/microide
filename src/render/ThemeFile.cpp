#include "render/ThemeFile.h"

#include <array>
#include <span>
#include <string>
#include <vector>

#include "render/ColorMath.h"
#include "util/ErrorOut.h"
#include "util/Hex.h"
#include "util/StringUtil.h"

namespace microide::render {

namespace {

enum class ColorKind : std::uint8_t { MayBeTranslucent, Opaque };

struct ThemeKey {
  std::string name;
  ColorKind kind = ColorKind::MayBeTranslucent;
  SDL_Color Theme::*role = nullptr;
  int ansi = -1;
  int project = -1;
};

struct RoleName {
  std::string_view name;
  SDL_Color Theme::*role;
  ColorKind kind = ColorKind::MayBeTranslucent;
};

constexpr RoleName kRoles[] = {
    {"window_background", &Theme::window_background},
    {"chrome_background", &Theme::chrome_background},
    {"chrome_active", &Theme::chrome_active},
    {"chrome_text", &Theme::chrome_text},
    {"chrome_active_text", &Theme::chrome_active_text},
    {"chrome_text_secondary", &Theme::chrome_text_secondary},
    {"surface_background", &Theme::surface_background},
    {"surface_raised", &Theme::surface_raised},
    {"surface_text", &Theme::surface_text},
    {"editor_background", &Theme::editor_background},
    {"gutter_background", &Theme::gutter_background},
    {"overlay_background", &Theme::overlay_background},
    {"overlay_backdrop", &Theme::overlay_backdrop},
    {"border", &Theme::border},
    {"accent", &Theme::accent},
    {"text_primary", &Theme::text_primary},
    {"text_secondary", &Theme::text_secondary},
    {"text_muted", &Theme::text_muted},
    {"text_disabled", &Theme::text_disabled},
    {"row_highlight", &Theme::row_highlight},
    {"selection_fill", &Theme::selection_fill},
    {"search_match", &Theme::search_match},
    {"search_match_active", &Theme::search_match_active},
    {"bracket_match_background", &Theme::bracket_match_background},
    {"cursor", &Theme::cursor},
    {"syntax_keyword", &Theme::syntax_keyword},
    {"syntax_type", &Theme::syntax_type},
    {"syntax_string", &Theme::syntax_string},
    {"syntax_comment", &Theme::syntax_comment},
    {"syntax_number", &Theme::syntax_number},
    {"syntax_constant", &Theme::syntax_constant},
    {"syntax_preprocessor", &Theme::syntax_preprocessor},
    {"syntax_operator", &Theme::syntax_operator},
    {"line_number", &Theme::line_number},
    {"current_line_number", &Theme::current_line_number},
    {"diff_added", &Theme::diff_added},
    {"diff_modified", &Theme::diff_modified},
    {"diff_deleted", &Theme::diff_deleted},
    {"diff_moved", &Theme::diff_moved},
    {"diagnostic_error", &Theme::diagnostic_error},
    {"diagnostic_warning", &Theme::diagnostic_warning},
    {"diagnostic_info", &Theme::diagnostic_info},
    {"diagnostic_hint", &Theme::diagnostic_hint},
    {"breakpoint", &Theme::breakpoint},
    {"breakpoint_unverified", &Theme::breakpoint_unverified},
    {"breakpoint_conditional", &Theme::breakpoint_conditional},
    {"debug_execution_line", &Theme::debug_execution_line},
    {"debug_execution_arrow", &Theme::debug_execution_arrow},
    {"terminal.foreground", &Theme::terminal_foreground, ColorKind::Opaque},
    {"terminal.background", &Theme::terminal_background, ColorKind::Opaque},
    {"terminal.cursor", &Theme::terminal_cursor},
    {"terminal.selection", &Theme::terminal_selection},
};

std::vector<ThemeKey> BuildThemeKeys() {
  std::vector<ThemeKey> keys;
  for (const RoleName& role : kRoles) {
    keys.push_back(ThemeKey{.name = std::string(role.name), .kind = role.kind, .role = role.role});
  }
  for (int index = 0; index < 16; ++index) {
    keys.push_back(ThemeKey{.name = "terminal.ansi" + std::to_string(index), .kind = ColorKind::Opaque, .ansi = index});
  }
  for (int index = 0; index < static_cast<int>(kProjectColorCount); ++index) {
    keys.push_back(ThemeKey{.name = "project." + std::to_string(index), .kind = ColorKind::Opaque, .project = index});
  }
  return keys;
}

std::span<const ThemeKey> ThemeKeys() {
  static const std::vector<ThemeKey> keys = BuildThemeKeys();
  return keys;
}

std::optional<SDL_Color> ParseColor(std::string_view text, ColorKind kind) {
  if (kind == ColorKind::Opaque && text.size() != 7) {
    return std::nullopt;
  }
  return ParseHexColor(text);
}

void Store(const ThemeKey& key, SDL_Color color, Theme& theme) {
  if (key.role != nullptr) {
    theme.*key.role = color;
  } else if (key.ansi >= 0) {
    theme.terminal_ansi[static_cast<std::size_t>(key.ansi)] = util::Rgba8{color.r, color.g, color.b, color.a};
  } else {
    theme.project_colors[static_cast<std::size_t>(key.project)] = color;
  }
}

std::optional<ThemePolarity> ParsePolarity(std::string_view word) {
  if (word == "dark") return ThemePolarity::Dark;
  if (word == "light") return ThemePolarity::Light;
  if (word == "dark-contrast") return ThemePolarity::DarkContrast;
  if (word == "light-contrast") return ThemePolarity::LightContrast;
  return std::nullopt;
}

struct SplitLine {
  std::string_view first;
  std::string_view rest;
};

SplitLine SplitFirstWord(std::string_view line) {
  std::size_t end = 0;
  while (end < line.size() && !util::IsAsciiSpace(static_cast<unsigned char>(line[end]))) {
    ++end;
  }
  return SplitLine{line.substr(0, end), util::TrimAsciiWhitespaceView(line.substr(end))};
}

template <typename Visit>
void ForEachContentLine(std::string_view text, Visit&& visit) {
  std::size_t number = 0;
  text = util::WithoutUtf8Bom(text);
  while (!text.empty()) {
    const std::size_t end = text.find('\n');
    const std::string_view raw = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    ++number;
    const std::string_view line = util::TrimAsciiWhitespaceView(raw);
    if (line.empty() || line.front() == '#') {
      continue;
    }
    if (!visit(number, line)) {
      return;
    }
  }
}

std::string Quoted(std::string_view text) {
  return "'" + std::string(text) + "'";
}

}

std::optional<SDL_Color> ParseHexColor(std::string_view text) {
  if (text.empty() || text.front() != '#' || (text.size() != 7 && text.size() != 9)) {
    return std::nullopt;
  }
  std::array<std::uint8_t, 4> bytes{0, 0, 0, 0xff};
  for (std::size_t at = 1; at + 1 < text.size(); at += 2) {
    const std::optional<std::uint8_t> byte = util::ParseHexByte(text[at], text[at + 1]);
    if (!byte.has_value()) {
      return std::nullopt;
    }
    bytes[at / 2] = *byte;
  }
  return SDL_Color{bytes[0], bytes[1], bytes[2], bytes[3]};
}

bool IsLightPolarity(ThemePolarity polarity) {
  return polarity == ThemePolarity::Light || polarity == ThemePolarity::LightContrast;
}

std::optional<ThemePolarity> ReadThemeFilePolarity(std::string_view text) {
  std::optional<ThemePolarity> polarity;
  ForEachContentLine(text, [&](std::size_t, std::string_view line) {
    polarity = ParsePolarity(SplitFirstWord(line).first);
    return false;
  });
  return polarity;
}

std::optional<ThemeDefinition> ParseThemeFile(std::string_view text, std::string* error) {
  const std::span<const ThemeKey> keys = ThemeKeys();
  std::vector<std::size_t> set_on_line(keys.size(), 0);
  ThemeDefinition definition;
  bool header_read = false;
  std::string failure;
  ForEachContentLine(text, [&](std::size_t number, std::string_view line) {
    const std::string at = "line " + std::to_string(number) + ": ";
    const SplitLine split = SplitFirstWord(line);
    if (!header_read) {
      const std::optional<ThemePolarity> polarity = ParsePolarity(split.first);
      if (!polarity.has_value() || split.rest.empty()) {
        failure = at + "the first line names the theme: dark, light, dark-contrast or light-contrast, then its name";
        return false;
      }
      definition.polarity = *polarity;
      definition.display_name = std::string(split.rest);
      header_read = true;
      return true;
    }
    std::size_t index = 0;
    while (index < keys.size() && keys[index].name != split.first) {
      ++index;
    }
    if (index == keys.size()) {
      failure = at + "unknown key " + Quoted(split.first);
      return false;
    }
    if (set_on_line[index] != 0) {
      failure = at + Quoted(split.first) + " is set twice (first on line " + std::to_string(set_on_line[index]) + ")";
      return false;
    }
    const std::optional<SDL_Color> color = ParseColor(split.rest, keys[index].kind);
    if (!color.has_value()) {
      failure = at + Quoted(split.first) + " has a bad colour " + Quoted(split.rest) +
                (keys[index].kind == ColorKind::Opaque ? " (#rrggbb)" : " (#rrggbb or #rrggbbaa)");
      return false;
    }
    Store(keys[index], *color, definition.theme);
    set_on_line[index] = number;
    return true;
  });
  if (!failure.empty()) {
    util::SetError(error, failure);
    return std::nullopt;
  }
  if (!header_read) {
    util::SetError(error, "the file is empty");
    return std::nullopt;
  }
  std::size_t missing = 0;
  std::string first_missing;
  for (std::size_t index = 0; index < keys.size(); ++index) {
    if (set_on_line[index] == 0 && missing++ == 0) {
      first_missing = keys[index].name;
    }
  }
  if (missing != 0) {
    util::SetError(error, "missing key " + Quoted(first_missing) +
                              (missing > 1 ? " and " + std::to_string(missing - 1) + " more" : ""));
    return std::nullopt;
  }
  definition.theme.selection_strong =
      CompositeOver(definition.theme.selection_fill, definition.theme.surface_background);
  util::ClearError(error);
  return definition;
}

}
