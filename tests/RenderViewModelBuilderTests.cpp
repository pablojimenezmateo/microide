#include "TestSupport.h"

#include "workspace/WindowTitleText.h"
#include "workspace/git/WorkspaceGitSidebarPresentation.h"
#include "workspace/SettingFlags.h"

#include "editor/BreakpointStore.h"
#include "editor/SingleLineEditor.h"
#include "editor/EditorViewModel.h"
#include "editor/EditorViewRenderer.h"
#include "editor/FoldingModel.h"
#include "editor/TextViewport.h"
#include "editor/WelcomeView.h"

#include <algorithm>
#include <cmath>
#include "render/DrawRecorder.h"
#include "render/PaintElement.h"
#include "render/Theme.h"
#include "render/TextRenderer.h"
#include "TestSupportSdl.h"
#include "support/SoftwareCanvas.h"
#include "workspace/debug/DebugViewModel.h"
#include "workspace/persistence/RecentsService.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "workspace/ToolbarTooltip.h"
#include "workspace/render/GitSidebarPaint.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/render/SidebarListPaint.h"
#include "workspace/render/SingleLineViewMetrics.h"
#include "util/StringUtil.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"
#include "workspace/services/SettingsViewService.h"
#include "workspace/state/ToolTab.h"
#include "workspace/services/StatusBarService.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/SidebarMetrics.h"
#include "workspace/UiMetrics.h"
#include "workspace/render/SidebarDockPaint.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/render/BottomPanelHeaderPaint.h"
#include "workspace/render/BottomPanelOutputPaint.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::ComputeLayout;
using microide::workspace::LayoutMode;
using microide::workspace::LayoutModeInputs;
using microide::workspace::RecentsService;
using microide::render::TextRenderer;
using microide::workspace::RenderViewModelBuilder;
using microide::workspace::SettingsOverlayRow;
using microide::workspace::SettingsViewService;
using microide::workspace::SettingsRowViewModel;
using microide::workspace::StatusBarService;
using microide::workspace::WorkspaceContext;

void TestBuilderConstructsAllSurfaceViewModels() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);

  const auto frame_vm = builder.BuildFrameSurface(layout);
  Expect(!frame_vm.compare_surface.has_value(),
         "BuildFrameSurface should not synthesize a compare surface for the default context");

  TextRenderer overlay_text_renderer;
  microide::workspace::OverlaySurfaceViewModel overlay_vm;
  builder.BuildOverlaySurfaceInto(overlay_vm, layout, layout.editor_area, overlay_text_renderer);
  Expect(!overlay_vm.visible, "default workspace context should not surface an overlay");

  const auto text_input_vm = builder.BuildTextInputSurface();
  Expect(text_input_vm.current_surface == microide::workspace::TextInputSurface::None,
         "default workspace context should report no active text-input surface");

  const auto sidebar_vm = builder.BuildSidebarSurface();
  Expect(sidebar_vm.project_state == &context.current_project_state,
         "BuildSidebarSurface should wire the project-state pointer for the render path");

  const auto bottom_vm = builder.BuildBottomPanelSurface();
  Expect(bottom_vm.height >= 0.0f,
         "BuildBottomPanelSurface should report a non-negative height");

  const auto hover_popup_vm = builder.BuildHoverPopup(false);
  Expect(!hover_popup_vm.has_active_target,
         "BuildHoverPopup should propagate active-target flag");

  const auto hover_targets_vm = builder.BuildHoverTargets();
  Expect(hover_targets_vm.diagnostics_store != nullptr,
         "BuildHoverTargets should reference the workspace diagnostics store");

  SettingsViewService settings_service;
  TextRenderer settings_text_renderer;
  const auto settings_vm =
      builder.BuildSettingsOverlay(layout, settings_service, settings_text_renderer);
  Expect(!settings_vm.visible,
         "BuildSettingsOverlay should report invisible when the service is closed");
}

void TestAQuickPicksEmptyStateNamesWhatItLists() {
  WorkspaceContext context;
  auto& pick = context.current_project_state.overlay.workflow.quick_pick;
  pick.title = "Select Language Mode";
  pick.noun = "languages";
  context.current_project_state.overlay.visible = true;
  context.current_project_state.overlay.mode = microide::workspace::OverlayMode::QuickPick;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f, LayoutModeInputs{}, true);
  microide::workspace::OverlaySurfaceViewModel vm;
  builder.BuildOverlaySurfaceInto(vm, layout, layout.overlay_anchor, text_renderer);
  Expect(vm.empty_label == "No matching languages",
         "a language picker with nothing matching says so, not \"" + std::string(vm.empty_label) + "\"");
}

void TestPickerChromeFitsANarrowOverlay() {
  WorkspaceContext context;
  auto& pick = context.current_project_state.overlay.workflow.quick_pick;
  pick.title = "Select a launch configuration for the debugger";
  context.current_project_state.overlay.visible = true;
  context.current_project_state.overlay.mode = microide::workspace::OverlayMode::QuickPick;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(800.0f, 600.0f, true, true, 280.0f, 160.0f, LayoutModeInputs{}, true);
  const SDL_FRect narrow_anchor{450.0f, 60.0f, 340.0f, 320.0f};
  microide::workspace::OverlaySurfaceViewModel vm;
  builder.BuildOverlaySurfaceInto(vm, layout, narrow_anchor, text_renderer);
  Expect(vm.visible, "the quick pick is up");
  const float left = vm.overlay_rect.x;
  const float right = vm.overlay_rect.x + vm.overlay_rect.w;
  const auto width = [&](std::string_view text) { return text_renderer.MeasureWidth(text); };
  Expect(vm.title.empty(), "a picker has no title row");
  Expect(!vm.query_placeholder.empty(), "the empty query names its mode");
  Expect(vm.query_field.x >= left && vm.query_field.x + vm.query_field.w <= right + 0.5f,
         "the query field sits inside the box");
  Expect(vm.query_field.x + width(vm.query_placeholder) <= vm.query_field.x + vm.query_field.w + 0.5f,
         "the placeholder fits its field: \"" + std::string(vm.query_placeholder) + "\"");
  Expect(!vm.empty_label.empty(), "the empty state still says something");
  Expect(left + 18.0f + width(vm.empty_label) <= right + 0.5f,
         "the empty-state line fits the box: \"" + std::string(vm.empty_label) + "\"");
}

void TestAPickersSummaryLineFitsItsBox() {
  for (const float anchor_width : {340.0f, 700.0f}) {
    WorkspaceContext context;
    auto& pick = context.current_project_state.overlay.workflow.quick_pick;
    pick.title = "Switch Worktree";
    pick.summary_line = "No working trees: not a git repository (and a longer reason than the box can hold)";
    context.current_project_state.overlay.visible = true;
    context.current_project_state.overlay.mode = microide::workspace::OverlayMode::QuickPick;
    RenderViewModelBuilder builder(context);
    TextRenderer text_renderer;
    const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f, LayoutModeInputs{}, true);
    const SDL_FRect anchor{300.0f, 60.0f, anchor_width, 320.0f};
    microide::workspace::OverlaySurfaceViewModel vm;
    builder.BuildOverlaySurfaceInto(vm, layout, anchor, text_renderer);
    Expect(vm.visible, "the quick pick is up");
    const float left = vm.overlay_rect.x;
    const float right = vm.overlay_rect.x + vm.overlay_rect.w;
    const float count_left = vm.count_rect.x;
    const float count_right = count_left + text_renderer.MeasureWidth(vm.count_text);
    Expect(!vm.count_text.empty(), "the reason still shows");
    Expect(count_left >= left && count_right <= right + 0.5f,
           "the count fits the box: \"" + std::string(vm.count_text) + "\" ends at " +
               std::to_string(count_right) + ", box to " + std::to_string(right));
    Expect(vm.query_field.x + vm.query_field.w <= count_left,
           "the count does not run under the query: \"" + std::string(vm.count_text) + "\"");
    Expect(std::fabs(vm.count_rect.y - vm.query_field.y) < microide::workspace::ui::kHeaderHeight,
           "the count shares the query's header row");
  }
}

void TestBuildOverlaySurfaceOwnsPickerRowsAndChrome() {
  WorkspaceContext context;
  auto& palette = context.current_project_state.overlay.workflow.command_palette;
  palette.items.push_back(microide::workspace::CommandPaletteItem{
      .primary_label = "Open File",
      .secondary_label = "Ctrl+O",
      .search_text = "open file ctrl+o",
  });
  palette.items.push_back(microide::workspace::CommandPaletteItem{
      .primary_label = "Save All",
      .secondary_label = {},
      .search_text = "save all",
  });
  palette.matches = {0, 1};
  palette.selected_index = 1;
  palette.summary_line = "2 of 2";
  context.current_project_state.overlay.visible = true;
  context.current_project_state.overlay.mode = microide::workspace::OverlayMode::CommandPalette;

  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  microide::workspace::OverlaySurfaceViewModel vm;
  builder.BuildOverlaySurfaceInto(vm, layout, layout.editor_area, text_renderer);

  Expect(vm.visible, "overlay VM should be visible");
  Expect(vm.title.empty(), "a picker has no title row");
  Expect(vm.has_query_field &&
             vm.query_surface == microide::workspace::TextInputSurface::CommandPalette,
         "palette VM should carry its query surface");
  Expect(vm.query_display_text.empty(), "an empty query prints no prefix of its own");
  Expect(vm.query_placeholder.starts_with("Run a command") &&
             vm.query_placeholder.find("Esc") != std::string_view::npos,
         "the placeholder names the mode and its keys, got \"" + std::string(vm.query_placeholder) + "\"");
  Expect(vm.count_text == "2 of 2", "the header shows the state-owned count");
  Expect(vm.total_rows == 2 && vm.rows.size() == 2, "both matches fit the visible window");
  Expect(vm.selected_row == 1, "selected row index should be forwarded");
  Expect(vm.rows[0].primary == "Open File" && vm.rows[1].primary == "Save All",
         "row primaries should be prebuilt");
  Expect(vm.rows[0].primary.data() == palette.items[0].primary_label.data(),
         "a fitting primary label should be a zero-copy view into state");
  Expect(vm.rows[0].secondary == "Ctrl+O" && vm.rows[0].secondary_width > 0.0f,
         "the accelerator column should be prebuilt with its measured width");
  Expect(vm.rows[1].secondary.empty() && vm.rows[1].secondary_width == 0.0f,
         "a row without an accelerator has no secondary column");

  context.current_project_state.overlay.scroll_row = 10000;
  builder.BuildOverlaySurfaceInto(vm, layout, layout.editor_area, text_renderer);
  Expect(vm.scroll_row == vm.list_layout.max_scroll,
         "an out-of-range stored scroll row should be clamped by the builder");
}

void TestBuildOverlaySurfaceBoundsALongSecondaryColumnToTheRow() {
  WorkspaceContext context;
  auto& palette = context.current_project_state.overlay.workflow.command_palette;
  palette.items.push_back(microide::workspace::CommandPaletteItem{
      .primary_label = "Open File",
      .secondary_label = std::string(400, 'x'),
      .search_text = "open file",
  });
  palette.matches = {0};
  context.current_project_state.overlay.visible = true;
  context.current_project_state.overlay.mode = microide::workspace::OverlayMode::CommandPalette;

  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  microide::workspace::OverlaySurfaceViewModel vm;
  builder.BuildOverlaySurfaceInto(vm, layout, layout.editor_area, text_renderer);

  Expect(vm.rows.size() == 1, "the one match is visible");
  const auto& row = vm.rows[0];
  Expect(row.primary == "Open File", "the label keeps its full text beside a long detail");
  Expect(row.secondary.size() < 400 && !row.secondary.empty(),
         "a detail wider than its share of the row is truncated, not dropped");
  Expect(row.secondary_width <= vm.list_layout.row_width - (10.0f + 9 * 8.0f),
         "the detail column starts right of the label, inside the row");
  Expect(text_renderer.MeasureWidth(row.secondary) + workspace::ui::kGapL <= row.secondary_width,
         "the truncated detail fits the column it is drawn in");
}

void TestBuildOverlaySurfaceComposesCompletion() {
  WorkspaceContext context;
  context.current_project_state.overlay.visible = true;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  microide::workspace::OverlaySurfaceViewModel vm;

  auto& completion = context.current_project_state.overlay.workflow.completion;
  completion.items.push_back(microide::workspace::CompletionSessionItem{
      .label = " push_back(const T &value)",
      .detail = "void",
      .documentation = "Adds an element to the end. Reallocates when full.\nSee also emplace_back.",
      .kind = microide::workspace::CompletionKind::Method,
  });
  completion.items.push_back(microide::workspace::CompletionSessionItem{.label = "pbuf"});
  completion.visible = {0, 1};
  completion.query = "pb";
  context.current_project_state.overlay.mode = microide::workspace::OverlayMode::Completion;
  builder.BuildOverlaySurfaceInto(vm, layout, layout.editor_area, text_renderer);
  Expect(vm.caret_anchored, "completion popup renders caret-anchored");
  Expect(vm.rows.size() == 2, "two items show two rows");
  if (vm.rows.size() != 2) {
    return;
  }
  Expect(vm.rows[0].kind == "m" && vm.rows[1].kind == "\u00b7",
         "a method reads m, an item with no kind a middle dot");
  Expect(vm.rows[0].primary == "push_back", "the label drops its parameter list");
  Expect(vm.rows[0].secondary == "void", "the detail is the right-aligned column");
  Expect(vm.rows[0].matches.size() == 2 && vm.rows[0].matches[0].start == 0 &&
             vm.rows[0].matches[0].length == 1 && vm.rows[0].matches[1].start == 5 &&
             vm.rows[0].matches[1].length == 1,
         "the marks are the characters the completion matcher scored: p and the b of back");
  Expect(vm.footer == "push_back(const T &value) \u00b7 Adds an element to the end.",
         "the footer is the selected item's signature and its first doc sentence, got " + std::string(vm.footer));
  Expect(vm.kind_width > 0.0f && vm.footer_rect.h > 0.0f, "with a kind column and a footer row");
  Expect(vm.footer_rect.y >= vm.list_layout.list_rect.y + vm.list_layout.list_rect.h,
         "and the footer sits below the list");
  Expect(vm.error_line.empty(), "a completion popup carries no error line: an empty answer opens nothing");
}

void TestCodeActionsHaveNoTitleRow() {
  WorkspaceContext context;
  context.current_project_state.overlay.visible = true;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  microide::workspace::OverlaySurfaceViewModel vm;
  auto& actions = context.current_project_state.overlay.workflow.code_actions;
  actions.items.resize(2);
  actions.items[0].title = "Add include <cstdio>";
  actions.items[1].title = "Fix spelling to 'printf'";
  context.current_project_state.overlay.mode = microide::workspace::OverlayMode::CodeActions;
  builder.BuildOverlaySurfaceInto(vm, layout, layout.editor_area, text_renderer);
  Expect(vm.caret_anchored, "the code-action list is a caret popup");
  Expect(vm.title.empty(), "with no Code Actions heading");
  Expect(vm.rows.size() == 2 && vm.rows[0].primary == "Add include <cstdio>",
         "two actions show exactly two rows");
  Expect(microide::workspace::OverlayListStartOffset(microide::workspace::OverlayMode::CodeActions) ==
             microide::workspace::OverlayListStartOffset(microide::workspace::OverlayMode::Completion),
         "and its list starts where completion's does, with no title row above it");
}

void TestBuildOverlaySurfaceFindWidgetSubmodel() {
  WorkspaceContext context;
  auto& buffer_search = context.current_project_state.overlay.workflow.buffer_search;
  buffer_search.query.SetText("needle");
  buffer_search.regex = true;
  buffer_search.whole_word = true;
  buffer_search.matches.push_back(microide::editor::SelectionRange{});
  buffer_search.matches.push_back(microide::editor::SelectionRange{});
  buffer_search.selected_index = 1;
  context.current_project_state.overlay.visible = true;
  context.current_project_state.overlay.mode = microide::workspace::OverlayMode::BufferReplace;

  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  microide::workspace::OverlaySurfaceViewModel vm;
  builder.BuildOverlaySurfaceInto(vm, layout, layout.editor_area, text_renderer);

  const auto& fw = vm.find_widget;
  Expect(fw.replace_mode, "BufferReplace builds the replace-mode widget");
  Expect(fw.toggles[0].label == "Aa" && !fw.toggles[0].active,
         "the in-file widget's first toggle should be match case");
  Expect(fw.toggles[1].label == "ab" && fw.toggles[1].active,
         "the in-file widget's second toggle should be whole word");
  Expect(fw.toggles[2].label == ".*" && fw.toggles[2].active,
         "the in-file widget's third toggle should be regex mode");
  Expect(fw.fw.toggle_count == microide::workspace::kBufferFindToggleCount,
         "the in-file widget should lay out one slot per toggle");
  Expect(fw.has_matches && fw.has_query, "widget flags should be forwarded");
  Expect(fw.count_text == "2 of 2", "the counter reads N of M");
  Expect(fw.search_display_text == "needle",
         "the unfocused search field shows the raw query (zero-copy view)");
  Expect(fw.search_display_text.data() == buffer_search.query.text().data(),
         "the unfocused field text must be a view into state, not a copy");
  Expect(fw.fw.widget.w > 0.0f, "the widget geometry should be computed in the builder");
}

void TestBuildDebugPaneSurfaceWiresEverySectionModel() {
  WorkspaceContext context;
  context.current_project_state.debug_pane.visible = true;
  context.current_project_state.debug_pane.mode = microide::workspace::DebugPaneMode::Variables;
  RenderViewModelBuilder builder(context);
  const auto vm = builder.BuildDebugPaneSurface();
  Expect(vm.execution == &context.current_project_state.debug_execution &&
             vm.variables == &context.current_project_state.debug_variables &&
             vm.watch == &context.current_project_state.debug_watch &&
             vm.breakpoints == &context.current_project_state.debug_breakpoints_panel,
         "the stacked sections paint together, so every section's model is wired");
  Expect(vm.mode == microide::workspace::DebugPaneMode::Variables, "the focused section is carried as the mode");
}

void TestBuildSidebarSurfaceFallbacksAreViewsIntoStableStorage() {
  static_assert(std::is_same_v<decltype(microide::workspace::SidebarSurfaceViewModel::
                                            query_fallback_text),
                                std::string_view>,
                "SidebarSurfaceViewModel::query_fallback_text must be std::string_view");
  static_assert(std::is_same_v<decltype(microide::workspace::SidebarSurfaceViewModel::
                                            replace_fallback_text),
                                std::string_view>,
                "SidebarSurfaceViewModel::replace_fallback_text must be std::string_view");

  WorkspaceContext context;
  RenderViewModelBuilder builder(context);

  const auto first = builder.BuildSidebarSurface();
  const auto second = builder.BuildSidebarSurface();
  Expect(first.query_fallback_text == "Search in project",
         "empty query should fall back to the default placeholder");
  Expect(first.replace_fallback_text == "Replace in project",
         "empty replace should fall back to the default placeholder");
  Expect(first.query_fallback_text.data() == second.query_fallback_text.data(),
         "back-to-back BuildSidebarSurface calls must reuse the same fallback storage "
         "(no per-call std::string allocation)");
  Expect(first.replace_fallback_text.data() == second.replace_fallback_text.data(),
         "back-to-back BuildSidebarSurface calls must reuse the same fallback storage "
         "for the replace placeholder");

  static_assert(std::is_same_v<decltype(microide::workspace::OverlaySurfaceViewModel::
                                            buffer_search_query_text),
                                std::string_view>,
                "OverlaySurfaceViewModel::buffer_search_query_text must be std::string_view");
}

void TestTheFramesGitSidebarIsNotChangedByAMidFrameRebuild() {
  WorkspaceContext context;
  auto& state = context.current_project_state;
  state.sidebar.view_id = "git";
  state.sidebar.visible = true;
  state.sidebar.git.repo_available = true;
  state.sidebar.git.snapshot_stale = true;
  state.sidebar.git.refreshing = false;
  microide::workspace::ResetGitSidebarPresentationCacheForTesting();
  RenderViewModelBuilder builder(context);
  const auto frame = builder.BuildSidebarSurface();
  Expect(frame.git_sidebar != nullptr, "the git sidebar is built");
  if (frame.git_sidebar == nullptr) {
    return;
  }
  const std::vector<std::string> painted = frame.git_sidebar->summary_lines;
  Expect(!painted.empty(), "the stale snapshot shows its banner (the case under test)");
  state.sidebar.git.refreshing = true;
  const auto& rebuilt = microide::workspace::CachedGitSidebarPresentation(state.sidebar.git, state.root);
  Expect(rebuilt.view_model.summary_lines != painted, "the rebuild sees the new state");
  Expect(frame.git_sidebar->summary_lines == painted,
         "the frame still paints the git snapshot it was prepared with");
}

void TestProjectSearchSidebarStatusFitsSidebarWidth() {
  using microide::workspace::ProjectSearchEditField;
  using microide::workspace::kWorkspaceDefaultSidebarWidth;

  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  context.current_project_state.sidebar.view_id = "search";
  auto& search = context.current_project_state.overlay.workflow.project_search;

  constexpr float kSidebarInset = 10.0f;
  const float text_width = kWorkspaceDefaultSidebarWidth - kSidebarInset * 2.0f;

  const auto status_for = [&]() {
    return builder.BuildSidebarSurface().project_search_status_text;
  };
  const auto expect_fits = [&](std::string_view what) {
    const std::string_view status = status_for();
    Expect(text_renderer.MeasureWidth(status) <= text_width,
           what.data());
    Expect(status.find(" rerun") == std::string_view::npos &&
               status.find("count all") == std::string_view::npos &&
               status.find("replace all") == std::string_view::npos,
           "the search status line must not carry the key cheat-sheet any more");
  };

  expect_fits("the idle search status must fit the default sidebar width");

  search.query.SetText("task");
  search.results.assign(26, microide::project::ProjectSearchResult{});
  expect_fits("a match-count status must fit the default sidebar width");

  search.truncated = true;
  search.total_matches = 4096;
  expect_fits("a capped-result status must fit the default sidebar width");

  search.truncated = false;
  search.results.clear();
  expect_fits("a no-matches status must fit the default sidebar width");

  search.editing = true;
  search.edit_field = ProjectSearchEditField::Query;
  expect_fits("the editing hint must fit the default sidebar width");
  search.edit_field = ProjectSearchEditField::Replace;
  expect_fits("the replace-editing hint must fit the default sidebar width");

  search.editing = false;
  search.error = "regex compile failed at offset 12";
  expect_fits("a search-error status must fit the default sidebar width");
}

void TestWrappedPlaceholderWrapsInsteadOfTruncating() {
  using microide::workspace::detail::ForEachWrappedLabelLine;

  TextRenderer text_renderer;
  constexpr std::string_view kHint = "No breakpoints — click the editor gutter to add one.";
  const float rail_width = 268.0f;

  std::vector<std::string> lines;
  const auto collect = [&](std::size_t, std::string_view line) { lines.emplace_back(line); };

  const std::size_t count =
      ForEachWrappedLabelLine(text_renderer, kHint, rail_width, 3, collect);
  Expect(count == lines.size(), "the emit count should match the lines emitted");
  Expect(lines.size() > 1, "a hint wider than the rail should wrap rather than truncate");
  for (const std::string& line : lines) {
    Expect(text_renderer.MeasureWidth(line) <= rail_width,
           "every wrapped line must fit the rail width");
  }
  Expect(lines.back().find("add one.") != std::string::npos,
         "wrapping must keep the tail of the hint that says what to do");

  Expect(ForEachWrappedLabelLine(text_renderer, "", rail_width, 3, collect) == 0,
         "empty text emits no lines");
  Expect(ForEachWrappedLabelLine(text_renderer, kHint, 0.0f, 3, collect) == 0,
         "a zero-width rail emits no lines");
  Expect(ForEachWrappedLabelLine(text_renderer, kHint, rail_width, 0, collect) == 0,
         "a zero line budget emits no lines");

  lines.clear();
  Expect(ForEachWrappedLabelLine(text_renderer, kHint, rail_width, 1, collect) == 1,
         "a one-line budget emits exactly one line");
  Expect(text_renderer.MeasureWidth(lines.front()) <= rail_width,
         "the single line must still fit the rail width");
}

void TestAWrappedLineHoldingOneLongWordStaysInItsBox() {
  using microide::workspace::detail::ForEachWrappedLabelLine;

  TextRenderer text_renderer;
  std::string unbroken = "@@";
  for (int index = 0; index < 60; ++index) {
    unbroken += "\xe4\xbd\xa0\xe5\xa5\xbd";
  }
  const std::string text = "Discard the selected hunk? " + unbroken + " taskflow is a tiny scheduler";
  const float box_width = 300.0f;

  std::vector<std::string> lines;
  ForEachWrappedLabelLine(text_renderer, text, box_width, 6,
                          [&](std::size_t, std::string_view line) { lines.emplace_back(line); });
  Expect(lines.size() >= 3, "the text wraps over several lines");
  for (const std::string& line : lines) {
    Expect(text_renderer.MeasureWidth(line) <= box_width,
           "a line that is one word wider than the box is cut to it, not drawn across the window: " +
               std::to_string(text_renderer.MeasureWidth(line)) + " px in a box of 300");
  }
  Expect(lines.back().find("scheduler") != std::string::npos, "and the words after it still follow");
}

void TestBuilderStatusBarSurfacesTooltipFromService() {
  WorkspaceContext context;
  StatusBarService service;
  microide::workspace::StatusBarSegmentValue branch{
      .text = "main, uncommitted changes",
      .tooltip = "Open Changes",
      .command = "sidebar-show",
      .command_arg = "git",
      .visible = true,
      .dirty = true,
      .run_count = 1,
  };
  branch.runs[0] = {.glyph = microide::workspace::StatusGlyph::Branch, .text = "main"};
  service.SetSegment(microide::workspace::StatusBarSegmentId::Branch, std::move(branch));
  service.SetSegment(microide::workspace::StatusBarSegmentId::LineColumn,
                     microide::workspace::StatusBarSegmentValue{.text = "Ln 1, Col 1", .visible = true});

  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  const auto vm = RenderViewModelBuilder(context).BuildStatusBar(layout, service);

  Expect(vm.visible, "status bar VM should be visible when layout reserves the strip");
  Expect(vm.left_segments.size() == 1, "status bar VM should expose the branch segment on the left");
  const auto& segment = vm.left_segments.front();
  Expect(segment.text == "main, uncommitted changes", "the label keeps the dirty state for the ui query");
  Expect(segment.tooltip == "Open Changes",
         "status bar VM should forward the segment tooltip so the render path can paint it");
  Expect(segment.clickable, "a segment carrying a command should report itself clickable");
  Expect(segment.command == "sidebar-show" && segment.command_arg == "git",
         "status bar VM should forward the command so the click handler has one source");
  Expect(segment.runs.size() == 1 && segment.runs[0].glyph == microide::workspace::StatusGlyph::Branch &&
             segment.runs[0].text == "main" && segment.dirty,
         "the branch paints its glyph, its name and a dirty dot, not its label");
  Expect(vm.right_segments.size() == 1 && vm.right_segments[0].runs.size() == 1 &&
             vm.right_segments[0].runs[0].glyph == microide::workspace::StatusGlyph::None &&
             vm.right_segments[0].runs[0].text == "Ln 1, Col 1",
         "a segment without runs paints its text as one plain run");
}

void TestBuilderMarksExecutionLineOnlyForMatchingFile() {
  WorkspaceContext ctx;
  RenderViewModelBuilder builder(ctx);

  microide::editor::TextViewport viewport;
  viewport.LoadContent("line0\nline1\nline2\nline3\n", "/proj/main.py");
  viewport.SetViewportSize(8, 80);

  microide::workspace::DebugExecutionView exec;
  exec.stopped = true;
  exec.thread_id = 1;
  microide::workspace::DebugStackFrameView frame;
  frame.SetSource("/proj/main.py");
  frame.line = 2;
  exec.frames.push_back(frame);

  microide::editor::EditorViewModel vm;
  builder.BuildEditorViewModelInto(vm, viewport, 8, nullptr,
                                   false,
                                   false,
                                   false, 3,
                                   false,
                                   true, nullptr, &exec);
  Expect(vm.execution_line_index.has_value() && *vm.execution_line_index == 2,
         "execution line should be marked on the focused frame's line for the matching file");

  builder.BuildEditorViewModelInto(vm, viewport, 8, nullptr, false, false, false, 3, false,
                                   false, nullptr, &exec);
  Expect(!vm.execution_line_index.has_value(),
         "execution line should not be marked when the debugger is disabled");

  exec.frames[0].SetSource("/proj/other.py");
  builder.BuildEditorViewModelInto(vm, viewport, 8, nullptr, false, false, false, 3, false,
                                   true, nullptr, &exec);
  Expect(!vm.execution_line_index.has_value(),
         "execution line should not be marked when the focused frame is in another file");
}

std::vector<microide::editor::OccurrenceRange> OccurrencesOf(const RenderViewModelBuilder& builder,
                                                             const microide::editor::TextViewport& viewport,
                                                             std::size_t visible_rows) {
  const auto vm = builder.BuildEditorViewModel(viewport, visible_rows, viewport.folding_model(), true, true);
  return {vm.occurrence_ranges.begin(), vm.occurrence_ranges.end()};
}

void TestBuilderOccurrencesFollowTheCaretToAnotherOne() {
  WorkspaceContext ctx;
  RenderViewModelBuilder builder(ctx);
  microide::editor::TextViewport viewport;
  viewport.LoadContent("value\nvalue\n", "/proj/caret.txt");
  viewport.SetViewportSize(8, 80);
  for (const std::size_t line : {std::size_t{0}, std::size_t{1}}) {
    viewport.MoveCursorTo(line, 2);
    for (const microide::editor::OccurrenceRange& range : OccurrencesOf(builder, viewport, 8)) {
      Expect(range.is_primary_seed == (range.line_index == line),
             "the occurrence under the caret, and no other, is marked as its own, line " + std::to_string(line));
    }
  }
}

void TestBuilderOccurrencesFollowAFold() {
  WorkspaceContext ctx;
  RenderViewModelBuilder builder(ctx);
  const std::vector<std::string> lines = {"value() {", "  a", "  b", "  c", "}", "value()"};
  microide::editor::FoldingModel::ComputeOptions options;
  options.bracket_pairs = {{'{', '}'}};
  options.use_indent_source = false;
  microide::editor::FoldingModel model;
  Expect(model.Compute(lines, options), "the block can be folded");
  microide::editor::TextViewport viewport;
  viewport.LoadContent("value() {\n  a\n  b\n  c\n}\nvalue()", "/proj/fold.txt");
  viewport.SetFoldingModel(&model);
  viewport.SetViewportSize(3, 80);
  viewport.MoveCursorTo(0, 2);
  Expect(OccurrencesOf(builder, viewport, 3).size() == 1, "the second `value` is below the pane");
  Expect(model.ToggleFold(0), "the block folds");
  Expect(OccurrencesOf(builder, viewport, 3).size() == 2, "a `value` a fold brings into view is highlighted");
}

void TestBuilderStickyLinesFollowAnotherDocument() {
  WorkspaceContext ctx;
  RenderViewModelBuilder builder(ctx);
  microide::editor::FoldingModel::ComputeOptions options;
  options.bracket_pairs = {{'{', '}'}};
  options.use_indent_source = false;
  microide::editor::TextViewport viewport;
  const auto sticky_line = [&](const std::vector<std::string>& lines) {
    microide::editor::FoldingModel model;
    Expect(model.Compute(lines, options), "the block can be folded");
    std::string text;
    for (const std::string& line : lines) {
      text += line + "\n";
    }
    viewport.LoadContent(text, "/proj/sticky.txt");
    viewport.SetViewportSize(2, 80);
    viewport.SetScrollLine(3);
    const auto vm = builder.BuildEditorViewModel(viewport, 2, &model, false, false, true, 3);
    return vm.sticky_lines.empty() ? lines.size() : vm.sticky_lines.front();
  };
  Expect(sticky_line({"a {", "  b", "  c", "  d", "  e", "  f", "  g", "}"}) == 0, "the first text's block starts at line 0");
  Expect(sticky_line({"a", "b {", "  c", "  d", "  e", "  f", "  g", "}"}) == 1,
         "the reloaded text's block starts at line 1");
}

void TestBuilderOccurrencesFollowAReloadedDocument() {
  WorkspaceContext ctx;
  RenderViewModelBuilder builder(ctx);
  microide::editor::TextViewport viewport;
  viewport.LoadContent("value value value\n", "/proj/reload.txt");
  viewport.SetViewportSize(8, 80);
  viewport.MoveCursorTo(0, 2);
  const auto build = [&](microide::editor::EditorViewModel& vm) {
    builder.BuildEditorViewModelInto(vm, viewport, 8, nullptr,
                                     true,
                                     true,
                                     false, 3,
                                     false);
  };
  microide::editor::EditorViewModel before;
  build(before);
  Expect(before.occurrence_ranges.size() == 3, "three `value`s are highlighted");
  const std::uint64_t revision = viewport.content_revision();
  auto& semantic = ctx.current_project_state.semantic_occurrences;
  semantic.path = viewport.path();
  semantic.document = viewport.document_identity();
  semantic.content_revision = revision;
  semantic.ranges = {microide::editor::OccurrenceRange{.line_index = 0, .start_column = 0, .end_column = 5}};
  microide::editor::TextViewport reloaded;
  reloaded.LoadContent("other other value\n", "/proj/reload.txt");
  viewport = reloaded;
  viewport.SetViewportSize(8, 80);
  viewport.MoveCursorTo(0, 2);
  microide::editor::EditorViewModel after;
  build(after);
  Expect(after.occurrence_ranges.size() == 2,
         "the reloaded text's two `other`s are highlighted -- not the old text's server set, nor its "
         "word scan -- got " +
             std::to_string(after.occurrence_ranges.size()));
}

void TestBuilderPrefersSemanticOccurrencesOverWordScan() {
  WorkspaceContext ctx;
  RenderViewModelBuilder builder(ctx);

  microide::editor::TextViewport viewport;
  viewport.LoadContent("value = 1\nother = value\nvalue = 2\n", "/proj/main.py");
  viewport.SetViewportSize(8, 80);
  viewport.MoveCursorTo(0, 2);

  const auto build = [&](microide::editor::EditorViewModel& vm) {
    builder.BuildEditorViewModelInto(vm, viewport, 8, nullptr,
                                     true,
                                     true,
                                     false, 3,
                                     false);
  };

  microide::editor::EditorViewModel textual;
  build(textual);
  Expect(textual.occurrence_ranges.size() == 3,
         "the word scan paints all three spellings of `value`");

  auto& semantic = ctx.current_project_state.semantic_occurrences;
  semantic.path = viewport.path();
  semantic.content_revision = viewport.content_revision();
  semantic.document = viewport.document_identity();
  semantic.ranges = {
      microide::editor::OccurrenceRange{.line_index = 0,
                                        .start_column = 0,
                                        .end_column = 5,
                                        .is_primary_seed = true,
                                        .kind = microide::editor::OccurrenceKind::Write},
      microide::editor::OccurrenceRange{.line_index = 1,
                                        .start_column = 8,
                                        .end_column = 13,
                                        .kind = microide::editor::OccurrenceKind::Read},
  };

  microide::editor::EditorViewModel vm;
  build(vm);
  Expect(vm.occurrence_ranges.size() == 2,
         "the semantic set replaces the word scan rather than merging with it");
  Expect(vm.occurrence_ranges[0].kind == microide::editor::OccurrenceKind::Write &&
             vm.occurrence_ranges[1].kind == microide::editor::OccurrenceKind::Read,
         "read/write kinds survive into the view model");

  viewport.MoveCursorTo(1, 2);
  microide::editor::EditorViewModel off_symbol;
  build(off_symbol);
  Expect(off_symbol.occurrence_ranges.size() != 2 || off_symbol.occurrence_ranges.empty() ||
             off_symbol.occurrence_ranges[0].line_index != 0 ||
             off_symbol.occurrence_ranges[0].end_column != 5,
         "a caret outside every semantic range falls back off the stale set");

  viewport.MoveCursorTo(0, 2);
  viewport.InsertText("x");
  viewport.MoveCursorTo(0, 2);
  microide::editor::EditorViewModel after_edit;
  build(after_edit);
  Expect(ctx.current_project_state.semantic_occurrences.content_revision !=
             viewport.content_revision(),
         "the edit moved the buffer past the stored set's revision");
  for (const auto& range : after_edit.occurrence_ranges) {
    Expect(range.kind == microide::editor::OccurrenceKind::Text,
           "after an edit the ranges come from the word scan, which only emits Text");
  }
}

void TestBuilderInsetGapsEmptyWithoutPluginPresentation() {
  WorkspaceContext ctx;
  RenderViewModelBuilder builder(ctx);

  microide::editor::TextViewport viewport;
  viewport.LoadContent("line0\nline1\nline2\nline3\n", "/proj/main.py");
  viewport.SetViewportSize(8, 80);

  const editor::InsetGapFeatureFlags all_on{
      .inline_surfaces = true, .code_lens_above = true, .ghost_text = true};
  microide::editor::EditorViewModel vm;
  builder.BuildEditorViewModelInto(vm, viewport, 8, nullptr, false, false, false, 3, false,
                                   false, nullptr, nullptr, all_on,
                                   16.0f);

  Expect(ctx.current_project_state.plugin_presentation_if_present() == nullptr,
         "the default workspace context allocates no plugin presentation bundle");
  Expect(vm.row_gaps.empty(),
         "no plugin presentation => no inline-inset row gaps regardless of feature flags");
  Expect(vm.row_gap_contents.empty(),
         "no plugin presentation => no row-gap contents regardless of feature flags");
  Expect(!vm.ghost_text_tail.has_value(),
         "no plugin presentation => no ghost-text tail regardless of feature flags");
}

void TestBuilderMarksConditionalAndLogpointGutterDots() {
  WorkspaceContext ctx;
  RenderViewModelBuilder builder(ctx);

  microide::editor::TextViewport viewport;
  viewport.LoadContent("line0\nline1\nline2\nline3\n", "/proj/main.py");
  viewport.SetViewportSize(8, 80);

  microide::editor::BreakpointStore store;
  const std::filesystem::path path("/proj/main.py");
  store.Set(path, 0);
  store.SetCondition(path, 1, "x > 0");
  store.SetHitCondition(path, 2, ">5");
  store.SetLogMessage(path, 3, "hit {x}");

  microide::editor::EditorViewModel vm;
  builder.BuildEditorViewModelInto(vm, viewport, 8, nullptr, false, false, false, 3, false,
                                   true, &store, nullptr);
  Expect(vm.breakpoint_gutter_marks.size() == 4,
         "all four breakpoints should surface gutter marks for the matching file");

  const auto mark_for = [&](std::size_t line) -> const microide::editor::BreakpointGutterMark* {
    for (const auto& mark : vm.breakpoint_gutter_marks) {
      if (mark.line_index == line) {
        return &mark;
      }
    }
    return nullptr;
  };
  const auto* plain = mark_for(0);
  const auto* conditional = mark_for(1);
  const auto* hit = mark_for(2);
  const auto* logpoint = mark_for(3);
  Expect(plain != nullptr && !plain->has_condition && !plain->is_logpoint,
         "a plain breakpoint carries neither the conditional nor the logpoint flag");
  Expect(conditional != nullptr && conditional->has_condition && !conditional->is_logpoint,
         "a condition makes the mark read as conditional, not a logpoint");
  Expect(hit != nullptr && hit->has_condition && !hit->is_logpoint,
         "a hit-count condition also reads as conditional");
  Expect(logpoint != nullptr && logpoint->is_logpoint,
         "a log message makes the mark read as a logpoint");
}

void TestBuilderWelcomeViewIsRegistrySourcedWithRecents() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);

  TemporaryDirectory temp;
  std::filesystem::create_directories(temp.path() / "alpha");
  std::filesystem::create_directories(temp.path() / "beta");
  const std::filesystem::path alpha = temp.path() / "alpha";
  const std::filesystem::path beta_slash = (temp.path() / "beta").string() + "/";
  RecentsService recents;
  recents.RecordProjectOpen(project::ProjectId::ForLocal(beta_slash));
  recents.RecordProjectOpen(project::ProjectId::ForLocal(alpha));
  const std::vector<microide::workspace::ResolvedKeybinding> bindings =
      microide::workspace::ResolveKeybindings(std::vector<plugin::PluginHost::ContributedKeybinding>{});
  const editor::WelcomeViewModel vm =
      builder.BuildWelcomeView(microide::workspace::WelcomeInputs{.recents = recents, .bindings = bindings});

  Expect(vm.kind == editor::WelcomeKind::NoProject, "no open project => NoProject variant");
  Expect(vm.start_links.size() == 3 && vm.start_links[0].label == "Open Folder…" &&
             vm.start_links[1].label == "Open Folder on Host…",
         "the cold-start page offers a host folder beside Open Folder");
  Expect(vm.recents.size() == 2, "every existing recent project should be surfaced");
  Expect(vm.recents[0].name == "alpha" && vm.recents[0].path == alpha,
         "recent name should be the folder name and path should be preserved");
  Expect(vm.recents[1].name == "beta",
         "a trailing slash should still yield the folder name");

  const std::string palette = microide::workspace::ActionChord(microide::workspace::ActionId::OpenCommandPalette, bindings);
  Expect(!palette.empty(), "the command palette is bound");
  Expect(!vm.start_links[0].chord.empty() && vm.start_links[1].chord.empty(),
         "a bound link shows its chord; Open Folder on Host…, bound to nothing, shows none");
  Expect(std::any_of(vm.start_links.begin(), vm.start_links.end(),
                     [&](const editor::WelcomeLink& link) {
                       return link.chord == palette &&
                              link.action ==
                                  static_cast<std::uint32_t>(microide::workspace::ActionId::OpenCommandPalette);
                     }),
         "each START link carries its action's registry chord (no drift)");
}

void TestBuilderWelcomeViewPrunesMissingRecents() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);

  TemporaryDirectory temp;
  std::filesystem::create_directories(temp.path() / "present");
  const std::filesystem::path present = temp.path() / "present";
  const std::filesystem::path missing = temp.path() / "deleted-temp-project";

  RecentsService recents;
  recents.RecordProjectOpen(project::ProjectId::ForLocal(present));
  recents.RecordProjectOpen(project::ProjectId::ForLocal(missing));
  const editor::WelcomeViewModel vm = builder.BuildWelcomeView(microide::workspace::WelcomeInputs{.recents = recents});

  Expect(vm.recents.size() == 1, "non-existent recent roots should be pruned");
  Expect(vm.recents[0].path == present,
         "the surviving recent should be the one that still exists on disk");
}

void TestBuilderWelcomeViewIsMemoized() {
  TemporaryDirectory temp;
  const std::filesystem::path first = temp.path() / "first";
  const std::filesystem::path second = temp.path() / "second";
  std::filesystem::create_directories(first);
  std::filesystem::create_directories(second);

  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  RenderViewModelBuilder::ResetWelcomeViewCacheForTesting();

  RecentsService recents;
  recents.RecordProjectOpen(project::ProjectId::ForLocal(first));
  const editor::WelcomeViewModel& a = builder.BuildWelcomeView(microide::workspace::WelcomeInputs{.recents = recents});
  Expect(RenderViewModelBuilder::WelcomeViewCacheMissesForTesting() == 1,
         "the first build should miss");
  Expect(a.recents.size() == 1, "the first build should list the one recorded project");

  const editor::WelcomeViewModel& b = builder.BuildWelcomeView(microide::workspace::WelcomeInputs{.recents = recents});
  Expect(RenderViewModelBuilder::WelcomeViewCacheHitsForTesting() == 1,
         "an unchanged repeat ask should hit the memo");
  Expect(&a == &b, "a hit should hand back the same model, not a rebuilt copy");

  recents.RecordProjectOpen(project::ProjectId::ForLocal(second));
  const editor::WelcomeViewModel& c = builder.BuildWelcomeView(microide::workspace::WelcomeInputs{.recents = recents});
  Expect(RenderViewModelBuilder::WelcomeViewCacheMissesForTesting() == 2,
         "an MRU change should invalidate the memo");
  Expect(c.recents.size() == 2, "the rebuilt model should see the new project");

  RecentsService other;
  other.RecordProjectOpen(project::ProjectId::ForLocal(second));
  const editor::WelcomeViewModel& d = builder.BuildWelcomeView(microide::workspace::WelcomeInputs{.recents = other});
  Expect(RenderViewModelBuilder::WelcomeViewCacheMissesForTesting() == 3,
         "a different RecentsService must miss, whatever its revision reads");
  Expect(d.recents.size() == 1,
         "the other service's model should list only ITS recents");
}

void TestBuilderWelcomeViewProjectHomeShowsRecentFiles() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "myproject";
  std::filesystem::create_directories(root);
  const std::filesystem::path present = root / "main.cpp";
  { std::ofstream(present) << "int main() {}\n"; }
  const std::filesystem::path missing = root / "ghost.cpp";

  WorkspaceContext context;
  context.current_project_state.root = root;
  context.current_project_state.id = project::ProjectId::ForLocal(root);
  RenderViewModelBuilder builder(context);

  RecentsService recents;
  recents.RecordFileOpen(present, root);
  recents.RecordFileOpen(missing, root);
  recents.RecordFileOpen(temp.path() / "other.cpp", temp.path() / "other");
  const editor::WelcomeViewModel vm = builder.BuildWelcomeView(microide::workspace::WelcomeInputs{.recents = recents});

  Expect(vm.kind == editor::WelcomeKind::ProjectHome, "an open project => ProjectHome variant");
  Expect(vm.title == "myproject", "the hero title should be the project folder name");
  Expect(vm.start_links.size() == 4 && vm.start_links[0].label == "New Text File" &&
             vm.start_links[1].label == "Open File…" && vm.start_links[2].label == "Find in Project…",
         "ProjectHome starts with new, open and find links");
  Expect(vm.recents.size() == 1,
         "only this project's existing recent files should be surfaced (missing + other pruned)");
  Expect(vm.recents[0].path == present && vm.recents[0].name == "main.cpp",
         "the surviving recent file should be the one that still exists on disk");
}

void TestBuilderWelcomeRecentFilesShowProjectRelativeFolders() {
  TemporaryDirectory temp;
  const std::filesystem::path mirror = temp.path() / "mirrors" / "box" / "repo";
  std::filesystem::create_directories(mirror / "src" / "editor");
  const std::filesystem::path nested = mirror / "src" / "editor" / "main.cpp";
  const std::filesystem::path top = mirror / "README.md";
  { std::ofstream(nested) << "int main() {}\n"; }
  { std::ofstream(top) << "# repo\n"; }

  for (const project::ProjectId& id : {project::ProjectId::ForLocal(mirror),
                                        project::ProjectId::ForRemote("dev@box", "/home/dev/repo")}) {
    WorkspaceContext context;
    context.current_project_state.root = mirror;
    context.current_project_state.id = id;
    RenderViewModelBuilder builder(context);
    RecentsService recents;
    recents.RecordFileOpen(top, mirror);
    recents.RecordFileOpen(nested, mirror);
    const editor::WelcomeViewModel vm = builder.BuildWelcomeView(microide::workspace::WelcomeInputs{.recents = recents});
    const std::string kind = id.IsRemote() ? "remote" : "local";
    Expect(vm.recents.size() == 2, kind + ": both recent files are listed");
    if (vm.recents.size() != 2) {
      continue;
    }
    Expect(vm.recents[0].name == "main.cpp" && vm.recents[0].path_display == "src/editor",
           kind + ": a nested file shows its project-relative folder, got '" +
               vm.recents[0].path_display + "'");
    Expect(vm.recents[1].name == "README.md" && vm.recents[1].path_display.empty(),
           kind + ": a root file shows no folder, got '" + vm.recents[1].path_display + "'");
    Expect(vm.recents[0].path == nested, kind + ": the row still opens the file itself");
    for (const editor::WelcomeRecent& row : vm.recents) {
      Expect(row.path_display.find(temp.path().string()) == std::string::npos,
             kind + ": no row shows the mirror's local directory");
    }
  }
}

void TestBuilderWelcomeViewNamesRemoteProjectsByHost() {
  RenderViewModelBuilder::ResetWelcomeViewCacheForTesting();
  const project::ProjectId remote = project::ProjectId::ForRemote("dev@box", "/home/dev/repo");
  {
    WorkspaceContext context;
    RenderViewModelBuilder builder(context);
    RecentsService recents;
    recents.RecordProjectOpen(remote);
    const editor::WelcomeViewModel vm = builder.BuildWelcomeView(microide::workspace::WelcomeInputs{.recents = recents});
    Expect(vm.recents.size() == 1, "a remote recent whose mirror is gone is still offered");
    Expect(vm.recents[0].name == "repo" && vm.recents[0].path_display == "dev@box:/home/dev/repo" &&
               vm.recents[0].remote_folder == "dev@box:/home/dev/repo",
           "named and reopened by host:/path: '" + vm.recents[0].path_display + "'");
  }
  {
    TemporaryDirectory temp;
    WorkspaceContext context;
    context.current_project_state.root = temp.path() / "app";
    context.current_project_state.id = remote;
    RenderViewModelBuilder builder(context);
    RecentsService recents;
    const editor::WelcomeViewModel vm = builder.BuildWelcomeView(microide::workspace::WelcomeInputs{.recents = recents});
    Expect(vm.kind == editor::WelcomeKind::ProjectHome && vm.title == "repo",
           "the home's title is the host folder's name, not the root's: '" + vm.title + "'");
  }
}

void TestComputeWelcomeLayoutProducesHitRegions() {
  const SDL_FRect rect{0.0f, 0.0f, 1200.0f, 800.0f};
  editor::WelcomeViewModel vm;
  vm.kind = editor::WelcomeKind::ProjectHome;
  vm.title = "app";
  vm.detail = "/work/app \u00b7 main";
  vm.start_links = {{.label = "New File", .chord = "Ctrl+N"}, {.label = "Open File…", .chord = "Ctrl+O"}};
  const editor::WelcomeLayout bare = editor::ComputeWelcomeLayout(rect, vm, 14.0f);
  Expect(bare.title_y.has_value() && bare.detail_y.has_value() && bare.start_heading_y.has_value() &&
             !bare.recent_heading_y.has_value(),
         "with no recent files there is no RECENT heading");
  Expect(bare.hit_regions.size() == 2 &&
             std::all_of(bare.hit_regions.begin(), bare.hit_regions.end(),
                         [](const editor::WelcomeHitRegion& region) {
                           return region.kind == editor::WelcomeHitRegion::Kind::StartLink;
                         }),
         "one region per START link, nothing else");

  vm.recents = {{.name = "x", .path_display = "src", .path = "/x"}, {.name = "y", .path_display = "", .path = "/y"}};
  const editor::WelcomeLayout layout = editor::ComputeWelcomeLayout(rect, vm, 14.0f);
  Expect(layout.recent_heading_y.has_value() && *layout.recent_heading_y > layout.hit_regions[1].rect.y,
         "RECENT follows the START links");
  std::size_t recents = 0;
  float last_y = 0.0f;
  for (const editor::WelcomeHitRegion& region : layout.hit_regions) {
    Expect(region.rect.x == layout.x && region.rect.w == layout.width && region.rect.y > last_y,
           "rows stack down one column");
    last_y = region.rect.y;
    if (region.kind == editor::WelcomeHitRegion::Kind::Recent) {
      Expect(region.index == recents++, "recent regions index into the model in order");
    }
  }
  Expect(recents == 2, "one region per recent file");

  const editor::WelcomeLayout cramped = editor::ComputeWelcomeLayout(SDL_FRect{0.0f, 0.0f, 600.0f, 120.0f}, vm, 14.0f);
  for (const editor::WelcomeHitRegion& region : cramped.hit_regions) {
    Expect(region.rect.y + region.rect.h <= 120.0f, "a short page drops the rows that do not fit");
  }
}

void TestSidebarSurfaceResolvesPluginViews() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  const auto mode_for = [&](const char* view_id) {
    context.current_project_state.sidebar.view_id = view_id;
    return builder.BuildSidebarSurface().mode;
  };
  Expect(mode_for("qa-api") == microide::workspace::SidebarMode::Plugin,
         "a plugin view id should resolve to the plugin sidebar");
  Expect(mode_for("tree") == microide::workspace::SidebarMode::Tree, "the tree stays the tree");
  Expect(mode_for("outline") == microide::workspace::SidebarMode::Outline, "built-ins keep their mode");
  Expect(mode_for("") == microide::workspace::SidebarMode::None, "no view id is no view");
}

}

void ShowSettingsTab(WorkspaceContext& context) {
  microide::workspace::EditorGroup& group = context.current_project_state.focused_group();
  group.open_tabs.push_back(microide::workspace::MakeToolTab(workspace::TabEntry::Kind::Settings));
  group.active_tab_index = group.open_tabs.size() - 1;
}

void TestSettingsOverlayCheckboxAgreesWithTheToggle() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);
  const std::vector<std::pair<std::string, bool>> cases = {
      {"true", true}, {"yes", true}, {"", true},     {"no", false},
      {"Off", false}, {"0", false},  {"FALSE", false}};
  std::vector<SettingsOverlayRow> rows;
  for (std::size_t index = 0; index < cases.size(); ++index) {
    SettingsOverlayRow row;
    row.id = "test.bool" + std::to_string(index);
    row.label = "Bool " + std::to_string(index);
    row.value = cases[index].first;
    row.value_display = cases[index].first;
    row.type = microide::workspace::SettingType::Bool;
    row.control_kind = microide::workspace::SettingsControlKind::Checkbox;
    rows.push_back(std::move(row));
  }
  service.RebuildSettingsRows({}, {}, {}, rows);
  service.SetSelectedCategory(0);
  const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
  std::size_t checked = 0;
  for (const SettingsRowViewModel& row : vm.rows) {
    for (std::size_t index = 0; index < cases.size(); ++index) {
      if (row.id == "test.bool" + std::to_string(index)) {
        ++checked;
        Expect(row.control.checkbox_on == microide::workspace::SettingFlagEnabled(std::optional(cases[index].first)) &&
                   row.control.checkbox_on == cases[index].second,
               "a Bool stored as \"" + cases[index].first + "\" is drawn as the toggle reads it");
      }
    }
  }
  Expect(checked == cases.size(), "every Bool row is built");
}

void TestSettingsRowDescriptionIsOneLine() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);

  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);
  std::vector<SettingsOverlayRow> rows;
  SettingsOverlayRow short_row;
  short_row.id = "test.short";
  short_row.label = "Short";
  short_row.description = "Tiny.";
  rows.push_back(short_row);
  SettingsOverlayRow long_row;
  long_row.id = "test.long";
  long_row.label = "Long";
  long_row.description =
      "This is a deliberately long help description that must wrap across several "
      "lines so the full text stays readable instead of being clipped with an "
      "ellipsis at the right edge of the settings row.";
  rows.push_back(long_row);
  service.RebuildSettingsRows({}, {}, {}, rows);
  service.SetSelectedCategory(0);

  const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
  Expect(vm.visible, "settings overlay should be visible after OpenSettings");
  Expect(vm.rows.size() >= 2, "both injected rows should be built into the view model");

  const SettingsRowViewModel* short_vm = nullptr;
  const SettingsRowViewModel* long_vm = nullptr;
  for (const SettingsRowViewModel& row : vm.rows) {
    if (row.id == "test.short") {
      short_vm = &row;
    } else if (row.id == "test.long") {
      long_vm = &row;
    }
  }
  Expect(short_vm != nullptr && long_vm != nullptr,
         "both the short and long rows should appear in the view model");
  Expect(long_vm->description == long_row.description, "the row carries its whole description to fit at paint");
  Expect(long_vm->row_rect.h == short_vm->row_rect.h,
         "a long description stays on one line, so its row is as tall as a short one");

  const SettingsRowViewModel& first = vm.rows.front();
  const SettingsRowViewModel& second = vm.rows[1];
  Expect(second.row_rect.y >= first.row_rect.y + first.row_rect.h - 0.5f,
         "consecutive rows must not overlap under variable-height stacking");
}

void TestBottomPanelCarriesEmptyStateHints() {
  using microide::workspace::PanelContentKind;
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);

  context.current_project_state.panel.content = PanelContentKind::Terminal;
  const auto terminal_vm = builder.BuildBottomPanelSurface();
  Expect(terminal_vm.empty_label.find("terminal") != std::string_view::npos,
         "an empty terminal panel should say how to start a session");

  context.current_project_state.panel.content = PanelContentKind::Output;
  const auto output_vm = builder.BuildBottomPanelSurface();
  Expect(output_vm.empty_label.find("output") != std::string_view::npos,
         "an empty output channel should say it is waiting on the tool");
  Expect(output_vm.empty_label != terminal_vm.empty_label,
         "the two panel kinds should not share one generic hint");

  context.current_project_state.panel.content = PanelContentKind::PluginSurface;
  Expect(builder.BuildBottomPanelSurface().empty_label.empty(),
         "a plugin content surface should not get the host's row-list hint");
}

void TestEmptyPickerStatesAreNotStatedTwice() {
  using microide::workspace::OverlayMode;
  const auto modes = std::to_array<OverlayMode>({
      OverlayMode::FileFinder,
      OverlayMode::CommandPalette,
      OverlayMode::CommitPicker,
      OverlayMode::QuickPick,
  });
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);
  for (const OverlayMode mode : modes) {
    WorkspaceContext context;
    context.current_project_state.overlay.visible = true;
    context.current_project_state.overlay.mode = mode;
    RenderViewModelBuilder builder(context);
    microide::workspace::OverlaySurfaceViewModel vm;
    builder.BuildOverlaySurfaceInto(vm, layout, layout.editor_area, text_renderer);
    Expect(vm.total_rows == 0, "the fixture should leave every picker with no rows");
    Expect(!vm.empty_label.empty(),
           "an empty picker must explain itself in the list area");
    Expect(vm.count_text.empty(),
           "an empty picker must not repeat its empty state in the count row");
  }
}

void TestFilteredCountSummaryWording() {
  using microide::workspace::BuildFilteredCountSummary;
  Expect(BuildFilteredCountSummary(12, 187, "commands") == "12 of 187 commands",
         "an active filter should report survivors out of the pre-filter total");
  Expect(BuildFilteredCountSummary(187, 187, "commands") == "187 commands",
         "an unfiltered list should omit the redundant denominator");
  Expect(BuildFilteredCountSummary(0, 187, "commands").empty(),
         "a zero-match count line should defer to the list's own empty-state label");
  Expect(BuildFilteredCountSummary(0, 0, "revisions").empty(),
         "an empty source list should likewise leave the count line blank");
  Expect(BuildFilteredCountSummary(1, 1, "settings") == "1 settings",
         "the noun is caller-supplied and not pluralized here");
}

void TestSettingsOverlayFooterReportsCountsAndKeys() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);

  SettingsViewService settings;
  settings.OpenSettings();
  ShowSettingsTab(context);
  std::vector<SettingsOverlayRow> rows;
  for (int i = 0; i < 4; ++i) {
    SettingsOverlayRow row;
    row.id = "test.row" + std::to_string(i);
    row.label = i == 0 ? "Needle" : "Other";
    rows.push_back(row);
  }
  settings.RebuildSettingsRows({}, {}, {}, rows);
  const auto settings_vm = builder.BuildSettingsOverlay(layout, settings, text_renderer);
  Expect(settings_vm.footer_summary == "4 settings",
         "an unfiltered Settings footer should report the row count with no 'of'");
  Expect(settings_vm.footer_hint.find("Tab pane") != std::string_view::npos,
         "an editable two-pane surface should advertise Tab and Enter");
  Expect(settings_vm.empty_label.empty(), "a populated list should carry no empty-state label");
  Expect(settings_vm.right_pane_rect.y + settings_vm.right_pane_rect.h <=
             settings_vm.footer_rect.y,
         "the Settings value pane must end above the footer band");

  settings.SetQuery("needle");
  settings.RebuildSettingsRows({}, {}, {}, rows);
  const auto filtered = builder.BuildSettingsOverlay(layout, settings, text_renderer);
  Expect(filtered.footer_summary == "1 of 4 settings",
         "a filtered footer should report survivors out of the pre-filter total");

  settings.SetQuery("zzzznotathing");
  settings.RebuildSettingsRows({}, {}, {}, rows);
  const auto empty = builder.BuildSettingsOverlay(layout, settings, text_renderer);
  Expect(empty.footer_summary.empty(),
         "a zero-match footer should leave the count blank, not read '0 of 4'");
  Expect(!empty.empty_label.empty(), "the zero-match message belongs in the list area");
}

void TestSettingsOverlayFontPickerBuildsScrollbarOnOverflow() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);

  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);
  SettingsOverlayRow font_row;
  font_row.id = "editor.font_family";
  font_row.label = "Font Family";
  font_row.description = "Editor font family.";
  font_row.control_kind = microide::workspace::SettingsControlKind::TextEdit;
  font_row.editable = true;
  font_row.suggests_fonts = true;
  service.RebuildSettingsRows({}, {}, {}, {font_row});
  service.SetSelectedCategory(0);

  const int total = SettingsViewService::kPickerVisibleFamilies + 5;
  std::vector<std::string> families;
  for (int i = 0; i < total; ++i) {
    families.push_back("Family " + std::string(1, static_cast<char>('A' + i)));
  }
  service.BeginFontValueEdit("editor.font_family", families);

  const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
  Expect(vm.value_picker.visible, "the font picker should be visible while editing a font row");
  Expect(vm.value_picker.scrollbar.has_value(),
         "an overflowing family list should build a picker scrollbar");
  Expect(vm.value_picker.items.size() ==
             static_cast<std::size_t>(SettingsViewService::kPickerVisibleFamilies) + 1,
         "the picker draws one window of families plus the Choose file… footer");
  Expect(vm.value_picker.items.front().text == "Family A",
         "at scroll 0 the window starts at the first family");

  service.SetPickerScroll(3);
  const auto scrolled = builder.BuildSettingsOverlay(layout, service, text_renderer);
  Expect(scrolled.value_picker.scrollbar.has_value(), "scrollbar persists while scrolled");
  Expect(scrolled.value_picker.items.front().text == "Family D",
         "a scroll offset of 3 starts the window at the fourth family");
}

void TestSettingsOverlayFontPickerStaysInsideAShortOverlay() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);
  SettingsOverlayRow font_row;
  font_row.id = "editor.font_family";
  font_row.label = "Font Family";
  font_row.control_kind = microide::workspace::SettingsControlKind::TextEdit;
  font_row.editable = true;
  font_row.suggests_fonts = true;
  service.RebuildSettingsRows({}, {}, {}, {font_row});
  service.SetSelectedCategory(0);
  std::vector<std::string> families;
  for (int i = 0; i < SettingsViewService::kPickerVisibleFamilies + 3; ++i) {
    families.push_back("Family " + std::to_string(i));
  }
  service.BeginFontValueEdit("editor.font_family", families);
  for (const float height : {300.0f, 340.0f, 380.0f, 420.0f, 546.0f, 720.0f}) {
    const auto layout = ComputeLayout(898.0f, height, true, false, 240.0f, 0.0f, LayoutModeInputs{}, true);
    const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
    if (!vm.value_picker.visible || vm.value_picker.rect.h > vm.rect.h) {
      continue;
    }
    const SDL_FRect& card = vm.value_picker.rect;
    const SDL_FRect& last = vm.value_picker.items.back().rect;
    Expect(card.y >= vm.rect.y && card.y + card.h <= vm.rect.y + vm.rect.h + 0.5f,
           "the picker stays inside a " + std::to_string(static_cast<int>(height)) + " px overlay: card " +
               std::to_string(card.y) + "+" + std::to_string(card.h) + ", overlay " + std::to_string(vm.rect.y) +
               "+" + std::to_string(vm.rect.h));
    Expect(last.y + last.h <= vm.rect.y + vm.rect.h + 0.5f, "and so does its Choose file… row");
  }
}


void TestSettingsSectionHeaderStaysInsideAShortView() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);
  SettingsOverlayRow row;
  row.id = "editor.wrap";
  row.label = "Wrap";
  row.description = "Wrap long lines at the edge of the view";
  row.control_kind = microide::workspace::SettingsControlKind::Checkbox;
  service.RebuildSettingsRows({}, {}, {}, {row});
  service.SetSelectedCategory(0);
  for (const float panel : {560.0f, 600.0f, 640.0f, 660.0f, 680.0f, 700.0f}) {
    const auto layout = ComputeLayout(434.0f, 900.0f, false, true, 240.0f, panel, LayoutModeInputs{}, true);
    const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
    if (!vm.visible) {
      continue;
    }
    const SDL_FRect& header = vm.section_header_rect;
    const float bottom = vm.rect.y + vm.rect.h;
    Expect(header.h <= 0.0f || (header.y >= vm.rect.y && header.y + header.h <= bottom + 0.5f),
           "the category's title and description stay inside a " + std::to_string(static_cast<int>(vm.rect.h)) +
               " px Settings view: header at " + std::to_string(header.y) + "+" + std::to_string(header.h) +
               ", view ends at " + std::to_string(bottom) +
               " (soak 18db55f7495a: painted into the bottom panel's tab strip, and left there when Keyboard "
               "Shortcuts took the pane)");
  }
}

constexpr float kSettingsTallEnoughForEveryBand = 100.0f;

void TestSettingsBandsAreLaidOutOnlyWhereTheyFit() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);
  SettingsOverlayRow row;
  row.id = "editor.wrap";
  row.label = "Wrap";
  row.control_kind = microide::workspace::SettingsControlKind::Checkbox;
  service.RebuildSettingsRows({}, {}, {}, {row});
  int short_views = 0;
  for (float panel = 500.0f; panel <= 860.0f; panel += 2.0f) {
    const auto layout = ComputeLayout(1024.0f, 900.0f, false, true, 240.0f, panel, LayoutModeInputs{}, true);
    const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
    if (!vm.visible) {
      continue;
    }
    short_views += vm.rect.h < kSettingsTallEnoughForEveryBand ? 1 : 0;
    const std::string view = std::to_string(static_cast<int>(vm.rect.h)) + " px Settings view";
    const float bottom = vm.rect.y + vm.rect.h;
    std::vector<std::pair<std::string, SDL_FRect>> bands{{"filter", vm.filter_rect},
                                                         {"modified only", vm.modified_only_rect},
                                                         {"footer", vm.footer_rect}};
    for (const auto& segment : vm.scope_segments) {
      bands.emplace_back("scope " + std::string(segment.label), segment.rect);
    }
    for (const auto& [name, band] : bands) {
      Expect(band.h <= 0.0f || (band.y >= vm.rect.y - 0.5f && band.y + band.h <= bottom + 0.5f),
             "the " + name + " of a " + view + " is left out or inside it: " + std::to_string(band.y) + "+" +
                 std::to_string(band.h) + ", the view ends at " + std::to_string(bottom) +
                 " (soak 6b257b86da31: Modified only overlapped the panel's maximize button)");
    }
    const auto overlaps = [](const SDL_FRect& a, const SDL_FRect& b) {
      return a.h > 0.0f && b.h > 0.0f && a.y < b.y + b.h - 0.5f && b.y < a.y + a.h - 0.5f;
    };
    Expect(!overlaps(vm.footer_rect, vm.filter_rect), "the footer of a " + view + " does not cover the filter");
  }
  Expect(short_views > 3, "the sweep reaches views too short for every band (" + std::to_string(short_views) + ")");
}

void TestSettingsEmptyStateIsShownOnlyWhereItFits() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);
  service.RebuildSettingsRows({}, {}, {}, {});
  int left_out = 0;
  int shown = 0;
  for (float panel = 500.0f; panel <= 860.0f; panel += 2.0f) {
    const auto layout = ComputeLayout(1024.0f, 900.0f, false, true, 240.0f, panel, LayoutModeInputs{}, true);
    const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
    if (!vm.visible) {
      continue;
    }
    if (vm.empty_label.empty()) {
      ++left_out;
      continue;
    }
    ++shown;
    const float label_bottom = vm.left_pane_rect.y + microide::workspace::ui::kGapS + text_renderer.LineHeight();
    const float bottom = vm.rect.y + vm.rect.h;
    Expect(label_bottom <= bottom + 0.5f,
           "the empty state of a " + std::to_string(static_cast<int>(vm.rect.h)) +
               " px Settings view ends inside it: " + std::to_string(label_bottom) + ", the view ends at " +
               std::to_string(bottom) + " (soak 402ddf9fc4af: it was drawn over the panel's tab row)");
  }
  Expect(left_out > 0 && shown > 0, "the sweep reaches views that leave it out (" + std::to_string(left_out) +
                                        ") and views that show it (" + std::to_string(shown) + ")");
}

void TestSettingsFontPickerStaysInsideWhenItsRowScrollsAway() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);
  std::vector<SettingsOverlayRow> rows;
  for (int i = 0; i < 40; ++i) {
    SettingsOverlayRow row;
    row.id = i == 20 ? "editor.font_family" : "editor.setting_" + std::to_string(i);
    row.label = i == 20 ? "Font Family" : "Setting " + std::to_string(i);
    row.control_kind = microide::workspace::SettingsControlKind::TextEdit;
    row.editable = true;
    row.suggests_fonts = i == 20;
    rows.push_back(std::move(row));
  }
  service.RebuildSettingsRows({}, {}, {}, rows);
  service.SetSelectedCategory(0);
  std::vector<std::string> families;
  for (int i = 0; i < SettingsViewService::kPickerVisibleFamilies + 3; ++i) {
    families.push_back("Family " + std::to_string(i));
  }
  service.BeginFontValueEdit("editor.font_family", families);
  const auto layout = ComputeLayout(964.0f, 615.0f, true, false, 240.0f, 0.0f, LayoutModeInputs{}, true);
  for (const int scroll : {0, 20, 39}) {
    service.SetScrollRow(scroll);
    const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
    Expect(vm.value_picker.visible, "the font picker shows while the row is edited");
    const SDL_FRect& card = vm.value_picker.rect;
    Expect(card.y >= vm.rect.y && card.y + card.h <= vm.rect.y + vm.rect.h + 0.5f,
           "with the rows scrolled to " + std::to_string(scroll) + " the picker stays inside the view: card " +
               std::to_string(card.y) + "+" + std::to_string(card.h) + ", view " + std::to_string(vm.rect.y) + "+" +
               std::to_string(vm.rect.h) + " (soak 28dc003dba7d: a row at -1158 in a 615 px window)");
  }
}

void TestAnOutputSnippetRowDrawsItsHighlightedCodeInsideItself() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(600, 40);
  TextRenderer text_renderer;
  const render::Theme theme{};
  std::string code;
  editor::HighlightedLine highlighted;
  for (int i = 0; i < 20; ++i) {
    code += "\xC3\xA9";
    highlighted.tokens.push_back(editor::SyntaxTokenKind::Keyword);
    highlighted.tokens.push_back(editor::SyntaxTokenKind::String);
  }
  const std::string prefix = "  1 | ";
  const float text_width = text_renderer.MeasureWidth(prefix + code);
  workspace::PreparedFrameState frame;
  frame.output_body.visible = true;
  frame.output_body.rows.push_back(workspace::PreparedFrameState::OutputRowPaint{
      .rect = SDL_FRect{0.0f, 10.0f, 4.0f + text_width, text_renderer.LineHeight()},
      .text_x = 4.0f,
      .text_width = text_width,
      .snippet = true,
      .prefix = prefix,
      .code = code,
      .highlighted = &highlighted,
  });
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  workspace::PaintBottomPanelOutputBody(canvas.renderer(), frame, theme, text_renderer);
  const auto overruns = render::TakePaintOverruns();
  render::SetPaintOverrunRecording(was);
  Expect(overruns.empty(),
         "a token boundary inside a UTF-8 character does not split it into runs wider than the row (soak "
         "1560e1aa200d), drew to x " +
             (overruns.empty() ? std::string("-")
                               : std::to_string(overruns.front().draw_rect.x + overruns.front().draw_rect.w)));
}

void TestAStripTabNeverDrawsOutsideItself() {
  using namespace microide::workspace::detail;
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(400, 60);
  TextRenderer text_renderer;
  const render::Theme theme{};
  const StripTabPalette palette{};
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  const StripTabStyle styles[] = {
      StripTabStyle{.text_left_padding = 10.0f, .close_right_reserve = 46.0f},
      StripTabStyle{.text_left_padding = 10.0f, .close_right_reserve = 0.0f},
      StripTabStyle{.text_left_padding = 8.0f, .close_right_reserve = 40.0f},
      StripTabStyle{.text_left_padding = 8.0f, .badge_size = 16.0f, .badge_gap = 6.0f, .close_right_reserve = 40.0f},
  };
  using workspace::StripTabGlyph;
  const StripTabGlyph glyphs[] = {StripTabGlyph::None, StripTabGlyph::List, StripTabGlyph::ReadingView,
                                  StripTabGlyph::Changes, StripTabGlyph::Note};
  std::string failures;
  for (const StripTabStyle& style : styles) {
    for (const StripTabGlyph glyph : glyphs) {
      for (float width = 1.0f; width <= 130.0f; width += 1.0f) {
        const SDL_FRect rect{20.0f, 10.0f, width, 30.0f};
        {
          const render::PaintElement tab(canvas.renderer(), rect, "tab");
          DrawStripTab(text_renderer, canvas.renderer(), theme, rect, "Terminal", "M", SDL_Color{200, 120, 40, 255},
                       true, true, style, palette, false, {}, 0.0f, glyph);
        }
        if (const auto overruns = render::TakePaintOverruns(); !overruns.empty() && failures.size() < 400) {
          failures += " [padding " + std::to_string(static_cast<int>(style.text_left_padding)) + " reserve " +
                      std::to_string(static_cast<int>(style.close_right_reserve)) + " badge " +
                      std::to_string(static_cast<int>(style.badge_size)) + " glyph " +
                      std::to_string(static_cast<int>(glyph)) + " width " + std::to_string(static_cast<int>(width)) +
                      ": drew to x " +
                      std::to_string(overruns.front().draw_rect.x + overruns.front().draw_rect.w) + "]";
        }
      }
    }
  }
  render::SetPaintOverrunRecording(was);
  Expect(failures.empty(), "a strip tab drew outside itself:" + failures);
}

void TestAPanelTabSlidingPastTheHeaderStaysInsideThePanel() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(800, 400);
  TextRenderer text_renderer;
  const render::Theme theme{};
  workspace::WorkspaceLayout layout;
  layout.bottom_panel = SDL_FRect{300.0f, 40.0f, 280.0f, 300.0f};
  const float tab_y = layout.bottom_panel.y + 2.0f;
  std::vector<workspace::VisibleStripTab> tabs;
  for (std::size_t i = 0; i < 2; ++i) {
    const float x = layout.bottom_panel.x + 4.0f + 90.0f * static_cast<float>(i);
    tabs.push_back(workspace::VisibleStripTab{
        .index = i,
        .rect = SDL_FRect{x, tab_y, 84.0f, 26.0f},
        .close_rect = SDL_FRect{x + 60.0f, tab_y + 5.0f, 16.0f, 16.0f},
        .active = i == 0,
        .display_title = "Terminal " + std::to_string(i + 1),
    });
  }
  std::vector<float> offsets = {0.0f, 0.0f};
  workspace::BottomPanelSurfaceViewModel panel{.content = workspace::PanelContentKind::Terminal};
  panel.tab_drag = workspace::BottomPanelTabDragViewModel{.sliding = true, .offsets = offsets};
  panel.tabs = &tabs;
  std::vector<SDL_FRect> damaged;
  workspace::PreparedFrameState frame;
  const auto prepare = [&] {
    workspace::PrepareBottomPanelHeaderFrame(
        frame, workspace::BottomPanelHeaderInputs{
                   .renderer = canvas.renderer(),
                   .layout = &layout,
                   .panel = &panel,
                   .theme = &theme,
                   .new_terminal_rect = SDL_FRect{540.0f, tab_y, 16.0f, 26.0f},
                   .maximize_rect = SDL_FRect{560.0f, tab_y, 16.0f, 26.0f},
                   .text = &text_renderer,
                   .pointer_over = [](const SDL_FRect&) { return false; },
                   .damage = [&damaged](const SDL_FRect& rect) { damaged.push_back(rect); },
               });
  };
  prepare();
  damaged.clear();
  offsets[0] = -30.0f;
  prepare();
  Expect(!damaged.empty(), "the slide damages the tab it moves");
  for (const SDL_FRect& rect : damaged) {
    Expect(rect.x >= layout.bottom_panel.x, [&] {
      return "a tab sliding past the header's left edge damages only inside the panel, not from x " +
             std::to_string(rect.x);
    });
  }
  workspace::PaintPassExtent extent;
  extent.Add(layout.bottom_panel);
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  {
    const render::PaintPassScope pass(canvas.renderer(), "bottom-panel", &workspace::PaintPassExtent::CoversThunk,
                                      &extent);
    workspace::PaintBottomPanelHeader(canvas.renderer(), frame, theme, text_renderer);
  }
  const auto overruns = render::TakePaintOverruns();
  render::SetPaintOverrunRecording(was);
  Expect(overruns.empty(), [&] {
    return "a panel tab sliding past the header's left edge paints only inside the panel (soak 37765899e629), drew "
           "from x " +
           (overruns.empty() ? std::string("-") : std::to_string(overruns.front().draw_rect.x));
  });
}

void TestAShortStripTabDrawsNothingOutsideItself() {
  using namespace microide::workspace::detail;
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(400, 80);
  TextRenderer text_renderer;
  const render::Theme theme{};
  const StripTabPalette palette{};
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  const StripTabStyle style{.text_left_padding = 10.0f, .badge_size = 14.0f, .badge_gap = 4.0f,
                            .close_right_reserve = 46.0f, .accent_edge = StripAccentEdge::Top};
  std::string failures;
  const auto note = [&](const char* what, float height) {
    if (const auto overruns = render::TakePaintOverruns(); !overruns.empty() && failures.size() < 400) {
      failures += std::string(" [") + what + " height " + std::to_string(static_cast<int>(height)) + ": drew " +
                  std::to_string(overruns.front().draw_rect.y) + "+" + std::to_string(overruns.front().draw_rect.h) +
                  "]";
    }
  };
  const SDL_FRect close_rect{20.0f + 200.0f - 12.0f - 16.0f, 10.0f + 7.0f, 16.0f, 16.0f};
  for (float height = 1.0f; height <= 40.0f; height += 1.0f) {
    const SDL_FRect rect{20.0f, 10.0f + std::max(0.0f, 30.0f - height), 200.0f, height};
    for (const bool hovered : {false, true}) {
      for (const bool active : {false, true}) {
        const render::PaintElement tab(canvas.renderer(), rect, "tab");
        DrawStripTab(text_renderer, canvas.renderer(), theme, rect, "notes.txt", "M", SDL_Color{200, 120, 40, 255},
                     true, active, style, palette, hovered,
                     StripTabRemoteMark{.secondary_label = "host", .state = editor::WelcomeStageState::Done});
        DrawStripTabCloseGlyph(canvas.renderer(), rect, close_rect, hovered, theme.text_secondary, theme.text_primary);
        for (const bool attention : {false, true}) {
          for (const int failed_exit_code : {0, 1, 127, 65535}) {
            DrawStripTabMarks(text_renderer, canvas.renderer(), theme, rect, close_rect, theme.surface_raised,
                              attention, failed_exit_code);
          }
        }
      }
    }
    note("tab", height);
    for (const bool hovered : {false, true}) {
      DrawTabStripOverflowButton(text_renderer, canvas.renderer(), theme, SDL_FRect{240.0f, 10.0f, 38.0f, height}, 12,
                                 hovered);
    }
    note("overflow", height);
  }
  render::SetPaintOverrunRecording(was);
  Expect(failures.empty(), "a short strip tab drew outside itself:" + failures);
}

editor::WelcomeViewModel WelcomeModelForPaint(editor::WelcomeKind kind, bool recents, bool remote) {
  editor::WelcomeViewModel vm;
  vm.kind = kind;
  vm.title = "taskflow";
  vm.detail = remote ? "/home/dev/a/rather/long/path/to/taskflow \u00b7 feature/very-long-branch \u00b7 dev@build-box"
                     : "/work/taskflow \u00b7 main";
  vm.detail_path_length = vm.detail.find(" \u00b7 ");
  vm.start_heading = "START";
  vm.recent_heading = "RECENT";
  vm.start_links = {{.label = "New File", .chord = "Ctrl+N"},
                    {.label = "Open File…", .chord = "Ctrl+O"},
                    {.label = "Find in Project…", .chord = "Ctrl+Shift+F"},
                    {.label = "Command Palette…", .chord = "Ctrl+Shift+P"}};
  if (recents) {
    for (const char* name : {"a.txt", "b.txt", "c.txt"}) {
      vm.recents.push_back({.name = name, .path_display = "src", .path = name});
      vm.recents.push_back({.name = name, .path_display = "/p", .path = name});
    }
  }
  return vm;
}

void TestTheWelcomePageIsTextOnlyWithLinksInTheAccent() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  EnsureDummySdlVideoInitialized();
  constexpr int kWidth = 900;
  constexpr int kHeight = 520;
  SoftwareCanvas canvas(kWidth, kHeight);
  TextRenderer text_renderer;
  render::Theme theme{};
  theme.chrome_text = SDL_Color{255, 0, 0, 255};
  theme.text_muted = SDL_Color{0, 255, 0, 255};
  theme.accent = SDL_Color{0, 0, 255, 255};
  theme.selection_strong = SDL_Color{255, 0, 255, 255};
  theme.surface_background = SDL_Color{0, 0, 0, 255};
  SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255);
  SDL_RenderClear(canvas.renderer());
  const editor::WelcomeViewModel vm = WelcomeModelForPaint(editor::WelcomeKind::ProjectHome, true, true);
  const SDL_FRect rect{0.0f, 0.0f, static_cast<float>(kWidth), static_cast<float>(kHeight)};
  editor::DrawWelcomeView(canvas.renderer(), text_renderer, theme, rect, vm);
  const editor::WelcomeLayout layout = editor::ComputeWelcomeLayout(rect, vm, text_renderer.LineHeight());
  bool title = false;
  bool dim = false;
  bool link = false;
  std::string mixed;
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const SDL_Color p = canvas.PixelAt(x, y);
      const int channels = (p.r > 0) + (p.g > 0) + (p.b > 0);
      title = title || (p.r > 160 && channels == 1);
      dim = dim || (p.g > 160 && channels == 1);
      link = link || (p.b > 160 && channels == 1);
      if (channels > 1 && mixed.empty()) {
        mixed = std::to_string(x) + "," + std::to_string(y);
      }
    }
  }
  Expect(title && dim && link, "the title, the dim detail and headings, and the accent links all draw");
  Expect(mixed.empty(), "nothing but text on the page's background: no button fill or box, at " + mixed);
  Expect(layout.hit_regions.size() == vm.start_links.size() + vm.recents.size() && layout.recent_heading_y.has_value(),
         "every link and recent file has a row");
}

void TestTheWelcomeSubtitleShortensThePathAndNeverTheHost() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(900, 520);
  TextRenderer text_renderer;
  const render::Theme theme{};
  const editor::WelcomeViewModel vm = WelcomeModelForPaint(editor::WelcomeKind::ProjectHome, false, true);
  const std::string_view facts = std::string_view(vm.detail).substr(vm.detail_path_length);
  const float width = text_renderer.MeasureWidth(facts) + text_renderer.MeasureWidth("/home/dev/a\u2026/taskflow");
  std::vector<render::RecordedDraw> draws;
  {
    const render::DrawRecorder recorder(draws, true);
    editor::DrawWelcomeView(canvas.renderer(), text_renderer, theme, SDL_FRect{0.0f, 0.0f, width, 520.0f}, vm);
  }
  std::string drawn;
  for (const render::RecordedDraw& draw : draws) {
    drawn.append(draw.what).append("|");
  }
  Expect(drawn.find("|" + std::string(facts) + " at ") != std::string::npos,
         "the branch and the host are drawn whole: " + drawn);
  Expect(drawn.find("|/home/d") != std::string::npos && drawn.find("\u2026") != std::string::npos &&
             drawn.find("flow at ") != std::string::npos && drawn.find("rather/long") == std::string::npos,
         "the path gives up its middle to make room: " + drawn);
}

void TestTheFoldedDockLineDropsTheHostBeforeCuttingIt() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(400, 120);
  TextRenderer text_renderer;
  const render::Theme theme{};
  workspace::PreparedFrameState frame;
  workspace::PreparedFrameState::SidebarDockPaint& dock = frame.sidebar_dock;
  dock.visible = true;
  dock.attention = true;
  dock.folded_text = "2 need you \u00b7 qa-local connected";
  const float text_x = workspace::SidebarRowLabelAfterMark(workspace::kSidebarInset);
  dock.line = SDL_FRect{0.0f, 0.0f, text_x + workspace::kSidebarInset + text_renderer.MeasureWidth("2 need you \u00b7 qa-local con\u2026"),
                        24.0f};
  std::vector<render::RecordedDraw> draws;
  {
    const render::DrawRecorder recorder(draws, true);
    workspace::PaintSidebarDock(canvas.renderer(), frame, theme, text_renderer);
  }
  std::string drawn;
  for (const render::RecordedDraw& draw : draws) {
    if (!draw.what.empty() && draw.what.find("need") != std::string::npos) {
      drawn = draw.what;
    }
  }
  Expect(drawn.starts_with("2 need you at "), "a host fact that does not fit is dropped whole, not cut: " + drawn);
}

void TestTheWelcomePageDrawsNothingOutsideItsSurface() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(1000, 520);
  TextRenderer text_renderer;
  const render::Theme theme{};
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  std::string failures;
  for (const editor::WelcomeKind kind : {editor::WelcomeKind::ProjectHome, editor::WelcomeKind::NoProject}) {
    for (const bool recents : {false, true}) {
      for (const bool remote : {false, true}) {
        if (remote && (!recents || kind == editor::WelcomeKind::NoProject)) {
          continue;
        }
        const editor::WelcomeViewModel vm = WelcomeModelForPaint(kind, recents, remote);
        const bool widths = recents;
        for (float size = 1.0f; size <= (widths ? 840.0f : 420.0f); size += 3.0f) {
          const bool tall = size > 420.0f;
          const float height = tall ? 420.0f : size;
          const SDL_FRect rect{20.0f, 10.0f, tall ? size - 420.0f : 900.0f, height};
          {
            const render::PaintElement welcome(canvas.renderer(), rect, "welcome");
            editor::DrawWelcomeView(canvas.renderer(), text_renderer, theme, rect, vm);
          }
          if (const auto overruns = render::TakePaintOverruns(); !overruns.empty() && failures.size() < 400) {
            const SDL_Rect& drew = overruns.front().draw_rect;
            failures += std::string(" [") + (kind == editor::WelcomeKind::ProjectHome ? "project" : "no-project") +
                        (recents ? " recents" : "") + (remote ? " remote" : "") + " " +
                        std::to_string(static_cast<int>(rect.w)) + "x" + std::to_string(static_cast<int>(height)) +
                        ": drew " + std::to_string(drew.x) + "," + std::to_string(drew.y) + " " +
                        std::to_string(drew.w) + "x" + std::to_string(drew.h) + "]";
          }
        }
      }
    }
  }
  render::SetPaintOverrunRecording(was);
  Expect(failures.empty(), "the welcome page drew outside its surface:" + failures);
}

void TestAWrappedHintDrawsNothingOutsideItsBox() {
  using namespace microide::workspace::detail;
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(600, 200);
  TextRenderer text_renderer;
  const render::Theme theme{};
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  std::string failures;
  for (const float scale : {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.75f}) {
    Expect(SDL_SetRenderScale(canvas.renderer(), scale, scale), "the hint test should set the scale");
    for (float height = 1.0f; height <= 60.0f; height += 1.0f) {
      for (const float top : {3.0f, 3.273f}) {
        const SDL_FRect box{4.0f, top, 120.0f, height};
        {
          const render::PaintElement element(canvas.renderer(), box, "hint");
          DrawWrappedPlaceholderIn(text_renderer, canvas.renderer(), box, theme.text_muted,
                                   theme.surface_background,
                                   "No output yet. Run a task or a build to see its output here.");
        }
        if (const auto overruns = render::TakePaintOverruns(); !overruns.empty() && failures.size() < 400) {
          failures += " [scale " + std::to_string(scale) + " height " + std::to_string(static_cast<int>(height)) +
                      ": drew " + std::to_string(overruns.front().draw_rect.y) + "+" +
                      std::to_string(overruns.front().draw_rect.h) + "]";
        }
      }
    }
  }
  (void)SDL_SetRenderScale(canvas.renderer(), 1.0f, 1.0f);
  render::SetPaintOverrunRecording(was);
  Expect(failures.empty(), "a wrapped hint drew outside its box:" + failures);
}

void TestSettingsOverlayRowKeepsItsControlsInsideItAtAnyWidth() {
  using microide::workspace::SettingsControlKind;
  const auto inside = [](const SDL_FRect& outer, const SDL_FRect& inner) {
    return inner.w <= 0.0f || (inner.x >= outer.x - 0.01f && inner.y >= outer.y - 0.01f &&
                               inner.x + inner.w <= outer.x + outer.w + 0.01f &&
                               inner.y + inner.h <= outer.y + outer.h + 0.01f);
  };
  const auto apart = [](const SDL_FRect& a, const SDL_FRect& b) {
    return a.w <= 0.0f || b.w <= 0.0f || a.x + a.w <= b.x + 0.01f || b.x + b.w <= a.x + 0.01f ||
           a.y + a.h <= b.y + 0.01f || b.y + b.h <= a.y + 0.01f;
  };
  const std::vector<SettingsControlKind> kinds = {SettingsControlKind::Checkbox, SettingsControlKind::Choice,
                                                  SettingsControlKind::TextEdit, SettingsControlKind::Stepper};
  for (const float window_w : {1280.0f, 800.0f, 640.0f, 360.0f, 300.0f}) {
    WorkspaceContext context;
    RenderViewModelBuilder builder(context);
    TextRenderer text_renderer;
    const auto layout = ComputeLayout(window_w, 720.0f, true, true, 280.0f, 160.0f, LayoutModeInputs{}, true);
    SettingsViewService service;
    service.OpenSettings();
    ShowSettingsTab(context);
    std::vector<SettingsOverlayRow> rows;
    for (std::size_t index = 0; index < kinds.size(); ++index) {
      SettingsOverlayRow row;
      row.id = "test.kind" + std::to_string(index);
      row.label = "Setting " + std::to_string(index);
      row.description = "What it does.";
      row.value = "4";
      row.value_display = "4";
      row.control_kind = kinds[index];
      row.modified = true;
      rows.push_back(std::move(row));
    }
    SettingsOverlayRow unset_text;
    unset_text.id = "test.unset";
    unset_text.label = "Unset";
    unset_text.control_kind = SettingsControlKind::TextEdit;
    unset_text.modified = true;
    rows.push_back(std::move(unset_text));
    service.RebuildSettingsRows({}, {}, {}, rows);
    service.SetSelectedCategory(0);
    const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
    Expect(vm.rows.size() == kinds.size() + 1, "every injected row is built");
    for (const SettingsRowViewModel& row : vm.rows) {
      const std::string where = std::string(row.id) + " in a " + std::to_string(static_cast<int>(window_w)) +
                                "-wide window (row " + std::to_string(row.row_rect.w) + " wide)";
      const auto& control = row.control;
      const std::vector<SDL_FRect> parts = {control.checkbox_rect, control.dec_rect, control.value_rect,
                                            control.inc_rect, row.reset_rect, row.dot_rect};
      for (const SDL_FRect& part : parts) {
        Expect(inside(row.row_rect, part), "every control of " + where + " lies inside its row");
      }
      if (control.kind == SettingsControlKind::TextEdit) {
        Expect(text_renderer.MeasureWidth(control.shown_value) <= control.value_rect.w - 12.0f + 0.01f,
               "the value \"" + control.shown_value + "\" of " + where + " fits its box (soak ae1f2c0b52c0)");
      }
      Expect(row.reset_rect.w > 0.0f && row.dot_rect.w > 0.0f, "a modified row " + where + " shows its dot and reset");
      Expect(apart(row.reset_rect, control.value_rect) && apart(row.reset_rect, control.dec_rect) &&
                 apart(row.reset_rect, control.checkbox_rect) && apart(row.dot_rect, control.value_rect) &&
                 apart(row.dot_rect, row.reset_rect),
             "the controls of " + where + " do not overlap");
      Expect(row.label_right > row.row_rect.x + 12.0f, "the label of " + where + " keeps some width");
    }
  }
}

void TestSettingsOverlayControlValueIsPrecomputed() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);

  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);

  SettingsOverlayRow empty_text_row;
  empty_text_row.id = "editor.font_family";
  empty_text_row.label = "Font Family";
  empty_text_row.control_kind = microide::workspace::SettingsControlKind::TextEdit;
  empty_text_row.editable = true;

  SettingsOverlayRow segmented_row;
  segmented_row.id = "editor.line_endings";
  segmented_row.label = "Line Endings";
  segmented_row.value = "lf";
  segmented_row.value_display = "LF";
  segmented_row.control_kind = microide::workspace::SettingsControlKind::Choice;

  service.RebuildSettingsRows({}, {}, {}, {empty_text_row, segmented_row});
  service.SetSelectedCategory(0);

  const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
  const SettingsRowViewModel* text_vm = nullptr;
  const SettingsRowViewModel* seg_vm = nullptr;
  for (const SettingsRowViewModel& row : vm.rows) {
    if (row.id == "editor.font_family") {
      text_vm = &row;
    } else if (row.id == "editor.line_endings") {
      seg_vm = &row;
    }
  }
  Expect(text_vm != nullptr && seg_vm != nullptr, "both settings rows should be built");
  Expect(text_vm->control.value_is_placeholder,
         "an empty non-editing TextEdit reports the default placeholder");
  Expect(text_vm->control.shown_value == "(default)",
         "the placeholder string is precomputed in the view model");
  Expect(!seg_vm->control.value_is_placeholder,
         "a segmented control with a value is not a placeholder");
  Expect(seg_vm->control.shown_value == "LF",
         "the segmented value is precomputed (fits, so untruncated)");
}

void TestSettingsOverlayCategoryRailScrolls() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);

  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);
  std::vector<SettingsOverlayRow> rows;
  constexpr int kCategoryCount = 40;
  for (int i = 0; i < kCategoryCount; ++i) {
    SettingsOverlayRow row;
    const std::string suffix = i < 10 ? "0" + std::to_string(i) : std::to_string(i);
    row.id = "cat" + suffix + ".toggle";
    row.label = "Toggle " + suffix;
    row.group = "Cat" + suffix;
    rows.push_back(row);
  }
  service.RebuildSettingsRows({}, {}, {}, rows);
  service.SetSelectedCategory(0);

  const auto unscrolled = builder.BuildSettingsOverlay(layout, service, text_renderer);
  Expect(static_cast<int>(unscrolled.categories.size()) == kCategoryCount,
         "every injected group should derive its own category");
  Expect(unscrolled.category_max_scroll > 0,
         "more categories than fit the rail should produce a positive max scroll");
  Expect(unscrolled.category_visible_rows < kCategoryCount,
         "not every category fits the rail at once in this fixture");
  Expect(unscrolled.category_scrollbar.has_value(),
         "an overflowing category rail should expose a scrollbar");
  Expect(unscrolled.category_scroll_row == 0,
         "the rail starts unscrolled");
  const float pane_bottom = unscrolled.left_pane_rect.y + unscrolled.left_pane_rect.h;
  Expect(unscrolled.categories.back().rect.y >= pane_bottom - 0.5f,
         "the tail category is off-screen before scrolling (the old clip bug)");

  service.SetCategoryScrollRow(unscrolled.category_max_scroll);
  const auto scrolled = builder.BuildSettingsOverlay(layout, service, text_renderer);
  Expect(scrolled.category_scroll_row == unscrolled.category_max_scroll,
         "the builder honors the requested category scroll");
  const float scrolled_pane_bottom = scrolled.left_pane_rect.y + scrolled.left_pane_rect.h;
  const microide::workspace::SettingsCategoryViewModel& last = scrolled.categories.back();
  Expect(last.rect.y >= scrolled.left_pane_rect.y - 0.5f &&
             last.rect.y + last.rect.h <= scrolled_pane_bottom + 0.5f,
         "the tail category becomes fully visible after scrolling to the bottom");
  Expect(scrolled.categories.front().rect.y < scrolled.left_pane_rect.y - 0.5f,
         "the first category scrolls above the pane top");
}

void TestSettingsOverlaySectionHeaderAndSubsections() {
  WorkspaceContext context;
  RenderViewModelBuilder builder(context);
  TextRenderer text_renderer;
  const auto layout = ComputeLayout(1280.0f, 720.0f, true, true, 280.0f, 160.0f,
                                    LayoutModeInputs{}, true);

  SettingsViewService service;
  service.OpenSettings();
  ShowSettingsTab(context);
  std::vector<SettingsOverlayRow> rows;
  SettingsOverlayRow master;
  master.id = "lsp.enabled";
  master.label = "Enable Language Server";
  master.group = "LSP";
  rows.push_back(master);
  SettingsOverlayRow feat_a;
  feat_a.id = "lsp.hover.enabled";
  feat_a.label = "Hover";
  feat_a.group = "LSP → Features";
  rows.push_back(feat_a);
  SettingsOverlayRow feat_b;
  feat_b.id = "lsp.completion.enabled";
  feat_b.label = "Completion";
  feat_b.group = "LSP → Features";
  rows.push_back(feat_b);
  service.RebuildSettingsRows({}, {}, {}, rows);

  const auto& categories = service.Categories();
  const auto lsp_it = std::find(categories.begin(), categories.end(), "LSP");
  Expect(lsp_it != categories.end(), "the LSP group should derive an LSP category");
  service.SetSelectedCategory(static_cast<int>(std::distance(categories.begin(), lsp_it)));

  const auto vm = builder.BuildSettingsOverlay(layout, service, text_renderer);
  Expect(vm.section_title == "LSP", "the header band shows the selected category title");
  Expect(!vm.section_subtitle.empty(), "known sections carry a one-line subtitle");
  Expect(vm.section_header_rect.h > 0.0f && vm.right_pane_rect.y >= vm.section_header_rect.y +
                                                                        vm.section_header_rect.h -
                                                                        0.5f,
         "value rows start below the fixed header band");

  const SettingsRowViewModel* master_vm = nullptr;
  const SettingsRowViewModel* hover_vm = nullptr;
  const SettingsRowViewModel* completion_vm = nullptr;
  for (const SettingsRowViewModel& row : vm.rows) {
    if (row.id == "lsp.enabled") master_vm = &row;
    else if (row.id == "lsp.hover.enabled") hover_vm = &row;
    else if (row.id == "lsp.completion.enabled") completion_vm = &row;
  }
  Expect(master_vm != nullptr && hover_vm != nullptr && completion_vm != nullptr,
         "all injected LSP rows should be built");
  Expect(master_vm->group_subheader.empty(),
         "the bare-group master row gets no subsection sub-header");
  Expect(hover_vm->group_subheader == "Features",
         "the first row of the Features subsection carries its sub-header");
  Expect(completion_vm->group_subheader.empty(),
         "later rows of the same subsection do not repeat the sub-header");
  Expect(hover_vm->row_rect.y > master_vm->row_rect.y + master_vm->row_rect.h - 0.5f,
         "the Features sub-header pushes its first row down below the master row");
}

void TestSettingsOverlayQueryFilterIsCaseInsensitive() {
  SettingsViewService service;
  service.OpenSettings();

  std::vector<SettingsOverlayRow> rows;
  SettingsOverlayRow theme;
  theme.id = "editor.colorScheme";
  theme.label = "Color Theme";
  rows.push_back(theme);
  SettingsOverlayRow tabs;
  tabs.id = "editor.tabSize";
  tabs.label = "Tab Width";
  rows.push_back(tabs);

  service.SetQuery("THEME");
  service.RebuildSettingsRows({}, {}, {}, rows);
  Expect(service.VisibleRowCount() == 1, "uppercase query should match the mixed-case label");

  service.SetQuery("tabsize");
  service.RebuildSettingsRows({}, {}, {}, rows);
  Expect(service.VisibleRowCount() == 1, "lowercase query should match the camelCase row id");

  service.SetQuery("");
  service.RebuildSettingsRows({}, {}, {}, rows);
  Expect(service.VisibleRowCount() == 2, "empty query should keep every row");
  service.SetQuery("zzz-nomatch");
  service.RebuildSettingsRows({}, {}, {}, rows);
  Expect(service.VisibleRowCount() == 0, "a non-matching query should hide every row");
}

void TestSettingsOverlayCategoryIndexIsRebuiltPerFilter() {
  SettingsViewService service;
  service.OpenSettings();

  std::vector<SettingsOverlayRow> rows;
  SettingsOverlayRow a;
  a.id = "editor.a";
  a.label = "Editor Alpha";
  a.group = "Editor";
  rows.push_back(a);
  SettingsOverlayRow b;
  b.id = "editor.b";
  b.label = "Editor Beta";
  b.group = "Editor";
  rows.push_back(b);
  SettingsOverlayRow c;
  c.id = "lsp.c";
  c.label = "Lsp Gamma";
  c.group = "LSP";
  rows.push_back(c);

  service.SetQuery("");
  service.RebuildSettingsRows({}, {}, {}, rows);
  Expect(service.RowCountInCategory(0) == 2, "the first category should hold both Editor rows");
  Expect(service.RowCountInCategory(1) == 1, "the second category should hold the single LSP row");
  const SettingsOverlayRow* r00 = service.RowAtVisibleIndex(0, 0);
  const SettingsOverlayRow* r01 = service.RowAtVisibleIndex(0, 1);
  const SettingsOverlayRow* r10 = service.RowAtVisibleIndex(1, 0);
  Expect(r00 != nullptr && r00->id == "editor.a", "category 0 row 0 is editor.a");
  Expect(r01 != nullptr && r01->id == "editor.b", "category 0 row 1 is editor.b");
  Expect(r10 != nullptr && r10->id == "lsp.c", "category 1 row 0 is lsp.c");
  Expect(service.RowAtVisibleIndex(0, 2) == nullptr, "out-of-range row index returns null");
  Expect(service.RowAtVisibleIndex(2, 0) == nullptr, "out-of-range category returns null");

  service.SetQuery("lsp.c");
  service.RebuildSettingsRows({}, {}, {}, rows);
  Expect(service.RowCountInCategory(0) == 1, "after filtering, category 0 holds only the LSP row");
  Expect(service.RowCountInCategory(1) == 0, "the second category no longer exists after filtering");
  const SettingsOverlayRow* filtered = service.RowAtVisibleIndex(0, 0);
  Expect(filtered != nullptr && filtered->id == "lsp.c",
         "the rebuilt index resolves the surviving LSP row");
}

void TestFittingTailStartMeasuresOnlyWhatCanShow() {
  std::size_t measured_bytes = 0;
  const auto measure = [&](std::string_view text) {
    measured_bytes += text.size();
    return static_cast<float>(text.size()) * 7.0f;
  };
  const std::string long_value = std::string(100000, 'y') + "TAIL";
  const std::size_t start = workspace::FittingTailStart(long_value, 70.0f, measure);
  Expect(start == long_value.size() - 10, "the tail that fits is its last ten characters, got " +
                                              std::to_string(long_value.size() - start));
  Expect(measured_bytes < 100000 * 4, "and finding it measures about the text once, not every suffix: " +
                                          std::to_string(measured_bytes) + " bytes");

  measured_bytes = 0;
  Expect(workspace::FittingTailStart("short", 70.0f, measure) == 0, "a value that fits is drawn whole");
  Expect(workspace::FittingTailStart("xyz", 5.0f, measure) == 3, "nothing fits: nothing is drawn");
  const std::string wide = "a\xc3\xa9\xc3\xa9\xc3\xa9";
  const std::size_t wide_start = workspace::FittingTailStart(wide, 3 * 7.0f, measure);
  Expect(wide_start == 1 || (wide_start > 1 && (static_cast<unsigned char>(wide[wide_start]) & 0xC0) != 0x80),
         "the tail starts on a character boundary, at " + std::to_string(wide_start));
}

void TestAFieldsTextNeverStartsWithALoneCombiningMark() {
  const auto measure = [](std::string_view text) {
    return static_cast<float>(microide::util::GridCellCount(text)) * 7.0f;
  };
  const std::string text = "abcde\xCC\x81" "fg";
  for (const float width : {14.0f, 15.0f, 20.0f}) {
    const std::size_t start = workspace::FittingTailStart(text, width, measure);
    Expect(text.substr(start) == "fg", "the tail keeps a mark with its letter or leaves both: " + text.substr(start));
  }
  render::TextRenderer renderer;
  editor::SingleLineEditor field;
  field.SetText(text);
  field.MoveEnd();
  const float cell = renderer.CharWidth();
  Expect(workspace::ComputeSingleLineViewMetrics(renderer, field, "", 2.5f * cell).displayed_text == "fg",
         "and so does the window around the caret");
}

void TestSingleLineViewMetricsCaretWindow() {
  using microide::workspace::ComputeSingleLineViewMetrics;
  TextRenderer text_renderer;
  editor::SingleLineEditor editor;
  editor.SetText("abcdefgh");

  {
    editor.MoveEnd();
    const auto metrics = ComputeSingleLineViewMetrics(text_renderer, editor, "> ", 400.0f);
    Expect(metrics.displayed_text == "> abcdefgh", "a wide field shows prefix and body whole");
    Expect(metrics.cursor_x == 80.0f, "the caret x is the measured width of everything left of it");
  }

  {
    editor.MoveEnd();
    const auto metrics = ComputeSingleLineViewMetrics(text_renderer, editor, "> ", 32.0f);
    Expect(metrics.displayed_text == "efgh", "a narrow field scrolls to keep the caret visible");
    Expect(metrics.cursor_x == 32.0f, "the caret sits at the right edge of the fitted window");
  }

  {
    editor.MoveEnd();
    const auto metrics = ComputeSingleLineViewMetrics(text_renderer, editor, "> ", 4.0f);
    Expect(metrics.displayed_text.empty(),
           "a field narrower than one glyph shows nothing rather than reading past the end");
    Expect(metrics.cursor_x == 0.0f, "with nothing to its left the caret sits at x=0");
    Expect(!metrics.selection_bytes.has_value(), "an empty window clips any selection away");
  }

  {
    editor.MoveEnd();
    editor.SelectAll();
    const auto clipped = ComputeSingleLineViewMetrics(text_renderer, editor, "> ", 32.0f);
    Expect(clipped.displayed_text == "efgh", "the window is unchanged by the selection");
    Expect(clipped.selection_bytes.has_value() && clipped.selection_bytes->first == 0 &&
               clipped.selection_bytes->second == 4,
           "a selection wider than the window is clipped to the window's own byte range");

    const auto whole = ComputeSingleLineViewMetrics(text_renderer, editor, "> ", 400.0f);
    Expect(whole.selection_bytes.has_value() && whole.selection_bytes->first == 2 &&
               whole.selection_bytes->second == 10,
           "in a full window the selection is offset past the prefix, which is never selectable");
  }
}

void TestWindowTitleIsValidUtf8ForAnyFileName() {
  std::string title;
  microide::workspace::ComposeWindowTitle(title, "compare: .git\xF0\x9F\x98\x80\xF0\x9F", true, "taskflow");
  Expect(microide::util::IsValidUtf8(title), "the window title is valid UTF-8: " + title);
  Expect(title == "\u25CF compare: .git\xF0\x9F\x98\x80\xEF\xBF\xBD\xEF\xBF\xBD \u2014 taskflow \u2014 microide",
         "the cut emoji's bytes read U+FFFD, the rest as before: " + title);
}

void TestAGitPanelLaysOutNothingBelowItsSidebar() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(800, 400);
  const render::Theme theme{};
  render::TextRenderer text;
  text.EnsureInitialized(canvas.renderer());
  auto presentation = std::make_shared<workspace::GitSidebarPresentation>();
  presentation->view_model.commit_summary_line = "3 files staged";
  for (int i = 0; i < 8; ++i) {
    presentation->view_model.summary_lines.push_back("banner line " + std::to_string(i));
  }
  const SDL_FRect sidebar{0.0f, 57.0f, 335.0f, 132.0f};
  workspace::PreparedFrameState frame;
  workspace::GitPanelInputs inputs;
  inputs.renderer = canvas.renderer();
  inputs.visible = true;
  inputs.sidebar = sidebar;
  inputs.presentation = presentation;
  inputs.theme = &theme;
  inputs.text_renderer = &text;
  inputs.pointer_over = [](const SDL_FRect&) { return false; };
  inputs.damage = [](const SDL_FRect&) {};
  workspace::PrepareGitPanelFrame(frame, inputs);
  const float bottom = sidebar.y + sidebar.h;
  for (const workspace::GitPanelTextPaint& line : frame.git_panel.lines) {
    Expect(line.rect.y < bottom, "soak bedd85542dec: a git panel line at y=" + std::to_string(line.rect.y) +
                                     " lies below the " + std::to_string(bottom) +
                                     " px sidebar's bottom, where it can only paint outside the sidebar");
  }
  for (const SDL_FRect& control : {frame.git_panel.branch_chip.rect, frame.git_panel.commit.rect}) {
    Expect(control.y < bottom, "a git panel control at y=" + std::to_string(control.y) + " lies below the sidebar");
  }
}

void TestTheBranchChipDrawsItsCountsBesideArrowGlyphs() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(800, 400);
  const render::Theme theme = render::MakeDefaultTheme();
  render::TextRenderer text;
  text.EnsureInitialized(canvas.renderer());
  const SDL_FRect sidebar{0.0f, 60.0f, 320.0f, 300.0f};
  struct Painted {
    SDL_FRect chip{};
    std::vector<std::string> texts;
    int arrow_strokes = 0;
    bool typed_arrow = false;
    bool chip_boxed = false;
    bool chip_filled = false;
    bool commit_boxed = false;
    bool commit_filled = false;
  };
  const auto paint = [&](int behind, int ahead) {
    auto presentation = std::make_shared<workspace::GitSidebarPresentation>();
    presentation->view_model.branch_button_label = "main";
    presentation->view_model.branch_behind = behind;
    presentation->view_model.branch_ahead = ahead;
    workspace::PreparedFrameState frame;
    workspace::GitPanelInputs inputs;
    inputs.renderer = canvas.renderer();
    inputs.visible = true;
    inputs.repository = true;
    inputs.sidebar = sidebar;
    inputs.presentation = presentation;
    inputs.theme = &theme;
    inputs.text_renderer = &text;
    inputs.pointer_over = [](const SDL_FRect&) { return false; };
    inputs.damage = [](const SDL_FRect&) {};
    workspace::PrepareGitPanelFrame(frame, inputs);
    Painted painted;
    painted.chip = frame.git_panel.branch_chip.rect;
    std::vector<render::RecordedDraw> draws;
    {
      const render::DrawRecorder recorder(draws, true);
      workspace::PaintGitPanel(canvas.renderer(), frame, theme, text);
    }
    const SDL_FRect& chip = painted.chip;
    const SDL_FRect& commit = frame.git_panel.commit.rect;
    const auto covers = [](const render::RecordedDraw& draw, const SDL_FRect& rect) {
      return draw.extent.x == rect.x && draw.extent.y == rect.y && draw.extent.w == rect.w &&
             draw.extent.h == rect.h;
    };
    for (const render::RecordedDraw& draw : draws) {
      painted.chip_boxed = painted.chip_boxed || (draw.what.starts_with("outline at ") && covers(draw, chip));
      painted.chip_filled = painted.chip_filled || (draw.what.starts_with("fill at ") && covers(draw, chip));
      painted.commit_boxed = painted.commit_boxed || (draw.what.starts_with("outline at ") && covers(draw, commit));
      painted.commit_filled = painted.commit_filled || (draw.what.starts_with("fill at ") && covers(draw, commit));
      const bool inside = draw.extent.x >= chip.x && draw.extent.x + draw.extent.w <= chip.x + chip.w &&
                          draw.extent.y >= chip.y && draw.extent.y + draw.extent.h <= chip.y + chip.h;
      if (!inside) {
        continue;
      }
      const bool is_rect = draw.what.starts_with("fill at ") || draw.what.starts_with("outline at ");
      if (is_rect) {
        painted.arrow_strokes += draw.what.starts_with("outline at ") && draw.extent.w == 4.0f &&
                                 draw.extent.h == 5.0f;
        continue;
      }
      painted.typed_arrow = painted.typed_arrow || draw.what.find("↑") != std::string::npos ||
                            draw.what.find("↓") != std::string::npos;
      painted.texts.push_back(draw.what.substr(0, draw.what.find(" at ")));
    }
    return painted;
  };
  const auto has = [](const Painted& painted, std::string_view text) {
    return std::find(painted.texts.begin(), painted.texts.end(), text) != painted.texts.end();
  };

  const Painted diverged = paint(2, 3);
  Expect(diverged.chip.w > 0.0f, "a repository's Changes header lays out the branch chip");
  Expect(has(diverged, "main") && has(diverged, "2") && has(diverged, "3"),
         "the chip draws the branch name and each count as its own text");
  Expect(diverged.arrow_strokes == 4, "each count has an arrow glyph of two strokes beside it, drew " +
                                          std::to_string(diverged.arrow_strokes) + " strokes");
  Expect(!diverged.typed_arrow, "no arrow character is drawn as text");
  Expect(!diverged.chip_boxed && !diverged.chip_filled,
         "the branch chip is a plain text action: no border, and no fill until the pointer is on it");
  Expect(diverged.commit_filled && !diverged.commit_boxed,
         "Commit is the header's one filled button, and it has no border either");

  const Painted level = paint(0, 0);
  Expect(has(level, "main") && level.texts.size() == 1 && level.arrow_strokes == 0,
         "a branch level with its upstream shows its name alone");

  const Painted ahead_only = paint(0, 12);
  Expect(has(ahead_only, "12") && ahead_only.arrow_strokes == 2, "a branch only ahead shows one count and one arrow");
}

void TestASidebarMeterRowRepaintsWithItsFigureAndKeepsItsDetailWhole() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 120);
  render::Theme theme{};
  theme.surface_background = SDL_Color{10, 10, 10, 255};
  theme.row_highlight = SDL_Color{30, 30, 30, 255};
  theme.border = SDL_Color{90, 90, 90, 255};
  theme.diff_added = SDL_Color{0, 200, 0, 255};
  theme.diagnostic_warning = SDL_Color{220, 160, 0, 255};
  theme.diagnostic_error = SDL_Color{230, 0, 0, 255};
  theme.text_secondary = SDL_Color{200, 200, 200, 255};
  theme.text_muted = SDL_Color{150, 150, 150, 255};
  render::TextRenderer text;
  text.EnsureInitialized(canvas.renderer());

  using Meter = workspace::SidebarRowMeter;
  struct Row {
    std::string label;
    std::string detail;
    std::optional<Meter> meter;
  };
  std::vector<Row> rows = {{"Memory", "36.2 / 61.4 GB", Meter{.permille = 590}},
                           {std::string(80, 'w'), "75.5%   12 MB", std::nullopt}};
  const SDL_FRect sidebar{0.0f, 0.0f, 300.0f, 120.0f};
  workspace::ScrollableListLayout list;
  list.list_rect = SDL_FRect{10.0f, 20.0f, 280.0f, 80.0f};
  list.row_x = 10.0f;
  list.row_y = 20.0f;
  list.row_width = 280.0f;
  list.row_step = 20.0f;
  list.row_height = 18.0f;
  list.visible_units = 4.0f;
  list.visible_rows = 4;

  workspace::PreparedFrameState frame;
  std::vector<SDL_FRect> damaged;
  const auto prepare = [&] {
    damaged.clear();
    workspace::SidebarListInputs inputs;
    inputs.renderer = canvas.renderer();
    inputs.visible = true;
    inputs.sidebar = sidebar;
    inputs.list = list;
    inputs.row_count = rows.size();
    inputs.selected_index = rows.size();
    inputs.row_at = [&](std::size_t i) {
      return workspace::SidebarListRow{
          .primary = rows[i].label, .secondary = rows[i].detail, .depth = 1, .trailing = true, .meter = rows[i].meter};
    };
    inputs.theme = &theme;
    inputs.text_renderer = &text;
    inputs.pointer_over = [](const SDL_FRect&) { return false; };
    inputs.damage = [&](const SDL_FRect& rect) { damaged.push_back(rect); };
    workspace::PrepareSidebarListFrame(frame, inputs);
  };
  const auto count = [&](SDL_Color color, const SDL_FRect& within) {
    SDL_FlushRenderer(canvas.renderer());
    SDL_Surface* surface = canvas.surface();
    const SDL_PixelFormatDetails* format = SDL_GetPixelFormatDetails(surface->format);
    std::size_t found = 0;
    for (int y = static_cast<int>(within.y); y < static_cast<int>(within.y + within.h); ++y) {
      for (int x = static_cast<int>(within.x); x < static_cast<int>(within.x + within.w); ++x) {
        Uint8 r = 0;
        Uint8 g = 0;
        Uint8 b = 0;
        const Uint32 pixel = *reinterpret_cast<const Uint32*>(static_cast<const Uint8*>(surface->pixels) +
                                                               y * surface->pitch + x * 4);
        SDL_GetRGB(pixel, format, nullptr, &r, &g, &b);
        found += r == color.r && g == color.g && b == color.b ? 1 : 0;
      }
    }
    return found;
  };
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  const auto paint = [&] {
    workspace::detail::FillRect(canvas.renderer(), sidebar, theme.surface_background);
    workspace::PaintSidebarList(canvas.renderer(), frame, theme, text);
  };

  prepare();
  prepare();
  Expect(damaged.empty(), "a settled list derives no damage");
  const SDL_FRect meter_row = frame.sidebar_list.rows[0].rect;
  const SDL_FRect long_row = frame.sidebar_list.rows[1].rect;
  paint();
  const std::size_t filled = count(theme.diff_added, meter_row);
  Expect(filled > 0 && count(theme.diff_added, long_row) == 0,
         "the meter's fill is drawn green in its row, and only there");
#if MICROIDE_HAS_SDL3_TTF
  const SDL_FRect right_end{long_row.x + long_row.w - 40.0f, long_row.y, 34.0f, long_row.h};
  Expect(count(theme.surface_background, right_end) < static_cast<std::size_t>(right_end.w * right_end.h),
         "a label too long for the row gives way to the detail at the right edge");
#endif

  rows[0].meter = Meter{.permille = 900};
  prepare();
  Expect(damaged.size() == 1 && damaged.front().y == meter_row.y && damaged.front().h == meter_row.h,
         "a meter that moved damages its own row: " + std::to_string(damaged.size()));
  paint();
  Expect(count(theme.diff_added, meter_row) > filled, "and its fill grew");

  rows[0].meter = Meter{.permille = 900, .level = Meter::Level::High};
  prepare();
  Expect(damaged.size() == 1, "a level that rose damages the row");
  paint();
  Expect(count(theme.diff_added, meter_row) == 0 && count(theme.diagnostic_warning, meter_row) > filled,
         "and is drawn yellow");

  rows[0].meter = Meter{.permille = 900, .level = Meter::Level::Critical};
  prepare();
  Expect(damaged.size() == 1, "and again when it is critical");
  paint();
  Expect(count(theme.diagnostic_warning, meter_row) == 0 && count(theme.diagnostic_error, meter_row) > filled,
         "drawn red");

  rows[0].meter.reset();
  prepare();
  Expect(damaged.size() == 1, "a figure that stopped being reported damages the row");
  paint();
  Expect(count(theme.diagnostic_error, meter_row) == 0, "and leaves no bar");

  rows[0].meter = Meter{.permille = 500};
  list.row_width = 150.0f;
  prepare();
  paint();
  Expect(count(theme.diff_added, frame.sidebar_list.rows[0].rect) == 0,
         "a row with no room between its label and its figure draws no stub of a bar");

  const std::vector<render::PaintOverrun> overruns = render::TakePaintOverruns();
  render::SetPaintOverrunRecording(was);
  Expect(overruns.empty(), "no row drew outside itself" +
                               (overruns.empty() ? std::string() : ": " + overruns.front().element));
}

void TestAWrappedSidebarRowFitsATrailingDetailWiderThanItself() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(320, 120);
  render::Theme theme{};
  render::TextRenderer text;
  text.EnsureInitialized(canvas.renderer());
  workspace::ScrollableListLayout list;
  list.list_rect = SDL_FRect{10.0f, 20.0f, 220.0f, 80.0f};
  list.row_x = 10.0f;
  list.row_y = 20.0f;
  list.row_width = 220.0f;
  list.row_step = 20.0f;
  list.row_height = 18.0f;
  list.visible_units = 4.0f;
  list.visible_rows = 4;
  const std::string message = "expected a semicolon after this statement";
  const std::string detail = "chaos-lsp(" + std::string(120, 'x') + ") 12:4";

  const std::function<workspace::SidebarListRow(std::size_t)> row_at = [&](std::size_t) {
    return workspace::SidebarListRow{.primary = message,
                                     .secondary = detail,
                                     .depth = 1,
                                     .trailing = true,
                                     .glyph = workspace::SidebarRowGlyph::Error,
                                     .max_lines = 2};
  };
  list.wrap = workspace::WrapSidebarListRows(1, 1, row_at, list.row_width, text);

  workspace::PreparedFrameState frame;
  workspace::SidebarListInputs inputs;
  inputs.renderer = canvas.renderer();
  inputs.visible = true;
  inputs.sidebar = SDL_FRect{0.0f, 0.0f, 240.0f, 120.0f};
  inputs.list = list;
  inputs.row_count = 1;
  inputs.selected_index = 1;
  inputs.row_at = row_at;
  inputs.theme = &theme;
  inputs.text_renderer = &text;
  inputs.pointer_over = [](const SDL_FRect&) { return false; };
  inputs.damage = [](const SDL_FRect&) {};
  workspace::PrepareSidebarListFrame(frame, inputs);

  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  workspace::PaintSidebarList(canvas.renderer(), frame, theme, text);
  const std::vector<render::PaintOverrun> overruns = render::TakePaintOverruns();
  render::SetPaintOverrunRecording(was);
  Expect(!frame.sidebar_list.rows.empty() && frame.sidebar_list.rows[0].line_count > 0,
         "a diagnostic row takes the wrapped path");
  Expect(overruns.empty(), "a trailing detail wider than its wrapped row is fitted, not drawn from far left of it "
                           "(soak ade75e1c2a4f)" +
                               (overruns.empty() ? std::string()
                                                 : ": drew from x " + std::to_string(overruns.front().draw_rect.x)));
}

void TestADiagnosticRowWrapsOnlyTheLinesItShows() {
  render::TextRenderer text;
  const std::string message(20000, 'x');
  const std::function<workspace::SidebarListRow(std::size_t)> row_at = [&](std::size_t) {
    return workspace::SidebarListRow{.primary = message,
                                     .secondary = "chaos 1:1",
                                     .depth = 1,
                                     .trailing = true,
                                     .glyph = workspace::SidebarRowGlyph::Error,
                                     .max_lines = 2};
  };
  text.ResetCacheStats();
  const auto wrap = workspace::WrapSidebarListRows(1, 1, row_at, 220.0f, text);
  Expect(wrap->lines.size() == 2 && wrap->lines[0].at == 0 &&
             wrap->lines[1].at + wrap->lines[1].length == message.size(),
         "a diagnostic keeps two lines, the second running to the end of its message for the painter to fit");
  Expect(text.CacheStats().measured_bytes < 4 * 8192, [&] {
    return "wrapping it measures what those two lines need, not the whole message (soak 7668ea621386): " +
           std::to_string(text.CacheStats().measured_bytes) + " bytes";
  });
}

void RegisterRenderViewModelBuilderTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RenderViewModelBuilder/ADiagnosticRowWrapsOnlyTheLinesItShows",
          TestADiagnosticRowWrapsOnlyTheLinesItShows);
  AddTest(tests, "RenderViewModelBuilder/ASidebarMeterRowRepaintsWithItsFigureAndKeepsItsDetailWhole",
          TestASidebarMeterRowRepaintsWithItsFigureAndKeepsItsDetailWhole);
  AddTest(tests, "RenderViewModelBuilder/AWrappedSidebarRowFitsATrailingDetailWiderThanItself",
          TestAWrappedSidebarRowFitsATrailingDetailWiderThanItself);
  AddTest(tests, "RenderViewModelBuilder/AGitPanelLaysOutNothingBelowItsSidebar", TestAGitPanelLaysOutNothingBelowItsSidebar);
  AddTest(tests, "RenderViewModelBuilder/TheBranchChipDrawsItsCountsBesideArrowGlyphs",
          TestTheBranchChipDrawsItsCountsBesideArrowGlyphs);
  AddTest(tests, "RenderViewModelBuilder/WindowTitleIsValidUtf8ForAnyFileName",
          TestWindowTitleIsValidUtf8ForAnyFileName);
  AddTest(tests, "RenderViewModelBuilder/AQuickPicksEmptyStateNamesWhatItLists",
          TestAQuickPicksEmptyStateNamesWhatItLists);
  AddTest(tests, "RenderViewModelBuilder/PickerChromeFitsANarrowOverlay", TestPickerChromeFitsANarrowOverlay);
  AddTest(tests, "RenderViewModelBuilder/APickersSummaryLineFitsItsBox", TestAPickersSummaryLineFitsItsBox);
  AddTest(tests, "RenderViewModelBuilder/SidebarSurfaceResolvesPluginViews", TestSidebarSurfaceResolvesPluginViews);
  AddTest(tests, "RenderViewModelBuilder/SingleLineViewMetricsCaretWindow",
          TestSingleLineViewMetricsCaretWindow);
  AddTest(tests, "RenderViewModelBuilder/AFieldsTextNeverStartsWithALoneCombiningMark",
          TestAFieldsTextNeverStartsWithALoneCombiningMark);
  AddTest(tests, "RenderViewModelBuilder/FittingTailStartMeasuresOnlyWhatCanShow", TestFittingTailStartMeasuresOnlyWhatCanShow);
  AddTest(tests, "RenderViewModelBuilder/SettingsOverlayCategoryIndexIsRebuiltPerFilter",
          TestSettingsOverlayCategoryIndexIsRebuiltPerFilter);
  AddTest(tests, "RenderViewModelBuilder/SettingsOverlayQueryFilterIsCaseInsensitive",
          TestSettingsOverlayQueryFilterIsCaseInsensitive);
  AddTest(tests, "RenderViewModelBuilder/SettingsOverlayCategoryRailScrolls",
          TestSettingsOverlayCategoryRailScrolls);
  AddTest(tests, "RenderViewModelBuilder/SettingsOverlaySectionHeaderAndSubsections",
          TestSettingsOverlaySectionHeaderAndSubsections);
  AddTest(tests, "RenderViewModelBuilder/SettingsOverlayFontPickerBuildsScrollbarOnOverflow",
          TestSettingsOverlayFontPickerBuildsScrollbarOnOverflow);
  AddTest(tests, "RenderViewModelBuilder/SettingsEmptyStateIsShownOnlyWhereItFits",
          TestSettingsEmptyStateIsShownOnlyWhereItFits);
  AddTest(tests, "RenderViewModelBuilder/SettingsBandsAreLaidOutOnlyWhereTheyFit",
          TestSettingsBandsAreLaidOutOnlyWhereTheyFit);
  AddTest(tests, "RenderViewModelBuilder/SettingsSectionHeaderStaysInsideAShortView",
          TestSettingsSectionHeaderStaysInsideAShortView);
  AddTest(tests, "RenderViewModelBuilder/SettingsFontPickerStaysInsideWhenItsRowScrollsAway",
          TestSettingsFontPickerStaysInsideWhenItsRowScrollsAway);
  AddTest(tests, "RenderViewModelBuilder/SettingsOverlayFontPickerStaysInsideAShortOverlay",
          TestSettingsOverlayFontPickerStaysInsideAShortOverlay);
  AddTest(tests, "RenderViewModelBuilder/AnOutputSnippetRowDrawsItsHighlightedCodeInsideItself",
          TestAnOutputSnippetRowDrawsItsHighlightedCodeInsideItself);
  AddTest(tests, "RenderViewModelBuilder/AStripTabNeverDrawsOutsideItself", TestAStripTabNeverDrawsOutsideItself);
  AddTest(tests, "RenderViewModelBuilder/AShortStripTabDrawsNothingOutsideItself",
          TestAShortStripTabDrawsNothingOutsideItself);
  AddTest(tests, "RenderViewModelBuilder/APanelTabSlidingPastTheHeaderStaysInsideThePanel",
          TestAPanelTabSlidingPastTheHeaderStaysInsideThePanel);
  AddTest(tests, "RenderViewModelBuilder/TheWelcomePageIsTextOnlyWithLinksInTheAccent",
          TestTheWelcomePageIsTextOnlyWithLinksInTheAccent);
  AddTest(tests, "RenderViewModelBuilder/TheWelcomePageDrawsNothingOutsideItsSurface",
          TestTheWelcomePageDrawsNothingOutsideItsSurface);
  AddTest(tests, "RenderViewModelBuilder/TheWelcomeSubtitleShortensThePathAndNeverTheHost",
          TestTheWelcomeSubtitleShortensThePathAndNeverTheHost);
  AddTest(tests, "RenderViewModelBuilder/TheFoldedDockLineDropsTheHostBeforeCuttingIt",
          TestTheFoldedDockLineDropsTheHostBeforeCuttingIt);
  AddTest(tests, "RenderViewModelBuilder/AWrappedHintDrawsNothingOutsideItsBox",
          TestAWrappedHintDrawsNothingOutsideItsBox);
  AddTest(tests, "RenderViewModelBuilder/TheFramesGitSidebarIsNotChangedByAMidFrameRebuild",
          TestTheFramesGitSidebarIsNotChangedByAMidFrameRebuild);
  AddTest(tests, "RenderViewModelBuilder/SettingsOverlayFooterReportsCountsAndKeys",
          TestSettingsOverlayFooterReportsCountsAndKeys);
  AddTest(tests, "RenderViewModelBuilder/FilteredCountSummaryWording",
          TestFilteredCountSummaryWording);
  AddTest(tests, "RenderViewModelBuilder/EmptyPickerStatesAreNotStatedTwice",
          TestEmptyPickerStatesAreNotStatedTwice);
  AddTest(tests, "RenderViewModelBuilder/BottomPanelCarriesEmptyStateHints",
          TestBottomPanelCarriesEmptyStateHints);
  AddTest(tests, "RenderViewModelBuilder/SettingsOverlayControlValueIsPrecomputed",
          TestSettingsOverlayControlValueIsPrecomputed);
  AddTest(tests, "RenderViewModelBuilder/SettingsOverlayCheckboxAgreesWithTheToggle",
          TestSettingsOverlayCheckboxAgreesWithTheToggle);
  AddTest(tests, "RenderViewModelBuilder/SettingsOverlayRowKeepsItsControlsInsideItAtAnyWidth",
          TestSettingsOverlayRowKeepsItsControlsInsideItAtAnyWidth);
  AddTest(tests, "RenderViewModelBuilder/SettingsRowDescriptionIsOneLine", TestSettingsRowDescriptionIsOneLine);
  AddTest(tests, "RenderViewModelBuilder/PrefersSemanticOccurrencesOverWordScan",
          TestBuilderPrefersSemanticOccurrencesOverWordScan);
  AddTest(tests, "RenderViewModelBuilder/OccurrencesFollowAReloadedDocument",
          TestBuilderOccurrencesFollowAReloadedDocument);
  AddTest(tests, "RenderViewModelBuilder/OccurrencesFollowTheCaretToAnotherOne",
          TestBuilderOccurrencesFollowTheCaretToAnotherOne);
  AddTest(tests, "RenderViewModelBuilder/OccurrencesFollowAFold", TestBuilderOccurrencesFollowAFold);
  AddTest(tests, "RenderViewModelBuilder/StickyLinesFollowAnotherDocument",
          TestBuilderStickyLinesFollowAnotherDocument);
  AddTest(tests, "RenderViewModelBuilder/WelcomeViewIsRegistrySourcedWithRecents",
          TestBuilderWelcomeViewIsRegistrySourcedWithRecents);
  AddTest(tests, "RenderViewModelBuilder/WelcomeViewNamesRemoteProjectsByHost",
          TestBuilderWelcomeViewNamesRemoteProjectsByHost);
  AddTest(tests, "RenderViewModelBuilder/WelcomeViewPrunesMissingRecents",
          TestBuilderWelcomeViewPrunesMissingRecents);
  AddTest(tests, "RenderViewModelBuilder/WelcomeViewIsMemoized",
          TestBuilderWelcomeViewIsMemoized);
  AddTest(tests, "RenderViewModelBuilder/WelcomeViewProjectHomeShowsRecentFiles",
          TestBuilderWelcomeViewProjectHomeShowsRecentFiles);
  AddTest(tests, "RenderViewModelBuilder/WelcomeRecentFilesShowProjectRelativeFolders",
          TestBuilderWelcomeRecentFilesShowProjectRelativeFolders);
  AddTest(tests, "RenderViewModelBuilder/ComputeWelcomeLayoutProducesHitRegions",
          TestComputeWelcomeLayoutProducesHitRegions);
  AddTest(tests, "RenderViewModelBuilder/ConstructsAllSurfaceViewModels",
          TestBuilderConstructsAllSurfaceViewModels);
  AddTest(tests, "RenderViewModelBuilder/OverlayOwnsPickerRowsAndChrome",
          TestBuildOverlaySurfaceOwnsPickerRowsAndChrome);
  AddTest(tests, "RenderViewModelBuilder/OverlayBoundsALongSecondaryColumnToTheRow",
          TestBuildOverlaySurfaceBoundsALongSecondaryColumnToTheRow);
  AddTest(tests, "RenderViewModelBuilder/OverlayComposesCompletion", TestBuildOverlaySurfaceComposesCompletion);
  AddTest(tests, "RenderViewModelBuilder/CodeActionsHaveNoTitleRow", TestCodeActionsHaveNoTitleRow);
  AddTest(tests, "RenderViewModelBuilder/OverlayFindWidgetSubmodel",
          TestBuildOverlaySurfaceFindWidgetSubmodel);
  AddTest(tests, "RenderViewModelBuilder/DebugPaneWiresEverySectionModel",
          TestBuildDebugPaneSurfaceWiresEverySectionModel);
  AddTest(tests, "RenderViewModelBuilder/SidebarFallbacksAreViewsIntoStableStorage",
          TestBuildSidebarSurfaceFallbacksAreViewsIntoStableStorage);
  AddTest(tests, "RenderViewModelBuilder/ProjectSearchSidebarStatusFitsSidebarWidth",
          TestProjectSearchSidebarStatusFitsSidebarWidth);
  AddTest(tests, "RenderViewModelBuilder/WrappedPlaceholderWrapsInsteadOfTruncating",
          TestWrappedPlaceholderWrapsInsteadOfTruncating);
  AddTest(tests, "RenderViewModelBuilder/AWrappedLineHoldingOneLongWordStaysInItsBox",
          TestAWrappedLineHoldingOneLongWordStaysInItsBox);
  AddTest(tests, "RenderViewModelBuilder/StatusBarSurfacesTooltipFromService",
          TestBuilderStatusBarSurfacesTooltipFromService);
  AddTest(tests, "RenderViewModelBuilder/MarksExecutionLineOnlyForMatchingFile",
          TestBuilderMarksExecutionLineOnlyForMatchingFile);
  AddTest(tests, "RenderViewModelBuilder/MarksConditionalAndLogpointGutterDots",
          TestBuilderMarksConditionalAndLogpointGutterDots);
  AddTest(tests, "RenderViewModelBuilder/InsetGapsEmptyWithoutPluginPresentation",
          TestBuilderInsetGapsEmptyWithoutPluginPresentation);
}

}
