#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "editor/BreakpointRender.h"
#include "editor/DecoratedTextGridRenderer.h"
#include "editor/DiagnosticsStore.h"
#include "editor/PluginDecorationStore.h"
#include "render/TextRenderer.h"
#include "render/Theme.h"

namespace microide::editor {

struct EditorRowRecord {
  struct PluginMark {
    GutterIconShape shape = GutterIconShape::Dot;
    SDL_Color color{};
  };
  struct Breakpoint {
    bool verified = false;
    BreakpointGutterKind kind = BreakpointGutterKind::Plain;
    bool enabled = true;
  };
  struct Fold {
    SDL_FRect rect{};
    bool collapsed = false;
  };
  struct Number {
    float x = 0.0f;
    std::array<char, 20> digits{};
    std::uint8_t length = 0;
  };
  struct TrailingText {
    float x = 0.0f;
    float y = 0.0f;
    SDL_Color foreground{};
    SDL_Color background{};
    bool on_background = false;
    std::string_view text;
  };
  struct Blame {
    float x = 0.0f;
    float y = 0.0f;
    SDL_Color background{};
    std::string_view text;
  };

  void Clear() {
    text.fills.clear();
    text.runs.clear();
    text.underlines.clear();
    diagnostic_marker.reset();
    fix_marker = false;
    plugin_mark.reset();
    breakpoint.reset();
    execution_marker = false;
    fold.reset();
    number.reset();
    caret_x.reset();
    ghost_text.reset();
    secondary_caret_xs.clear();
    trailing_texts.clear();
    blame.reset();
  }

  float y = 0.0f;
  float line_height = 0.0f;
  float gutter_x = 0.0f;
  float gutter_width = 0.0f;
  bool on_current_line = false;
  DecoratedTextRow text;
  std::optional<DiagnosticSeverity> diagnostic_marker;
  bool fix_marker = false;
  std::optional<PluginMark> plugin_mark;
  std::optional<Breakpoint> breakpoint;
  bool execution_marker = false;
  std::optional<Fold> fold;
  std::optional<Number> number;
  std::optional<float> caret_x;
  std::optional<std::string_view> ghost_text;
  std::vector<float> secondary_caret_xs;
  std::vector<TrailingText> trailing_texts;
  std::optional<Blame> blame;
};

struct EditorRowRecordFingerprint {
  enum Part : std::size_t {
    kTextPlace,
    kTextFills,
    kTextRunPositions,
    kTextRunColors,
    kTextRunCharacters,
    kTextUnderlines,
    kGutter,
    kCarets,
    kTrailing,
    kBlame,
    kPartCount
  };
  std::array<std::uint64_t, kPartCount> parts{};
  bool operator==(const EditorRowRecordFingerprint&) const = default;
};

std::string_view EditorRowRecordPartName(std::size_t part);

EditorRowRecordFingerprint FingerprintOf(const EditorRowRecord& record);

struct EditorGutterNumber {
  float x = 0.0f;
  float y = 0.0f;
  SDL_Color color{};
  std::string text;
};

void DrawEditorRowRecord(SDL_Renderer* renderer, const render::TextRenderer& text_renderer,
                         const render::Theme& theme, const EditorRowRecord& record,
                         std::vector<EditorGutterNumber>& gutter_numbers);

void DrawFoldGutterMarker(SDL_Renderer* renderer, SDL_Color glyph, SDL_Color background, SDL_Color border,
                          const SDL_FRect& rect, bool collapsed);

}
