#include <memory>

#include "workspace/coordinators/WorkspacePanelMouseCoordinator.h"

#include "render/SdlConvert.h"
#include "util/Parse.h"
#include "util/StringUtil.h"

#include "workspace/coordinators/SelectionAutoscroll.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "workspace/ListSelection.h"
#include "workspace/PluginSurfacePreview.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/shell/ShellGlueCache.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/WorkspaceOutputReference.h"
#include "util/InvokeIfSet.h"
#include "terminal/TerminalLinks.h"
#include "terminal/TerminalSelection.h"

namespace microide::workspace {

namespace {

std::optional<std::size_t> BottomPanelLineIndexAtPoint(
    const WorkspaceShell::LogSurfaceLayout& panel_layout,
    float y,
    std::size_t line_count) {
  return BottomPanelLineIndexAtY(panel_layout.text_y, panel_layout.line_height,
                                 panel_layout.scroll.visible_rows,
                                 panel_layout.scroll.vertical_scroll, y, line_count);
}

std::optional<PanelMouseCoordinator::FilePlace> PlaceOfFileLink(std::string_view url) {
  constexpr std::string_view kScheme = "file://";
  if (!url.starts_with(kScheme)) {
    return std::nullopt;
  }
  url.remove_prefix(kScheme.size());
  PanelMouseCoordinator::FilePlace place;
  if (const std::size_t fragment = url.rfind("#L"); fragment != std::string_view::npos) {
    const std::string_view position = url.substr(fragment + 2);
    const std::size_t colon = position.find(':');
    place.line = util::ParseSize(position.substr(0, colon)).value_or(0);
    if (colon != std::string_view::npos) {
      place.column = util::ParseSize(position.substr(colon + 1)).value_or(0);
    }
    url = url.substr(0, fragment);
  }
  place.path = url;
  std::error_code error;
  return !url.empty() && std::filesystem::is_regular_file(place.path, error) ? std::optional(std::move(place))
                                                                             : std::nullopt;
}

}

PanelMouseCoordinator::PanelMouseCoordinator(ProjectWorkspaceState& state,
                                             InteractionState& interaction_state,
                                             Services services,
                                             Operations operations)
    : state_(state),
      interaction_state_(interaction_state),
      services_(services),
      operations_(std::move(operations)) {}

bool PanelMouseCoordinator::HandleResizeButtonDown(const SDL_Event& event,
                                                   const WorkspaceLayout& layout) {
  if (event.button.button != SDL_BUTTON_LEFT || !operations_.bottom_panel_visible() ||
      !Contains(operations_.bottom_panel_resize_handle_rect(layout), event.button.x,
                event.button.y)) {
    return false;
  }
  if (event.button.clicks >= 2) {
    if (const auto window_rect = operations_.current_window_rect(); window_rect.has_value()) {
      state_.panel.height = operations_.clamp_bottom_panel_height(
          kWorkspaceDefaultBottomPanelHeight, window_rect->h);
    }
    interaction_state_.drag_target = DragTarget::None;
    return true;
  }
  interaction_state_.drag_target = DragTarget::BottomPanelDivider;
  return true;
}

bool PanelMouseCoordinator::HandleButtonDown(const SDL_Event& event, const WorkspaceLayout& layout) {
  const PanelPress press{.x = event.button.x,
                         .y = event.button.y,
                         .button = event.button.button,
                         .clicks = event.button.clicks};
  const bool visible = operations_.bottom_panel_visible();
  const bool in_content = visible && Contains(operations_.bottom_panel_content_rect(layout), press.x, press.y);
  if (in_content && state_.panel.content == PanelContentKind::Terminal) {
    if (press.left() && GrabTerminalDivider(press, layout)) {
      return true;
    }
    services_.terminal_panel.ActivatePaneAt(layout, press.x, press.y);
  }
  if (visible && press.left() && (GrabRowScrollbar(press, layout) || GrabPluginSurfaceScrollbar(press, layout))) {
    return true;
  }
  if (visible && press.left() && operations_.terminal_find_mouse_down &&
      operations_.terminal_find_mouse_down(press.x, press.y)) {
    state_.surface.focus = FocusTarget::Panel;
    return true;
  }
  if (PressInProgram(event)) {
    return true;
  }
  if (!visible || !Contains(layout.bottom_panel, press.x, press.y)) {
    return false;
  }
  if (!press.left()) {
    return in_content && PressTerminalOtherButton(press);
  }
  if (TerminalPaneState* pane = ActivePanelTerminalPane()) {
    if (in_content && OpenTerminalLink(press)) {
      return true;
    }
    StartTerminalSelection(*pane, press, layout, in_content);
  }
  if (state_.panel.content == PanelContentKind::Output && OpenOutputReference(press, layout)) {
    return true;
  }
  if (state_.panel.content != PanelContentKind::None) {
    state_.surface.focus = FocusTarget::Panel;
  }
  if (in_content && state_.panel.content == PanelContentKind::PluginSurface) {
    PressPluginSurface(press, layout);
  }
  return true;
}

bool PanelMouseCoordinator::GrabTerminalDivider(const PanelPress& press, const WorkspaceLayout& layout) {
  const auto divider = services_.terminal_panel.DividerAt(layout, press.x, press.y);
  if (!divider.has_value()) {
    return false;
  }
  if (press.clicks >= 2) {
    services_.terminal_panel.ResetActiveTabDivider(divider->boundary);
    interaction_state_.drag_target = DragTarget::None;
    return true;
  }
  interaction_state_.drag_target = DragTarget::TerminalPaneDivider;
  interaction_state_.drag_terminal_pane_boundary = static_cast<std::uint8_t>(divider->boundary);
  state_.surface.focus = FocusTarget::Panel;
  return true;
}

int PanelMouseCoordinator::GrabScrollbar(const ScrollbarGeometry& scrollbar, float y, int max_scroll) {
  interaction_state_.drag_target = DragTarget::BottomPanelScrollbar;
  interaction_state_.drag_scrollbar_offset = ScrollbarGrabOffset(scrollbar, y, true);
  state_.surface.focus = FocusTarget::Panel;
  const float units = ScrollUnitsForPointer(scrollbar, y, interaction_state_.drag_scrollbar_offset);
  return std::clamp(static_cast<int>(std::lround(units)), 0, max_scroll);
}

bool PanelMouseCoordinator::GrabRowScrollbar(const PanelPress& press, const WorkspaceLayout& layout) {
  const std::size_t line_count = operations_.bottom_panel_line_count();
  const auto scroll = operations_.compute_bottom_panel_log_layout(layout, line_count).scroll;
  if (!scroll.vertical_scrollbar.has_value() || !Contains(scroll.vertical_scrollbar->track, press.x, press.y)) {
    return false;
  }
  operations_.set_bottom_panel_scroll_row(
      GrabScrollbar(*scroll.vertical_scrollbar, press.y, scroll.max_vertical_scroll), line_count, scroll.visible_rows);
  return true;
}

const editor::SurfaceContent* PanelMouseCoordinator::ShownPluginSurface() const {
  if (state_.panel.content != PanelContentKind::PluginSurface) {
    return nullptr;
  }
  const editor::SurfaceContent* content = operations_.active_plugin_surface();
  return content != nullptr && content->has_body() ? content : nullptr;
}

bool PanelMouseCoordinator::GrabPluginSurfaceScrollbar(const PanelPress& press, const WorkspaceLayout& layout) {
  const editor::SurfaceContent* content = ShownPluginSurface();
  if (content == nullptr) {
    return false;
  }
  const SDL_FRect body = operations_.bottom_panel_content_rect(layout);
  const auto scrollbar = MakeVerticalScrollbarGeometry(body, PluginSurfacePreviewContentHeight(*content), body.h,
                                                       static_cast<float>(state_.panel.surface_scroll_y));
  if (!scrollbar.has_value() || !Contains(scrollbar->track, press.x, press.y)) {
    return false;
  }
  state_.panel.surface_scroll_y =
      GrabScrollbar(*scrollbar, press.y, MaxPluginSurfacePreviewScroll(*content, body.h));
  return true;
}

void PanelMouseCoordinator::PressPluginSurface(const PanelPress& press, const WorkspaceLayout& layout) {
  const editor::SurfaceContent* content = ShownPluginSurface();
  if (content == nullptr) {
    return;
  }
  const editor::SurfaceHitRegion* region =
      FindPluginSurfacePreviewHitRegion(*content, operations_.bottom_panel_content_rect(layout),
                                        static_cast<float>(state_.panel.surface_scroll_y), press.x, press.y);
  if (region != nullptr) {
    operations_.execute_command(region->command);
  }
}

bool PanelMouseCoordinator::PressTerminalOtherButton(const PanelPress& press) {
  if (state_.panel.content != PanelContentKind::Terminal || state_.terminal_tabs.empty()) {
    return false;
  }
  if (press.button == SDL_BUTTON_RIGHT) {
    state_.surface.focus = FocusTarget::Panel;
    services_.menus.OpenAnchoredMenu(MenuId::TerminalContext, MakeRect(press.x, press.y, 1.0f, 1.0f));
    return true;
  }
  if (press.button != SDL_BUTTON_MIDDLE) {
    return false;
  }
  PastePrimarySelection();
  state_.surface.focus = FocusTarget::Panel;
  return true;
}

void PanelMouseCoordinator::PastePrimarySelection() {
  const auto text = services_.terminal_panel.ReadPrimarySelectionText();
  if (!text.has_value()) {
    return;
  }
  services_.terminal_panel.ClearTerminalSelection();
  if (TerminalPaneState* pane = state_.active_terminal_pane()) {
    pane->follow_tail = true;
    services_.terminal_panel.AppendTerminalPendingInput(*text);
    pane->session.PasteText(*text);
  }
}

void PanelMouseCoordinator::OpenFileAt(const FilePlace& place) {
  if (place.line > 0) {
    operations_.open_file_at(place.path, {.line = place.line - 1,
                                          .column = place.column > 0 ? place.column - 1 : 0,
                                          .counts = lsp_encoding::PositionEncoding::Utf32});
  } else {
    operations_.open_file(place.path);
  }
  state_.surface.focus = FocusTarget::Editor;
}

bool PanelMouseCoordinator::OpenTerminalLink(const PanelPress& press) {
  const auto link = services_.terminal_panel.TerminalLinkAtPoint(press.x, press.y);
  if (!link.has_value()) {
    return false;
  }
  if (const std::optional<FilePlace> place = PlaceOfFileLink(link->target)) {
    OpenFileAt(*place);
    return true;
  }
  if (!operations_.open_external_url(link->target)) {
    return false;
  }
  state_.surface.focus = FocusTarget::Panel;
  return true;
}

void PanelMouseCoordinator::StartTerminalSelection(TerminalPaneState& pane, const PanelPress& press,
                                                   const WorkspaceLayout& layout, bool in_content) {
  const auto scroll = operations_.compute_bottom_panel_log_layout(layout, pane.session.LineCount()).scroll;
  const auto first_row = static_cast<std::size_t>(std::max(0, scroll.vertical_scroll));
  const std::vector<terminal::TerminalLine> lines =
      in_content ? pane.session.SnapshotLineRange(first_row, static_cast<std::size_t>(std::max(0, scroll.visible_rows)))
                 : std::vector<terminal::TerminalLine>{};
  const auto position = in_content ? operations_.terminal_selection_position_for_point(
                                         static_cast<int>(press.x), static_cast<int>(press.y), lines, first_row)
                                   : std::nullopt;
  if (!position.has_value()) {
    services_.terminal_panel.ClearTerminalSelection();
    return;
  }
  const bool on_a_line = position->row >= first_row && position->row - first_row < lines.size();
  SelectFrom(pane, press, *position, on_a_line ? &lines[position->row - first_row] : nullptr);
  pane.mouse_selecting = true;
  pane.follow_tail = false;
}

void PanelMouseCoordinator::SelectFrom(TerminalPaneState& pane, const PanelPress& press,
                                       const terminal::TerminalSelectionPoint& position,
                                       const terminal::TerminalLine* line) const {
  const bool extends = (interaction_state_.key_modifiers & SDL_KMOD_SHIFT) != 0 && press.clicks == 1 &&
                       pane.selection_anchor.has_value() && !pane.session.WantsMouseCapture();
  if (extends && line != nullptr) {
    const terminal::TerminalSelectionEnds ends =
        terminal::ExtendTerminalSelection(pane.selection_unit, pane.selection_origin, *line, position);
    pane.selection_anchor = ends.anchor;
    pane.selection_head = ends.head;
    return;
  }
  pane.selection_unit = terminal::TerminalSelectionUnit::Cell;
  pane.selection_origin = terminal::TerminalSelectionBounds{.start = position, .end = position};
  if (press.clicks >= 2 && line != nullptr) {
    const bool word = press.clicks == 2;
    const std::optional<terminal::TerminalSelectionBounds> bounds =
        word ? terminal::TerminalWordBoundsAt(*line, position.row, position.column)
             : terminal::TerminalLineBoundsAt(*line, position.row);
    if (bounds.has_value()) {
      pane.selection_unit = word ? terminal::TerminalSelectionUnit::Word : terminal::TerminalSelectionUnit::Line;
      pane.selection_origin = *bounds;
    }
  }
  pane.selection_anchor = pane.selection_origin.start;
  pane.selection_head = pane.selection_origin.end;
}

bool PanelMouseCoordinator::OpenOutputReference(const PanelPress& press, const WorkspaceLayout& layout) {
  const std::vector<std::string>* entries = operations_.output_channel_entries();
  if (entries == nullptr || entries->empty()) {
    return false;
  }
  const auto panel_layout = operations_.compute_bottom_panel_log_layout(layout, entries->size());
  if (!Contains(panel_layout.content_rect, press.x, press.y)) {
    return false;
  }
  const auto index = BottomPanelLineIndexAtPoint(panel_layout, press.y, entries->size());
  const auto reference =
      index.has_value() && *index < entries->size() ? ParseOutputReference((*entries)[*index]) : std::nullopt;
  if (!reference.has_value()) {
    return false;
  }
  const std::filesystem::path path = reference->path;
  OpenFileAt({.path = (path.is_relative() ? state_.root / path : path).lexically_normal(),
              .line = reference->line,
              .column = reference->column});
  return true;
}

bool PanelMouseCoordinator::HandleButtonUp(const SDL_Event& event) {
  if (ReleaseInProgram(event)) {
    return true;
  }

  if (event.button.button != SDL_BUTTON_LEFT) {
    return false;
  }

  if (interaction_state_.drag_target == DragTarget::BottomPanelDivider ||
      interaction_state_.drag_target == DragTarget::BottomPanelScrollbar) {
    interaction_state_.drag_target = DragTarget::None;
    return true;
  }

  if (auto* terminal_tab = ActivePanelTerminalPane()) {
    if (terminal_tab->mouse_selecting) {
      terminal_tab->mouse_selecting = false;
      selection_autoscroll::Disarm(interaction_state_);
      services_.terminal_panel.SyncPrimarySelectionWithTerminalSelection();
      return true;
    }
  }

  return false;
}

bool PanelMouseCoordinator::HandleDrag(const SDL_Event& event,
                                       const WorkspaceLayout& layout) {
  if (interaction_state_.drag_target == DragTarget::TerminalPaneDivider) {
    const std::size_t boundary = interaction_state_.drag_terminal_pane_boundary;
    for (const TerminalPaneDividerRect& divider : services_.terminal_panel.PaneRects(layout).dividers) {
      if (divider.boundary != boundary || divider.pair_extent <= 0.0f) {
        continue;
      }
      services_.terminal_panel.ResizeActiveTabDivider(boundary, (static_cast<float>(event.motion.x) - divider.pair_start) / divider.pair_extent);
      return true;
    }
    return false;
  }

  if (interaction_state_.drag_target == DragTarget::BottomPanelDivider) {
    const auto window_rect = operations_.current_window_rect();
    if (!window_rect.has_value()) {
      return false;
    }
    const float desired_height =
        layout.bottom_panel.y + layout.bottom_panel.h - static_cast<float>(event.motion.y);
    state_.panel.height = operations_.clamp_bottom_panel_height(desired_height, window_rect->h);
    return true;
  }

  if (interaction_state_.drag_target != DragTarget::BottomPanelScrollbar ||
      !operations_.bottom_panel_visible()) {
    return false;
  }

  if (state_.panel.content == PanelContentKind::PluginSurface) {
    const editor::SurfaceContent* content = operations_.active_plugin_surface();
    if (content == nullptr || !content->has_body()) {
      interaction_state_.drag_target = DragTarget::None;
      return false;
    }
    const SDL_FRect body = operations_.bottom_panel_content_rect(layout);
    const auto geometry = MakeVerticalScrollbarGeometry(
        body, PluginSurfacePreviewContentHeight(*content), body.h,
        static_cast<float>(state_.panel.surface_scroll_y));
    if (!geometry.has_value()) {
      interaction_state_.drag_target = DragTarget::None;
      return false;
    }
    state_.panel.surface_scroll_y = std::clamp(
        static_cast<int>(std::lround(
            ScrollUnitsForPointer(*geometry, static_cast<float>(event.motion.y),
                                  interaction_state_.drag_scrollbar_offset))),
        0, MaxPluginSurfacePreviewScroll(*content, body.h));
    state_.surface.focus = FocusTarget::Panel;
    return true;
  }

  const std::size_t line_count = operations_.bottom_panel_line_count();
  const auto panel_layout = operations_.compute_bottom_panel_log_layout(layout, line_count);
  if (!panel_layout.scroll.vertical_scrollbar.has_value()) {
    interaction_state_.drag_target = DragTarget::None;
    return false;
  }
  operations_.set_bottom_panel_scroll_row(
      std::clamp(static_cast<int>(std::lround(ScrollUnitsForPointer(
                     *panel_layout.scroll.vertical_scrollbar, static_cast<float>(event.motion.y),
                     interaction_state_.drag_scrollbar_offset))),
                 0, panel_layout.scroll.max_vertical_scroll),
      line_count, panel_layout.scroll.visible_rows);
  state_.surface.focus = FocusTarget::Panel;
  return true;
}

bool PanelMouseCoordinator::HandleMotion(const SDL_Event& event) {
  if (auto* terminal_tab = ActivePanelTerminalPane()) {
    const bool buttons_down =
        (event.motion.state & (SDL_BUTTON_LMASK | SDL_BUTTON_MMASK | SDL_BUTTON_RMASK)) != 0;
    ProgramMousePress& held = interaction_state_.program_press;
    const bool pressed_elsewhere =
        buttons_down && (held.buttons == 0 || held.pane_serial != terminal_tab->serial);
    if (!pressed_elsewhere && ProgramOwnsPointer(*terminal_tab) &&
        terminal_tab->session.WantsMouseMotionCapture(buttons_down)) {
      if (const auto viewport_position =
              operations_.terminal_viewport_position_for_point(event.motion.x, event.motion.y);
          viewport_position.has_value()) {
        terminal::TerminalSession::MouseButton button =
            terminal::TerminalSession::MouseButton::None;
        if ((event.motion.state & SDL_BUTTON_LMASK) != 0) {
          button = terminal::TerminalSession::MouseButton::Left;
        } else if ((event.motion.state & SDL_BUTTON_MMASK) != 0) {
          button = terminal::TerminalSession::MouseButton::Middle;
        } else if ((event.motion.state & SDL_BUTTON_RMASK) != 0) {
          button = terminal::TerminalSession::MouseButton::Right;
        }
        held.row = viewport_position->row;
        held.column = viewport_position->column;
        services_.terminal_panel.ClearTerminalSelection();
        terminal_tab->session.SendMouseMotion(button, viewport_position->row,
                                              viewport_position->column,
                                              render::ToKeyModifiers(interaction_state_.key_modifiers));
        return true;
      }
    }
  }

  if (auto* terminal_tab = ActivePanelTerminalPane()) {
    if (terminal_tab->mouse_selecting && (event.motion.state & SDL_BUTTON_LMASK) != 0 &&
        operations_.bottom_panel_visible()) {
      const auto layout_state = operations_.current_workspace_layout();
      if (!layout_state.has_value()) {
        return false;
      }
      const WorkspaceLayout layout = *layout_state;
      const std::size_t line_count = terminal_tab->session.LineCount();
      const auto panel_layout = operations_.compute_bottom_panel_log_layout(layout, line_count);

      const selection_autoscroll::Band band{
          .rect = panel_layout.content_rect,
          .first_line_y = panel_layout.text_y,
          .line_height = panel_layout.line_height,
          .visible_rows = static_cast<std::size_t>(std::max(0, panel_layout.scroll.visible_rows)),
      };
      selection_autoscroll::Arm(interaction_state_, InteractionState::SelectionAutoscrollOwner::Terminal, band,
                                event.motion.x, event.motion.y);
      interaction_state_.selection_pointer_x = event.motion.x;
      interaction_state_.selection_pointer_y = event.motion.y;
      const SDL_FPoint pointer =
          selection_autoscroll::ClampPointerToBand(band, event.motion.x, event.motion.y);

      const std::size_t first_row =
          static_cast<std::size_t>(std::max(0, panel_layout.scroll.vertical_scroll));
      thread_local std::vector<terminal::TerminalLine> motion_lines;
      terminal_tab->session.SnapshotLineRangeInto(
          first_row, static_cast<std::size_t>(std::max(0, panel_layout.scroll.visible_rows)),
          motion_lines);
      const std::vector<terminal::TerminalLine>& terminal_lines = motion_lines;
      if (const auto position = operations_.terminal_selection_position_for_point(
              static_cast<int>(std::lround(pointer.x)),
              static_cast<int>(std::lround(pointer.y)), terminal_lines, first_row);
          position.has_value() && position->row >= first_row &&
          position->row - first_row < terminal_lines.size()) {
        const terminal::TerminalSelectionEnds ends =
            terminal::ExtendTerminalSelection(terminal_tab->selection_unit, terminal_tab->selection_origin,
                                    terminal_lines[position->row - first_row], *position);
        terminal_tab->selection_anchor = ends.anchor;
        terminal_tab->selection_head = ends.head;
        state_.surface.focus = FocusTarget::Panel;
        return true;
      }
    }
  }

  if (TerminalTabState* tab = state_.active_terminal_tab();
      tab != nullptr && ActivePanelTerminalPane() != nullptr) {
    std::optional<TerminalLinkHit> link;
    if (operations_.bottom_panel_visible()) {
      if (const auto layout = operations_.current_workspace_layout();
          layout.has_value() &&
          Contains(operations_.bottom_panel_content_rect(*layout), event.motion.x, event.motion.y)) {
        link = services_.terminal_panel.TerminalLinkAtPoint(event.motion.x, event.motion.y);
      }
    }
    if (TerminalPanelService::HoverLink(*tab, link)) {
      return true;
    }
  }

  return false;
}

bool PanelMouseCoordinator::HandleWheel(const SDL_Event& event,
                                        const WorkspaceLayout& layout,
                                        int vertical_ticks) {
  if (auto* terminal_tab = ActivePanelTerminalPane()) {
    if (terminal_tab->session.WantsMouseCapture()) {
      if (const auto viewport_position =
              operations_.terminal_viewport_position_for_point(event.wheel.mouse_x, event.wheel.mouse_y);
          viewport_position.has_value()) {
        const auto button = vertical_ticks > 0 ? terminal::TerminalSession::MouseButton::WheelUp
                                               : terminal::TerminalSession::MouseButton::WheelDown;
        const int step_count = std::abs(vertical_ticks);
        services_.terminal_panel.ClearTerminalSelection();
        for (int i = 0; i < step_count; ++i) {
          terminal_tab->session.SendMouseButton(button, true, viewport_position->row,
                                                viewport_position->column,
                                                render::ToKeyModifiers(interaction_state_.key_modifiers));
        }
        return true;
      }
    }
  }

  if (!operations_.bottom_panel_visible() ||
      !Contains(layout.bottom_panel, event.wheel.mouse_x, event.wheel.mouse_y)) {
    return false;
  }

  TerminalPaneState* pane = services_.terminal_panel.PaneAt(
      layout, static_cast<float>(event.wheel.mouse_x), static_cast<float>(event.wheel.mouse_y));
  if (pane != nullptr && pane != state_.active_terminal_pane()) {
    const std::size_t line_count = pane->session.LineCount();
    const int visible_rows =
        operations_.compute_bottom_panel_log_layout(layout, line_count).scroll.visible_rows;
    const int max_scroll = TailScrollRowForContent(line_count, visible_rows);
    const int current = pane->follow_tail
                            ? max_scroll
                            : ClampScrollRowToContent(pane->scroll_row, line_count, visible_rows);
    const int target = ClampScrollRowToContent(current - vertical_ticks * kWheelScrollRows,
                                               line_count, visible_rows);
    pane->scroll_row = target;
    pane->follow_tail = target >= max_scroll;
    return true;
  }

  ScrollPanelRows(layout, -vertical_ticks * kWheelScrollRows);
  return true;
}

void PanelMouseCoordinator::ScrollPanelRows(const WorkspaceLayout& layout, int row_delta) {
  if (state_.panel.content == PanelContentKind::PluginSurface) {
    const editor::SurfaceContent* content = operations_.active_plugin_surface();
    if (content == nullptr || !content->has_body()) {
      return;
    }
    const SDL_FRect body = operations_.bottom_panel_content_rect(layout);
    state_.panel.surface_scroll_y = std::clamp(
        state_.panel.surface_scroll_y +
            static_cast<int>(std::lround(static_cast<float>(row_delta) *
                                         PanelPixelsPerScrollRow(layout))),
        0, MaxPluginSurfacePreviewScroll(*content, body.h));
    return;
  }

  const std::size_t line_count = operations_.bottom_panel_line_count();
  const auto panel_layout = operations_.compute_bottom_panel_log_layout(layout, line_count);
  operations_.set_bottom_panel_scroll_row(
      std::clamp(panel_layout.scroll.vertical_scroll + row_delta, 0,
                 panel_layout.scroll.max_vertical_scroll),
      line_count, panel_layout.scroll.visible_rows);
}

int PanelMouseCoordinator::ScrollSpanRows(const WorkspaceLayout& layout) {
  if (state_.panel.content == PanelContentKind::PluginSurface) {
    const editor::SurfaceContent* content = operations_.active_plugin_surface();
    if (content == nullptr || !content->has_body()) {
      return 0;
    }
    const SDL_FRect body = operations_.bottom_panel_content_rect(layout);
    const float step = PanelPixelsPerScrollRow(layout);
    return static_cast<int>(std::lround(
        static_cast<float>(MaxPluginSurfacePreviewScroll(*content, body.h)) / step)) + 1;
  }
  const std::size_t line_count = operations_.bottom_panel_line_count();
  return static_cast<int>(std::min<std::size_t>(
      line_count, static_cast<std::size_t>(std::numeric_limits<int>::max())));
}

float PanelMouseCoordinator::PanelPixelsPerScrollRow(const WorkspaceLayout& layout) {
  const float line_height = operations_.compute_bottom_panel_log_layout(layout, 0).line_height;
  return line_height > 0.0f ? line_height : 14.0f;
}

bool PanelMouseCoordinator::ProgramOwnsPointer(const TerminalPaneState& pane) const {
  return pane.session.WantsMouseCapture() && !pane.mouse_selecting &&
         (interaction_state_.key_modifiers & SDL_KMOD_SHIFT) == 0;
}

TerminalPaneState* PanelMouseCoordinator::ActivePanelTerminalPane() {
  return state_.panel.content == PanelContentKind::Terminal ? state_.active_terminal_pane()
                                                            : nullptr;
}

bool PanelMouseCoordinator::PressInProgram(const SDL_Event& event) {
  auto* terminal_tab = ActivePanelTerminalPane();
  if (terminal_tab == nullptr) {
    return false;
  }

  const auto viewport_position =
      operations_.terminal_viewport_position_for_point(event.button.x, event.button.y);
  const auto mouse_button = operations_.terminal_mouse_button_for_sdl(event.button.button);
  if (!viewport_position.has_value() ||
      mouse_button == terminal::TerminalSession::MouseButton::None ||
      !ProgramOwnsPointer(*terminal_tab)) {
    return false;
  }

  services_.terminal_panel.ClearTerminalSelection();
  terminal_tab->session.SendMouseButton(mouse_button, true, viewport_position->row,
                                        viewport_position->column,
                                        render::ToKeyModifiers(interaction_state_.key_modifiers));
  ProgramMousePress& held = interaction_state_.program_press;
  if (held.pane_serial != terminal_tab->serial) {
    held = ProgramMousePress{.pane_serial = terminal_tab->serial};
  }
  held.buttons |= SDL_BUTTON_MASK(event.button.button);
  held.row = viewport_position->row;
  held.column = viewport_position->column;
  state_.surface.focus = FocusTarget::Panel;
  return true;
}

bool PanelMouseCoordinator::ReleaseInProgram(const SDL_Event& event) {
  ProgramMousePress& held = interaction_state_.program_press;
  if ((held.buttons & SDL_BUTTON_MASK(event.button.button)) == 0) {
    return false;
  }
  if (const auto position = operations_.terminal_viewport_position_for_point(event.button.x, event.button.y);
      position.has_value()) {
    held.row = position->row;
    held.column = position->column;
  }
  SendProgramRelease(event.button.button);
  return true;
}

void PanelMouseCoordinator::SendProgramRelease(Uint8 button) {
  ProgramMousePress& held = interaction_state_.program_press;
  held.buttons &= ~SDL_BUTTON_MASK(button);
  if (TerminalPaneState* pane = ActivePanelTerminalPane(); pane != nullptr && pane->serial == held.pane_serial) {
    pane->session.SendMouseButton(operations_.terminal_mouse_button_for_sdl(button), false, held.row, held.column,
                                  render::ToKeyModifiers(interaction_state_.key_modifiers));
  }
}

void PanelMouseCoordinator::ReleaseProgramButtons() {
  for (const Uint8 button : {SDL_BUTTON_LEFT, SDL_BUTTON_MIDDLE, SDL_BUTTON_RIGHT}) {
    if ((interaction_state_.program_press.buttons & SDL_BUTTON_MASK(button)) != 0) {
      SendProgramRelease(button);
    }
  }
}

PanelMouseCoordinator& WorkspaceShell::MakePanelMouseCoordinator() {
  if (glue_->panel_mouse_coordinator != nullptr) {
    return *glue_->panel_mouse_coordinator;
  }
  glue_->panel_mouse_coordinator = std::make_unique<PanelMouseCoordinator>(
      context_.current_project_state, context_.interaction_state,
      PanelMouseCoordinator::Services{
          .terminal_panel = MakeTerminalPanelService(),
          .menus = MakeMenuCoordinator(),
      },
      PanelMouseCoordinator::Operations{
          .bottom_panel_visible = [this]() { return BottomPanelVisible(); },
          .bottom_panel_resize_handle_rect =
              [](const WorkspaceLayout& layout) { return BottomPanelResizeHitRect(layout); },
          .compute_bottom_panel_log_layout =
              [this](const WorkspaceLayout& layout, std::size_t line_count) {
                return ComputeBottomPanelLogLayout(layout, line_count);
              },
          .bottom_panel_line_count =
              [this]() {
                if (BottomPanelShowsTerminal() && ActiveTerminalPane() != nullptr) {
                  return ActiveTerminalPane()->session.LineCount();
                }
                if (BottomPanelShowsOutput()) {
                  if (const auto* entries =
                          OutputChannelEntries(context_.current_project_state.panel.output.channel_id);
                      entries != nullptr) {
                    return entries->size();
                  }
                  return std::size_t{0};
                }
                return std::size_t{0};
              },
          .set_bottom_panel_scroll_row = [this](
                                             int row, std::size_t count,
                                             int visible_rows) { SetBottomPanelScrollRow(row, count, visible_rows); },
          .bottom_panel_content_rect = [](const WorkspaceLayout& layout) { return BottomPanelContentRect(layout); },
          .terminal_find_mouse_down = [this](float x, float y) { return HandleTerminalFindMouseDown(x, y); },
          .open_external_url =
              [this](std::string_view url) {
                return MakeTerminalPanelService().OpenUrlForPane(
                    context_.current_project_state.active_terminal_pane(), url);
              },
          .terminal_selection_position_for_point =
              [this](int x, int y, const std::vector<terminal::TerminalLine>& lines, std::size_t first_row) {
                return TerminalSelectionPointAt(x, y, lines, first_row);
              },
          .current_workspace_layout = [this]() { return CurrentWorkspaceLayout(); },
          .terminal_viewport_position_for_point = [this](int x,
                                                         int y) { return TerminalViewportPositionForPoint(x, y); },
          .terminal_mouse_button_for_sdl = [](Uint8 button) { return TerminalMouseButtonFromSdl(button); },
          .output_channel_entries =
              [this]() { return OutputChannelEntries(context_.current_project_state.panel.output.channel_id); },
          .open_file = [this](const std::filesystem::path& path) { OpenFile(path); },
          .open_file_at =
              [this](const std::filesystem::path& path, const CaretReveal& reveal) { return OpenFileAt(path, reveal); },
          .current_window_rect = [this]() { return CurrentWindowRect(); },
          .clamp_bottom_panel_height =
              [this](float desired_height, float window_height) {
                return ClampBottomPanelHeight(
                    desired_height, window_height,
                    EditorAreaMinimumSize(context_.current_project_state.editor_split).height);
              },
          .active_plugin_surface = [this]() -> const editor::SurfaceContent* {
            const auto& panel = context_.current_project_state.panel;
            const auto* pres = context_.current_project_state.plugin_presentation_if_present();
            return pres != nullptr ? pres->surfaces.Find(panel.surface_owner, panel.surface_id) : nullptr;
          },
          .execute_command =
              [this](const std::string& command) {
                std::string error_message;
                ExecuteCommandName(command, {}, ActionSource::Command, &error_message);
              },
      });
  return *glue_->panel_mouse_coordinator;
}

}
