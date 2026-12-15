#include "TestSupport.h"

#include "util/AnsiPalette.h"
#include "render/Theme.h"
#include "render/BuiltinThemeText.h"
#include "render/ThemeCatalog.h"
#include "render/ProjectAccent.h"
#include "render/ThemeFile.h"
#include "render/ThemeGate.h"
#include "terminal/TerminalAnsiColors.h"
#include "workspace/WorkspaceProjectPresentation.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <utility>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

SDL_Color CompositeOver(SDL_Color foreground, SDL_Color background) {
  const float alpha = static_cast<float>(foreground.a) / 255.0f;
  const auto blend = [&](Uint8 fg, Uint8 bg) {
    return static_cast<Uint8>(
        std::clamp(std::lround(static_cast<float>(fg) * alpha +
                               static_cast<float>(bg) * (1.0f - alpha)),
                   0l, 255l));
  };
  return SDL_Color{blend(foreground.r, background.r),
                   blend(foreground.g, background.g),
                   blend(foreground.b, background.b),
                   0xff};
}

void ExpectContrastAtLeast(std::string_view label,
                           SDL_Color foreground,
                           SDL_Color background,
                           float minimum) {
  const float actual = render::Contrast(foreground, background);
  Expect(actual >= minimum,
         std::string(label) + " contrast " + std::to_string(actual) +
             " should be at least " + std::to_string(minimum));
}

void ExpectContrastAtMost(std::string_view label,
                          SDL_Color foreground,
                          SDL_Color background,
                          float maximum) {
  const float actual = render::Contrast(foreground, background);
  Expect(actual <= maximum,
         std::string(label) + " contrast " + std::to_string(actual) +
             " should be at most " + std::to_string(maximum));
}

void ExpectReadableDefaultThemeForegrounds() {
  const render::Theme theme = render::MakeDefaultTheme();
  const SDL_Color editor = theme.editor_background;

  ExpectContrastAtLeast("default text primary", theme.text_primary, editor, 7.0f);
  ExpectContrastAtLeast("default text secondary", theme.text_secondary, editor, 4.5f);
  ExpectContrastAtLeast("default text muted", theme.text_muted, editor, 4.5f);
  ExpectContrastAtLeast("default text disabled", theme.text_disabled, editor, 3.0f);
  ExpectContrastAtLeast("default surface text", theme.surface_text, theme.surface_background, 7.0f);
  ExpectContrastAtLeast("default chrome text", theme.chrome_text, theme.chrome_background, 7.0f);

  ExpectContrastAtLeast("default syntax keyword", theme.syntax_keyword, editor, 4.5f);
  ExpectContrastAtLeast("default syntax type", theme.syntax_type, editor, 4.5f);
  ExpectContrastAtLeast("default syntax string", theme.syntax_string, editor, 4.5f);
  ExpectContrastAtLeast("default syntax comment", theme.syntax_comment, editor, 4.5f);
  ExpectContrastAtLeast("default syntax number", theme.syntax_number, editor, 4.5f);
  ExpectContrastAtLeast("default syntax constant", theme.syntax_constant, editor, 4.5f);
  ExpectContrastAtLeast("default syntax preprocessor", theme.syntax_preprocessor, editor, 4.5f);
  ExpectContrastAtLeast("default syntax operator", theme.syntax_operator, editor, 4.5f);

  ExpectContrastAtLeast("default line number", theme.line_number, theme.gutter_background, 3.0f);
  ExpectContrastAtLeast("default current line number", theme.current_line_number,
                        theme.gutter_background, 4.5f);
  ExpectContrastAtLeast("default diff added", theme.diff_added, editor, 4.5f);
  ExpectContrastAtLeast("default diff modified", theme.diff_modified, editor, 4.5f);
  ExpectContrastAtLeast("default diff deleted", theme.diff_deleted, editor, 4.5f);
  ExpectContrastAtLeast("default diagnostic error", theme.diagnostic_error, editor, 4.5f);
  ExpectContrastAtLeast("default diagnostic warning", theme.diagnostic_warning, editor, 4.5f);
  ExpectContrastAtLeast("default diagnostic info", theme.diagnostic_info, editor, 4.5f);
  ExpectContrastAtLeast("default diagnostic hint", theme.diagnostic_hint, editor, 4.5f);
}

void ExpectReadableDecorationUnderlays(const render::Theme& theme, std::string_view label_prefix) {
  const SDL_Color editor = theme.editor_background;
  const SDL_Color occurrence = CompositeOver(theme.search_match, editor);
  const SDL_Color active_occurrence = CompositeOver(theme.search_match_active, editor);
  const SDL_Color selection = CompositeOver(theme.selection_fill, editor);
  const std::string prefix(label_prefix);

  ExpectContrastAtLeast(prefix + " occurrence is visible", occurrence, editor, 1.10f);
  ExpectContrastAtMost(prefix + " occurrence stays subdued", occurrence, editor, 1.70f);
  ExpectContrastAtLeast(prefix + " active occurrence is visible", active_occurrence, editor, 1.25f);
  ExpectContrastAtMost(prefix + " active occurrence stays behind text", active_occurrence, editor,
                       2.35f);
  ExpectContrastAtMost(prefix + " selection stays behind text", selection, editor, 2.10f);

  ExpectContrastAtLeast(prefix + " primary text over occurrence", theme.text_primary, occurrence,
                        4.5f);
  ExpectContrastAtLeast(prefix + " primary text over active occurrence", theme.text_primary,
                        active_occurrence, 4.5f);
  ExpectContrastAtLeast(prefix + " primary text over selection", theme.text_primary, selection,
                        4.5f);
  ExpectContrastAtLeast(prefix + " comments over occurrence", theme.syntax_comment, occurrence,
                        4.0f);
  ExpectContrastAtLeast(prefix + " comments over active occurrence", theme.syntax_comment,
                        active_occurrence, 2.9f);
  ExpectContrastAtLeast(prefix + " comments over selection", theme.syntax_comment, selection, 2.9f);

  Expect(theme.selection_strong.a == 0xff, prefix + " selection_strong is opaque");
  ExpectContrastAtLeast(prefix + " primary text over selection_strong", theme.text_primary,
                        theme.selection_strong, 4.5f);
}

void ExpectDefaultThemeDecorationUnderlaysStayReadable() {
  ExpectReadableDecorationUnderlays(render::MakeDefaultTheme(), "default");
}

void ExpectProjectAccentDecorationUnderlaysStayReadable() {
  for (std::size_t index = 0; index < render::kProjectColorCount; ++index) {
    render::Theme theme = render::MakeDefaultTheme();
    render::ApplyProjectAccent(theme, theme.project_colors[index]);
    ExpectReadableDecorationUnderlays(theme, "project accent " + std::to_string(index));
  }
}

void ExpectAProjectKeepsTheColourSlotItHad() {
  const std::pair<const char*, std::size_t> pinned[] = {
      {"/home/user/src/microide", 5}, {"/srv/www/site", 9}, {"/tmp/scratch", 0}, {"C:/work/app", 0},
  };
  for (const auto& [root, index] : pinned) {
    Expect(workspace::ProjectColorIndex(root) == index,
           std::string(root) + " picks project." + std::to_string(index) + " as it did, got " +
               std::to_string(workspace::ProjectColorIndex(root)));
  }
}

void ExpectOverlayBackgroundsAreOpaque() {
  Expect(render::MakeDefaultTheme().overlay_background.a == SDL_ALPHA_OPAQUE,
         "the default theme's overlay background should be opaque");
  Expect(render::MakeLightTheme().overlay_background.a == SDL_ALPHA_OPAQUE,
         "the light theme's overlay background should be opaque");
}

void ExpectAnsi256ColorClampsOutOfRangeIndices() {
  using microide::util::Ansi256Color;
  const util::Rgba8 fallback = Ansi256Color(-1, util::kDarkAnsiPalette);
  Expect(Ansi256Color(256, util::kDarkAnsiPalette) == fallback,
         "index 256 is out of range and must not wrap into the grayscale ramp");
  Expect(Ansi256Color(300, util::kDarkAnsiPalette) == fallback,
         "index 300 is out of range and must clamp to the fallback colour");
  Expect(Ansi256Color(1'000'000, util::kDarkAnsiPalette) == fallback,
         "a very large index must clamp rather than overflow the ramp math");
  const util::Rgba8 last_gray = Ansi256Color(255, util::kDarkAnsiPalette);
  Expect(last_gray.r == 238 && last_gray.g == 238 && last_gray.b == 238,
         "index 255 remains the top of the grayscale ramp (0xEE)");
}

std::string BuiltinText(std::string_view id) {
  for (const render::BuiltinThemeText& builtin : render::BuiltinThemeTexts()) {
    if (builtin.id == id) {
      return std::string(builtin.text);
    }
  }
  return {};
}

std::string Replaced(std::string text, std::string_view from, std::string_view to) {
  const std::size_t at = text.find(from);
  Expect(at != std::string::npos, "the fixture text holds " + std::string(from));
  return at == std::string::npos ? text : text.replace(at, from.size(), to);
}

void ExpectTheBuiltInsAreCompleteFilesInAFixedOrder() {
  const render::ThemeCatalog catalog = render::ThemeCatalog::Build({});
  Expect(catalog.Refusals().empty(), "every built-in theme file is complete");
  std::vector<std::string> ids;
  std::vector<std::string> names;
  for (const render::ThemeEntry& entry : catalog.Entries()) {
    ids.push_back(entry.id);
    names.push_back(entry.definition.display_name);
  }
  Expect(ids == std::vector<std::string>{"dark", "light", "dark-soft", "dark-contrast"},
         "the built-ins come in their fixed order: dark, light, dark-soft, dark-contrast");
  Expect(names == std::vector<std::string>{"Dark", "Light", "Soft Dark", "High Contrast Dark"},
         "each built-in's header names it");
  Expect(catalog.Find("dark-soft")->definition.polarity == render::ThemePolarity::Dark &&
             catalog.Find("dark-contrast")->definition.polarity == render::ThemePolarity::DarkContrast,
         "Soft Dark is a dark theme and High Contrast Dark a dark-contrast one");
  Expect(catalog.Entries()[0].definition.display_name == "Dark" &&
             catalog.Entries()[0].definition.polarity == render::ThemePolarity::Dark,
         "dark's header names it Dark, a dark theme");
  Expect(catalog.Entries()[1].definition.display_name == "Light" &&
             render::IsLightPolarity(catalog.Entries()[1].definition.polarity),
         "light's header names it Light, a light theme");
  Expect(std::memcmp(&catalog.Entries()[0].definition.theme, &render::MakeDefaultTheme(), sizeof(render::Theme)) == 0,
         "MakeDefaultTheme is the dark file");
  Expect(catalog.Entries()[0].definition.theme.terminal_ansi == util::kDarkAnsiPalette &&
             catalog.Entries()[1].definition.theme.terminal_ansi == util::kLightAnsiPalette,
         "each built-in carries its terminal palette");
}

void ExpectAThemeFileIsCompleteOrRefusedWithTheLineAndKey() {
  const std::string dark = BuiltinText("dark");
  std::string error;
  const std::optional<render::ThemeDefinition> parsed =
      render::ParseThemeFile(Replaced(dark, "dark Dark", "light-contrast  My  Theme "), &error);
  Expect(parsed.has_value() && parsed->display_name == "My  Theme" &&
             parsed->polarity == render::ThemePolarity::LightContrast,
         "a complete file parses, its header gives the polarity and the display name: " + error);
  Expect(parsed.has_value() && parsed->theme.overlay_backdrop.a == 0xaa,
         "a role written #rrggbbaa keeps its alpha");

  const auto refused = [&](const std::string& text, std::string_view expected, std::string_view what) {
    std::string reason;
    Expect(!render::ParseThemeFile(text, &reason).has_value(), std::string(what) + " is refused");
    Expect(reason.find(expected) != std::string::npos,
           std::string(what) + ": the reason says \"" + std::string(expected) + "\", it says \"" + reason + "\"");
  };
  refused(Replaced(dark, "accent                   #729ed8\n", ""), "missing key 'accent'", "a missing role");
  refused(Replaced(dark, "border ", "boarder "), "line 26: unknown key 'boarder'", "an unknown key");
  refused(dark + "cursor #ffffff\n", "'cursor' is set twice (first on line 37)", "a repeated key");
  refused(Replaced(dark, "#d7deea", "#d7dexa"), "line 16: 'chrome_text' has a bad colour '#d7dexa'", "a bad colour");
  refused(Replaced(dark, "#1f242c", "#1f242c80"), "'terminal.ansi0' has a bad colour '#1f242c80' (#rrggbb)",
          "a terminal colour with alpha");
  refused(Replaced(dark, "dark Dark", "dusk Dark"), "line 11: the first line names the theme", "an unknown polarity");
  refused(Replaced(dark, "dark Dark", "dark"), "line 11: the first line names the theme", "a header with no name");
  refused("# only a comment\n\n", "the file is empty", "an empty file");
}

void ExpectUserThemesFollowTheBuiltInsAndReplaceThemByName() {
  TemporaryDirectory temp;
  const std::filesystem::path dir = temp.path() / "themes";
  const std::string dark = BuiltinText("dark");
  WriteFile(dir / "dark.theme", Replaced(dark, "#080b11", "#0a0c10"));
  WriteFile(dir / "zebra.theme", Replaced(dark, "dark Dark", "dark Aardvark"));
  WriteFile(dir / "apple.theme", Replaced(BuiltinText("light"), "light Light", "light Zest"));
  WriteFile(dir / "broken.theme", Replaced(Replaced(dark, "dark Dark", "light Broken"), "border ", "boarder "));
  WriteFile(dir / "light.theme", "light Light\nnope #000000\n");
  WriteFile(dir / "notes.txt", "not a theme");
  WriteFile(dir / "huge.theme", "dark Huge\n# " + std::string(70u * 1024, 'x') + "\n");
  WriteFile(dir / "sharp.theme", "dark-contrast Sharp\nnope #000000\n");

  const render::ThemeCatalog catalog = render::ThemeCatalog::Build(dir);
  std::vector<std::string> ids;
  for (const render::ThemeEntry& entry : catalog.Entries()) {
    ids.push_back(entry.id);
  }
  Expect(ids == std::vector<std::string>{"dark", "light", "dark-soft", "dark-contrast", "zebra", "apple"},
         "built-ins first in their order, then valid user themes by display name");
  Expect(catalog.Find("dark")->definition.theme.window_background.r == 0x0a && !catalog.Find("dark")->file.empty(),
         "a user file with a built-in's name replaces it in place");
  Expect(catalog.Find("light")->file.empty(), "a refused user file leaves its built-in in place");
  Expect(catalog.Find("broken") == nullptr && catalog.FindRefusal("broken") != nullptr,
         "a refused file is not offered");
  Expect(catalog.FindRefusal("huge") != nullptr &&
             catalog.FindRefusal("huge")->reason.find("larger than 64 KiB") != std::string::npos,
         "a file over the size budget is refused for that");
  Expect(render::DescribeThemeRefusal(*catalog.FindRefusal("broken")).find("broken.theme: line 26: unknown key 'boarder'") !=
             std::string::npos,
         "the message names the file, the line and the key");

  Expect(catalog.Resolve("broken").id == "light", "a refused light theme falls back to light");
  Expect(catalog.Resolve("sharp").id == "dark-contrast",
         "a refused high-contrast theme falls back to the high-contrast built-in, not to Dark");
  Expect(catalog.Resolve("gone").id == "dark", "an unknown name falls back to dark");
  Expect(catalog.Resolve("default").id == "dark", "the old name default is dark");
  Expect(catalog.Resolve("dukelight-tc").id == "light" && catalog.Resolve("sunny-day").id == "light" &&
             catalog.Resolve("bubblegum").id == "light",
         "the old light schemes map to light");
  Expect(catalog.Resolve("one-dark").id == "dark" && catalog.Resolve("monokai").id == "dark",
         "the old dark schemes map to dark");
  WriteFile(dir / "monokai.theme", Replaced(dark, "dark Dark", "dark Monokai"));
  Expect(render::ThemeCatalog::Build(dir).Resolve("monokai").id == "monokai",
         "a user file with an old scheme's name is that theme, not the mapping");
}

void ExpectEveryBuiltInPassesTheContrastGate() {
  for (const render::BuiltinThemeText& builtin : render::BuiltinThemeTexts()) {
    std::string error;
    const std::optional<render::ThemeDefinition> definition = render::ParseThemeFile(builtin.text, &error);
    Expect(definition.has_value(), std::string(builtin.id) + " parses: " + error);
    if (!definition.has_value()) {
      continue;
    }
    std::string failing;
    for (const render::ThemeGateFailure& failure : render::CheckThemeGate(*definition)) {
      failing += "\n  " + render::DescribeThemeGateFailure(failure);
    }
    Expect(failing.empty(), std::string(builtin.id) + " passes the contrast gate, as written and with each project:" +
                                failing);
  }
}

void ExpectTheGateNamesThePairTheVariantAndTheColumn() {
  const std::string dark = BuiltinText("dark");
  const auto first_failure = [](const std::string& text) {
    std::string error;
    const std::optional<render::ThemeDefinition> definition = render::ParseThemeFile(text, &error);
    Expect(definition.has_value(), "the fixture parses: " + error);
    const std::vector<render::ThemeGateFailure> failures =
        definition.has_value() ? render::CheckThemeGate(*definition) : std::vector<render::ThemeGateFailure>{};
    return failures.empty() ? std::string("none") : render::DescribeThemeGateFailure(failures.front());
  };
  const std::string dim = first_failure(Replaced(dark, "text_muted               #8b98ab", "text_muted #3a4150"));
  Expect(dim == "no project open: text_muted on editor_background 1.82 < 4.50",
         "a role read as written names it with no project open: " + dim);
  const std::string grey = first_failure(Replaced(dark, "project.4                #92a5f5", "project.4 #303030"));
  Expect(grey == "project 4: accent on editor_background 3.49 < 4.50",
         "a role a project rewrites names the project: " + grey);
  const std::string sharp = first_failure(Replaced(dark, "dark Dark", "dark-contrast Sharp"));
  Expect(sharp == "no project open: text_muted on editor_background 6.36 < 7.00",
         "a high-contrast theme is held to the second column: " + sharp);
}

void ExpectAUserThemeFailingTheGateIsRefusedNamingThePair() {
  TemporaryDirectory temp;
  const std::filesystem::path dir = temp.path() / "themes";
  WriteFile(dir / "dim.theme",
            Replaced(Replaced(BuiltinText("dark"), "dark Dark", "dark Dim"), "text_muted               #8b98ab",
                     "text_muted #3a4150"));
  const render::ThemeCatalog catalog = render::ThemeCatalog::Build(dir);
  Expect(catalog.Find("dim") == nullptr && catalog.FindRefusal("dim") != nullptr, "a file failing the gate is refused");
  const std::string told = catalog.FindRefusal("dim") != nullptr ? render::DescribeThemeRefusal(*catalog.FindRefusal("dim")) : "";
  Expect(told == "Theme not loaded: dim.theme: fails the contrast check: no project open: text_muted on "
                 "editor_background 1.82 < 4.50",
         "the message names the file and the first failing pair: " + told);
}

}

void RegisterThemeTests(std::vector<TestCase>& tests) {
  AddTest(tests, "Theme every built-in passes the contrast gate", ExpectEveryBuiltInPassesTheContrastGate);
  AddTest(tests, "Theme the gate names the pair, the variant and the column",
          ExpectTheGateNamesThePairTheVariantAndTheColumn);
  AddTest(tests, "Theme a user theme failing the gate is refused naming the pair",
          ExpectAUserThemeFailingTheGateIsRefusedNamingThePair);
  AddTest(tests, "Theme ANSI 256 colour clamps out-of-range indices",
          ExpectAnsi256ColorClampsOutOfRangeIndices);
  AddTest(tests, "Theme default foregrounds preserve readable contrast",
          ExpectReadableDefaultThemeForegrounds);
  AddTest(tests, "Theme default decoration underlays stay readable",
          ExpectDefaultThemeDecorationUnderlaysStayReadable);
  AddTest(tests, "Theme project accent decoration underlays stay readable",
          ExpectProjectAccentDecorationUnderlaysStayReadable);
  AddTest(tests, "Theme a project keeps the colour slot it had", ExpectAProjectKeepsTheColourSlotItHad);
  AddTest(tests, "Theme overlay backgrounds are opaque", ExpectOverlayBackgroundsAreOpaque);
  AddTest(tests, "Theme the built-ins are complete files in a fixed order",
          ExpectTheBuiltInsAreCompleteFilesInAFixedOrder);
  AddTest(tests, "Theme a file is complete or refused with the line and key",
          ExpectAThemeFileIsCompleteOrRefusedWithTheLineAndKey);
  AddTest(tests, "Theme user themes follow the built-ins and replace them by name",
          ExpectUserThemesFollowTheBuiltInsAndReplaceThemByName);
}

}
