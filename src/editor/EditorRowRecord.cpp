#include "editor/EditorRowRecord.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "editor/DiagnosticsRender.h"
#include "editor/ExecutionLineRender.h"
#include "editor/GutterIconRegistry.h"
#include "render/SurfacePrimitives.h"
#include "util/PerformanceTrace.h"

namespace microide::editor {

namespace {

const DecoratedTextGridRenderer kDecoratedRowRenderer;

class RecordHash {
 public:
  RecordHash& Add(std::uint64_t word) {
    constexpr std::uint64_t kMultiplier = 0x9E3779B97F4A7C15ull;
    hash_ = (hash_ ^ word) * kMultiplier;
    hash_ ^= hash_ >> 32;
    return *this;
  }
  RecordHash& Add(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return Add(static_cast<std::uint64_t>(bits));
  }
  RecordHash& Add(bool value) { return Add(static_cast<std::uint64_t>(value ? 1 : 2)); }
  RecordHash& Add(const SDL_FRect& rect) { return Add(rect.x).Add(rect.y).Add(rect.w).Add(rect.h); }
  RecordHash& Add(SDL_Color color) {
    return Add(static_cast<std::uint64_t>(color.r) << 24 | static_cast<std::uint64_t>(color.g) << 16 |
               static_cast<std::uint64_t>(color.b) << 8 | color.a);
  }
  RecordHash& Add(std::string_view text) {
    Add(static_cast<std::uint64_t>(text.size()));
    const char* data = text.data();
    std::size_t size = text.size();
    for (; size >= sizeof(std::uint64_t); data += sizeof(std::uint64_t), size -= sizeof(std::uint64_t)) {
      std::uint64_t word = 0;
      std::memcpy(&word, data, sizeof(word));
      Add(word);
    }
    if (size > 0) {
      std::uint64_t word = 0;
      std::memcpy(&word, data, size);
      Add(word);
    }
    return *this;
  }
  std::uint64_t value() const { return hash_; }

 private:
  std::uint64_t hash_ = 0x243F6A8885A308D3ull;
};

void DrawCaret(SDL_Renderer* renderer, float caret_x, float y, float line_height, SDL_Color cursor) {
  const SDL_FRect caret = SDL_FRect{std::round(caret_x), y - 1.0f, 1.0f, line_height};
  render::SetDrawColor(renderer, cursor);
  render::FillRectInDrawColor(renderer, caret);
}

}

std::string_view EditorRowRecordPartName(std::size_t part) {
  constexpr std::array<std::string_view, EditorRowRecordFingerprint::kPartCount> kNames = {
      "text-place", "text-fills", "text-run-positions", "text-run-colors", "text-run-characters", "text-underlines",
      "gutter",     "carets",     "trailing",           "blame"};
  return part < kNames.size() ? kNames[part] : std::string_view("?");
}

EditorRowRecordFingerprint FingerprintOf(const EditorRowRecord& record) {
  EditorRowRecordFingerprint out;
  RecordHash place;
  place.Add(record.y).Add(record.line_height);
  out.parts[EditorRowRecordFingerprint::kTextPlace] = place.value();

  RecordHash fills;
  fills.Add(static_cast<std::uint64_t>(record.text.fills.size()));
  for (const DecoratedTextFill& fill : record.text.fills) {
    fills.Add(fill.rect).Add(fill.color);
  }
  out.parts[EditorRowRecordFingerprint::kTextFills] = fills.value();

  RecordHash positions;
  RecordHash colors;
  RecordHash characters;
  for (RecordHash* runs : {&positions, &colors, &characters}) {
    runs->Add(static_cast<std::uint64_t>(record.text.runs.size()));
  }
  for (const DecoratedTextRun& run : record.text.runs) {
    positions.Add(run.x).Add(run.y);
    colors.Add(run.color);
    characters.Add(run.text);
  }
  out.parts[EditorRowRecordFingerprint::kTextRunPositions] = positions.value();
  out.parts[EditorRowRecordFingerprint::kTextRunColors] = colors.value();
  out.parts[EditorRowRecordFingerprint::kTextRunCharacters] = characters.value();

  RecordHash underlines;
  underlines.Add(static_cast<std::uint64_t>(record.text.underlines.size()));
  for (const DecoratedUnderline& underline : record.text.underlines) {
    underlines.Add(underline.rect).Add(underline.color);
  }
  out.parts[EditorRowRecordFingerprint::kTextUnderlines] = underlines.value();

  RecordHash gutter;
  gutter.Add(record.y).Add(record.line_height).Add(record.gutter_x).Add(record.gutter_width);
  gutter.Add(record.on_current_line);
  gutter.Add(record.diagnostic_marker.has_value());
  if (record.diagnostic_marker.has_value()) {
    gutter.Add(static_cast<std::uint64_t>(*record.diagnostic_marker));
  }
  gutter.Add(record.fix_marker);
  gutter.Add(record.plugin_mark.has_value());
  if (record.plugin_mark.has_value()) {
    gutter.Add(static_cast<std::uint64_t>(record.plugin_mark->shape)).Add(record.plugin_mark->color);
  }
  gutter.Add(record.breakpoint.has_value());
  if (record.breakpoint.has_value()) {
    gutter.Add(record.breakpoint->verified)
        .Add(static_cast<std::uint64_t>(record.breakpoint->kind))
        .Add(record.breakpoint->enabled);
  }
  gutter.Add(record.execution_marker);
  gutter.Add(record.fold.has_value());
  if (record.fold.has_value()) {
    gutter.Add(record.fold->rect).Add(record.fold->collapsed);
  }
  gutter.Add(record.number.has_value());
  if (record.number.has_value()) {
    gutter.Add(record.number->x).Add(std::string_view(record.number->digits.data(), record.number->length));
  }
  out.parts[EditorRowRecordFingerprint::kGutter] = gutter.value();

  RecordHash carets;
  carets.Add(record.caret_x.has_value());
  if (record.caret_x.has_value()) {
    carets.Add(*record.caret_x);
  }
  carets.Add(record.ghost_text.has_value());
  if (record.ghost_text.has_value()) {
    carets.Add(*record.ghost_text);
  }
  carets.Add(static_cast<std::uint64_t>(record.secondary_caret_xs.size()));
  for (const float x : record.secondary_caret_xs) {
    carets.Add(x);
  }
  out.parts[EditorRowRecordFingerprint::kCarets] = carets.value();

  RecordHash trailing;
  trailing.Add(static_cast<std::uint64_t>(record.trailing_texts.size()));
  for (const EditorRowRecord::TrailingText& item : record.trailing_texts) {
    trailing.Add(item.x).Add(item.y).Add(item.foreground).Add(item.on_background);
    if (item.on_background) {
      trailing.Add(item.background);
    }
    trailing.Add(item.text);
  }
  out.parts[EditorRowRecordFingerprint::kTrailing] = trailing.value();

  RecordHash blame;
  blame.Add(record.blame.has_value());
  if (record.blame.has_value()) {
    blame.Add(record.blame->x).Add(record.blame->y).Add(record.blame->background).Add(record.blame->text);
  }
  out.parts[EditorRowRecordFingerprint::kBlame] = blame.value();
  return out;
}

void DrawFoldGutterMarker(SDL_Renderer* renderer, SDL_Color glyph, SDL_Color background, SDL_Color border,
                          const SDL_FRect& rect, bool collapsed) {
  if (renderer == nullptr || rect.w <= 0.0f || rect.h <= 0.0f) {
    return;
  }
  render::FillRect(renderer, rect, background);
  render::OutlineRect(renderer, rect, border);

  render::SetDrawColor(renderer, glyph);
  const float thickness = std::max(2.0f, std::floor(rect.h * 0.18f));
  const float mid_y = std::floor(rect.y + (rect.h - thickness) * 0.5f);
  const SDL_FRect horizontal = SDL_FRect{rect.x + 2.0f, mid_y, std::max(1.0f, rect.w - 4.0f), thickness};
  render::FillRectInDrawColor(renderer, horizontal);
  if (!collapsed) {
    return;
  }

  const float mid_x = std::floor(rect.x + (rect.w - thickness) * 0.5f);
  const SDL_FRect vertical = SDL_FRect{mid_x, rect.y + 2.0f, thickness, std::max(1.0f, rect.h - 4.0f)};
  render::FillRectInDrawColor(renderer, vertical);
}

void DrawEditorRowRecord(SDL_Renderer* renderer, const render::TextRenderer& text_renderer,
                         const render::Theme& theme, const EditorRowRecord& record,
                         std::vector<EditorGutterNumber>& gutter_numbers) {
  {
    util::PerformanceTrace::Scope row_render_scope("EditorViewRenderer::Render::DecoratedRow");
    kDecoratedRowRenderer.RenderRow(renderer, text_renderer, record.text);
  }
  const float y = record.y;
  if (record.diagnostic_marker.has_value()) {
    DrawDiagnosticGutterMarker(renderer, theme, record.gutter_x, y, record.gutter_width, record.line_height,
                               *record.diagnostic_marker);
  }
  if (record.fix_marker && !record.plugin_mark.has_value() && !record.breakpoint.has_value() &&
      !record.execution_marker) {
    DrawFixGutterMarker(renderer, theme, record.gutter_x, y, record.line_height);
  }
  if (record.plugin_mark.has_value()) {
    GutterIconRegistry::Draw(renderer, record.plugin_mark->shape, record.plugin_mark->color, record.gutter_x, y,
                             record.gutter_width, record.line_height);
  }
  if (record.breakpoint.has_value()) {
    DrawBreakpointGutterMarker(renderer, theme, record.gutter_x, y, record.gutter_width, record.line_height,
                               record.breakpoint->verified, record.breakpoint->kind, record.breakpoint->enabled);
  }
  if (record.execution_marker) {
    DrawExecutionLineGutterMarker(renderer, theme, record.gutter_x, y, record.gutter_width, record.line_height);
  }
  if (record.fold.has_value()) {
    DrawFoldGutterMarker(renderer, record.on_current_line ? theme.current_line_number : theme.line_number,
                         theme.row_highlight, theme.border, record.fold->rect, record.fold->collapsed);
  }
  if (record.number.has_value()) {
    EditorGutterNumber& number = gutter_numbers.emplace_back();
    number.x = record.number->x;
    number.y = y;
    number.color = record.on_current_line ? theme.current_line_number : theme.line_number;
    number.text.assign(record.number->digits.data(), record.number->length);
  }
  if (record.caret_x.has_value()) {
    DrawCaret(renderer, *record.caret_x, y, record.line_height, theme.cursor);
    if (record.ghost_text.has_value()) {
      text_renderer.DrawString(renderer, *record.caret_x, y, theme.text_muted, *record.ghost_text);
    }
  }
  for (const float caret_x : record.secondary_caret_xs) {
    DrawCaret(renderer, caret_x, y, record.line_height, theme.cursor);
  }
  for (const EditorRowRecord::TrailingText& item : record.trailing_texts) {
    if (item.on_background) {
      text_renderer.DrawStringOn(renderer, item.x, item.y, item.foreground, item.background, item.text);
    } else {
      text_renderer.DrawString(renderer, item.x, item.y, item.foreground, item.text);
    }
  }
  if (record.blame.has_value()) {
    text_renderer.DrawStringOn(renderer, record.blame->x, record.blame->y, theme.text_disabled,
                               record.blame->background, record.blame->text);
  }
}

}
