#include "render/ThemeGate.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>

#include "render/ColorMath.h"
#include "render/ProjectAccent.h"
#include "render/SdlConvert.h"

namespace microide::render {
namespace {

enum class Level : std::uint8_t { Body, Secondary, Ansi8, OnMatch, Faint, OnActiveMatch, Swatch, Border, RaisedBorder };

float Minimum(Level level, bool high_contrast) {
  switch (level) {
    case Level::Body:
      return high_contrast ? 10.0f : 7.0f;
    case Level::Secondary:
      return high_contrast ? 7.0f : 4.5f;
    case Level::Ansi8:
      return high_contrast ? 4.5f : 4.0f;
    case Level::OnMatch:
      return high_contrast ? 4.5f : 4.0f;
    case Level::Faint:
      return high_contrast ? 4.5f : 3.0f;
    case Level::OnActiveMatch:
      return high_contrast ? 4.5f : 2.9f;
    case Level::Swatch:
      return high_contrast ? 4.5f : 2.8f;
    case Level::Border:
      return high_contrast ? 3.0f : 1.3f;
    case Level::RaisedBorder:
      return high_contrast ? 3.0f : 1.5f;
  }
  return 0.0f;
}

struct Named {
  std::string_view name;
  SDL_Color color;
  std::string_view owner{};
};

std::string NameOf(Named named) {
  return named.owner.empty() ? std::string(named.name) : std::string(named.owner) + "'s " + std::string(named.name);
}

constexpr std::array<std::string_view, 16> kAnsiNames = {
    "terminal.ansi0",  "terminal.ansi1",  "terminal.ansi2",  "terminal.ansi3", "terminal.ansi4",  "terminal.ansi5",
    "terminal.ansi6",  "terminal.ansi7",  "terminal.ansi8",  "terminal.ansi9", "terminal.ansi10", "terminal.ansi11",
    "terminal.ansi12", "terminal.ansi13", "terminal.ansi14", "terminal.ansi15"};

class Gate {
 public:
  Gate(bool high_contrast, std::string variant, std::vector<ThemeGateFailure>& failures)
      : high_contrast_(high_contrast), variant_(std::move(variant)), failures_(failures) {}

  void Text(Named text, Named background, Level level) {
    Pair(text, " on ", background, Contrast(CompositeOver(text.color, background.color), background.color),
         Minimum(level, high_contrast_));
  }

  void Apart(Named a, Named b, float minimum) { Pair(a, " against ", b, Contrast(a.color, b.color), minimum); }

  void Pair(Named a, std::string_view relation, Named b, float ratio, float minimum) {
    if (Passes(ratio, minimum)) {
      return;
    }
    Check(NameOf(a) + std::string(relation) + NameOf(b), ratio, minimum);
  }

  void Raised(Named raised, Named below, SDL_Color border) {
    const float lift = Contrast(raised.color, below.color);
    const float edge = Contrast(border, raised.color);
    const float edge_minimum = Minimum(Level::RaisedBorder, high_contrast_);
    if (lift >= kRaisedLift || edge >= edge_minimum) {
      return;
    }
    Check(NameOf(raised) + " against " + NameOf(below) + ", and border against it at " +
              Format(edge) + " (needs " + Format(edge_minimum) + ")",
          lift, kRaisedLift);
  }

  static bool Passes(float ratio, float minimum) { return ratio + 0.005f >= minimum; }

  void Check(std::string pair, float ratio, float minimum) {
    if (Passes(ratio, minimum)) {
      return;
    }
    failures_.push_back(ThemeGateFailure{.pair = variant_ + ": " + std::move(pair), .ratio = ratio, .minimum = minimum});
  }

  [[nodiscard]] float MinimumFor(Level level) const { return Minimum(level, high_contrast_); }

  static std::string Format(float value) {
    std::array<char, 16> text{};
    std::snprintf(text.data(), text.size(), "%.2f", static_cast<double>(value));
    return text.data();
  }

 private:
  static constexpr float kRaisedLift = 1.1f;

  bool high_contrast_;
  std::string variant_;
  std::vector<ThemeGateFailure>& failures_;
};

void CheckTextRoles(const Theme& t, Gate& gate) {
  const std::array<Named, 4> surfaces = {Named{"editor_background", t.editor_background},
                                         Named{"surface_background", t.surface_background},
                                         Named{"surface_raised", t.surface_raised},
                                         Named{"overlay_background", t.overlay_background}};
  const std::array<std::pair<Named, Level>, 4> texts = {
      std::pair{Named{"text_primary", t.text_primary}, Level::Body},
      std::pair{Named{"text_secondary", t.text_secondary}, Level::Secondary},
      std::pair{Named{"text_muted", t.text_muted}, Level::Secondary},
      std::pair{Named{"text_disabled", t.text_disabled}, Level::Faint}};
  for (const auto& [text, level] : texts) {
    for (const Named& surface : surfaces) {
      gate.Text(text, surface, level);
    }
  }
  gate.Text({"surface_text", t.surface_text}, {"surface_background", t.surface_background}, Level::Body);
  gate.Text({"surface_text", t.surface_text}, {"surface_raised", t.surface_raised}, Level::Body);
  gate.Text({"chrome_text", t.chrome_text}, {"chrome_background", t.chrome_background}, Level::Body);
  gate.Text({"chrome_text_secondary", t.chrome_text_secondary}, {"chrome_background", t.chrome_background},
            Level::Secondary);
  gate.Text({"cursor", t.cursor}, {"editor_background", t.editor_background}, Level::Body);
  gate.Text({"line_number", t.line_number}, {"gutter_background", t.gutter_background}, Level::Faint);
  gate.Text({"current_line_number", t.current_line_number}, {"gutter_background", t.gutter_background},
            Level::Body);
}

void CheckAccent(const Theme& t, Gate& gate) {
  for (const Named& background : {Named{"editor_background", t.editor_background},
                                  Named{"surface_background", t.surface_background},
                                  Named{"surface_raised", t.surface_raised},
                                  Named{"chrome_background", t.chrome_background},
                                  Named{"overlay_background", t.overlay_background}}) {
    gate.Text({"accent", t.accent}, background, Level::Secondary);
  }
  gate.Text({"chrome_background", t.chrome_background}, {"accent", t.accent}, Level::Secondary);
  gate.Text({"chrome_background", t.chrome_background},
            {"the accent hover fill", PrimaryActionHoverFill(t.accent, t.text_primary)}, Level::Secondary);
}

std::array<Named, 8> SyntaxRoles(const Theme& t) {
  return {Named{"syntax_keyword", t.syntax_keyword},         Named{"syntax_type", t.syntax_type},
          Named{"syntax_string", t.syntax_string},           Named{"syntax_comment", t.syntax_comment},
          Named{"syntax_number", t.syntax_number},           Named{"syntax_constant", t.syntax_constant},
          Named{"syntax_preprocessor", t.syntax_preprocessor}, Named{"syntax_operator", t.syntax_operator}};
}

void CheckSyntax(const Theme& t, Gate& gate) {
  for (const Named& role : SyntaxRoles(t)) {
    gate.Text(role, {"editor_background", t.editor_background}, Level::Secondary);
  }
}

void CheckEditorWashes(const Theme& t, Gate& gate) {
  const Named editor{"editor_background", t.editor_background};
  const Named selection{"the selection_fill composite", CompositeOver(t.selection_fill, t.editor_background)};
  const Named row{"the row_highlight composite", CompositeOver(t.row_highlight, t.editor_background)};
  const Named match{"the search_match composite", CompositeOver(t.search_match, t.editor_background)};
  const Named active_match{"the search_match_active composite",
                           CompositeOver(t.search_match_active, t.editor_background)};
  for (const Named& role : SyntaxRoles(t)) {
    gate.Text(role, selection, Level::Faint);
    gate.Text(role, row, Level::Secondary);
    gate.Text(role, match, Level::OnMatch);
    gate.Text(role, active_match, Level::OnActiveMatch);
  }
  const Named primary{"text_primary", t.text_primary};
  for (const Named& wash : {selection, row, match}) {
    gate.Text(primary, wash, Level::Body);
  }
  gate.Text(primary, active_match, Level::Secondary);
  gate.Text(primary, {"the selection_fill composite over surface_background", t.selection_strong}, Level::Secondary);
  gate.Apart(selection, editor, 1.4f);
  gate.Apart(match, editor, 1.3f);
  gate.Apart(active_match, editor, 1.3f);
  gate.Apart(row, editor, 1.08f);
  gate.Apart({"the row_highlight composite over surface_background", CompositeOver(t.row_highlight, t.surface_background)},
             {"surface_background", t.surface_background}, 1.08f);
}

void CheckTones(const Theme& t, Gate& gate) {
  const std::array<Named, 8> tones = {
      Named{"diagnostic_error", t.diagnostic_error}, Named{"diagnostic_warning", t.diagnostic_warning},
      Named{"diagnostic_info", t.diagnostic_info},   Named{"diagnostic_hint", t.diagnostic_hint},
      Named{"diff_added", t.diff_added},             Named{"diff_modified", t.diff_modified},
      Named{"diff_deleted", t.diff_deleted},         Named{"diff_moved", t.diff_moved}};
  for (const Named& tone : tones) {
    const Named over_surface{"wash over surface_background", ToneWash(t.surface_background, tone.color), tone.name};
    const Named over_editor{"wash over editor_background", ToneWash(t.editor_background, tone.color), tone.name};
    gate.Text(tone, over_surface, Level::Secondary);
    gate.Text(tone, over_editor, Level::Secondary);
    gate.Text({"text_primary", t.text_primary}, over_editor, Level::Body);
  }
}

void CheckSeparation(const Theme& t, Gate& gate) {
  for (const Named& surface : {Named{"surface_background", t.surface_background},
                               Named{"editor_background", t.editor_background},
                               Named{"chrome_background", t.chrome_background}}) {
    gate.Text({"border", t.border}, surface, Level::Border);
  }
  gate.Raised({"surface_raised", t.surface_raised}, {"surface_background", t.surface_background}, t.border);
  gate.Raised({"overlay_background", t.overlay_background}, {"editor_background", t.editor_background}, t.border);
}

void CheckTerminal(const Theme& t, ThemePolarity polarity, Gate& gate) {
  const Named background{"terminal.background", t.terminal_background};
  const auto ansi = [&](std::size_t index) { return ToSdlColor(t.terminal_ansi[index]); };
  for (std::size_t index = 1; index < 16; ++index) {
    gate.Text({kAnsiNames[index], ansi(index)}, background, index == 8 ? Level::Ansi8 : Level::Secondary);
  }
  if (IsLightPolarity(polarity)) {
    gate.Text({kAnsiNames[0], ansi(0)}, background, Level::Body);
  }
  gate.Text({"terminal.foreground", t.terminal_foreground}, background, Level::Body);
  gate.Text({"dim terminal.foreground", TerminalDim(t.terminal_foreground, t.terminal_background)}, background,
            Level::Faint);
  for (std::size_t index : {1, 2, 3, 4, 5, 6, 9, 10, 11, 12, 13, 14}) {
    const SDL_Color swatch = ansi(index);
    const float best = std::max(Contrast(ansi(0), swatch), Contrast(ansi(15), swatch));
    if (!Gate::Passes(best, gate.MinimumFor(Level::Swatch))) {
      gate.Check("terminal.ansi0 or terminal.ansi15 on " + std::string(kAnsiNames[index]), best,
                 gate.MinimumFor(Level::Swatch));
    }
  }
}

void CheckProjectDerived(const Theme& t, Gate& gate) {
  CheckAccent(t, gate);
  gate.Text({"chrome_active_text", t.chrome_active_text}, {"chrome_active", t.chrome_active}, Level::Body);
  CheckEditorWashes(t, gate);
  gate.Text({"terminal.foreground", t.terminal_foreground},
            {"the terminal.selection composite", CompositeOver(t.terminal_selection, t.terminal_background)},
            Level::Body);
}

void CheckFileOnly(const Theme& t, ThemePolarity polarity, Gate& gate) {
  CheckTextRoles(t, gate);
  CheckSyntax(t, gate);
  CheckTones(t, gate);
  CheckSeparation(t, gate);
  CheckTerminal(t, polarity, gate);
}

bool IsHighContrast(ThemePolarity polarity) {
  return polarity == ThemePolarity::DarkContrast || polarity == ThemePolarity::LightContrast;
}

}

std::vector<ThemeGateFailure> CheckThemeGate(const ThemeDefinition& definition) {
  std::vector<ThemeGateFailure> failures;
  const bool high_contrast = IsHighContrast(definition.polarity);
  Gate as_written(high_contrast, "no project open", failures);
  CheckFileOnly(definition.theme, definition.polarity, as_written);
  CheckProjectDerived(definition.theme, as_written);
  for (std::size_t index = 0; index < kProjectColorCount; ++index) {
    Theme tinted = definition.theme;
    ApplyProjectAccent(tinted, definition.theme.project_colors[index]);
    Gate with_project(high_contrast, "project " + std::to_string(index), failures);
    CheckProjectDerived(tinted, with_project);
  }
  return failures;
}

std::string DescribeThemeGateFailure(const ThemeGateFailure& failure) {
  return failure.pair + " " + Gate::Format(failure.ratio) + " < " + Gate::Format(failure.minimum);
}

}
