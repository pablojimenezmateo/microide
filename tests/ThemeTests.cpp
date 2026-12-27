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
  Expect(ids == std::vector<std::string>{"dark-soft", "dark", "light", "dark-contrast"},
         "the built-ins come in their fixed order, the default first: dark-soft, dark, light, dark-contrast");
  Expect(names == std::vector<std::string>{"Soft Dark", "Dark", "Light", "High Contrast Dark"},
         "each built-in's header names it");
  Expect(catalog.Find("dark-soft")->definition.polarity == render::ThemePolarity::Dark &&
             catalog.Find("dark-contrast")->definition.polarity == render::ThemePolarity::DarkContrast,
         "Soft Dark is a dark theme and High Contrast Dark a dark-contrast one");
  Expect(catalog.Find("dark")->definition.polarity == render::ThemePolarity::Dark &&
             render::IsLightPolarity(catalog.Find("light")->definition.polarity),
         "Dark is a dark theme and Light a light one");
  Expect(catalog.Entries()[0].id == render::kDefaultThemeId &&
             std::memcmp(&catalog.Entries()[0].definition.theme, &render::MakeDefaultTheme(), sizeof(render::Theme)) == 0,
         "the default theme is the first built-in, and MakeDefaultTheme is its file");
  Expect(catalog.Find("dark")->definition.theme.terminal_ansi == util::kDarkAnsiPalette &&
             catalog.Find("light")->definition.theme.terminal_ansi == util::kLightAnsiPalette,
         "Dark and Light carry the terminal palettes the terminal used before themes held them");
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
  const std::string marked = "\xEF\xBB\xBF" + dark.substr(dark.find("dark Dark"));
  Expect(render::ParseThemeFile(marked, &error).has_value(), "a file saved with a byte order mark parses: " + error);
  Expect(render::ReadThemeFilePolarity(marked) == render::ThemePolarity::Dark, "and gives its polarity");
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
  Expect(ids == std::vector<std::string>{"dark-soft", "dark", "light", "dark-contrast", "zebra", "apple"},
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
  Expect(catalog.Resolve("gone").id == "dark-soft", "an unknown name falls back to the default, dark-soft");
  Expect(catalog.Resolve("default").id == "dark-soft", "the old name default is the default, dark-soft");
  Expect(catalog.Resolve("dark").id == "dark", "dark by its id is Dark");
  Expect(catalog.Resolve("dukelight-tc").id == "light" && catalog.Resolve("sunny-day").id == "light" &&
             catalog.Resolve("bubblegum").id == "light",
         "the old light schemes map to light");
  Expect(catalog.Resolve("one-dark").id == "dark-soft" && catalog.Resolve("monokai").id == "dark-soft",
         "the old dark schemes map to the default dark, dark-soft");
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
  const std::string faint = first_failure(Replaced(dark, "text_muted               #8b98ab", "text_muted #8b98ab08"));
  Expect(faint.starts_with("no project open: text_muted on editor_background 1."),
         "a text colour is judged as it is seen, blended on what is below it: " + faint);
}

void ExpectAUserThemeFailingTheGateLoadsWithItsWarnings() {
  TemporaryDirectory temp;
  const std::filesystem::path dir = temp.path() / "themes";
  WriteFile(dir / "dim.theme",
            Replaced(Replaced(BuiltinText("dark"), "dark Dark", "dark Dim"), "text_muted               #8b98ab",
                     "text_muted #3a4150"));
  WriteFile(dir / "red.theme", Replaced(Replaced(BuiltinText("dark"), "dark Dark", "dark Red"),
                                        "diff_deleted             #cd7a82", "diff_deleted #e06060"));
  const render::ThemeCatalog catalog = render::ThemeCatalog::Build(dir);
  const render::ThemeEntry* dim = catalog.Find("dim");
  Expect(dim != nullptr && catalog.FindRefusal("dim") == nullptr, "a file failing the gate loads");
  if (dim == nullptr) {
    return;
  }
  const std::size_t count = dim->contrast_warnings.size();
  Expect(count > 1, "and carries every failing pair");
  const std::string told = render::DescribeContrastWarnings(*dim);
  Expect(told == "dim.theme: " + std::to_string(count) +
                     " contrast warnings, first: no project open: text_muted on editor_background 1.82 < 4.50",
         "the warning names the file, the count and the first failing pair: " + told);
  const std::vector<std::string> lines = render::ContrastWarningLines(*dim);
  Expect(lines.size() == count && lines.front() == "dim.theme: no project open: text_muted on editor_background 1.82 < 4.50",
         "the detail lines are one per pair, as microide_theme_check prints them");
  const render::ThemeEntry* red = catalog.Find("red");
  Expect(red != nullptr && render::DescribeContrastWarnings(*red) ==
                               "red.theme: 1 contrast warning: no project open: diff_deleted on diff_deleted's wash "
                               "over surface_background 4.38 < 4.50",
         "one failing pair reads in the singular");
  const render::ThemeEntry* dark = catalog.Find("dark");
  Expect(dark != nullptr && dark->contrast_warnings.empty() && render::DescribeContrastWarnings(*dark).empty(),
         "a built-in has no warnings");
}

}

void RegisterThemeTests(std::vector<TestCase>& tests) {
  AddTest(tests, "Theme every built-in passes the contrast gate", ExpectEveryBuiltInPassesTheContrastGate);
  AddTest(tests, "Theme the gate names the pair, the variant and the column",
          ExpectTheGateNamesThePairTheVariantAndTheColumn);
  AddTest(tests, "Theme a user theme failing the gate is refused naming the pair",
          ExpectAUserThemeFailingTheGateLoadsWithItsWarnings);
  AddTest(tests, "Theme ANSI 256 colour clamps out-of-range indices",
          ExpectAnsi256ColorClampsOutOfRangeIndices);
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
