#include "architecture/DesignSystemArchitectureRules.h"
#include "architecture/SourcePattern.h"

#include "TestSupport.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace microide::tests::architecture {

namespace {

constexpr std::array<std::string_view, 3> kChromeSourceExtensions = {".cpp", ".h", ".inc"};

const SourcePattern& SizeLiteralPattern() {
  static const SourcePattern pattern(
      R"(\b(?:constexpr|const)\s+float\s+[A-Za-z0-9_]*(?:[Hh]eight|[Ww]idth|[Ss]ize|[Ii]nset|[Pp]adding|[Gg]ap|[Mm]argin|[Tt]hickness|[Ss]lot)\s*(?:=|\{)\s*-?[0-9]+(?:\.[0-9]*)?f?\s*\}?\s*;)");
  return pattern;
}

const SourcePattern& InlineOffGridSpacingPattern() {
  static const SourcePattern pattern(R"([-+*]\s*(?:8|12|14|16|18)\.0f\b)");
  return pattern;
}

const SourcePattern& ColorLiteralPattern() {
  static const SourcePattern pattern(
      R"(\b(?:SDL_Color|(?:util::)?Rgba8)\b(?:\s+[A-Za-z_][A-Za-z0-9_]*)?\s*(?:=\s*)?\{\s*(?:\.r\s*=\s*)?(?:0[xX][0-9a-fA-F]+|[0-9]+)\s*,)");
  return pattern;
}

const SourcePattern& BorderedButtonPattern() {
  static const SourcePattern pattern(
      R"(\b(?:DrawButtonCentered|ResolveButtonColors|DrawModeTab|DrawLabelBox|DrawButton)\s*\()");
  return pattern;
}

const SourcePattern& LegacyEmptyRowPattern() {
  static const SourcePattern pattern(R"(\bDrawWrappedPlaceholderIn\s*\()");
  return pattern;
}

bool InAnyUnit(const std::filesystem::path&) {
  return true;
}

bool InASidebarOrPanelView(const std::filesystem::path& path) {
  const std::string name = path.filename().string();
  return name.find("Sidebar") != std::string::npos || name.find("Panel") != std::string::npos ||
         name.find("DebugPane") != std::string::npos;
}

struct LiteralRatchet {
  std::string_view label;
  std::string_view home;
  const SourcePattern& (*pattern)();
  std::string_view home_matches_nothing;
  std::string_view noun;
  std::string_view advice;
  bool (*in_scope)(const std::filesystem::path&) = InAnyUnit;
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
    .home = "src/util/ColorMath.cpp",
    .pattern = ColorLiteralPattern,
    .home_matches_nothing =
        "the colour math writes no literal black or white; the pattern no longer matches a colour literal",
    .noun = "literal colours in src/workspace",
    .advice = "read a render::Theme role, or a tone through workspace/render/TonePaint.h",
};

constexpr std::string_view kGapTokenDeclaration = "inline constexpr float kGapM";

constexpr std::string_view kTextActionHome = "src/workspace/render/WorkspaceShellRenderPrimitives.h";
constexpr std::string_view kTextActionDefinition = "inline void DrawTextAction(";

constexpr LiteralRatchet kLegacyEmptyRowRatchet{
    .label = "sidebar and panel views paint no more empty rows of their own than the cap",
    .home = "src/workspace/render/WorkspaceShellRenderPrimitives.h",
    .pattern = LegacyEmptyRowPattern,
    .home_matches_nothing =
        "the primitives header defines no wrapped placeholder; delete this rule with it, or re-anchor it",
    .noun = "empty rows painted outside EmptyStateRow in sidebar and panel views",
    .advice = "an empty view shows one EmptyStateRow (workspace/EmptyStateRow.h, render/EmptyStateRowPaint): a "
              "sentence in the secondary tone and at most one plain text action, never an error tone",
    .in_scope = InASidebarOrPanelView,
};

std::size_t CountLiterals(const LiteralRatchet& ratchet, const std::filesystem::path& repo_root,
                          std::vector<Violation>* where) {
  std::size_t count = 0;
  const std::filesystem::path home = repo_root / ratchet.home;
  for (const std::filesystem::path& path : SourceFilesUnder(repo_root / "src/workspace", kChromeSourceExtensions)) {
    if (path == home || !ratchet.in_scope(path)) {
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
  CountLiterals(ratchet, repo_root, &sites);
  RequireCountAtCap(result, repo_root / "src/workspace", std::move(sites),
                    {.cap = cap, .noun = ratchet.noun, .advice = ratchet.advice});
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

std::size_t CountInlineOffGridSpacings(const std::filesystem::path& repo_root, std::vector<Violation>* where) {
  std::size_t count = 0;
  for (const std::filesystem::path& path : SourceFilesUnder(repo_root / "src/workspace", kChromeSourceExtensions)) {
    count += CodeMaskedMatchCount(ReadText(path), InlineOffGridSpacingPattern(), where, path);
  }
  return count;
}

RuleResult CheckInlineSpacingRatchetsDownAtCap(const std::filesystem::path& repo_root, std::size_t cap) {
  RuleResult result;
  result.label = "workspace layout and render units write no more off-grid spacing inline than the cap";
  result.hard_fail = true;
  const std::filesystem::path home = repo_root / kSizeRatchet.home;
  if (ReadRuleTarget(result, home).find(kGapTokenDeclaration) == std::string::npos) {
    if (result.missing_targets.empty()) {
      result.missing_targets.push_back(Violation{
          .path = home,
          .line = 1,
          .message = "the token header no longer declares kGapM, the grid this rule sends a spacing to; re-anchor "
                     "the rule",
      });
    }
    return result;
  }
  std::vector<Violation> sites;
  CountInlineOffGridSpacings(repo_root, &sites);
  RequireCountAtCap(result, repo_root / "src/workspace", std::move(sites),
                    {.cap = cap,
                     .noun = "inline spacings of 8, 12, 14, 16 or 18 in src/workspace",
                     .advice = "a gap is ui::kGapXs, kGapS, kGapM or kGapL (2 / 4 / 6 / 10) or a sum of them; an "
                               "inset on both sides is twice its token"});
  return result;
}

RuleResult CheckInlineSpacingRatchetsDown(const std::filesystem::path& repo_root) {
  return CheckInlineSpacingRatchetsDownAtCap(repo_root, kMaxInlineOffGridSpacings);
}

RuleResult CheckNoBorderedButtons(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "workspace chrome draws no bordered text button";
  result.hard_fail = true;
  const std::filesystem::path home = repo_root / kTextActionHome;
  if (ReadRuleTarget(result, home).find(kTextActionDefinition) == std::string::npos) {
    if (result.missing_targets.empty()) {
      result.missing_targets.push_back(Violation{
          .path = home,
          .line = 1,
          .message = "the primitives header no longer defines DrawTextAction, the style this rule sends a bordered "
                     "button to; re-anchor the rule",
      });
    }
    return result;
  }
  for (const std::filesystem::path& path : SourceFilesUnder(repo_root / "src/workspace", kChromeSourceExtensions)) {
    std::vector<Violation> sites;
    CodeMaskedMatchCount(ReadText(path), BorderedButtonPattern(), &sites, path);
    for (Violation& site : sites) {
      site.message = "a bordered text button: a text action is DrawPrimaryAction (one per surface), DrawTextAction "
                     "or DrawTextToggle, and a header lays its actions out with ToolbarLayout";
      result.violations.push_back(std::move(site));
    }
  }
  return result;
}

std::size_t CountLegacyEmptyRowSites(const std::filesystem::path& repo_root, std::vector<Violation>* where) {
  return CountLiterals(kLegacyEmptyRowRatchet, repo_root, where);
}

RuleResult CheckEmptyRowsGoThroughEmptyStateRowAtCap(const std::filesystem::path& repo_root, std::size_t cap) {
  return CheckLiteralsAtCap(kLegacyEmptyRowRatchet, repo_root, cap);
}

RuleResult CheckEmptyRowsGoThroughEmptyStateRow(const std::filesystem::path& repo_root) {
  return CheckEmptyRowsGoThroughEmptyStateRowAtCap(repo_root, kMaxLegacyEmptyRowSites);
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

constexpr std::array<std::string_view, 2> kHeaderTypes = {"src/workspace/TabHeader.h", "src/workspace/PanelHeader.h"};
constexpr std::array<std::string_view, 2> kHeaderLayoutUnits = {"src/workspace/TabHeader.cpp",
                                                                "src/workspace/PanelHeader.cpp"};
constexpr std::array<std::string_view, 4> kHeaderRegions = {"row", "status", "title", "back"};

struct HeaderPaint {
  std::string_view path;
  std::string_view signature;
};

constexpr std::array<HeaderPaint, 2> kHeaderPaints = {{
    {"src/workspace/render/WorkspaceShellRenderCompare.cpp", "void PaintCompareHeader("},
    {"src/workspace/render/WorkspaceShellRenderMerge.cpp", "void PaintMergeHeader("},
}};

constexpr std::string_view kHeaderAdvice =
    "a header action is a ToolbarItem that LayoutToolbar places, ranks and overflows, painted by PaintToolbar";

const SourcePattern& HeaderRectMemberPattern() {
  static const SourcePattern pattern(
      R"((?:^|\n)[ \t]*SDL_FRect[ \t]+([A-Za-z_][A-Za-z0-9_]*)[ \t]*(?:\{[^}\n]*\}|=[^;\n]*)?;)");
  return pattern;
}

const SourcePattern& HandPaintedActionPattern() {
  static const SourcePattern pattern(
      R"(\b(?:DrawButtonCentered|ResolveButtonColors|DrawModeTab|DrawLabelBox|DrawButton|DrawPrimaryAction|DrawTextAction|DrawTextToggle|PaintToolbarButton)\s*\()");
  return pattern;
}

void CheckHeaderRegions(RuleResult& result, const std::filesystem::path& path, const std::string& text) {
  if (!CodeMaskedPatternAppears(text, SourcePattern(R"(\bToolbarLayout\s+toolbar\b)"))) {
    result.missing_targets.push_back(
        Violation{.path = path, .line = 1, .message = "the header type holds no ToolbarLayout toolbar to check"});
    return;
  }
  const std::vector<bool> is_code = BuildCodeMask(text);
  for (SourceMatchIterator it(text.begin(), text.end(), HeaderRectMemberPattern()), end; it != end; ++it) {
    const std::size_t name = static_cast<std::size_t>(it->position(1));
    if (!is_code[name] ||
        std::find(kHeaderRegions.begin(), kHeaderRegions.end(), it->str(1)) != kHeaderRegions.end()) {
      continue;
    }
    result.violations.push_back(Violation{
        .path = path,
        .line = LineNumberAt(text, name),
        .message = "header rect '" + it->str(1) + "' is placed by hand: " + std::string(kHeaderAdvice),
    });
  }
}

}

RuleResult CheckHeaderActionsUseToolbarLayout(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "tab and panel headers lay their actions out with ToolbarLayout";
  result.hard_fail = true;
  for (const std::string_view type : kHeaderTypes) {
    const std::filesystem::path path = repo_root / type;
    const std::string text = ReadRuleTarget(result, path);
    if (!text.empty()) {
      CheckHeaderRegions(result, path, text);
    }
  }
  for (const std::string_view unit : kHeaderLayoutUnits) {
    const std::filesystem::path path = repo_root / unit;
    const std::string text = ReadRuleTarget(result, path);
    if (!text.empty() && !CodeMaskedPatternAppears(text, SourcePattern(R"(\bLayoutToolbar\s*\()"))) {
      result.violations.push_back(Violation{
          .path = path, .line = 1, .message = "the header unit lays out no toolbar: " + std::string(kHeaderAdvice)});
    }
  }
  for (const HeaderPaint& paint : kHeaderPaints) {
    const std::filesystem::path path = repo_root / paint.path;
    const std::string text = ReadRuleTarget(result, path);
    if (text.empty()) {
      continue;
    }
    const auto body = ExtractMemberFunctionBodyWithOffset(text, paint.signature);
    if (!body.has_value()) {
      result.missing_targets.push_back(Violation{
          .path = path, .line = 1, .message = "no " + std::string(paint.signature) + "...) body to check"});
      continue;
    }
    const std::size_t body_line = LineNumberAt(text, body->second) - 1;
    if (!CodeMaskedPatternAppears(body->first, SourcePattern(R"(\bPaintToolbar\s*\()"))) {
      result.violations.push_back(Violation{.path = path,
                                            .line = body_line + 1,
                                            .message = "the header paint draws no PaintToolbar: " +
                                                       std::string(kHeaderAdvice)});
    }
    const std::size_t before = result.violations.size();
    AppendCodeMaskRegexViolations(result, path, body->first, HandPaintedActionPattern(),
                                  "a header action painted by hand: " + std::string(kHeaderAdvice));
    for (std::size_t i = before; i < result.violations.size(); ++i) {
      result.violations[i].line += body_line;
    }
  }
  return result;
}

namespace {

constexpr std::string_view kWindowTitleUnit = "src/workspace/WindowTitleText.h";

struct Mark {
  std::string_view utf8;
  std::string_view name;
};

constexpr std::array<Mark, 18> kTypedMarks = {{
    {"\u25c6", "U+25C6 black diamond"},
    {"\u25d0", "U+25D0 half circle"},
    {"\u25cf", "U+25CF black circle"},
    {"\u25cb", "U+25CB white circle"},
    {"\u25cc", "U+25CC dotted circle"},
    {"\u2713", "U+2713 check mark"},
    {"\u2715", "U+2715 multiplication x"},
    {"\u00d7", "U+00D7 multiplication sign"},
    {"\u25a0", "U+25A0 black square"},
    {"\u25b8", "U+25B8 right triangle"},
    {"\u25be", "U+25BE down triangle"},
    {"\u2304", "U+2304 down arrowhead"},
    {"\u2303", "U+2303 up arrowhead"},
    {"\u2039", "U+2039 single left angle quote"},
    {"\u2191", "U+2191 up arrow"},
    {"\u2193", "U+2193 down arrow"},
    {"\u22ef", "U+22EF midline ellipsis"},
    {"\u21c5", "U+21C5 up down arrows"},
}};

int HexValue(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

void AppendUtf8(std::string& out, unsigned long code_point) {
  if (code_point < 0x80) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else if (code_point < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (code_point >> 18)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  }
}

std::string BytesOfLiteral(std::string_view literal) {
  std::string bytes;
  for (std::size_t i = 0; i < literal.size(); ++i) {
    if (literal[i] != '\\' || i + 1 >= literal.size()) {
      bytes.push_back(literal[i]);
      continue;
    }
    const char kind = literal[i + 1];
    const std::size_t max_digits = kind == 'x' ? 2 : kind == 'u' ? 4 : kind == 'U' ? 8 : 0;
    unsigned long value = 0;
    std::size_t digits = 0;
    while (digits < max_digits && i + 2 + digits < literal.size() && HexValue(literal[i + 2 + digits]) >= 0) {
      value = value * 16 + static_cast<unsigned long>(HexValue(literal[i + 2 + digits]));
      ++digits;
    }
    if (digits == 0) {
      bytes.push_back(literal[i]);
      bytes.push_back(kind);
      ++i;
      continue;
    }
    if (kind == 'x') {
      bytes.push_back(static_cast<char>(value));
    } else {
      AppendUtf8(bytes, value);
    }
    i += 1 + digits;
  }
  return bytes;
}

const Mark* TypedMarkIn(std::string_view literal) {
  const std::string bytes = BytesOfLiteral(literal);
  for (const Mark& mark : kTypedMarks) {
    if (bytes.find(mark.utf8) != std::string::npos) {
      return &mark;
    }
  }
  return nullptr;
}

bool IsControlProtocolUnit(const std::filesystem::path& workspace_root, const std::filesystem::path& path) {
  const std::filesystem::path relative = path.lexically_relative(workspace_root);
  return !relative.empty() && *relative.begin() == "control";
}

}

RuleResult CheckMarksAreDrawnNotTyped(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a mark in workspace chrome is a drawn glyph, never a typed character";
  result.hard_fail = true;
  const std::filesystem::path title_unit = repo_root / kWindowTitleUnit;
  const std::string title_text = ReadRuleTarget(result, title_unit);
  if (title_text.empty()) {
    return result;
  }
  bool title_holds_a_mark = false;
  ForEachStringLiteral(title_text, [&](std::string_view literal, std::size_t) {
    title_holds_a_mark = title_holds_a_mark || TypedMarkIn(literal) != nullptr;
  });
  if (!title_holds_a_mark) {
    result.missing_targets.push_back(Violation{
        .path = title_unit,
        .line = 1,
        .message = "the window title unit types no mark: either the title lost its unsaved dot and this exemption "
                   "should go, or the rule no longer recognizes a typed mark",
    });
    return result;
  }
  const std::filesystem::path workspace_root = repo_root / "src/workspace";
  for (const std::filesystem::path& path : SourceFilesUnder(workspace_root, kChromeSourceExtensions)) {
    if (path == title_unit || IsControlProtocolUnit(workspace_root, path)) {
      continue;
    }
    const std::string text = ReadText(path);
    ForEachStringLiteral(text, [&](std::string_view literal, std::size_t literal_start) {
      if (const Mark* mark = TypedMarkIn(literal)) {
        result.violations.push_back(Violation{
            .path = path,
            .line = LineNumberAt(text, literal_start),
            .message = "this literal types " + std::string(mark->name) +
                       ": draw the mark with a glyph primitive (render/WorkspaceShellRenderPrimitives.h), or say it "
                       "in words; running text holds letters, digits and the separators only",
        });
      }
    });
  }
  return result;
}

constexpr std::string_view kBannerStripUnit = "src/workspace/render/EditorBannerPaint.cpp";

RuleResult CheckBannersPaintThroughTheBannerStrip(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a banner-like strip paints only through the banner strip (PaintEditorBanner)";
  result.hard_fail = true;
  const std::filesystem::path strip_unit = repo_root / kBannerStripUnit;
  const std::string strip_text = ReadRuleTarget(result, strip_unit);
  if (strip_text.empty()) {
    return result;
  }
  if (strip_text.find("\"editor-banner\"") == std::string::npos ||
      strip_text.find("void PaintEditorBanner(") == std::string::npos) {
    result.missing_targets.push_back(Violation{
        .path = strip_unit,
        .line = 1,
        .message = "the banner strip no longer defines PaintEditorBanner painting the \"editor-banner\" element: "
                   "repoint this rule at the strip",
    });
    return result;
  }
  for (const std::filesystem::path& path : SourceFilesUnder(repo_root / "src/workspace", kChromeSourceExtensions)) {
    if (path == strip_unit) {
      continue;
    }
    const std::string text = ReadText(path);
    ForEachStringLiteral(text, [&](std::string_view literal, std::size_t literal_start) {
      const std::size_t line_start = text.rfind('\n', literal_start);
      const std::string_view line_head(text.data() + (line_start == std::string::npos ? 0 : line_start + 1),
                                       literal_start - (line_start == std::string::npos ? 0 : line_start + 1));
      if (literal.find("banner") != std::string_view::npos && line_head.find("PaintElement") != std::string_view::npos) {
        result.violations.push_back(Violation{
            .path = path,
            .line = LineNumberAt(text, literal_start),
            .message = "this unit paints a banner element of its own: show the state through the banner strip "
                       "(an EditorBannerState kind painted by PaintEditorBanner)",
        });
      }
    });
    for (std::size_t at = text.find("void Paint"); at != std::string::npos; at = text.find("void Paint", at + 1)) {
      const std::size_t open = text.find('(', at);
      const std::string_view name(text.data() + at + 5, open == std::string::npos ? 0 : open - at - 5);
      if (name.ends_with("Banner") && name != "PaintEditorBanner") {
        result.violations.push_back(Violation{
            .path = path,
            .line = LineNumberAt(text, at),
            .message = "a banner painter besides PaintEditorBanner: give the state a banner kind instead",
        });
      }
    }
  }
  return result;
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

void RunInlineSpacingRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src/workspace/render");
  const std::filesystem::path unit = root / "src/workspace/render/Probe.cpp";
  WriteFile(unit, "float Right(float x, float w) { return x + w - 8.0f; }\n");
  Expect(!CheckInlineSpacingRatchetsDownAtCap(root, 0).missing_targets.empty(),
         "a tree without the token header must report a missing target, not pass");

  WriteFile(root / kTokenHeader, "inline constexpr float kGapM = 6.0f;\n");
  Expect(CheckInlineSpacingRatchetsDownAtCap(root, 0).violations.size() == 1,
         "an off-grid spacing in an expression above the cap fails");
  Expect(CheckInlineSpacingRatchetsDownAtCap(root, 1).violations.empty(), "a count at the cap passes");
  Expect(CheckInlineSpacingRatchetsDownAtCap(root, 2).violations.size() == 1,
         "a count below the cap fails until the cap is lowered");

  WriteFile(unit,
            "float A(float x) { return x + ui::kGapM; }\n"
            "float B(float w) { return w - 2.0f * ui::kGapS; }\n"
            "float C(float x) { return x + 6.0f + 10.0f - 4.0f * 2.0f; }\n"
            "float D(float x) { return std::max(16.0f, x); }\n"
            "float E(float x) { return x * 0.8f + 118.0f; }\n"
            "const char* kDoc = \"x + 12.0f\";\n");
  Expect(CountInlineOffGridSpacings(root, nullptr) == 0,
         "tokens, on-grid numbers, a bound that is no operand, other numbers and a string are not off-grid spacings");

  WriteFile(unit,
            "float A(float x) { return x + 12.0f; }\n"
            "float B(float w) { return w - 2.0f * 14.0f; }\n"
            "float C(float x) { return x -16.0f + y +  18.0f; }\n");
  Expect(CountInlineOffGridSpacings(root, nullptr) == 4, "each of 12, 14, 16 and 18 as an operand counts");

  WriteFile(root / kTokenHeader, "namespace ui {}\n");
  Expect(!CheckInlineSpacingRatchetsDownAtCap(root, 100).missing_targets.empty(),
         "a token header that declares no gap token must report a missing target, not pass");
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
  Expect(CheckChromeColorLiteralsRatchetDownAtCap(root, 2).violations.size() == 1,
         "a cap left above the count fails, so it is lowered with the count");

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
            "SDL_Color  spaced { 128 , 128 , 128 , 255 };\n"
            "constexpr util::Rgba8 kRed{0xe0, 0x40, 0x40, 0xff};\n");
  Expect(CountChromeColorLiterals(root, nullptr) == 5,
         "a named constant, a copy-list, designated members, a spaced spelling and a kernel colour all count");

  WriteFile(root / kColorRatchet.home, "Theme MakeTheme();\n");
  Expect(!CheckChromeColorLiteralsRatchetDownAtCap(root, 100).missing_targets.empty(),
         "a theme source the pattern matches nothing in must report a missing target, not pass");
}

void RunBorderedButtonRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src/workspace/render");
  const std::filesystem::path unit = root / "src/workspace/render/Probe.cpp";
  const std::filesystem::path home = root / kTextActionHome;
  WriteFile(unit, "void Paint() { DrawButtonCentered(text, renderer, theme, rect, label, tone, state); }\n");
  Expect(!CheckNoBorderedButtons(root).missing_targets.empty(),
         "a tree without the primitives header must report a missing target, not pass");

  WriteFile(home, "inline void DrawTextAction(const render::TextRenderer& text_renderer) {}\n");
  Expect(CheckNoBorderedButtons(root).violations.size() == 1, "a bordered button in a render unit fails");

  WriteFile(unit,
            "void Paint() {\n"
            "  DrawPrimaryAction(text, renderer, theme, rect, label, state);\n"
            "  DrawTextAction(text, renderer, theme, rect, label, state);\n"
            "  DrawTextToggle(text, renderer, theme, rect, label, state);\n"
            "  DrawButtonGlyph(renderer, rect);\n"
            "  const char* doc = \"DrawButtonCentered(\";\n"
            "}\n");
  Expect(CheckNoBorderedButtons(root).violations.empty() && CheckNoBorderedButtons(root).missing_targets.empty(),
         "the two text action styles, a toggle, another name starting the same way and a string are not bordered "
         "buttons");

  WriteFile(unit,
            "void Paint() {\n"
            "  const ButtonColors colors = ResolveButtonColors(theme, tone, state);\n"
            "  DrawModeTab(text, renderer, theme, rect, hovered, active, label, icon);\n"
            "  painter.DrawButton(rect, label, hovered);\n"
            "  painter.DrawLabelBox(rect, label, fill, border, ink);\n"
            "}\n");
  Expect(CheckNoBorderedButtons(root).violations.size() == 4,
         "the colour resolver, the mode tab, and the compare painter's button and label box all count");

  WriteFile(unit, "void Paint() {}\n");
  WriteFile(home,
            "inline void DrawTextAction(const render::TextRenderer& text_renderer) {}\n"
            "inline void DrawButtonCentered(const render::TextRenderer& text_renderer) {}\n");
  Expect(CheckNoBorderedButtons(root).violations.size() == 1,
         "the primitives header is not exempt: the style defined again there fails");

  WriteFile(home, "inline void DrawPrimaryAction() {}\n");
  Expect(!CheckNoBorderedButtons(root).missing_targets.empty(),
         "a primitives header without the text action must report a missing target, not pass");
}

void RunLegacyEmptyRowRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src/workspace/render");
  const std::filesystem::path view = root / "src/workspace/render/ProbeSidebarPaint.cpp";
  WriteFile(view, "void Paint() { DrawWrappedPlaceholderIn(text, renderer, box, ink, background, empty); }\n");
  Expect(!CheckEmptyRowsGoThroughEmptyStateRowAtCap(root, 0).missing_targets.empty(),
         "a tree without the primitives header must report a missing target, not pass");

  WriteFile(root / kLegacyEmptyRowRatchet.home,
            "inline std::size_t DrawWrappedPlaceholderIn(const render::TextRenderer& text_renderer) {}\n");
  Expect(CheckEmptyRowsGoThroughEmptyStateRowAtCap(root, 0).violations.size() == 1,
         "a wrapped placeholder in a sidebar view above the cap fails, and the definition in its header is free");
  Expect(CheckEmptyRowsGoThroughEmptyStateRowAtCap(root, 1).violations.empty(), "a count at the cap passes");

  WriteFile(root / "src/workspace/render/ProbeBottomPanelPaint.cpp",
            "void Paint() { DrawWrappedPlaceholderIn(text, renderer, hint, ink, background, label); }\n");
  WriteFile(root / "src/workspace/render/DebugPaneProbe.cpp",
            "void Paint() { DrawWrappedPlaceholderIn(text, renderer, hint, ink, background, label); }\n");
  Expect(CountLegacyEmptyRowSites(root, nullptr) == 3, "panel and debug pane views count as well as sidebars");

  WriteFile(root / "src/workspace/render/PromptDialogPaint.cpp",
            "void Paint() { DrawWrappedPlaceholderIn(text, renderer, box, ink, background, message); }\n");
  WriteFile(view,
            "void Paint() {\n"
            "  PaintEmptyStateRow(renderer, theme, text, layout, row, hovered, background);\n"
            "  const char* doc = \"DrawWrappedPlaceholderIn(\";\n"
            "}\n");
  Expect(CountLegacyEmptyRowSites(root, nullptr) == 2,
         "a prompt's message is not a view's empty row, and EmptyStateRow or a string does not count");

  WriteFile(root / kLegacyEmptyRowRatchet.home, "inline void DrawTextAction() {}\n");
  Expect(!CheckEmptyRowsGoThroughEmptyStateRowAtCap(root, 100).missing_targets.empty(),
         "a primitives header with no wrapped placeholder left must report a missing target, not pass");
}

void RunMarkRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src/workspace/git");
  std::filesystem::create_directories(root / "src/workspace/control");
  const std::filesystem::path unit = root / "src/workspace/git/Probe.cpp";
  WriteFile(unit, "void Label(std::string& label) { label += \"\xe2\x9c\x93 \"; }\n");
  Expect(!CheckMarksAreDrawnNotTyped(root).missing_targets.empty(),
         "a tree without the window title unit must report a missing target, not pass");

  WriteFile(root / kWindowTitleUnit, "void Title(std::string& out) { out.append(\"\\u25CF \"); }\n");
  const RuleResult typed = CheckMarksAreDrawnNotTyped(root);
  Expect(typed.missing_targets.empty() && typed.violations.size() == 1 && typed.violations[0].path == unit &&
             typed.violations[0].line == 1,
         "a typed check mark in a presentation file fails naming the file and line; the title's dot is exempt");

  WriteFile(unit,
            "const char* a = \"\\u2191\";\n"
            "const char* b = \"1\\xe2\\x86\\x93\";\n"
            "const char* c = \"Terminal \xe2\x96\xb8 New\";\n"
            "const char* d = \"\\U000022EF\";\n");
  Expect(CheckMarksAreDrawnNotTyped(root).violations.size() == 4,
         "a mark fails however it is spelled: a \\u escape, \\x bytes, the character itself, a \\U escape");

  WriteFile(unit,
            "const char* a = \"a \xc2\xb7 b \xe2\x80\xba c \xe2\x86\x92 d\xe2\x80\xa6 \xe2\x80\x94 e\";\n"
            "const char* b = \"x\";\n"
            "const char* c = \"\\\\u2191 is how the source spells it\";\n");
  WriteFile(root / "src/workspace/control/Protocol.cpp", "const char* k = \"2\\u2193 1\\u2191\";\n");
  Expect(CheckMarksAreDrawnNotTyped(root).violations.empty(),
         "the separators, the ellipsis, a dash, a letter, an escaped backslash and control protocol text all pass");

  WriteFile(root / kWindowTitleUnit, "void Title(std::string& out) { out.append(\"microide\"); }\n");
  Expect(!CheckMarksAreDrawnNotTyped(root).missing_targets.empty(),
         "a title unit that types no mark must report a missing target, not pass");
}

void WriteCleanHeaderTree(const std::filesystem::path& root) {
  std::filesystem::create_directories(root / "src/workspace/render");
  WriteFile(root / kHeaderTypes[0],
            "template <std::size_t N>\n"
            "struct TabHeader {\n"
            "  SDL_FRect row{};\n"
            "  SDL_FRect status{};\n"
            "  ToolbarLayout toolbar;\n"
            "  std::optional<SDL_FRect> ControlAt(float x, float y) const;\n"
            "};\n"
            "MergeHeader LayOutMergeHeader(const SDL_FRect& surface);\n");
  WriteFile(root / kHeaderTypes[1],
            "struct PanelHeader {\n"
            "  SDL_FRect row{};\n"
            "  SDL_FRect title{};\n"
            "  SDL_FRect back{};\n"
            "  ToolbarLayout toolbar;\n"
            "};\n");
  for (const std::string_view unit : kHeaderLayoutUnits) {
    WriteFile(root / unit, "void LayOut(Header& header) { header.toolbar = LayoutToolbar(header.row, items); }\n");
  }
  WriteFile(root / kHeaderPaints[0].path,
            "void PaintCompareHeader(const Painter& painter, const CompareHeader& header) {\n"
            "  PaintToolbar(renderer, header.toolbar, header.Items(), pointer, open, theme, text);\n"
            "}\n"
            "void PaintRows() { painter.DrawButton(rect, \"Show all\", hovered); }\n");
  WriteFile(root / kHeaderPaints[1].path,
            "void PaintMergeHeader(SDL_Renderer* renderer, const MergeHeader& header) {\n"
            "  PaintToolbar(renderer, header.toolbar, header.Items(), pointer, open, theme, text);\n"
            "  // DrawTextAction(text, renderer, theme, rect, \"Save\", state);\n"
            "}\n");
}

void RunHeaderToolbarRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  Expect(!CheckHeaderActionsUseToolbarLayout(root).missing_targets.empty(),
         "a tree without the header units must report missing targets, not pass");

  WriteCleanHeaderTree(root);
  const RuleResult clean = CheckHeaderActionsUseToolbarLayout(root);
  Expect(clean.missing_targets.empty() && clean.violations.empty(),
         "headers whose regions are row, status, title and back, laid out and painted through the toolbar, pass; "
         "a parameter rect, a rect inside optional, a button outside the header paint and a comment are free");

  WriteFile(root / kHeaderTypes[0],
            "struct TabHeader {\n"
            "  SDL_FRect row{};\n"
            "  SDL_FRect save_button{};\n"
            "  ToolbarLayout toolbar;\n"
            "};\n");
  const RuleResult own_rect = CheckHeaderActionsUseToolbarLayout(root);
  Expect(own_rect.violations.size() == 1 && own_rect.violations[0].line == 3 &&
             own_rect.violations[0].path == root / kHeaderTypes[0],
         "a hand-placed button rect in a header type fails, naming the file and line");

  WriteCleanHeaderTree(root);
  WriteFile(root / kHeaderLayoutUnits[1], "void LayOut(Header& header) { header.sync = header.row; }\n");
  Expect(CheckHeaderActionsUseToolbarLayout(root).violations.size() == 1,
         "a header unit that lays out no toolbar fails");

  WriteCleanHeaderTree(root);
  WriteFile(root / kHeaderPaints[1].path,
            "\n"
            "void PaintMergeHeader(SDL_Renderer* renderer, const MergeHeader& header) {\n"
            "  PaintToolbar(renderer, header.toolbar, header.Items(), pointer, open, theme, text);\n"
            "  DrawTextAction(text, renderer, theme, rect, \"Save\", state);\n"
            "  PaintToolbarButton(renderer, button, theme, text);\n"
            "}\n");
  const RuleResult hand_painted = CheckHeaderActionsUseToolbarLayout(root);
  Expect(hand_painted.violations.size() == 2 && hand_painted.violations[0].line == 4 &&
             hand_painted.violations[1].line == 5,
         "a text action and a lone toolbar button painted in a header paint fail, each on its own line");

  WriteFile(root / kHeaderPaints[1].path,
            "void PaintMergeHeader(SDL_Renderer* renderer, const MergeHeader& header) {\n"
            "  painter.DrawButton(rect, \"Base\", hovered);\n"
            "}\n");
  Expect(CheckHeaderActionsUseToolbarLayout(root).violations.size() == 2,
         "a header paint that skips the toolbar fails, and so does its bordered button");

  WriteFile(root / kHeaderPaints[1].path, "void PaintMergeRows() {}\n");
  Expect(!CheckHeaderActionsUseToolbarLayout(root).missing_targets.empty(),
         "a renamed header paint must report a missing target, not pass");

  WriteCleanHeaderTree(root);
  WriteFile(root / kHeaderTypes[1], "struct PanelHeader { SDL_FRect row{}; };\n");
  Expect(!CheckHeaderActionsUseToolbarLayout(root).missing_targets.empty(),
         "a header type without a toolbar must report a missing target, not pass");
}

}

const std::vector<NamedRule>& DesignSystemArchitectureRuleList() {
  static const std::vector<NamedRule> rules = {
      {"CheckChromeSizeConstantsRatchetDown", CheckChromeSizeConstantsRatchetDown},
      {"CheckInlineSpacingRatchetsDown", CheckInlineSpacingRatchetsDown},
      {"CheckChromeColorLiteralsRatchetDown", CheckChromeColorLiteralsRatchetDown},
      {"CheckNoBorderedButtons", CheckNoBorderedButtons},
      {"CheckEmptyRowsGoThroughEmptyStateRow", CheckEmptyRowsGoThroughEmptyStateRow},
      {"CheckMarksAreDrawnNotTyped", CheckMarksAreDrawnNotTyped},
      {"CheckHeaderActionsUseToolbarLayout", CheckHeaderActionsUseToolbarLayout},
      {"CheckBannersPaintThroughTheBannerStrip", CheckBannersPaintThroughTheBannerStrip},
  };
  return rules;
}

void RunBannerStripRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src/workspace/render");
  const std::filesystem::path probe = root / "src/workspace/render/Probe.cpp";
  WriteFile(probe, "void PaintProbe() { const render::PaintElement element(renderer, rect, \"probe-row\"); }\n");
  Expect(!CheckBannersPaintThroughTheBannerStrip(root).missing_targets.empty(),
         "a tree without the banner strip must report a missing target, not pass");
  WriteFile(root / kBannerStripUnit,
            "void PaintEditorBanner(SDL_Renderer* renderer) {\n"
            "  const render::PaintElement element(renderer, strip, \"editor-banner\");\n}\n");
  const RuleResult clean = CheckBannersPaintThroughTheBannerStrip(root);
  Expect(clean.missing_targets.empty() && clean.violations.empty(), "the strip itself and a plain row pass");
  WriteFile(probe, "void PaintProbe() {\n  const render::PaintElement element(renderer, rect, \"host-banner\");\n}\n");
  Expect(CheckBannersPaintThroughTheBannerStrip(root).violations.size() == 1,
         "an element named for a banner outside the strip fails");
  WriteFile(probe, "void PaintMergeBanner(SDL_Renderer* renderer) {}\n");
  Expect(CheckBannersPaintThroughTheBannerStrip(root).violations.size() == 1,
         "a second banner painter fails");
  WriteFile(probe, "std::string_view text = \"the banner says\";\n");
  Expect(CheckBannersPaintThroughTheBannerStrip(root).violations.empty(),
         "the word banner in plain text is not a strip");
}

void RunDesignSystemRuleFixtures() {
  RunBannerStripRuleFixtures();
  RunSizeRuleFixtures();
  RunInlineSpacingRuleFixtures();
  RunColorRuleFixtures();
  RunBorderedButtonRuleFixtures();
  RunLegacyEmptyRowRuleFixtures();
  RunMarkRuleFixtures();
  RunHeaderToolbarRuleFixtures();
}

}
