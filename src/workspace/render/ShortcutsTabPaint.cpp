#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include <algorithm>
#include <string_view>
#include <utility>

#include "render/DevicePixelSnap.h"
#include "workspace/UiMetrics.h"
#include "workspace/render/DerivedDamage.h"
#include "workspace/render/ShortcutsTabPaint.h"
#include "workspace/services/ShortcutsViewService.h"

namespace microide::workspace {

using namespace detail;

namespace {

constexpr std::string_view kCommandColumn = "Command";
constexpr std::string_view kKeyColumn = "Key";
constexpr std::string_view kWhenColumn = "When";

void AddEditorState(PaintFingerprint& key, const editor::SingleLineEditor& editor) {
  key.Add(std::string_view(editor.text()))
      .Add(editor.caret())
      .Add(editor.selection_anchor().has_value())
      .Add(editor.selection_anchor().value_or(0));
}

float TextY(const SDL_FRect& band, const render::TextRenderer& text) {
  return band.y + std::floor((band.h - text.LineHeight()) * 0.5f);
}

void DrawFitted(const render::TextRenderer& text, SDL_Renderer* renderer, float x, float y, float width,
                SDL_Color color, SDL_Color background, std::string_view label) {
  if (width <= 0.0f || label.empty()) {
    return;
  }
  text.DrawStringOn(renderer, x, y, color, background, text.TruncateToWidthEphemeralView(label, width));
}

bool Laid(const SDL_FRect& band) { return band.h > 0.0f; }

void PaintShortcutsHeader(SDL_Renderer* renderer, const ShortcutsTabViewModel& vm, const render::Theme& theme,
                          const render::TextRenderer& text) {
  FillRect(renderer, vm.header_rect, theme.chrome_background);
  render::FillHairline(renderer, MakeRect(vm.header_rect.x, vm.header_rect.y + vm.header_rect.h - 1.0f, vm.header_rect.w, 1.0f),
               theme.border);
  const float pad = ui::kGapL;
  const float inner_w = vm.header_rect.w - 2.0f * pad;
  const float count_w = std::min(text.MeasureWidth(vm.count_text), inner_w);
  const float count_x = vm.header_rect.x + vm.header_rect.w - pad - count_w;
  DrawFitted(text, renderer, vm.header_rect.x + pad, TextY(vm.header_rect, text),
             count_x - ui::kGapL - vm.header_rect.x - pad, theme.text_primary, theme.chrome_background, vm.title);
  DrawFitted(text, renderer, count_x, TextY(vm.header_rect, text), count_w, theme.text_muted,
             theme.chrome_background, vm.count_text);
}

void PaintShortcutsFilter(SDL_Renderer* renderer, const PreparedFrameState::ShortcutsTabPaint& tab,
                          const render::Theme& theme, const render::TextRenderer& text) {
  const ShortcutsTabViewModel& vm = tab.vm;
  DrawTextFieldFrame(renderer, theme, vm.filter_rect, tab.filter_focused);
  const float filter_x = vm.filter_rect.x + ui::kGapM;
  const float filter_w = vm.filter_rect.w - 2.0f * ui::kGapM;
  DrawFitted(text, renderer, filter_x, TextY(vm.filter_rect, text), filter_w,
             vm.query_empty ? theme.text_disabled : theme.text_primary, theme.surface_background,
             vm.query_empty ? vm.filter_placeholder : std::string_view(vm.query_display));
  if (tab.filter_focused) {
    FillRect(renderer,
             MakeRect(std::min(filter_x + vm.query_caret_x, vm.filter_rect.x + vm.filter_rect.w - ui::kGapS),
                      vm.filter_rect.y + ui::kGapS, 1.0f, vm.filter_rect.h - 2.0f * ui::kGapS),
             theme.accent);
  }
}

void PaintShortcutsColumns(SDL_Renderer* renderer, const ShortcutsTabViewModel& vm, const render::Theme& theme,
                           const render::TextRenderer& text) {
  const float columns_y = TextY(vm.columns_rect, text);
  DrawFitted(text, renderer, vm.columns_rect.x + ui::kGapL, columns_y, vm.label_width, theme.text_muted,
             theme.surface_background, kCommandColumn);
  DrawFitted(text, renderer, vm.chord_x, columns_y, vm.chord_width, theme.text_muted, theme.surface_background,
             kKeyColumn);
  DrawFitted(text, renderer, vm.when_x, columns_y, vm.when_width, theme.text_muted, theme.surface_background,
             kWhenColumn);
  render::FillHairline(renderer,
               MakeRect(vm.columns_rect.x, vm.columns_rect.y + vm.columns_rect.h - 1.0f, vm.columns_rect.w, 1.0f),
               theme.border);
}

void PaintShortcutsFrame(SDL_Renderer* renderer, const PreparedFrameState::ShortcutsTabPaint& tab,
                         const render::Theme& theme, const render::TextRenderer& text) {
  const ShortcutsTabViewModel& vm = tab.vm;
  FillRect(renderer, vm.rect, theme.surface_background);
  if (Laid(vm.header_rect)) {
    PaintShortcutsHeader(renderer, vm, theme, text);
  }
  if (Laid(vm.filter_rect)) {
    PaintShortcutsFilter(renderer, tab, theme, text);
  }
  if (Laid(vm.columns_rect)) {
    PaintShortcutsColumns(renderer, vm, theme, text);
  }
  if (!vm.empty_label.empty()) {
    DrawFitted(text, renderer, vm.empty_rect.x, vm.empty_rect.y, vm.empty_rect.w, theme.text_secondary,
               theme.surface_background, vm.empty_label);
  }
}

void PaintShortcutRow(SDL_Renderer* renderer, const ShortcutsTabViewModel& vm, const ShortcutRowViewModel& row,
                      const render::Theme& theme, const render::TextRenderer& text) {
  DrawSelectableRowBackground(renderer, theme, row.rect, theme.surface_background, row.selected, true);
  const SDL_Color background = row.selected ? theme.row_highlight : theme.surface_background;
  const float y = TextY(row.rect, text);
  DrawFitted(text, renderer, row.rect.x + ui::kGapL, y, vm.label_width, theme.text_primary, background, row.label);
  DrawFitted(text, renderer, vm.chord_x, y, vm.chord_width, theme.text_primary, background, row.chord);
  DrawFitted(text, renderer, vm.when_x, y, vm.when_width, theme.text_muted, background, row.when);
}

}

std::uint64_t ShortcutsViewModelKey(const ShortcutsViewService& service, const std::optional<SDL_FRect>& rect,
                                    std::uint64_t metrics_generation) {
  PaintFingerprint key;
  AddEditorState(key, service.QueryEditor());
  key.Add(service.Generation()).Add(rect.has_value()).Add(metrics_generation);
  if (rect.has_value()) {
    key.Add(*rect);
  }
  return key.value();
}

void PrepareShortcutsTabFrame(PreparedFrameState& frame, ShortcutsTabInputs inputs) {
  PreparedFrameState::ShortcutsTabPaint& tab = frame.shortcuts_tab;
  tab.filter_focused = inputs.filter_focused;
  tab.scrollbar_active = inputs.scrollbar_dragged;
  const ShortcutsTabViewModel& vm = tab.vm;
  std::vector<DerivedDamage::Unit>& units = frame.derived_damage.Begin(DerivedSurface::ShortcutsTab);
  if (vm.visible) {
    const render::Theme& theme = *inputs.theme;
    const std::uint64_t style = PaintFingerprint{}
                                    .Add(theme.surface_background)
                                    .Add(theme.chrome_background)
                                    .Add(theme.border)
                                    .Add(theme.accent)
                                    .Add(theme.text_primary)
                                    .Add(theme.text_secondary)
                                    .Add(theme.text_muted)
                                    .Add(theme.text_disabled)
                                    .Add(theme.row_highlight)
                                    .Add(inputs.text_renderer->MetricsGeneration())
                                    .value();
    const auto unit = [&](const SDL_FRect& rect, std::uint64_t fingerprint) {
      units.push_back(
          DerivedDamage::Unit{.rect = render::SnapToDevicePixelsF(inputs.renderer, rect), .fingerprint = fingerprint});
    };
    unit(vm.rect, PaintFingerprint{}
                      .Add(style)
                      .Add(vm.rect)
                      .Add(vm.header_rect)
                      .Add(vm.filter_rect)
                      .Add(vm.columns_rect)
                      .Add(vm.list_rect)
                      .Add(vm.count_text)
                      .Add(vm.query_empty)
                      .Add(std::string_view(vm.query_display))
                      .Add(vm.query_caret_x)
                      .Add(tab.filter_focused)
                      .Add(vm.label_width)
                      .Add(vm.chord_x)
                      .Add(vm.chord_width)
                      .Add(vm.when_x)
                      .Add(vm.when_width)
                      .Add(vm.empty_label)
                      .Add(vm.empty_rect)
                      .value());
    for (const ShortcutRowViewModel& row : vm.rows) {
      unit(row.rect, PaintFingerprint{}
                         .Add(style)
                         .Add(row.rect)
                         .Add(row.selected)
                         .Add(row.label)
                         .Add(row.chord)
                         .Add(row.when)
                         .Add(vm.label_width)
                         .Add(vm.chord_x)
                         .Add(vm.chord_width)
                         .Add(vm.when_x)
                         .Add(vm.when_width)
                         .value());
    }
    if (vm.scrollbar.has_value()) {
      unit(vm.scrollbar->track, PaintFingerprint{}
                                    .Add(style)
                                    .Add(vm.scrollbar->track)
                                    .Add(vm.scrollbar->thumb)
                                    .Add(tab.scrollbar_active)
                                    .value());
    }
  }
  frame.derived_damage.Commit(DerivedSurface::ShortcutsTab, inputs.damage);
}

void PaintShortcutsTab(SDL_Renderer* renderer, const PreparedFrameState::ShortcutsTabPaint& tab,
                       const render::Theme& theme, const render::TextRenderer& text) {
  const ShortcutsTabViewModel& vm = tab.vm;
  if (!vm.visible) {
    return;
  }
  {
    const render::PaintElement element(renderer, vm.rect, "shortcuts-tab");
    PaintShortcutsFrame(renderer, tab, theme, text);
  }
  for (const ShortcutRowViewModel& row : vm.rows) {
    const render::PaintElement element(renderer, row.rect, "shortcut-row");
    PaintShortcutRow(renderer, vm, row, theme, text);
  }
  if (vm.scrollbar.has_value()) {
    const render::PaintElement element(renderer, vm.scrollbar->track, "shortcuts-scrollbar");
    DrawScrollbar(renderer, theme, vm.scrollbar->track, vm.scrollbar->thumb, tab.scrollbar_active);
  }
}

}
