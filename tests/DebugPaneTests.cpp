#include "TestSupport.h"

#include "editor/BreakpointRender.h"
#include "editor/ExecutionLineRender.h"
#include "editor/GutterMetrics.h"
#include "workspace/debug/DebugPaneMouseCoordinator.h"
#include "workspace/debug/DebugPaneRegistry.h"
#include "workspace/debug/DebugPaneSections.h"
#include "workspace/debug/DebugViewModel.h"
#include "workspace/debug/DebugPaneService.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/state/WorkspaceProjectState.h"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::BuiltinDebugPaneSurfaceSpecs;
using microide::workspace::Contains;
using microide::workspace::DebugBreakpointRowView;
using microide::workspace::DebugPaneMode;
using microide::workspace::DebugPaneSectionsLayout;
using microide::workspace::DebugPaneMouseCoordinator;
using microide::workspace::DebugPaneRowAtPoint;
using microide::workspace::DebugPaneRowHit;
using microide::workspace::DebugPaneService;
using microide::workspace::DebugPaneState;
using microide::workspace::FindDebugPaneSurface;
using microide::workspace::MakeRect;
using microide::workspace::ProjectWorkspaceState;
using microide::workspace::WorkspaceLayout;
using microide::workspace::WorkspaceShell;

DebugPaneSectionsLayout OneSectionBody(DebugPaneMode section, const SDL_FRect& body) {
  DebugPaneSectionsLayout sections;
  sections.sections[microide::workspace::DebugPaneSectionIndex(section)].body = body;
  return sections;
}

DebugPaneService MakeService(ProjectWorkspaceState& state) {
  return DebugPaneService(state, DebugPaneService::Operations{
                                     .request_frame = []() {},
                                     .note_layout_inputs_changed = []() {},
                                 });
}

void TestDebugPaneRegistry() {
  const auto specs = BuiltinDebugPaneSurfaceSpecs();
  Expect(specs.size() == 4, "the debug pane has four built-in surfaces");
  Expect(specs[0].mode == DebugPaneMode::Variables, "Variables is the first tab");
  Expect(specs[1].mode == DebugPaneMode::Breakpoints, "Breakpoints is the second tab");
  Expect(specs[2].mode == DebugPaneMode::Watch, "Watch is the third tab");
  Expect(specs[3].mode == DebugPaneMode::CallStack, "Call Stack is the last tab");
  Expect(ProjectWorkspaceState{}.debug_pane.mode == DebugPaneMode::Variables,
         "the pane defaults to the Variables surface");
  const auto* watch = FindDebugPaneSurface("watch");
  Expect(watch != nullptr && watch->mode == DebugPaneMode::Watch,
         "FindDebugPaneSurface resolves by id");
  const auto* bp = FindDebugPaneSurface(DebugPaneMode::Breakpoints);
  Expect(bp != nullptr && bp->id == "breakpoints", "FindDebugPaneSurface resolves by mode");
  Expect(FindDebugPaneSurface("nope") == nullptr, "unknown id resolves to nullptr");
}

void TestDebugPaneServiceShowAndToggle() {
  ProjectWorkspaceState state;
  DebugPaneService service = MakeService(state);

  Expect(!state.debug_pane.visible, "pane starts hidden");

  service.ShowMode(DebugPaneMode::Variables);
  Expect(state.debug_pane.visible && state.debug_pane.mode == DebugPaneMode::Variables,
         "ShowMode makes the pane visible on the requested surface");
  Expect(state.surface.focus == microide::workspace::FocusTarget::DebugPane,
         "showing the pane moves focus to it");

  service.Toggle();
  Expect(!state.debug_pane.visible, "Toggle hides a visible pane");
  Expect(state.surface.focus == microide::workspace::FocusTarget::Editor,
         "hiding the pane returns focus to the editor");

  service.Toggle();
  Expect(state.debug_pane.visible && state.debug_pane.mode == DebugPaneMode::Variables,
         "Toggle re-shows the pane on its last surface");
}

void TestDebugPaneServiceOpenOnStop() {
  ProjectWorkspaceState state;
  DebugPaneService service = MakeService(state);

  service.OpenOnStop();
  Expect(state.debug_pane.visible && state.debug_pane.mode == DebugPaneMode::Variables,
         "the first stop opens the pane on the Variables inspector");

  service.ShowMode(DebugPaneMode::CallStack);
  service.OpenOnStop();
  Expect(state.debug_pane.mode == DebugPaneMode::CallStack,
         "a stop while the pane is already open preserves the active surface");
}

void TestDebugPaneServiceClose() {
  ProjectWorkspaceState state;
  DebugPaneService service = MakeService(state);
  service.ShowMode(DebugPaneMode::CallStack);
  service.Close();
  Expect(!state.debug_pane.visible, "Close hides the pane (session teardown)");
}

void TestDebugPaneRowAtPointMapsCenters() {
  const SDL_FRect content = MakeRect(0.0f, 30.0f, 200.0f, 320.0f);
  const float text_y = 38.0f;
  const float line_height = 16.0f;
  const int visible_rows = 20;
  const std::size_t line_count = 10;
  for (int k = 0; k < static_cast<int>(line_count); ++k) {
    const float y = text_y + static_cast<float>(k) * line_height + line_height * 0.5f;
    const DebugPaneRowHit hit =
        DebugPaneRowAtPoint(content, text_y, line_height, visible_rows, 0, line_count,
                            100.0f, y);
    Expect(hit.in_content, "row center is inside the content rect");
    Expect(hit.row_index == k, "row center maps to its own absolute row");
  }
}

void TestDebugPaneRowAtPointTopBandIsRowZero() {
  const SDL_FRect content = MakeRect(0.0f, 30.0f, 200.0f, 320.0f);
  const DebugPaneRowHit hit =
      DebugPaneRowAtPoint(content, 38.0f, 16.0f, 20,
                          0, 10, 100.0f, 31.0f);
  Expect(hit.in_content && hit.row_index == 0, "the top inset hits row 0, not nothing");
}

void TestDebugPaneRowAtPointMisses() {
  const SDL_FRect content = MakeRect(0.0f, 30.0f, 200.0f, 320.0f);
  const DebugPaneRowHit below =
      DebugPaneRowAtPoint(content, 38.0f, 16.0f, 20,
                          0, 3, 100.0f, 200.0f);
  Expect(below.in_content && below.row_index == -1, "below the last row: in content, no row");
  const DebugPaneRowHit outside =
      DebugPaneRowAtPoint(content, 38.0f, 16.0f, 20,
                          0, 10, 100.0f, 10.0f);
  Expect(!outside.in_content && outside.row_index == -1, "above the content: no hit at all");
}

void TestDebugPaneRowAtPointHonorsScroll() {
  const SDL_FRect content = MakeRect(0.0f, 30.0f, 200.0f, 320.0f);
  const DebugPaneRowHit hit =
      DebugPaneRowAtPoint(content, 38.0f, 16.0f, 20,
                          3, 20, 100.0f, 46.0f);
  Expect(hit.row_index == 3, "first visible band maps to the scrolled-to absolute row");
}

void TestDebugPaneClickFrameNavigates() {
  ProjectWorkspaceState state;
  state.debug_pane.visible = true;
  state.debug_pane.mode = DebugPaneMode::CallStack;
  state.debug_execution.stopped = true;
  microide::workspace::DebugStackFrameView frame;
  frame.id = 7;
  frame.SetSource("main.cpp");
  frame.line = 5;
  state.debug_execution.frames.push_back(frame);

  std::string opened;
  int focused_frame = -1;
  WorkspaceShell::LogSurfaceLayout panel_layout;
  panel_layout.content_rect = MakeRect(0.0f, 30.0f, 200.0f, 370.0f);
  panel_layout.text_x = 12.0f;
  panel_layout.text_y = 38.0f;
  panel_layout.line_height = 16.0f;
  panel_layout.scroll.visible_rows = 20;
  panel_layout.scroll.vertical_scroll = 0;

  microide::workspace::InteractionState interaction;
  DebugPaneMouseCoordinator coordinator(
      state, interaction,
      DebugPaneMouseCoordinator::Operations{
          .debug_pane_sections =
              [&](const WorkspaceLayout&) { return OneSectionBody(state.debug_pane.mode, panel_layout.content_rect); },
          .compute_debug_pane_list_layout =
              [&](const WorkspaceLayout&, DebugPaneMode) { return panel_layout; },
          .open_file_at = [&](const std::filesystem::path& p, const microide::workspace::CaretReveal&) { opened = p.string(); return true; },
          .on_debug_frame_focus_changed = [&](int id) { focused_frame = id; },
      });

  WorkspaceLayout layout;
  layout.right_pane = MakeRect(0.0f, 0.0f, 200.0f, 400.0f);
  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  event.button.button = SDL_BUTTON_LEFT;
  event.button.x = 100.0f;
  event.button.y = 46.0f;
  event.button.clicks = 1;

  Expect(coordinator.HandleButtonDown(event, layout), "the click is consumed by the pane");
  Expect(opened == "main.cpp", "clicking the frame row opens its source file");
  Expect(focused_frame == 7, "clicking the frame row focuses that DAP frame");
}

void TestDebugPaneScrollbarDrags() {
  ProjectWorkspaceState state;
  state.debug_pane.visible = true;
  state.debug_pane.mode = DebugPaneMode::CallStack;
  state.debug_execution.stopped = true;
  for (int i = 0; i < 200; ++i) {
    microide::workspace::DebugStackFrameView frame;
    frame.id = i;
    frame.SetSource("main.cpp");
    frame.line = static_cast<std::size_t>(i);
    state.debug_execution.frames.push_back(frame);
  }
  const std::size_t row_count = state.debug_execution.PanelRowCount();
  Expect(row_count > 20, "the fixture is tall enough to scroll");

  const SDL_FRect content = MakeRect(0.0f, 30.0f, 200.0f, 320.0f);
  WorkspaceShell::LogSurfaceLayout panel_layout;
  panel_layout.content_rect = content;
  panel_layout.text_x = 12.0f;
  panel_layout.text_y = 38.0f;
  panel_layout.line_height = 16.0f;

  const int& scroll_row = state.debug_pane.scroll_rows[microide::workspace::DebugPaneSectionIndex(DebugPaneMode::CallStack)];
  auto rebuild = [&]() {
    panel_layout.scroll = microide::workspace::ComputeScrollSurfaceLayout(content, row_count,
                                                                         20,
                                                                         scroll_row);
  };
  rebuild();
  Expect(panel_layout.scroll.vertical_scrollbar.has_value(), "the pane shows a scrollbar");

  int opened_count = 0;
  microide::workspace::InteractionState interaction;
  DebugPaneMouseCoordinator coordinator(
      state, interaction,
      DebugPaneMouseCoordinator::Operations{
          .debug_pane_sections =
              [&](const WorkspaceLayout&) { return OneSectionBody(DebugPaneMode::CallStack, content); },
          .compute_debug_pane_list_layout =
              [&](const WorkspaceLayout&, DebugPaneMode) {
                rebuild();
                return panel_layout;
              },
          .open_file_at = [&](const std::filesystem::path&, const microide::workspace::CaretReveal&) { return ++opened_count > 0; },
          .on_debug_frame_focus_changed = [](int) {},
      });

  WorkspaceLayout layout;
  layout.right_pane = MakeRect(0.0f, 0.0f, 200.0f, 400.0f);

  const SDL_FRect track = panel_layout.scroll.vertical_scrollbar->track;
  SDL_Event press{};
  press.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  press.button.button = SDL_BUTTON_LEFT;
  press.button.clicks = 1;
  press.button.x = track.x + track.w * 0.5f;
  press.button.y = track.y + track.h * 0.75f;
  Expect(coordinator.HandleButtonDown(press, layout), "the scrollbar press is consumed");
  Expect(interaction.drag_target == microide::workspace::DragTarget::DebugPaneScrollbar,
         "pressing the track arms the pane scrollbar drag");
  Expect(scroll_row > 0, "pressing low on the track jumps the view down");
  Expect(opened_count == 0, "a scrollbar grab never activates the row behind it");

  const int after_press = scroll_row;
  SDL_Event drag{};
  drag.type = SDL_EVENT_MOUSE_MOTION;
  drag.motion.state = SDL_BUTTON_LMASK;
  drag.motion.x = track.x + track.w * 0.5f;
  drag.motion.y = track.y + 1.0f;
  Expect(coordinator.HandleDrag(drag, layout), "the drag is consumed");
  Expect(scroll_row == 0, "dragging the thumb to the top scrolls back to row 0");
  Expect(after_press != scroll_row, "the drag actually moved the view");
  Expect(state.surface.focus == microide::workspace::FocusTarget::DebugPane,
         "grabbing the pane scrollbar focuses the pane");
}

void TestDebugPaneRightClickOpensRowMenus() {
  ProjectWorkspaceState state;
  state.debug_pane.visible = true;
  state.debug_pane.mode = DebugPaneMode::Breakpoints;
  state.breakpoint_store.Toggle("main.cpp", 4);

  WorkspaceShell::LogSurfaceLayout panel_layout;
  panel_layout.content_rect = MakeRect(0.0f, 30.0f, 200.0f, 370.0f);
  panel_layout.text_x = 12.0f;
  panel_layout.text_y = 38.0f;
  panel_layout.line_height = 16.0f;
  panel_layout.scroll.visible_rows = 20;
  panel_layout.scroll.vertical_scroll = 0;

  state.debug_breakpoints_panel.Rebuild(state.breakpoint_store,
                                        state.function_breakpoint_store);
  const std::size_t breakpoint_rows = state.debug_breakpoints_panel.RowCount();
  Expect(breakpoint_rows > 0, "the breakpoints panel fixture should have rows");

  DebugPaneMode clicked_section = DebugPaneMode::Breakpoints;
  std::string breakpoint_menu_path;
  int value_menus_opened = 0;
  int opened_files = 0;
  microide::workspace::InteractionState interaction;
  DebugPaneMouseCoordinator coordinator(
      state, interaction,
      DebugPaneMouseCoordinator::Operations{
          .debug_pane_sections =
              [&](const WorkspaceLayout&) { return OneSectionBody(clicked_section, panel_layout.content_rect); },
          .compute_debug_pane_list_layout =
              [&](const WorkspaceLayout&, DebugPaneMode) { return panel_layout; },
          .open_file_at = [&](const std::filesystem::path&, const microide::workspace::CaretReveal&) { return ++opened_files > 0; },
          .open_debug_value_context_menu = [&](const SDL_FRect&) { ++value_menus_opened; },
          .open_breakpoint_context_menu =
              [&](const std::filesystem::path& path, std::size_t, const SDL_FRect&) {
                breakpoint_menu_path = path.string();
              },
      });

  WorkspaceLayout layout;
  layout.right_pane = MakeRect(0.0f, 0.0f, 200.0f, 400.0f);
  const auto press_at = [&](float y, Uint8 button) {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = button;
    event.button.clicks = 1;
    event.button.x = 100.0f;
    event.button.y = y;
    return coordinator.HandleButtonDown(event, layout);
  };

  const auto& rows = state.debug_breakpoints_panel.Rows();
  std::size_t breakpoint_row = rows.size();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    if (rows[i].kind == DebugBreakpointRowView::Kind::Breakpoint && !rows[i].path.empty()) {
      breakpoint_row = i;
      break;
    }
  }
  Expect(breakpoint_row < rows.size(), "the fixture should contain a line breakpoint row");
  const float breakpoint_y =
      panel_layout.text_y + static_cast<float>(breakpoint_row) * panel_layout.line_height + 8.0f;

  Expect(press_at(breakpoint_y, SDL_BUTTON_RIGHT), "the right-click should be consumed");
  Expect(breakpoint_menu_path.find("main.cpp") != std::string::npos,
         "right-clicking a breakpoint row should open the gutter breakpoint menu for its file");
  Expect(opened_files == 0, "right-clicking a breakpoint row must not navigate the editor");
  Expect(state.surface.focus == microide::workspace::FocusTarget::DebugPane,
         "a right-click in the pane should focus the pane");

  clicked_section = DebugPaneMode::Watch;
  state.debug_watch.AddExpression("counter");
  state.debug_watch.AddExpression("total");
  Expect(state.debug_watch.Rows().size() >= 2, "the watch fixture should have two rows");

  Expect(press_at(panel_layout.text_y + panel_layout.line_height + 4.0f, SDL_BUTTON_RIGHT),
         "a right-click on a watch row should be consumed");
  Expect(value_menus_opened == 1, "a value row should open the shared value row menu");
  Expect(state.debug_watch.SelectedRow() == 1,
         "the row under the pointer should be selected before the menu opens");
}

using SectionContents = std::array<microide::workspace::DebugPaneSectionContent, microide::workspace::kDebugPaneSectionCount>;

SectionContents Contents(std::size_t call_stack, std::size_t variables, std::size_t watch, std::size_t breakpoints,
                         std::array<bool, 4> collapsed = {false, false, true, true}) {
  return SectionContents{{{call_stack, collapsed[0]},
                          {variables, collapsed[1]},
                          {watch, collapsed[2]},
                          {breakpoints, collapsed[3]}}};
}

void ExpectSectionsTileTheArea(const DebugPaneSectionsLayout& layout, const SDL_FRect& area, const std::string& what) {
  float y = area.y;
  for (const microide::workspace::DebugPaneSectionLayout& section : layout.sections) {
    for (const SDL_FRect* rect : {&section.header, &section.body}) {
      Expect(rect->h >= 0.0f && rect->y == y && rect->x == area.x && rect->w == area.w,
             what + ": each header and body starts where the one above ends and spans the pane");
      y += rect->h;
    }
    Expect(!section.collapsed || section.body.h == 0.0f, what + ": a collapsed section has no body");
  }
  Expect(y <= area.y + area.h + 0.001f, what + ": the sections end inside the pane");
}

void TestDebugPaneSectionsStackWithTheCallStackBounded() {
  namespace ui = microide::workspace::ui;
  const SDL_FRect area = MakeRect(10.0f, 20.0f, 300.0f, 1000.0f);
  const float line_height = 20.0f;
  const float headers = ui::kControlHeight * 4.0f;

  const DebugPaneSectionsLayout few = microide::workspace::ComputeDebugPaneSections(area, line_height, Contents(5, 40, 3, 2));
  ExpectSectionsTileTheArea(few, area, "five frames");
  Expect(few.Of(DebugPaneMode::CallStack).header.h == ui::kControlHeight &&
             few.Of(DebugPaneMode::CallStack).body.h == 5.0f * line_height,
         "the call stack takes its rows' height");
  Expect(few.Of(DebugPaneMode::Variables).body.h == area.h - headers - 5.0f * line_height,
         "the variables take the rest");
  Expect(few.Of(DebugPaneMode::Breakpoints).header.y + ui::kControlHeight == area.y + area.h,
         "the collapsed sections' headers sit at the foot of the pane");

  const DebugPaneSectionsLayout deep = microide::workspace::ComputeDebugPaneSections(area, line_height, Contents(100, 40, 3, 2));
  ExpectSectionsTileTheArea(deep, area, "a hundred frames");
  Expect(deep.Of(DebugPaneMode::CallStack).body.h == 300.0f, "a deep call stack stops at 30 % of the pane");
  Expect(deep.Of(DebugPaneMode::Variables).body.h == area.h - headers - 300.0f, "and the variables keep the rest");

  const DebugPaneSectionsLayout ragged =
      microide::workspace::ComputeDebugPaneSections(MakeRect(0.0f, 0.0f, 300.0f, 990.0f), 17.0f, Contents(100, 40, 3, 2));
  Expect(ragged.Of(DebugPaneMode::CallStack).body.h == 17.0f * 17.0f,
         "the bound is whole rows: 30 % of 990 is 297, which holds 17 rows of 17");
}

void TestDebugPaneSectionsFillFallsToTheLastExpandedSection() {
  const SDL_FRect area = MakeRect(0.0f, 0.0f, 300.0f, 1000.0f);
  const float bodies = area.h - microide::workspace::ui::kControlHeight * 4.0f;

  const DebugPaneSectionsLayout without_variables = microide::workspace::ComputeDebugPaneSections(
      area, 20.0f, Contents(100, 40, 2, 0, {false, true, false, true}));
  ExpectSectionsTileTheArea(without_variables, area, "variables collapsed");
  Expect(without_variables.Of(DebugPaneMode::CallStack).body.h == 300.0f &&
             without_variables.Of(DebugPaneMode::Watch).body.h == bodies - 300.0f,
         "with Variables collapsed the last expanded section takes the rest");

  const DebugPaneSectionsLayout only_stack = microide::workspace::ComputeDebugPaneSections(
      area, 20.0f, Contents(100, 40, 2, 0, {false, true, true, true}));
  Expect(only_stack.Of(DebugPaneMode::CallStack).body.h == bodies,
         "a section alone is not bounded: it takes the whole pane");

  const DebugPaneSectionsLayout none = microide::workspace::ComputeDebugPaneSections(
      area, 20.0f, Contents(100, 40, 2, 0, {true, true, true, true}));
  ExpectSectionsTileTheArea(none, area, "everything collapsed");
  Expect(!microide::workspace::DebugPaneFillSection(Contents(1, 1, 1, 1, {true, true, true, true})).has_value(),
         "with everything collapsed nothing fills");
}

void TestDebugPaneSectionsKeepRoomForTheFillSection() {
  const SDL_FRect area = MakeRect(0.0f, 0.0f, 300.0f, 600.0f);
  const DebugPaneSectionsLayout layout = microide::workspace::ComputeDebugPaneSections(
      area, 20.0f, Contents(100, 100, 100, 100, {false, false, false, false}));
  ExpectSectionsTileTheArea(layout, area, "everything expanded and overflowing");
  Expect(layout.Of(DebugPaneMode::CallStack).body.h == 180.0f && layout.Of(DebugPaneMode::Watch).body.h == 180.0f,
         "the bounded sections take their 30 % in order");
  Expect(layout.Of(DebugPaneMode::Breakpoints).body.h == 80.0f,
         "the last bounded section takes the whole rows left once the fill section's room is set aside");
  Expect(layout.Of(DebugPaneMode::Variables).body.h >=
             20.0f * static_cast<float>(microide::workspace::kDebugPaneFillSectionReservedRows),
         "and the variables keep at least their reserved rows");
}

void TestDebugPaneSectionsStayInsideAnyPane() {
  for (const float height : {0.0f, 1.0f, 21.0f, 50.0f, 88.0f, 89.0f, 140.0f, 399.5f, 2000.0f}) {
    for (const float line_height : {0.0f, 13.0f, 20.0f, 41.0f}) {
      for (const std::size_t rows : {std::size_t{0}, std::size_t{1}, std::size_t{7}, std::size_t{5000}}) {
        for (unsigned bits = 0; bits < 16; ++bits) {
          const SDL_FRect area = MakeRect(700.0f, 31.0f, 288.0f, height);
          const DebugPaneSectionsLayout layout = microide::workspace::ComputeDebugPaneSections(
              area, line_height,
              Contents(rows, rows + 3, rows, rows / 2,
                       {(bits & 1u) != 0, (bits & 2u) != 0, (bits & 4u) != 0, (bits & 8u) != 0}));
          if (height <= 0.0f) {
            Expect(layout.Of(DebugPaneMode::CallStack).header.h == 0.0f, "a pane with no height lays out nothing");
            continue;
          }
          ExpectSectionsTileTheArea(layout, area,
                                    "height " + std::to_string(height) + " line " + std::to_string(line_height) +
                                        " rows " + std::to_string(rows) + " collapsed " + std::to_string(bits));
        }
      }
    }
  }
}

void TestDebugPaneSectionHitsNameTheSectionUnderThePoint() {
  const SDL_FRect area = MakeRect(0.0f, 0.0f, 300.0f, 1000.0f);
  const DebugPaneSectionsLayout layout = microide::workspace::ComputeDebugPaneSections(area, 20.0f, Contents(5, 40, 3, 2));
  const SDL_FRect variables = layout.Of(DebugPaneMode::Variables).body;
  Expect(layout.BodyAt(150.0f, variables.y + 1.0f) == DebugPaneMode::Variables &&
             !layout.HeaderAt(150.0f, variables.y + 1.0f).has_value(),
         "a point in a body names its section and no header");
  const SDL_FRect watch = layout.Of(DebugPaneMode::Watch).header;
  Expect(layout.HeaderAt(150.0f, watch.y + 1.0f) == DebugPaneMode::Watch &&
             !layout.BodyAt(150.0f, watch.y + 1.0f).has_value(),
         "a point in a collapsed section's header names it and no body");
  Expect(!layout.HeaderAt(-5.0f, 10.0f).has_value() && !layout.BodyAt(150.0f, 1001.0f).has_value(),
         "a point outside the pane names nothing");
}

void TestDebugPaneServiceCollapsesAndExpandsSections() {
  ProjectWorkspaceState state;
  DebugPaneService service = MakeService(state);
  const DebugPaneState& pane = state.debug_pane;
  Expect(!pane.Collapsed(DebugPaneMode::CallStack) && !pane.Collapsed(DebugPaneMode::Variables) &&
             pane.Collapsed(DebugPaneMode::Watch) && pane.Collapsed(DebugPaneMode::Breakpoints),
         "Watch and Breakpoints start collapsed");

  service.ShowMode(DebugPaneMode::Watch);
  Expect(pane.visible && pane.mode == DebugPaneMode::Watch && !pane.Collapsed(DebugPaneMode::Watch) &&
             state.surface.focus == microide::workspace::FocusTarget::DebugPane,
         "showing a section opens the pane, expands the section and focuses it");

  service.ToggleSection(DebugPaneMode::Watch);
  Expect(pane.Collapsed(DebugPaneMode::Watch) && pane.mode == DebugPaneMode::CallStack,
         "collapsing the focused section moves the keyboard to the first section still open");

  service.ToggleSection(DebugPaneMode::Breakpoints);
  Expect(!pane.Collapsed(DebugPaneMode::Breakpoints) && pane.mode == DebugPaneMode::Breakpoints,
         "expanding a section focuses it");

  service.ToggleSection(DebugPaneMode::Variables);
  Expect(pane.Collapsed(DebugPaneMode::Variables) && pane.mode == DebugPaneMode::Breakpoints,
         "collapsing another section leaves the focused one alone");

  service.Close();
  service.OpenOnStop();
  Expect(pane.visible && pane.mode == DebugPaneMode::CallStack && pane.Collapsed(DebugPaneMode::Variables),
         "a stop opens the pane on the first open section and expands nothing the user collapsed");
}

void TestDebugPaneHeaderClickTogglesAndTheWheelScrollsTheSectionUnderThePointer() {
  ProjectWorkspaceState state;
  state.debug_pane.visible = true;
  state.debug_pane.mode = DebugPaneMode::Variables;
  state.debug_execution.stopped = true;
  for (int i = 0; i < 100; ++i) {
    microide::workspace::DebugStackFrameView frame;
    frame.id = i;
    state.debug_execution.frames.push_back(frame);
  }
  WorkspaceLayout layout;
  layout.right_pane = MakeRect(0.0f, 0.0f, 200.0f, 1000.0f);
  const float line_height = 20.0f;
  const auto sections = [&]() {
    return microide::workspace::ComputeDebugPaneSections(layout.right_pane, line_height,
                                                         microide::workspace::DebugPaneSectionContents(state));
  };
  std::vector<DebugPaneMode> toggled;
  microide::workspace::InteractionState interaction;
  DebugPaneMouseCoordinator coordinator(
      state, interaction,
      DebugPaneMouseCoordinator::Operations{
          .debug_pane_sections = [&](const WorkspaceLayout&) { return sections(); },
          .compute_debug_pane_list_layout =
              [&](const WorkspaceLayout&, DebugPaneMode section) {
                WorkspaceShell::LogSurfaceLayout list;
                list.content_rect = sections().Of(section).body;
                list.text_x = list.content_rect.x;
                list.text_y = list.content_rect.y;
                list.line_height = line_height;
                list.scroll = microide::workspace::ComputeScrollSurfaceLayout(
                    list.content_rect, microide::workspace::DebugPaneSectionRowCount(state, section),
                    static_cast<int>(list.content_rect.h / line_height), state.debug_pane.ScrollRow(section));
                return list;
              },
          .toggle_debug_pane_section = [&](DebugPaneMode section) { toggled.push_back(section); },
          .open_file_at = [](const std::filesystem::path&, const microide::workspace::CaretReveal&) { return true; },
      });

  const auto press = [&](const SDL_FRect& rect, Uint8 button) {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = button;
    event.button.clicks = 1;
    event.button.x = rect.x + rect.w * 0.5f;
    event.button.y = rect.y + rect.h * 0.5f;
    return coordinator.HandleButtonDown(event, layout);
  };
  Expect(press(sections().Of(DebugPaneMode::Watch).header, SDL_BUTTON_LEFT) &&
             toggled == std::vector<DebugPaneMode>{DebugPaneMode::Watch},
         "a click on a section's header toggles that section");
  Expect(press(sections().Of(DebugPaneMode::Breakpoints).header, SDL_BUTTON_RIGHT) && toggled.size() == 1,
         "a right-click on a header is taken and toggles nothing");

  SDL_Event wheel{};
  wheel.type = SDL_EVENT_MOUSE_WHEEL;
  const SDL_FRect stack = sections().Of(DebugPaneMode::CallStack).body;
  wheel.wheel.mouse_x = stack.x + 20.0f;
  wheel.wheel.mouse_y = stack.y + 20.0f;
  Expect(coordinator.HandleWheel(wheel, layout, -1), "the wheel over the call stack is taken");
  Expect(state.debug_pane.ScrollRow(DebugPaneMode::CallStack) > 0 &&
             state.debug_pane.ScrollRow(DebugPaneMode::Variables) == 0 && state.debug_pane.mode == DebugPaneMode::Variables,
         "it scrolls the section under the pointer, not the focused one, and moves no focus");

  SDL_Event body_press{};
  body_press.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  body_press.button.button = SDL_BUTTON_RIGHT;
  body_press.button.clicks = 1;
  body_press.button.x = stack.x + 20.0f;
  body_press.button.y = stack.y + 20.0f;
  Expect(coordinator.HandleButtonDown(body_press, layout) && state.debug_pane.mode == DebugPaneMode::CallStack,
         "a press in a section's body makes it the section the keyboard and the row menus act on");
}

bool Inside(const SDL_FRect& inner, const SDL_FRect& outer) {
  return inner.x >= outer.x && inner.y >= outer.y && inner.x + inner.w <= outer.x + outer.w + 0.001f &&
         inner.y + inner.h <= outer.y + outer.h + 0.001f;
}

void ExpectHeaderInsidePane(const microide::workspace::DebugPaneHeaderLayout& header, const SDL_FRect& pane,
                            const std::string& what) {
  if (header.rect.h <= 0.0f) {
    Expect(header.toolbar.button_count == 0 && header.status.h == 0.0f, what + ": an empty header shows nothing");
    return;
  }
  Expect(Inside(header.rect, pane) && header.rect.y == pane.y && header.rect.w == pane.w,
         what + ": the header is the top of the pane");
  Expect(Inside(header.toolbar.widget, header.rect) && header.toolbar.widget.y == pane.y,
         what + ": the buttons' strip opens the header");
  Expect(header.status.h == 0.0f ||
             (Inside(header.status, header.rect) && header.status.y == header.toolbar.widget.y + header.toolbar.widget.h),
         what + ": the status line is directly under the strip");
  for (std::size_t i = 0; i < header.toolbar.button_count; ++i) {
    Expect(Inside(header.toolbar.buttons[i], header.toolbar.widget), what + ": every button is inside the strip");
    for (std::size_t j = 0; j < i; ++j) {
      Expect(!SDL_HasRectIntersectionFloat(&header.toolbar.buttons[i], &header.toolbar.buttons[j]),
             what + ": no two buttons overlap");
    }
  }
}

void TestDebugPaneHeaderHoldsTheStepButtonsAndTheStatusLine() {
  using microide::workspace::ComputeDebugPaneHeaderLayout;
  using microide::workspace::DebugToolbarButton;
  const SDL_FRect pane = MakeRect(900.0f, 40.0f, 320.0f, 600.0f);
  const microide::workspace::DebugPaneHeaderLayout header = ComputeDebugPaneHeaderLayout(pane, false);
  ExpectHeaderInsidePane(header, pane, "a wide pane");
  Expect(header.toolbar.button_count == 6 && header.toolbar.kinds[0] == DebugToolbarButton::ContinuePause &&
             header.toolbar.kinds[5] == DebugToolbarButton::Stop,
         "the header holds continue, the three steps, restart and stop");
  Expect(header.toolbar.buttons[0].y == header.toolbar.buttons[5].y, "a wide pane keeps them on one row");
  Expect(header.status.h == microide::workspace::ui::kControlHeight && header.rect.h == header.toolbar.widget.h + header.status.h,
         "the status line is one control tall and the header is the strip plus it");

  const microide::workspace::DebugPaneHeaderLayout reverse = ComputeDebugPaneHeaderLayout(pane, true);
  Expect(reverse.toolbar.button_count == 8 && reverse.toolbar.kinds[4] == DebugToolbarButton::ReverseContinue &&
             reverse.toolbar.kinds[5] == DebugToolbarButton::StepBack,
         "an adapter that steps back adds the two reverse buttons");

  const SDL_FRect narrow = MakeRect(900.0f, 40.0f, 120.0f, 600.0f);
  const microide::workspace::DebugPaneHeaderLayout wrapped = ComputeDebugPaneHeaderLayout(narrow, true);
  ExpectHeaderInsidePane(wrapped, narrow, "a narrow pane");
  Expect(wrapped.toolbar.button_count == 8 && wrapped.toolbar.buttons[7].y > wrapped.toolbar.buttons[0].y &&
             wrapped.toolbar.buttons[0].w == header.toolbar.buttons[0].w,
         "a narrow pane wraps the buttons onto more rows at their full size");
  Expect(wrapped.rect.h > header.rect.h, "and its header grows by the rows it added");
}

void TestDebugPaneHeaderStaysInsideAnyPane() {
  for (const float width : {0.0f, 20.0f, 37.0f, 38.0f, 64.0f, 120.0f, 199.0f, 248.0f, 249.0f, 600.0f}) {
    for (const float height : {0.0f, 10.0f, 37.0f, 38.0f, 59.0f, 60.0f, 61.0f, 100.0f, 720.0f}) {
      for (const bool reverse : {false, true}) {
        const SDL_FRect pane = MakeRect(13.0f, 7.0f, width, height);
        ExpectHeaderInsidePane(microide::workspace::ComputeDebugPaneHeaderLayout(pane, reverse), pane,
                               "pane " + std::to_string(width) + "x" + std::to_string(height));
      }
    }
  }
}

void TestDebugPaneStatusNamesWhyTheSessionPaused() {
  microide::workspace::DebugExecutionView execution;
  microide::workspace::DebugPaneStatusText running = microide::workspace::DebugPaneStatus(execution, false);
  Expect(running.state == "Running" && running.reason.empty() && running.location.empty(),
         "a running session has no reason and no place");

  execution.stopped = true;
  execution.stop_reason = "breakpoint";
  microide::workspace::DebugStackFrameView top;
  top.display_primary = "main";
  top.display_secondary = "main.cpp:9";
  microide::workspace::DebugStackFrameView caller;
  caller.display_secondary = "start.cpp:40";
  execution.frames = {top, caller};
  execution.focused_frame_index = 1;
  const microide::workspace::DebugPaneStatusText paused = microide::workspace::DebugPaneStatus(execution, true);
  Expect(microide::workspace::JoinHintSegments({paused.state, paused.reason, paused.location}) ==
             "Paused \xC2\xB7 breakpoint \xC2\xB7 main.cpp:9",
         "a paused session reads Paused, the adapter's reason, and where the top frame stopped");
  Expect(microide::workspace::DebugPaneStatus(execution, false).state == "Running",
         "a session resumed before its frames clear reads Running");

  execution.frames.clear();
  execution.stop_reason.clear();
  const microide::workspace::DebugPaneStatusText bare = microide::workspace::DebugPaneStatus(execution, true);
  Expect(bare.state == "Paused" && bare.reason.empty() && bare.location.empty(),
         "a stop with no reason and no frames is just Paused");
}

void TestDebugPaneRowAtPointLargeScrolledList() {
  const SDL_FRect content = MakeRect(0.0f, 30.0f, 240.0f, 800.0f);
  const float text_y = 38.0f;
  const float line_height = 16.0f;
  const int visible_rows = 48;
  const std::size_t line_count = 5000;
  for (const int scroll : {0, 1, 100, 2500, 4990}) {
    for (int band = 0; band < visible_rows; ++band) {
      const float y = text_y + static_cast<float>(band) * line_height + line_height * 0.5f;
      const DebugPaneRowHit hit = DebugPaneRowAtPoint(content, text_y, line_height, visible_rows,
                                                      scroll, line_count, 100.0f, y);
      const std::size_t absolute = static_cast<std::size_t>(scroll) + static_cast<std::size_t>(band);
      if (absolute < line_count) {
        Expect(hit.in_content && hit.row_index == static_cast<int>(absolute),
               "a visible band maps to its absolute row at any scroll depth");
      } else {
        Expect(hit.in_content && hit.row_index == -1,
               "a band beyond the last populated row resolves to no row");
      }
    }
  }
}

void TestGutterMarkersClearLineNumbers() {
  using microide::editor::BreakpointGutterMarkerRect;
  using microide::editor::ExecutionLineGutterMarkerRect;
  for (const float gutter_x : {0.0f, 40.0f, 123.5f}) {
    for (const float line_height : {12.0f, 16.0f, 24.0f, 40.0f}) {
      const float digits_left = gutter_x + microide::editor::kGutterLineNumberInset;
      const SDL_FRect bp = BreakpointGutterMarkerRect(gutter_x, 100.0f, 56.0f,
                                                      line_height);
      Expect(bp.x >= gutter_x + microide::editor::kGutterMarkerInset - 0.01f,
             "breakpoint dot starts within the marker strip");
      Expect(bp.x + bp.w <= digits_left + 0.01f,
             "breakpoint dot ends before the line-number digits");
      const SDL_FRect exec = ExecutionLineGutterMarkerRect(gutter_x, 100.0f,
                                                           56.0f, line_height);
      Expect(exec.x + exec.w <= digits_left + 0.01f,
             "execution arrow ends before the line-number digits");
    }
  }
}

void TestEveryBreakpointRowAClickActsOnIsActionable() {
  ProjectWorkspaceState state;
  Expect(state.function_breakpoint_store.Add("main"), "a function breakpoint");
  state.breakpoint_store.Set("/repo/main.cpp", 4, true);
  state.debug_breakpoints_panel.SetAdvertisedFilters("debugpy", {{.filter = "raised", .label = "Raised"}});
  state.debug_breakpoints_panel.Rebuild(state.breakpoint_store, state.function_breakpoint_store);
  const std::vector<DebugBreakpointRowView>& rows = state.debug_breakpoints_panel.Rows();
  std::array<int, 4> seen{};
  for (std::size_t row = 0; row < rows.size(); ++row) {
    ++seen[static_cast<std::size_t>(rows[row].kind)];
    Expect(workspace::DebugPaneRowIsActionable(state, DebugPaneMode::Breakpoints, row) ==
               (rows[row].kind != DebugBreakpointRowView::Kind::Header),
           "a click acts on every row but a heading: " + rows[row].display);
  }
  Expect(std::ranges::count(seen, 0) == 0, "every kind of row is in the list");
}

}

void RegisterDebugPaneTests(std::vector<TestCase>& tests) {
  AddTest(tests, "DebugPane/Registry", TestDebugPaneRegistry);
  AddTest(tests, "DebugPane/EveryBreakpointRowAClickActsOnIsActionable",
          TestEveryBreakpointRowAClickActsOnIsActionable);
  AddTest(tests, "DebugPane/ServiceShowAndToggle", TestDebugPaneServiceShowAndToggle);
  AddTest(tests, "DebugPane/ServiceOpenOnStop", TestDebugPaneServiceOpenOnStop);
  AddTest(tests, "DebugPane/ServiceClose", TestDebugPaneServiceClose);
  AddTest(tests, "DebugPane/ServiceCollapsesAndExpandsSections", TestDebugPaneServiceCollapsesAndExpandsSections);
  AddTest(tests, "DebugPane/SectionsStackWithTheCallStackBounded", TestDebugPaneSectionsStackWithTheCallStackBounded);
  AddTest(tests, "DebugPane/SectionsFillFallsToTheLastExpandedSection",
          TestDebugPaneSectionsFillFallsToTheLastExpandedSection);
  AddTest(tests, "DebugPane/SectionsKeepRoomForTheFillSection", TestDebugPaneSectionsKeepRoomForTheFillSection);
  AddTest(tests, "DebugPane/SectionsStayInsideAnyPane", TestDebugPaneSectionsStayInsideAnyPane);
  AddTest(tests, "DebugPane/SectionHitsNameTheSectionUnderThePoint", TestDebugPaneSectionHitsNameTheSectionUnderThePoint);
  AddTest(tests, "DebugPane/HeaderClickTogglesAndTheWheelScrollsTheSectionUnderThePointer",
          TestDebugPaneHeaderClickTogglesAndTheWheelScrollsTheSectionUnderThePointer);
  AddTest(tests, "DebugPane/HeaderHoldsTheStepButtonsAndTheStatusLine",
          TestDebugPaneHeaderHoldsTheStepButtonsAndTheStatusLine);
  AddTest(tests, "DebugPane/HeaderStaysInsideAnyPane", TestDebugPaneHeaderStaysInsideAnyPane);
  AddTest(tests, "DebugPane/StatusNamesWhyTheSessionPaused", TestDebugPaneStatusNamesWhyTheSessionPaused);
  AddTest(tests, "DebugPane/RowAtPointMapsCenters", TestDebugPaneRowAtPointMapsCenters);
  AddTest(tests, "DebugPane/RowAtPointTopBandIsRowZero", TestDebugPaneRowAtPointTopBandIsRowZero);
  AddTest(tests, "DebugPane/RowAtPointMisses", TestDebugPaneRowAtPointMisses);
  AddTest(tests, "DebugPane/RowAtPointHonorsScroll", TestDebugPaneRowAtPointHonorsScroll);
  AddTest(tests, "DebugPane/RowAtPointLargeScrolledList", TestDebugPaneRowAtPointLargeScrolledList);
  AddTest(tests, "DebugPane/ClickFrameNavigates", TestDebugPaneClickFrameNavigates);
  AddTest(tests, "DebugPane/ScrollbarDrags", TestDebugPaneScrollbarDrags);
  AddTest(tests, "DebugPane/RightClickOpensRowMenus", TestDebugPaneRightClickOpensRowMenus);
  AddTest(tests, "DebugPane/GutterMarkersClearLineNumbers", TestGutterMarkersClearLineNumbers);
}

}
