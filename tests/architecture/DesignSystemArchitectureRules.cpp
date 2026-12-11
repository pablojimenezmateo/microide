#include "architecture/DesignSystemArchitectureRules.h"

#include "TestSupport.h"

#include <array>
#include <regex>
#include <string>
#include <string_view>

namespace microide::tests::architecture {

namespace {

constexpr std::array<std::string_view, 3> kChromeSourceExtensions = {".cpp", ".h", ".inc"};

const std::regex& SizeLiteralPattern() {
  static const std::regex pattern(
      R"(\b(?:constexpr|const)\s+float\s+[A-Za-z0-9_]*(?:[Hh]eight|[Ww]idth|[Ss]ize|[Ii]nset|[Pp]adding|[Gg]ap|[Mm]argin|[Tt]hickness|[Ss]lot)\s*(?:=|\{)\s*-?[0-9]+(?:\.[0-9]*)?f?\s*\}?\s*;)");
  return pattern;
}

const std::regex& ColorLiteralPattern() {
  static const std::regex pattern(
      R"(\bSDL_Color\b(?:\s+[A-Za-z_][A-Za-z0-9_]*)?\s*(?:=\s*)?\{\s*(?:\.r\s*=\s*)?(?:0[xX][0-9a-fA-F]+|[0-9]+)\s*,)");
  return pattern;
}

struct LiteralRatchet {
  std::string_view label;
  std::string_view home;
  const std::regex& (*pattern)();
  std::string_view home_matches_nothing;
  std::string_view noun;
  std::string_view advice;
};

constexpr LiteralRatchet kSizeRatchet{
    .label = "workspace chrome declares no more literal sizes of its own than the cap",
    .home = "src/workspace/UiMetrics.h",
    .pattern = SizeLiteralPattern,
    .home_matches_nothing =
        "the token header declares no literal size; the pattern no longer matches a size declaration",
    .noun = "literal sizes outside UiMetrics.h",
    .advice = "read a token from workspace/UiMetrics.h, or write the size as an expression of tokens",
};

constexpr LiteralRatchet kColorRatchet{
    .label = "workspace chrome writes no more literal colours of its own than the cap",
    .home = "src/render/Theme.cpp",
    .pattern = ColorLiteralPattern,
    .home_matches_nothing =
        "the theme source writes no literal colour; the pattern no longer matches a colour literal",
    .noun = "literal colours in src/workspace",
    .advice = "read a render::Theme role, or a tone through workspace/render/TonePaint.h",
};

std::size_t CountLiterals(const LiteralRatchet& ratchet, const std::filesystem::path& repo_root,
                          std::vector<Violation>* where) {
  std::size_t count = 0;
  const std::filesystem::path home = repo_root / ratchet.home;
  for (const std::filesystem::path& path : SourceFilesUnder(repo_root / "src/workspace", kChromeSourceExtensions)) {
    if (path == home) {
      continue;
    }
    count += CodeMaskedMatchCount(ReadText(path), ratchet.pattern(), where, path);
  }
  return count;
}

RuleResult CheckLiteralsAtCap(const LiteralRatchet& ratchet, const std::filesystem::path& repo_root,
                              std::size_t cap) {
  RuleResult result;
  result.label = std::string(ratchet.label);
  result.hard_fail = true;
  const std::filesystem::path home = repo_root / ratchet.home;
  const std::string home_text = ReadRuleTarget(result, home);
  if (home_text.empty()) {
    return result;
  }
  if (CodeMaskedMatchCount(home_text, ratchet.pattern(), nullptr, home) == 0) {
    result.missing_targets.push_back(Violation{
        .path = home,
        .line = 1,
        .message = std::string(ratchet.home_matches_nothing),
    });
    return result;
  }
  std::vector<Violation> sites;
  const std::size_t count = CountLiterals(ratchet, repo_root, &sites);
  if (count > cap) {
    for (Violation& site : sites) {
      site.message = std::to_string(count) + " " + std::string(ratchet.noun) + " exceed the cap of " +
                     std::to_string(cap) + ": " + std::string(ratchet.advice);
      result.violations.push_back(std::move(site));
    }
  }
  return result;
}

}

std::size_t CountChromeSizeLiterals(const std::filesystem::path& repo_root, std::vector<Violation>* where) {
  return CountLiterals(kSizeRatchet, repo_root, where);
}

RuleResult CheckChromeSizeConstantsRatchetDownAtCap(const std::filesystem::path& repo_root, std::size_t cap) {
  return CheckLiteralsAtCap(kSizeRatchet, repo_root, cap);
}

RuleResult CheckChromeSizeConstantsRatchetDown(const std::filesystem::path& repo_root) {
  return CheckChromeSizeConstantsRatchetDownAtCap(repo_root, kMaxChromeSizeLiterals);
}

std::size_t CountChromeColorLiterals(const std::filesystem::path& repo_root, std::vector<Violation>* where) {
  return CountLiterals(kColorRatchet, repo_root, where);
}

RuleResult CheckChromeColorLiteralsRatchetDownAtCap(const std::filesystem::path& repo_root, std::size_t cap) {
  return CheckLiteralsAtCap(kColorRatchet, repo_root, cap);
}

RuleResult CheckChromeColorLiteralsRatchetDown(const std::filesystem::path& repo_root) {
  return CheckChromeColorLiteralsRatchetDownAtCap(repo_root, kMaxChromeColorLiterals);
}

namespace {

constexpr std::string_view kTokenHeader = kSizeRatchet.home;

void RunSizeRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src/workspace/render");
  const std::filesystem::path unit = root / "src/workspace/render/Probe.cpp";
  WriteFile(unit, "constexpr float kFooHeight = 23.0f;\n");
  Expect(!CheckChromeSizeConstantsRatchetDownAtCap(root, 0).missing_targets.empty(),
         "a tree without the token header must report a missing target, not pass");

  WriteFile(root / kTokenHeader, "inline constexpr float kRowHeight = 20.0f;\n");
  Expect(CheckChromeSizeConstantsRatchetDownAtCap(root, 0).violations.size() == 1,
         "a literal size in a render unit above the cap fails, and the token header's own are free");
  Expect(CheckChromeSizeConstantsRatchetDownAtCap(root, 1).violations.empty(), "a count at the cap passes");

  WriteFile(unit,
            "constexpr float kBandHeight = ui::kRowHeight + ui::kGapM;\n"
            "constexpr float kPi = 3.14159f;\n"
            "constexpr float kDockMaxShare = 0.4f;\n"
            "float width = 0.0f;\n"
            "const float measured_width = text.MeasureWidth(label);\n"
            "const char* kDoc = \"constexpr float kDocHeight = 23.0f;\";\n");
  Expect(CountChromeSizeLiterals(root, nullptr) == 0,
         "an expression of tokens, a ratio, a mutable accumulator, a measured value and a string are not sizes");

  WriteFile(unit,
            "static constexpr float kCardPadding = 12.0f;\n"
            "void Lay() { const float button_width = 24.0f; const float gap{8}; }\n"
            "inline constexpr float kScrollbarThickness = 6;\n");
  Expect(CountChromeSizeLiterals(root, nullptr) == 4,
         "a constant, a local, a braced initializer and a snake_case name ending in a size word all count");

  WriteFile(root / kTokenHeader, "namespace ui {}\n");
  Expect(!CheckChromeSizeConstantsRatchetDownAtCap(root, 100).missing_targets.empty(),
         "a token header the pattern matches nothing in must report a missing target, not pass");
}

void RunColorRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src/workspace/render");
  const std::filesystem::path unit = root / "src/workspace/render/Probe.cpp";
  WriteFile(unit, "const SDL_Color fill = SDL_Color{12, 34, 56, 255};\n");
  Expect(!CheckChromeColorLiteralsRatchetDownAtCap(root, 0).missing_targets.empty(),
         "a tree without the theme source must report a missing target, not pass");

  WriteFile(root / kColorRatchet.home, "Theme theme; theme.accent = SDL_Color{0x4f, 0x9c, 0xff, 0xff};\n");
  Expect(CheckChromeColorLiteralsRatchetDownAtCap(root, 0).violations.size() == 1,
         "a literal colour in a render unit above the cap fails, and the theme's own are free");
  Expect(CheckChromeColorLiteralsRatchetDownAtCap(root, 1).violations.empty(), "a count at the cap passes");

  WriteFile(unit,
            "const SDL_Color fill = theme.accent;\n"
            "SDL_Color Tint(SDL_Color base) { return SDL_Color{base.r, base.g, base.b, 128}; }\n"
            "SDL_Color empty{};\n"
            "const char* kDoc = \"SDL_Color{1, 2, 3, 4}\";\n");
  Expect(CountChromeColorLiterals(root, nullptr) == 0,
         "a theme role, a colour built from another, an empty colour and a string are not literal colours");

  WriteFile(unit,
            "constexpr SDL_Color kBlue{0x4f, 0x9c, 0xff, 0xff};\n"
            "SDL_Color shade = {0, 0, 0, 255};\n"
            "Draw(SDL_Color{.r = 1, .g = 2, .b = 3, .a = 255});\n"
            "SDL_Color  spaced { 128 , 128 , 128 , 255 };\n");
  Expect(CountChromeColorLiterals(root, nullptr) == 4,
         "a named constant, a copy-list, designated members and a spaced spelling all count");

  WriteFile(root / kColorRatchet.home, "Theme MakeTheme();\n");
  Expect(!CheckChromeColorLiteralsRatchetDownAtCap(root, 100).missing_targets.empty(),
         "a theme source the pattern matches nothing in must report a missing target, not pass");
}

}

void RunDesignSystemRuleFixtures() {
  RunSizeRuleFixtures();
  RunColorRuleFixtures();
}

}
