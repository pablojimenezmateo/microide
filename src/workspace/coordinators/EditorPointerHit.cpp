#include "workspace/coordinators/EditorPointerHit.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "editor/EditorInsetLayout.h"
#include "editor/EditorViewRenderer.h"
#include "editor/InlayHintColumns.h"
#include "editor/PluginSurfaceStore.h"
#include "editor/TextViewport.h"
#include "render/TextRenderer.h"
#include "util/PathMatch.h"
#include "workspace/SettingFlags.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

namespace {

bool SettingOn(const SettingValueGetter& get_setting_value, std::string_view id) {
  return get_setting_value && SettingFlagEnabled(get_setting_value(id));
}

}

namespace {

editor::InsetGapOptions PointerInsetGapOptions(const ProjectWorkspaceState& state,
                                               const editor::TextViewport& viewport,
                                               const editor::EditorViewMetrics& metrics,
                                               const SettingValueGetter& get_setting_value) {
  editor::InsetGapOptions options{
      .inline_surfaces = SettingOn(get_setting_value, "plugins.inline_surfaces"),
      .code_lens_above = SettingOn(get_setting_value, "plugins.code_lens_above"),
      .code_lens_height = metrics.line_height};
  if (const auto* ghost = state.ghost_text_if_present();
      ghost != nullptr && ghost->lines.size() > 1 &&
      SettingOn(get_setting_value, "plugins.ghost_text") &&
      util::SamePathNormalized(viewport.path(), ghost->path)) {
    options.ghost_anchor_line = ghost->anchor_line;
    options.ghost_height = static_cast<float>(ghost->lines.size() - 1) * metrics.line_height;
  }
  return options;
}

}

const editor::FileDecorations* DrawnEditorDecorations(const ProjectWorkspaceState& state,
                                                      const editor::TextViewport& viewport) {
  const auto* presentation = state.plugin_presentation_if_present();
  return presentation != nullptr && !viewport.dirty() && !viewport.path().empty()
             ? presentation->decorations.FindByPathKey(viewport.path_key())
             : nullptr;
}

static std::vector<editor::RowGap> GapsBetweenShownRows(const ProjectWorkspaceState& state,
                                                        const editor::TextViewport& viewport,
                                                        const editor::EditorViewMetrics& metrics,
                                                        const SettingValueGetter& get_setting_value) {
  std::vector<editor::RowGap> gaps;
  if (const auto* pres = state.plugin_presentation_if_present(); pres != nullptr) {
    std::vector<editor::RowGapContent> contents;
    editor::BuildRowGapsForWindow(pres->surfaces, pres->decorations, viewport, metrics.visible_rows,
                                  PointerInsetGapOptions(state, viewport, metrics, get_setting_value),
                                  gaps, contents);
  }
  return gaps;
}

float ShownRowTop(const ProjectWorkspaceState& state, const editor::TextViewport& viewport,
                  const editor::EditorViewMetrics& metrics, const SettingValueGetter& get_setting_value,
                  std::size_t shown_row) {
  const std::vector<editor::RowGap> gaps = GapsBetweenShownRows(state, viewport, metrics, get_setting_value);
  return editor::EditorRowYLayout(metrics.first_line_y, metrics.line_height,
                                  static_cast<std::uint32_t>(viewport.scroll_line()), gaps)
      .RowTop(shown_row);
}

void VisibleRowTops(const ProjectWorkspaceState& state, const editor::TextViewport& viewport,
                    const editor::EditorViewMetrics& metrics,
                    const SettingValueGetter& get_setting_value, std::vector<float>& out_tops) {
  out_tops.clear();
  const std::vector<editor::RowGap> gaps = GapsBetweenShownRows(state, viewport, metrics, get_setting_value);
  const editor::EditorRowYLayout rows(metrics.first_line_y, metrics.line_height,
                                      static_cast<std::uint32_t>(viewport.scroll_line()), gaps);
  out_tops.reserve(metrics.visible_rows);
  for (std::size_t i = 0; i < metrics.visible_rows; ++i) {
    out_tops.push_back(rows.RowTop(i));
  }
}

editor::EditorRowYLayout::HitResult ResolveGapAwareRow(
    const ProjectWorkspaceState& state, const editor::TextViewport& viewport,
    const editor::EditorViewMetrics& metrics, float y, const SettingValueGetter& get_setting_value) {
  const auto* pres = state.plugin_presentation_if_present();
  if (pres == nullptr) {
    return editor::EditorRowYLayout(metrics.first_line_y, metrics.line_height,
                                    static_cast<std::uint32_t>(viewport.scroll_line()))
        .HitTest(y, metrics.visible_rows);
  }
  return editor::ResolveInsetClick(pres->surfaces, pres->decorations, viewport,
                                   metrics.first_line_y, metrics.line_height, metrics.visible_rows,
                                   y, PointerInsetGapOptions(state, viewport, metrics, get_setting_value))
      .hit;
}

int CorrectClickVisualColumnForInlay(const editor::TextViewport& viewport,
                                     const ProjectWorkspaceState& state,
                                     const render::TextRenderer& text_renderer,
                                     std::size_t visual_row, int display_visual_column) {
  if (display_visual_column < 0 || visual_row >= viewport.visual_line_count()) {
    return display_visual_column;
  }
  const editor::FileDecorations* file_dec = DrawnEditorDecorations(state, viewport);
  if (file_dec == nullptr) {
    return display_visual_column;
  }
  const auto row = viewport.WrappedVisualRowLayout(visual_row);
  const std::size_t text_begins_at = viewport.soft_wrap() ? row.indent : viewport.horizontal_scroll();
  const auto display_column = static_cast<std::size_t>(display_visual_column);
  if (display_column < text_begins_at) {
    return display_visual_column;
  }
  thread_local std::vector<editor::InlayCellSpan> hints;
  editor::BuildShownRowInlaySpans(viewport, visual_row,
                                  file_dec->InlineTextsForLine(static_cast<std::uint32_t>(row.line_index)),
                                  text_renderer, text_renderer.CharWidth(), hints);
  return static_cast<int>(
      text_begins_at +
      editor::InlayRowDisplacement(hints).VisualColumnForDisplayColumn(display_column - text_begins_at));
}

EditorPointerHit ResolveEditorPointerHit(const ProjectWorkspaceState& state,
                                         const editor::TextViewport& viewport,
                                         const editor::EditorViewMetrics& metrics,
                                         const render::TextRenderer& text_renderer, float x,
                                         float y, const SettingValueGetter& get_setting_value) {
  const std::size_t row = ResolveGapAwareRow(state, viewport, metrics, y, get_setting_value).row;
  const float text_offset_x = std::max(0.0f, x - metrics.text_x);
  const int display_visual_column = static_cast<int>(
      viewport.horizontal_scroll() +
      static_cast<std::size_t>(
          std::max(0L, std::lround(text_offset_x / std::max(1.0f, text_renderer.CharWidth())))));
  EditorPointerHit hit;
  hit.visual_row = static_cast<int>(viewport.scroll_line() + row);
  const int visual_column = CorrectClickVisualColumnForInlay(
      viewport, state, text_renderer, static_cast<std::size_t>(hit.visual_row),
      display_visual_column);
  hit.hit_column = std::max(0, visual_column - static_cast<int>(viewport.horizontal_scroll()));
  hit.position = viewport.LogicalPositionForVisualHit(hit.visual_row, hit.hit_column);
  return hit;
}

}
