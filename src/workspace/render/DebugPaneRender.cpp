#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <string_view>
#include <vector>

#include "render/DevicePixelSnap.h"
#include "render/PaintElement.h"
#include "util/PerformanceTrace.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/debug/DebugPaneRegistry.h"
#include "workspace/debug/DebugPaneSections.h"
#include "workspace/render/DebugPanePaint.h"
#include "workspace/render/SingleLineViewMetrics.h"

namespace microide::workspace {

using namespace detail;

namespace {

SDL_Color ValueKindColor(const render::Theme& theme, DebugValueKind kind) {
  switch (kind) {
    case DebugValueKind::Number:
      return theme.syntax_number;
    case DebugValueKind::String:
      return theme.syntax_string;
    case DebugValueKind::Pointer:
      return theme.syntax_constant;
    case DebugValueKind::Boolean:
      return theme.syntax_keyword;
    case DebugValueKind::Aggregate:
    case DebugValueKind::Plain:
    case DebugValueKind::Scope:
    case DebugValueKind::Pending:
    case DebugValueKind::Error:
      return theme.text_secondary;
  }
  return theme.text_secondary;
}

class DebugPaneRowLayout {
 public:
  DebugPaneRowLayout(PreparedFrameState::DebugPaneBodyPaint& body, const DebugPaneInputs& inputs,
                     DebugPaneMode section)
      : body_(body),
        pane_(inputs),
        in_(inputs.sections[DebugPaneSectionIndex(section)]),
        edit_slot_(static_cast<int>(DebugPaneSectionIndex(section))),
        theme_(*inputs.theme),
        text_(*inputs.text_renderer) {}

  PreparedFrameState::DebugPaneRowPaint& Row(int row, bool lit, bool hoverable = true) {
    PreparedFrameState::DebugPaneRowPaint& painted = body_.rows.emplace_back();
    painted.band = MakeRect(in_.content.x, DebugPaneRowBandTop(in_.text_y, pane_.line_height, row), in_.content.w,
                            pane_.line_height);
    painted.text_y = painted.band.y;
    painted.highlighted = lit || (hoverable && pane_.pointer_over(painted.band));
    return painted;
  }
  static void Run(PreparedFrameState::DebugPaneRowPaint& row, float x, float width, SDL_Color color,
                  std::string_view text) {
    row.runs.push_back(DebugTextRun{.x = x, .width = width, .color = color, .text = text});
  }
  void TwoColumns(PreparedFrameState::DebugPaneRowPaint& row, float x, float width, std::string_view primary,
                  SDL_Color primary_color, std::string_view secondary, SDL_Color secondary_color) {
    Run(row, x, width, primary_color, primary);
    if (secondary.empty()) {
      return;
    }
    const float secondary_x = x + text_.MeasureWidth(primary) + 12.0f;
    if (const float secondary_w = x + width - secondary_x; secondary_w > 0.0f) {
      Run(row, secondary_x, secondary_w, secondary_color, secondary);
    }
  }

  void CallStackRow(const DebugExecutionView& view, std::size_t index, int row) {
    constexpr float kIndentStep = 16.0f;
    const auto ref = view.PanelRowAt(index);
    if (ref.kind == DebugExecutionView::PanelRowRef::Kind::Session) {
      const DebugSessionView& session = view.sessions[ref.index];
      const bool focused = session.id == view.focused_session_id;
      SDL_Color color = focused ? theme_.text_primary : theme_.text_secondary;
      if (session.attention && !focused) {
        color = theme_.accent;
      }
      Run(Row(row, focused), in_.text_x, in_.text_width, color, session.display);
      return;
    }
    const float thread_indent = view.HasSessionSelector() ? kIndentStep : 0.0f;
    if (ref.kind == DebugExecutionView::PanelRowRef::Kind::Thread) {
      const DebugThreadView& thread = view.threads[ref.index];
      const bool focused = thread.id == view.focused_thread_id;
      Run(Row(row, focused), in_.text_x + thread_indent, in_.text_width - thread_indent,
          focused ? theme_.text_primary : theme_.text_secondary, thread.display);
      return;
    }
    const DebugStackFrameView& stack_frame = view.frames[ref.index];
    const bool focused = ref.index == view.focused_frame_index;
    const float indent = thread_indent + (view.HasThreadSelector() ? kIndentStep : 0.0f);
    TwoColumns(Row(row, focused), in_.text_x + indent, in_.text_width - indent, stack_frame.display_primary,
               focused ? theme_.text_primary : theme_.text_secondary, stack_frame.display_secondary,
               theme_.text_muted);
  }

  template <typename Model>
  void ValueTreeRow(const Model& model, std::size_t index, int row) {
    const std::vector<DebugVariableRowView>& rows = model.Rows();
    if (index >= rows.size()) {
      return;
    }
    const DebugVariableRowView& var = rows[index];
    PreparedFrameState::DebugPaneRowPaint& painted = Row(row, index == model.SelectedRow());
    const float row_x = in_.text_x + static_cast<float>(var.depth) * kDebugPaneTreeIndentStep;
    const float name_x = row_x + kDebugPaneTreeDisclosureSlot;
    const float content_right = in_.text_x + in_.text_width;
    const float name_avail = content_right - name_x;
    if (name_avail <= 0.0f) {
      return;
    }
    if (var.is_placeholder || var.is_show_more || var.kind == DebugValueKind::Scope) {
      const SDL_Color color = var.is_placeholder ? theme_.text_muted : theme_.accent;
      if (!var.is_placeholder && !var.is_show_more && var.has_children) {
        Disclose(painted, row_x, var.expanded);
      }
      Run(painted, name_x, name_avail, color, var.display_name);
      return;
    }
    if (var.has_children) {
      Disclose(painted, row_x, var.expanded);
    }
    const float name_w = text_.MeasureWidth(var.display_name);
    const bool editing =
        model.IsEditing() && model.EditingNodeId().has_value() && *model.EditingNodeId() == var.node_id;
    Run(painted, name_x, name_avail, theme_.text_primary, var.display_name);
    if (editing) {
      Edit(painted, model.EditBuffer(), name_x + std::min(name_w, name_avail) + 12.0f);
      return;
    }
    float values_right = content_right;
    if (!var.display_type.empty()) {
      const float type_w = text_.MeasureWidth(var.display_type);
      const float type_x = content_right - type_w;
      constexpr float kMinValueRoom = 48.0f;
      if (type_x > name_x + name_w + 12.0f + kMinValueRoom) {
        Run(painted, type_x, type_w, theme_.text_muted, var.display_type);
        values_right = type_x - 8.0f;
      }
    }
    if (var.display_value.empty()) {
      return;
    }
    const float value_x =
        std::max(in_.text_x + std::max(120.0f, in_.text_width * 0.40f), name_x + name_w + 12.0f);
    if (const float value_w = values_right - value_x; value_w > 0.0f) {
      Run(painted, value_x, value_w, ValueKindColor(theme_, var.kind), var.display_value);
    }
  }

  void BreakpointRow(const DebugBreakpointsModel& model, std::size_t index, int row, int selected_row) {
    if (index >= model.Rows().size()) {
      return;
    }
    const DebugBreakpointRowView& bp = model.Rows()[index];
    if (bp.kind == DebugBreakpointRowView::Kind::Header) {
      Run(Row(row, false, false), in_.text_x, in_.text_width, theme_.text_muted, bp.display);
      return;
    }
    PreparedFrameState::DebugPaneRowPaint& painted = Row(row, selected_row == static_cast<int>(index));
    const std::string_view checkbox = bp.enabled ? "[x] " : "[ ] ";
    const float box_w = text_.MeasureWidth(checkbox);
    if (bp.kind == DebugBreakpointRowView::Kind::ExceptionFilter) {
      const SDL_Color color = bp.enabled ? theme_.text_primary : theme_.text_secondary;
      Run(painted, in_.text_x, box_w, color, checkbox);
      Run(painted, in_.text_x + box_w, in_.text_width - box_w, color, bp.display);
      return;
    }
    const float x = in_.text_x + kDebugPaneBreakpointIndent;
    const SDL_Color primary = bp.failed    ? theme_.diagnostic_warning
                              : bp.enabled ? theme_.text_secondary
                                           : theme_.text_disabled;
    Run(painted, x, box_w, primary, checkbox);
    TwoColumns(painted, x + box_w, in_.text_width - kDebugPaneBreakpointIndent - box_w, bp.display, primary,
               bp.secondary, theme_.text_muted);
  }

 private:
  void Disclose(PreparedFrameState::DebugPaneRowPaint& row, float x, bool expanded) {
    row.disclosure = true;
    row.expanded = expanded;
    row.disclosure_x = x;
  }
  void Edit(PreparedFrameState::DebugPaneRowPaint& row, const editor::SingleLineEditor& buffer, float value_x) {
    const float value_w = in_.text_x + in_.text_width - value_x;
    if (value_w <= 4.0f) {
      return;
    }
    row.edit_slot = edit_slot_;
    PreparedFrameState::DebugEditPaint& edit = body_.edits[static_cast<std::size_t>(edit_slot_)];
    edit.field = MakeRect(value_x - 2.0f, row.band.y, value_w, row.band.h);
    edit.text_x = value_x + 2.0f;
    const SingleLineViewMetrics metrics =
        ComputeSingleLineViewMetrics(text_, buffer, "", std::max(1.0f, value_w - 8.0f));
    edit.text.assign(metrics.displayed_text);
    edit.selection = SDL_FRect{};
    if (metrics.selection_bytes.has_value()) {
      const std::string_view shown = edit.text;
      const auto [begin, end] = *metrics.selection_bytes;
      const float sel_x = edit.text_x + text_.MeasureWidth(shown.substr(0, begin));
      const float sel_w = text_.MeasureWidth(shown.substr(begin, end - begin));
      if (sel_w > 0.0f) {
        edit.selection = MakeRect(sel_x, row.band.y, sel_w, row.band.h);
      }
    }
    edit.caret = pane_.edit_caret_shown
                     ? MakeRect(edit.text_x + metrics.cursor_x, row.band.y, 1.5f, std::min(text_.LineHeight(), row.band.h))
                     : SDL_FRect{};
  }

  PreparedFrameState::DebugPaneBodyPaint& body_;
  const DebugPaneInputs& pane_;
  const DebugPaneSectionInputs& in_;
  int edit_slot_ = -1;
  const render::Theme& theme_;
  const render::TextRenderer& text_;
};

void DrawModeGlyph(SDL_Renderer* renderer, DebugPaneMode mode, const SDL_FRect& icon, SDL_Color color) {
  const float cx = icon.x + icon.w * 0.5f;
  const float cy = icon.y + icon.h * 0.5f;
  switch (mode) {
    case DebugPaneMode::CallStack: {
      const float bar_w = std::min(10.0f, icon.w - 4.0f);
      for (int i = -1; i <= 1; ++i) {
        FillRect(renderer, MakeRect(cx - bar_w * 0.5f, cy + static_cast<float>(i) * 3.0f - 0.5f, bar_w, 1.5f),
                 color);
      }
      break;
    }
    case DebugPaneMode::Variables: {
      const float bar_w = std::min(9.0f, icon.w - 4.0f);
      FillRect(renderer, MakeRect(cx - bar_w * 0.5f, cy - 2.5f, bar_w, 1.5f), color);
      FillRect(renderer, MakeRect(cx - bar_w * 0.5f, cy + 1.0f, bar_w, 1.5f), color);
      break;
    }
    case DebugPaneMode::Watch:
      DrawSearchGlyph(renderer, icon, color);
      break;
    case DebugPaneMode::Breakpoints:
      DrawGlyphDot(renderer, cx, cy, color);
      break;
  }
}

void DrawDisclosure(SDL_Renderer* renderer, float x, float band_y, float line_height, bool expanded,
                    SDL_Color color) {
  constexpr int kSize = 7;
  const float cy = band_y + line_height * 0.5f;
  for (int i = 0; i < kSize; ++i) {
    const float extent = static_cast<float>(kSize - i * 2);
    if (extent <= 0.0f) {
      break;
    }
    FillRect(renderer,
             expanded ? MakeRect(x + static_cast<float>(i), cy - 2.0f + static_cast<float>(i), extent, 1.0f)
                      : MakeRect(x + static_cast<float>(i), cy - extent * 0.5f, 1.0f, extent),
             color);
  }
}

std::string_view SectionHint(DebugPaneMode section) {
  switch (section) {
    case DebugPaneMode::CallStack:
      return "Not paused — start a debug session and hit a breakpoint.";
    case DebugPaneMode::Variables:
      return "No variables — start a debug session and pause to inspect scope.";
    case DebugPaneMode::Watch:
      return "No watch expressions — click or press Insert to add one.";
    case DebugPaneMode::Breakpoints:
      return "No breakpoints — click the editor gutter to add one.";
  }
  return {};
}

void LayOutSectionRows(DebugPaneRowLayout& layout, const DebugPaneSurfaceViewModel& pane, DebugPaneMode section,
                       std::size_t entry, int row) {
  switch (section) {
    case DebugPaneMode::CallStack:
      layout.CallStackRow(*pane.execution, entry, row);
      break;
    case DebugPaneMode::Variables:
      layout.ValueTreeRow(*pane.variables, entry, row);
      break;
    case DebugPaneMode::Watch:
      layout.ValueTreeRow(*pane.watch, entry, row);
      break;
    case DebugPaneMode::Breakpoints:
      layout.BreakpointRow(*pane.breakpoints, entry, row, pane.breakpoints_selected_row);
      break;
  }
}

constexpr float kSectionHeaderGlyphSlot = ui::kRowHeight - ui::kGapS;

void PaintSectionHeader(SDL_Renderer* renderer, const render::Theme& theme, const render::TextRenderer& text_renderer,
                        const DebugSectionHeaderPaint& header) {
  const SDL_Color background = header.hovered ? theme.row_highlight : theme.surface_raised;
  FillRect(renderer, header.rect, background);
  FillRect(renderer, MakeRect(header.rect.x, header.rect.y, header.rect.w, 1.0f), theme.border);
  const float center_y = header.rect.y + header.rect.h * 0.5f;
  float x = header.rect.x + ui::kGapM;
  DrawChevron(renderer, x, center_y, !header.collapsed, theme.text_muted);
  x += ui::kGapL + ui::kGapS;
  const SDL_Color foreground = header.focused ? theme.text_primary : theme.text_secondary;
  DrawModeGlyph(renderer, header.mode, MakeRect(x, header.rect.y, kSectionHeaderGlyphSlot, header.rect.h), foreground);
  x += kSectionHeaderGlyphSlot + ui::kGapS;
  const std::string_view count(header.count.data(), header.count_length);
  const float count_width = count.empty() ? 0.0f : text_renderer.MeasureWidth(count) + ui::kGapL;
  const float right = header.rect.x + header.rect.w - ui::kGapL;
  if (const float label_width = right - count_width - x; label_width > 0.0f) {
    DrawVCenteredTextOn(text_renderer, renderer, MakeRect(x, header.rect.y, label_width, header.rect.h), 0.0f,
                        foreground, background, text_renderer.TruncateToWidthEphemeralView(header.label, label_width));
    const float detail_x = x + text_renderer.MeasureWidth(header.label);
    const float separator_width = text_renderer.MeasureWidth(kFactSeparator);
    if (const float detail_width = right - count_width - detail_x - separator_width;
        !header.detail.empty() && detail_width > 0.0f) {
      DrawVCenteredTextOn(text_renderer, renderer, MakeRect(detail_x, header.rect.y, separator_width, header.rect.h),
                          0.0f, theme.text_muted, background, kFactSeparator);
      DrawVCenteredTextOn(text_renderer, renderer,
                          MakeRect(detail_x + separator_width, header.rect.y, detail_width, header.rect.h), 0.0f,
                          theme.text_muted, background,
                          text_renderer.TruncateToWidthEphemeralView(header.detail, detail_width));
    }
  }
  if (!count.empty() && right - count_width > x) {
    DrawVCenteredTextOn(text_renderer, renderer,
                        MakeRect(right - count_width + ui::kGapL, header.rect.y, count_width, header.rect.h), 0.0f,
                        theme.text_muted, background, count);
  }
}

}

void PrepareDebugPaneFrame(PreparedFrameState& frame, const DebugPaneInputs& inputs) {
  PreparedFrameState::DebugPaneBodyPaint& body = frame.debug_pane;
  body.visible = false;
  body.headers.clear();
  body.rows.clear();
  body.hints.fill(TerminalHintPaint{});
  for (std::optional<PanelScrollbarPaint>& scrollbar : body.scrollbars) {
    scrollbar.reset();
  }
  std::vector<DerivedDamage::Unit>& units = frame.derived_damage.Begin(DerivedSurface::DebugPane);
  if (inputs.visible) {
    const DebugPaneSurfaceViewModel& pane = *inputs.pane;
    const render::Theme& theme = *inputs.theme;
    body.visible = true;
    body.line_height = inputs.line_height;
    const std::uint64_t style = PaintFingerprint()
                                    .Add(theme.surface_background)
                                    .Add(theme.row_highlight)
                                    .Add(theme.text_muted)
                                    .Add(theme.surface_raised)
                                    .Add(theme.accent)
                                    .Add(theme.selection_fill)
                                    .Add(theme.cursor)
                                    .Add(theme.border)
                                    .Add(inputs.text_renderer->MetricsGeneration())
                                    .value();
    const auto unit = [&](const SDL_FRect& rect, std::uint64_t fingerprint) {
      units.push_back(
          DerivedDamage::Unit{.rect = render::SnapToDevicePixelsF(inputs.renderer, rect), .fingerprint = fingerprint});
    };
    for (std::size_t i = 0; i < kDebugPaneSectionCount; ++i) {
      const DebugPaneSectionInputs& section = inputs.sections[i];
      const DebugPaneMode mode = DebugPaneSectionAt(i);
      const DebugPaneSurfaceSpec* spec = FindDebugPaneSurface(mode);
      DebugSectionHeaderPaint& header = body.headers.emplace_back(DebugSectionHeaderPaint{
          .rect = section.header,
          .mode = mode,
          .label = spec != nullptr ? spec->label : std::string_view{},
          .detail = DebugPaneSectionDetail(*pane.execution, mode),
          .hovered = inputs.pointer_over(section.header),
          .focused = pane.focus == FocusTarget::DebugPane && pane.mode == mode,
          .collapsed = section.collapsed,
      });
      if (section.collapsed) {
        const std::to_chars_result written =
            std::to_chars(header.count.data(), header.count.data() + header.count.size(), section.item_count);
        header.count_length =
            written.ec == std::errc{} ? static_cast<std::uint8_t>(written.ptr - header.count.data()) : std::uint8_t{0};
      }
      unit(header.rect, FingerprintOf(header, style));
    }
    for (std::size_t i = 0; i < kDebugPaneSectionCount; ++i) {
      const DebugPaneSectionInputs& section = inputs.sections[i];
      if (!section.collapsed && section.line_count == 0) {
        body.hints[i] = TerminalHintPaint{
            .rect = MakeRect(section.text_x, section.content.y, section.text_width, section.content.h),
            .text = SectionHint(DebugPaneSectionAt(i))};
      }
      unit(body.hints[i].rect, FingerprintOf(body.hints[i], style));
    }
    for (std::size_t i = 0; i < kDebugPaneSectionCount; ++i) {
      const DebugPaneSectionInputs& section = inputs.sections[i];
      if (!section.collapsed && section.scrollbar.has_value()) {
        body.scrollbars[i] = PanelScrollbarPaint{
            .track = section.scrollbar->track, .thumb = section.scrollbar->thumb, .active = section.scrollbar_active};
        unit(body.scrollbars[i]->track, FingerprintOf(*body.scrollbars[i], style));
      } else {
        unit(SDL_FRect{}, 0);
      }
    }
    for (std::size_t i = 0; i < kDebugPaneSectionCount; ++i) {
      const DebugPaneSectionInputs& section = inputs.sections[i];
      if (section.collapsed) {
        continue;
      }
      DebugPaneRowLayout layout(body, inputs, DebugPaneSectionAt(i));
      for (int row = 0; row < section.visible_rows; ++row) {
        const int index = section.first_row + row;
        if (index < 0 || static_cast<std::size_t>(index) >= section.line_count) {
          break;
        }
        LayOutSectionRows(layout, pane, DebugPaneSectionAt(i), static_cast<std::size_t>(index), row);
      }
    }
    for (const PreparedFrameState::DebugPaneRowPaint& row : body.rows) {
      unit(row.band, FingerprintOf(row, row.edit_slot >= 0 ? &body.edits[static_cast<std::size_t>(row.edit_slot)] : nullptr,
                                   style));
    }
  }
  frame.derived_damage.Commit(DerivedSurface::DebugPane, inputs.damage);
}

void PaintDebugPaneBody(SDL_Renderer* renderer, const PreparedFrameState& frame, const render::Theme& theme,
                        const render::TextRenderer& text_renderer) {
  const PreparedFrameState::DebugPaneBodyPaint& body = frame.debug_pane;
  if (!body.visible) {
    return;
  }
  for (const DebugSectionHeaderPaint& header : body.headers) {
    const render::PaintElement element(renderer, header.rect, "debug-section-header");
    PaintSectionHeader(renderer, theme, text_renderer, header);
  }
  for (const PreparedFrameState::DebugPaneRowPaint& row : body.rows) {
    const render::PaintElement element(renderer, row.band, "debug-row");
    const SDL_Color background = row.highlighted ? theme.row_highlight : theme.surface_background;
    if (row.highlighted) {
      FillRect(renderer, row.band, background);
    }
    if (row.disclosure) {
      DrawDisclosure(renderer, row.disclosure_x, row.text_y, body.line_height, row.expanded, theme.text_muted);
    }
    for (const DebugTextRun& run : row.runs) {
      DrawTextOn(text_renderer, renderer, run.x, row.text_y, run.color, background,
                 text_renderer.TruncateToWidthEphemeralView(run.text, run.width));
    }
    if (row.edit_slot >= 0) {
      const PreparedFrameState::DebugEditPaint& edit = body.edits[static_cast<std::size_t>(row.edit_slot)];
      DrawTextFieldFrame(renderer, theme, edit.field, true);
      if (edit.selection.w > 0.0f) {
        FillRect(renderer, edit.selection, theme.selection_fill);
      }
      text_renderer.DrawString(renderer, edit.text_x, row.text_y, theme.text_primary, edit.text);
      if (edit.caret.w > 0.0f) {
        FillRect(renderer, edit.caret, theme.cursor);
      }
    }
  }
  for (const TerminalHintPaint& hint : body.hints) {
    if (hint.text.empty()) {
      continue;
    }
    const render::PaintElement element(renderer, hint.rect, "debug-hint");
    DrawWrappedPlaceholderIn(text_renderer, renderer, hint.rect, theme.text_muted, theme.surface_background, hint.text);
  }
  for (const std::optional<PanelScrollbarPaint>& scrollbar : body.scrollbars) {
    if (!scrollbar.has_value()) {
      continue;
    }
    const render::PaintElement element(renderer, scrollbar->track, "debug-scrollbar");
    DrawScrollbar(renderer, theme, scrollbar->track, scrollbar->thumb, scrollbar->active);
  }
}

void WorkspaceShell::RenderDebugPaneSurface(SDL_Renderer* renderer,
                                            const WorkspaceLayout& layout) {
  if (!prepare_cached_debug_pane_vm_.has_value()) {
    return;
  }
  const DebugPaneSurfaceViewModel& pane_vm = *prepare_cached_debug_pane_vm_;
  if (!pane_vm.visible || layout.right_pane.w <= 0.0f || layout.right_pane.h <= 0.0f) {
    return;
  }

  util::PerformanceTrace::Scope pane_scope("WorkspaceShell::RenderDebugPane");

  DrawFilledRect(renderer, layout.right_pane, theme_.surface_background);

  PaintDebugPaneBody(renderer, frame_state_, theme_, text_renderer_);

  if (pane_vm.focus == FocusTarget::DebugPane) {
    DrawSurfaceFocusRing(renderer, layout.right_pane);
  }
}

}
