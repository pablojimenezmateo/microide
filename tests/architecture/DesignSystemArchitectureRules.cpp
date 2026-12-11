#include "architecture/DesignSystemArchitectureRules.h"

#include "TestSupport.h"

#include <array>
#include <regex>
#include <string>
#include <string_view>

namespace microide::tests::architecture {

namespace {

constexpr std::string_view kTokenHeader = "src/workspace/UiMetrics.h";
constexpr std::array<std::string_view, 3> kChromeSourceExtensions = {".cpp", ".h", ".inc"};

const std::regex& SizeLiteralPattern() {
  static const std::regex pattern(
      R"(\b(?:constexpr|const)\s+float\s+[A-Za-z0-9_]*(?:[Hh]eight|[Ww]idth|[Ss]ize|[Ii]nset|[Pp]adding|[Gg]ap|[Mm]argin|[Tt]hickness|[Ss]lot)\s*(?:=|\{)\s*-?[0-9]+(?:\.[0-9]*)?f?\s*\}?\s*;)");
  return pattern;
}

}

std::size_t CountChromeSizeLiterals(const std::filesystem::path& repo_root, std::vector<Violation>* where) {
  std::size_t count = 0;
  const std::filesystem::path token_header = repo_root / kTokenHeader;
  for (const std::filesystem::path& path : SourceFilesUnder(repo_root / "src/workspace", kChromeSourceExtensions)) {
    if (path == token_header) {
      continue;
    }
    count += CodeMaskedMatchCount(ReadText(path), SizeLiteralPattern(), where, path);
  }
  return count;
}

RuleResult CheckChromeSizeConstantsRatchetDownAtCap(const std::filesystem::path& repo_root, std::size_t cap) {
  RuleResult result;
  result.label = "workspace chrome declares no more literal sizes of its own than the cap";
  result.hard_fail = true;
  const std::filesystem::path token_header = repo_root / kTokenHeader;
  const std::string tokens = ReadRuleTarget(result, token_header);
  if (tokens.empty()) {
    return result;
  }
  if (CodeMaskedMatchCount(tokens, SizeLiteralPattern(), nullptr, token_header) == 0) {
    result.missing_targets.push_back(Violation{
        .path = token_header,
        .line = 1,
        .message = "the token header declares no literal size; the pattern no longer matches a size declaration",
    });
    return result;
  }
  std::vector<Violation> sites;
  const std::size_t count = CountChromeSizeLiterals(repo_root, &sites);
  if (count > cap) {
    for (Violation& site : sites) {
      site.message = std::to_string(count) + " literal sizes outside UiMetrics.h exceed the cap of " +
                     std::to_string(cap) +
                     ": read a token from workspace/UiMetrics.h, or write the size as an expression of tokens";
      result.violations.push_back(std::move(site));
    }
  }
  return result;
}

RuleResult CheckChromeSizeConstantsRatchetDown(const std::filesystem::path& repo_root) {
  return CheckChromeSizeConstantsRatchetDownAtCap(repo_root, kMaxChromeSizeLiterals);
}

void RunDesignSystemRuleFixtures() {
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

}
