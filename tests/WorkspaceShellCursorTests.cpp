#include "TestSupport.h"
#include "support/ProjectSearchWait.h"
#include "TestSupportSdl.h"
#include "perf/AllocationCounter.h"
#include "WorkspaceShellEventHelpers.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <chrono>
#include <filesystem>
#include <thread>

namespace microide::tests {
namespace {

using microide::workspace::StatusBarSegmentId;

using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;
using microide::workspace::BottomPanelResizeHandleRect;
using microide::workspace::BottomPanelResizeCursorRect;
using microide::workspace::BottomPanelResizeHitRect;
using microide::workspace::Contains;
using microide::workspace::EditorSplitOrientation;
using microide::workspace::RectsEqual;
using microide::workspace::SidebarResizeCursorRect;
using microide::workspace::SidebarResizeHandleRect;
using microide::workspace::SidebarResizeHitRect;
using microide::workspace::WindowControlButtonHitRect;
using microide::workspace::WorkspaceShell;

void TestWorkspaceShellCursorUpdatesWhenBottomPanelHidesWithoutMotion() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::SetWindowChromeEnabled(shell, true);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::EnsureTerminalTab(shell);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  const SDL_FRect panel_visual = BottomPanelResizeHandleRect(layout);
  const float x = panel_visual.x + panel_visual.w * 0.5f;
  const float y = panel_visual.y + panel_visual.h * 0.5f;
  Expect(Contains(BottomPanelResizeCursorRect(layout), x, y),
         "cursor regression should target the visible bottom-panel resize seam");

  WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
  Expect(WorkspaceShellTestAccess::CursorKindAtIsNsResize(shell, x, y),
         "resize hit target over the bottom panel should resolve to the vertical resize cursor");
  Expect(WorkspaceShellTestAccess::CachedCursorIsNsResize(shell),
         "resize hit target over the bottom panel should use the vertical resize cursor");
  Expect(WorkspaceShellTestAccess::CursorKindAtIsNsResize(shell, x, y),
         "hit testing should agree with the cached cursor over the panel divider");

  WorkspaceShellTestAccess::CloseTerminalTab(shell, 0);

  WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
  Expect(!WorkspaceShellTestAccess::CachedCursorIsNsResize(shell),
         "hiding the bottom panel should clear a stale vertical resize cursor without pointer motion");
  Expect(WorkspaceShellTestAccess::CursorKindAtIsText(shell, x, y),
         "the same point should now resolve to editor text once the panel is gone");
}

void TestWorkspaceShellCursorRestoresAfterMouseLeave() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::SetWindowChromeEnabled(shell, true);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::EnsureTerminalTab(shell);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  const SDL_FRect panel_visual = BottomPanelResizeHandleRect(layout);
  const float x = panel_visual.x + panel_visual.w * 0.5f;
  const float y = panel_visual.y + panel_visual.h * 0.5f;
  Expect(Contains(BottomPanelResizeCursorRect(layout), x, y),
         "cursor regression should target the visible bottom-panel resize seam");

  (void)SendMouseMotion(shell, x, y, static_cast<SDL_MouseButtonFlags>(0));
  Expect(WorkspaceShellTestAccess::CachedCursorIsNsResize(shell),
         "motion over the panel divider should select the vertical resize cursor");

  (void)SendWindowMouseLeave(shell);
  Expect(WorkspaceShellTestAccess::CachedCursorIsDefault(shell),
         "mouse leave should reset the cached cursor kind");

  (void)SendMouseMotion(shell, x, y, static_cast<SDL_MouseButtonFlags>(0));
  Expect(WorkspaceShellTestAccess::CachedCursorIsNsResize(shell),
         "returning to the divider after mouse leave should restore the resize cursor");
}

void TestWorkspaceShellSettingsOverlayCursorKind() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::SetWindowChromeEnabled(shell, true);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  const float outside_x = layout.editor_surface.x + 4.0f;
  const float outside_y = layout.editor_surface.y + 4.0f;

  WorkspaceShellTestAccess::OpenSettingsTab(shell);
  WorkspaceShellTestAccess::UpdateMouseCursor(shell, outside_x, outside_y);
  Expect(WorkspaceShellTestAccess::CursorKindAtIsDefault(shell, outside_x, outside_y),
         "settings overlay should force the default cursor over the dimmed editor backdrop");

  const SDL_FRect first_row = WorkspaceShellTestAccess::SettingsViewShownRowRect(shell, 0);
  Expect(first_row.w > 0.0f && first_row.h > 0.0f,
         "the settings overlay should expose at least one visible value row");
  const float row_x = first_row.x + first_row.w * 0.5f;
  const float row_y = first_row.y + first_row.h * 0.5f;
  WorkspaceShellTestAccess::UpdateMouseCursor(shell, row_x, row_y);
  Expect(WorkspaceShellTestAccess::CursorKindAtIsPointer(shell, row_x, row_y),
         "settings rows should expose a pointer cursor");

  for (const SDL_FRect& control : WorkspaceShellTestAccess::SettingsHeaderControlRects(shell)) {
    Expect(control.w > 0.0f, "the scope segments and Modified only are laid out at 1280 wide");
    const float x = control.x + control.w * 0.5f;
    const float y = control.y + control.h * 0.5f;
    WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
    Expect(WorkspaceShellTestAccess::CursorKindAtIsPointer(shell, x, y),
           "the Settings header's scope segments and Modified only show a pointer");
  }
}

void TestWorkspaceShellResizeCursorFallsBackOutsideVisibleSeams() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::EnsureTerminalTab(shell);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);

  const SDL_FRect sidebar_visual = SidebarResizeHandleRect(layout);
  Expect(RectsEqual(SidebarResizeHitRect(layout), SidebarResizeCursorRect(layout)),
         "sidebar resize hit rect must equal the cursor rect (no over-extended grab pad)");
  const float sidebar_x = sidebar_visual.x + sidebar_visual.w + 2.0f;
  const float sidebar_y = sidebar_visual.y + sidebar_visual.h * 0.5f;
  Expect(!Contains(SidebarResizeHitRect(layout), sidebar_x, sidebar_y),
         "just outside the seam should fall outside the drag pad");
  Expect(!Contains(SidebarResizeCursorRect(layout), sidebar_x, sidebar_y),
         "sidebar seam regression should probe a point just outside the cursor rect");
  WorkspaceShellTestAccess::UpdateMouseCursor(shell, sidebar_x, sidebar_y);
  Expect(!WorkspaceShellTestAccess::CachedCursorIsEwResize(shell),
         "leaving the visible sidebar seam should clear the horizontal resize cursor promptly");
  Expect(!WorkspaceShellTestAccess::CursorKindAtIsEwResize(shell, sidebar_x, sidebar_y),
         "just outside the sidebar seam the cursor should no longer resolve to horizontal resize");

  const SDL_FRect panel_visual = BottomPanelResizeHandleRect(layout);
  Expect(RectsEqual(BottomPanelResizeHitRect(layout), BottomPanelResizeCursorRect(layout)),
         "panel resize hit rect must equal the cursor rect (no over-extended grab pad)");
  const float panel_x = panel_visual.x + panel_visual.w * 0.5f;
  const float panel_y = panel_visual.y - 2.0f;
  Expect(!Contains(BottomPanelResizeHitRect(layout), panel_x, panel_y),
         "just outside the seam should fall outside the drag pad");
  Expect(!Contains(BottomPanelResizeCursorRect(layout), panel_x, panel_y),
         "panel seam regression should probe a point just outside the cursor rect");
  WorkspaceShellTestAccess::UpdateMouseCursor(shell, panel_x, panel_y);
  Expect(!WorkspaceShellTestAccess::CachedCursorIsNsResize(shell),
         "leaving the visible bottom-panel seam should clear the resize cursor promptly");
  Expect(WorkspaceShellTestAccess::CursorKindAtIsText(shell, panel_x, panel_y),
         "just above the panel seam the editor should reclaim the text cursor");
}

void TestWorkspaceShellWindowControlCursorUsesPaddedHitRect() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::SetWindowChromeEnabled(shell, true);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  const auto minimize_rect = WorkspaceShellTestAccess::MinimizeButtonRect(shell);
  Expect(minimize_rect.has_value(),
         "custom window chrome should expose a minimize button for cursor regression testing");
  const float x = minimize_rect->x - 1.0f;
  const float y = minimize_rect->y + minimize_rect->h * 0.5f;
  Expect(!Contains(*minimize_rect, x, y),
         "window-control regression should probe just outside the painted button");
  Expect(Contains(WindowControlButtonHitRect(*minimize_rect), x, y),
         "window-control regression should stay inside the padded hit rect");

  WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
  Expect(WorkspaceShellTestAccess::CachedCursorIsPointer(shell),
         "window controls should acquire the pointer cursor slightly outside the painted glyph box");
  Expect(WorkspaceShellTestAccess::CursorKindAtIsPointer(shell, x, y),
         "window-control hit testing should use the padded hover target");
  Expect(shell.WindowHitTest(x, y) == SDL_HITTEST_NORMAL,
         "a press there reaches the button instead of dragging the window");
}

void TestWorkspaceShellCustomFrameResizeCursorsMatchHitTest() {
  EnsureDummySdlVideoInitialized();

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::SetWindowChromeEnabled(shell, true);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  const auto expect_cursor = [&](float x,
                                 float y,
                                 SDL_HitTestResult expected_hit,
                                 bool (*kind_at)(WorkspaceShell&, float, float),
                                 bool (*cached_kind)(const WorkspaceShell&),
                                 const char* message) {
    Expect(shell.WindowHitTest(x, y) == expected_hit, message);
    WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
    Expect(kind_at(shell, x, y),
           "custom frame hit-test and cursor kind should agree");
    Expect(cached_kind(shell),
           "custom frame cursor should be cached after updating the mouse cursor");
  };

  expect_cursor(1.0f, 1.0f, SDL_HITTEST_RESIZE_TOPLEFT,
                WorkspaceShellTestAccess::CursorKindAtIsNwResize,
                WorkspaceShellTestAccess::CachedCursorIsNwResize,
                "top-left custom frame edge should resize diagonally");
  expect_cursor(1278.0f, 1.0f, SDL_HITTEST_RESIZE_TOPRIGHT,
                WorkspaceShellTestAccess::CursorKindAtIsNeResize,
                WorkspaceShellTestAccess::CachedCursorIsNeResize,
                "top-right custom frame edge should resize diagonally");
  expect_cursor(1278.0f, 718.0f, SDL_HITTEST_RESIZE_BOTTOMRIGHT,
                WorkspaceShellTestAccess::CursorKindAtIsSeResize,
                WorkspaceShellTestAccess::CachedCursorIsSeResize,
                "bottom-right custom frame edge should resize diagonally");
  expect_cursor(1.0f, 718.0f, SDL_HITTEST_RESIZE_BOTTOMLEFT,
                WorkspaceShellTestAccess::CursorKindAtIsSwResize,
                WorkspaceShellTestAccess::CachedCursorIsSwResize,
                "bottom-left custom frame edge should resize diagonally");
  expect_cursor(640.0f, 1.0f, SDL_HITTEST_RESIZE_TOP,
                WorkspaceShellTestAccess::CursorKindAtIsNResize,
                WorkspaceShellTestAccess::CachedCursorIsNResize,
                "top custom frame edge should use a vertical resize cursor");
  expect_cursor(1278.0f, 360.0f, SDL_HITTEST_RESIZE_RIGHT,
                WorkspaceShellTestAccess::CursorKindAtIsEResize,
                WorkspaceShellTestAccess::CachedCursorIsEResize,
                "right custom frame edge should use a horizontal resize cursor");
  expect_cursor(640.0f, 718.0f, SDL_HITTEST_RESIZE_BOTTOM,
                WorkspaceShellTestAccess::CursorKindAtIsSResize,
                WorkspaceShellTestAccess::CachedCursorIsSResize,
                "bottom custom frame edge should use a vertical resize cursor");
  expect_cursor(1.0f, 360.0f, SDL_HITTEST_RESIZE_LEFT,
                WorkspaceShellTestAccess::CursorKindAtIsWResize,
                WorkspaceShellTestAccess::CachedCursorIsWResize,
                "left custom frame edge should use a horizontal resize cursor");
}

void TestWorkspaceShellStatusBarSegmentsDispatchTheirCommands() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::SetStatusBarGitSnapshot(shell, true, "main", false);
  WorkspaceShellTestAccess::RefreshStatusBar(shell);

  const auto project_rect =
      WorkspaceShellTestAccess::StatusBarSegmentRect(shell, StatusBarSegmentId::Branch);
  Expect(project_rect.has_value(), "the branch segment should be present at this width");
  const float px = project_rect->x + project_rect->w * 0.5f;
  const float py = project_rect->y + project_rect->h * 0.5f;
  Expect(WorkspaceShellTestAccess::CursorKindAtIsPointer(shell, px, py),
         "a segment that runs a command should show the pointer cursor");

  Expect(SendMouseDown(shell, px, py, SDL_BUTTON_LEFT),
         "a click on an actionable status bar segment should be handled");
  Expect(WorkspaceShellTestAccess::SidebarMode(shell) == WorkspaceShell::SidebarMode::Git,
         "clicking the branch segment should open Changes");

  const auto encoding_rect =
      WorkspaceShellTestAccess::StatusBarSegmentRect(shell, StatusBarSegmentId::Encoding);
  if (encoding_rect.has_value()) {
    Expect(WorkspaceShellTestAccess::CursorKindAtIsDefault(
               shell, encoding_rect->x + encoding_rect->w * 0.5f,
               encoding_rect->y + encoding_rect->h * 0.5f),
           "a segment with no command must not advertise itself as a control");
  }
}

void TestWorkspaceShellCursorUpdatesWhenProjectSearchResultsArriveWithoutMotion() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "workspace";
  const std::filesystem::path source = root / "src" / "main.cpp";
  WriteFile(source, "alpha\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);

  WorkspaceShellTestAccess::ShowSearchSidebar(shell, "alpha", false);
  WaitForProjectSearch(shell);
  Expect(WorkspaceShellTestAccess::ProjectSearchResults(shell).size() == 1,
         "search cursor fixture should expose one result");
  const SDL_FRect result_rect = WorkspaceShellTestAccess::ProjectSearchResultRect(shell, 0);
  const float x = result_rect.x + result_rect.w * 0.5f;
  const float y = result_rect.y + result_rect.h * 0.5f;

  WorkspaceShellTestAccess::ShowSearchSidebar(shell, "nomatch", false);
  WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
  Expect(WorkspaceShellTestAccess::CachedCursorIsDefault(shell),
         "clearing search results should reset the cached cursor over the old result row");
  Expect(WorkspaceShellTestAccess::CursorKindAtIsDefault(shell, x, y),
         "without search results the old result row should no longer resolve to a pointer");
  WaitForProjectSearch(shell);
  Expect(WorkspaceShellTestAccess::ProjectSearchResults(shell).empty(),
         "nomatch query should leave the search result list empty");

  WorkspaceShellTestAccess::ShowSearchSidebar(shell, "alpha", false);
  WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
  Expect(WorkspaceShellTestAccess::CachedCursorIsDefault(shell),
         "before result updates arrive the cached cursor should remain default");
  WaitForProjectSearch(shell);
  Expect(WorkspaceShellTestAccess::ProjectSearchResults(shell).size() == 1,
         "rerunning the search should repopulate the result row under the mouse");

  WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
  Expect(WorkspaceShellTestAccess::CachedCursorIsPointer(shell),
         "sidebar redraws that repopulate search results should invalidate the cached cursor");
  Expect(WorkspaceShellTestAccess::CursorKindAtIsPointer(shell, x, y),
         "the repopulated search result row should resolve to the pointer cursor");
}

void TestWorkspaceShellCursorSplitNonFocusedGroupTabUsesPointer() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(shell, EditorSplitOrientation::Vertical),
         "splitting the editor should succeed with an active tab");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 2,
         "the split should create a second editor group");
  Expect(WorkspaceShellTestAccess::FocusedGroupIndex(shell) == 1,
         "the split should focus the new group");

  const SDL_FRect tab_rect = WorkspaceShellTestAccess::GroupEditorTabRect(shell, 0, 0);
  Expect(tab_rect.w > 0.0f && tab_rect.h > 0.0f,
         "the non-focused split group should expose its own tab rect");
  const float x = tab_rect.x + tab_rect.w * 0.5f;
  const float y = tab_rect.y + tab_rect.h * 0.5f;

  WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
  Expect(WorkspaceShellTestAccess::CursorKindAtIsPointer(shell, x, y),
         "a tab in the non-focused split group should resolve to the pointer cursor");
  Expect(WorkspaceShellTestAccess::CachedCursorIsPointer(shell),
         "hovering a non-focused split-group tab should cache the pointer cursor");
}

void TestWorkspaceShellCommandPaletteMatchesIndexIntoItems() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::OpenCommandPalette(shell);

  const std::size_t item_count = WorkspaceShellTestAccess::CommandPaletteItemCount(shell);
  Expect(item_count > 0, "the command palette should populate built-in command rows");
  Expect(WorkspaceShellTestAccess::CommandPaletteMatchCount(shell) == item_count,
         "with no query every item is a match");
  for (std::size_t i = 0; i < item_count; ++i) {
    Expect(WorkspaceShellTestAccess::CommandPaletteMatchLabelAt(shell, i) ==
               WorkspaceShellTestAccess::CommandPaletteItemLabelAt(shell, i),
           "each unfiltered match index must resolve to the same-position item");
  }

  const std::string first_label = WorkspaceShellTestAccess::CommandPaletteItemLabelAt(shell, 0);
  Expect(!first_label.empty(), "the first palette item should carry a label");
  WorkspaceShellTestAccess::SetCommandPaletteQueryAndRefresh(shell, first_label);
  const std::size_t narrowed = WorkspaceShellTestAccess::CommandPaletteMatchCount(shell);
  Expect(narrowed >= 1 && narrowed <= item_count,
         "an exact-label query keeps at least the matching row and never grows the set");
  bool first_label_survives = false;
  for (std::size_t i = 0; i < narrowed; ++i) {
    const std::string label = WorkspaceShellTestAccess::CommandPaletteMatchLabelAt(shell, i);
    Expect(!label.empty(), "every surviving match must resolve to a valid item row");
    if (label == first_label) {
      first_label_survives = true;
    }
  }
  Expect(first_label_survives,
         "querying a row's own label must keep that row among the matches");
}

void TestWorkspaceShellCursorRecomputesWhenCommandPaletteOpensWithoutMotion() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  const float x = layout.editor_surface.x + layout.editor_surface.w * 0.5f;
  const float y = layout.editor_surface.y + layout.editor_surface.h * 0.5f;

  WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
  const int before = WorkspaceShellTestAccess::CachedCursorValue(shell);

  WorkspaceShellTestAccess::OpenCommandPalette(shell);
  const int fresh_after = WorkspaceShellTestAccess::CursorKindAtValue(shell, x, y);
  Expect(fresh_after != before,
         "command palette open should change the resolved cursor kind at the test point");

  WorkspaceShellTestAccess::UpdateMouseCursor(shell, x, y);
  Expect(WorkspaceShellTestAccess::CachedCursorValue(shell) == fresh_after,
         "opening the command palette must recompute the stationary cursor (no stale fast path)");
}

void TestWorkspaceShellRenderDoesNotPollLivePointer() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  Expect(!WorkspaceShellTestAccess::MousePositionValid(shell),
         "a freshly opened workspace should have no cached pointer position");
  WorkspaceShellTestAccess::RenderFrame(shell);
  Expect(!WorkspaceShellTestAccess::MousePositionValid(shell),
         "rendering must not seed the pointer position from a live OS poll");
  WorkspaceShellTestAccess::RenderFrame(shell);
  Expect(!WorkspaceShellTestAccess::MousePositionValid(shell),
         "repeated renders must remain free of any live pointer poll");
}

void TestWorkspaceShellEditorDragSelectionSurvivesLeavingTheEditorArea() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source,
            "alpha bravo charlie delta echo\n"
            "foxtrot golf hotel india juliet\n"
            "kilo lima mike november oscar\n"
            "papa quebec romeo sierra tango\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  const SDL_FRect pane = WorkspaceShellTestAccess::ActiveEditorPaneRect(shell);
  const auto metrics = WorkspaceShellTestAccess::ActiveEditorMetrics(shell);
  const float first_row_y = metrics.first_line_y + metrics.line_height * 0.5f;
  const float start_x = metrics.text_x + 0.1f;

  Expect(SendMouseDown(shell, start_x, first_row_y, SDL_BUTTON_LEFT),
         "pressing inside the editor should start a selection");

  Expect(SendMouseMotion(shell, pane.x - 300.0f, first_row_y, SDL_BUTTON_LMASK),
         "dragging left out of the editor area should still be handled");
  const std::string after_left = WorkspaceShellTestAccess::ActiveEditorSelectedText(shell);

  Expect(SendMouseMotion(shell, pane.x + pane.w + 500.0f, first_row_y, SDL_BUTTON_LMASK),
         "dragging right out of the editor area should still be handled");
  const std::string after_right = WorkspaceShellTestAccess::ActiveEditorSelectedText(shell);
  Expect(after_right != after_left,
         "two different out-of-area pointer positions must select different text");
  Expect(after_right.find("alpha") != std::string::npos,
         "dragging right along the first row should select that row's text");

  Expect(SendMouseMotion(shell, pane.x + pane.w * 0.5f, pane.y + pane.h + 400.0f,
                         SDL_BUTTON_LMASK),
         "dragging below the editor area should still be handled");
  const std::string after_down = WorkspaceShellTestAccess::ActiveEditorSelectedText(shell);
  Expect(after_down.find('\n') != std::string::npos,
         "dragging below the first row must extend the selection past it, not pin it "
         "to the row where the pointer left the pane");

  Expect(SendMouseUp(shell, pane.x + pane.w * 0.5f, pane.y + pane.h + 400.0f, SDL_BUTTON_LEFT),
         "releasing after the out-of-area drag should be handled");
}

void TestWorkspaceShellEditorDragAutoscrollsPastTheEdge() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "long.txt";
  std::string content;
  for (int i = 0; i < 400; ++i) {
    content += "line " + std::to_string(i) + " of the document\n";
  }
  WriteFile(source, content);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  const SDL_FRect pane = WorkspaceShellTestAccess::ActiveEditorPaneRect(shell);
  const auto metrics = WorkspaceShellTestAccess::ActiveEditorMetrics(shell);

  Expect(SendMouseDown(shell, metrics.text_x + 0.1f,
                       metrics.first_line_y + metrics.line_height * 0.5f, SDL_BUTTON_LEFT),
         "pressing inside the editor should start a selection");
  Expect(SendMouseMotion(shell, pane.x + pane.w * 0.5f, pane.y + pane.h + 200.0f,
                         SDL_BUTTON_LMASK),
         "dragging below the editor should be handled");

  const std::size_t scroll_after_motion =
      WorkspaceShellTestAccess::ActiveEditorViewportScrollLine(shell);
  for (int tick = 0; tick < 5; ++tick) {
    const auto result = WorkspaceShellTestAccess::HandleScheduledWake(shell);
    Expect(result.handled, "an armed selection autoscroll should keep the wake busy");
  }
  const std::size_t scroll_after_ticks =
      WorkspaceShellTestAccess::ActiveEditorViewportScrollLine(shell);
  Expect(scroll_after_ticks > scroll_after_motion,
         "holding the pointer past the bottom edge must keep scrolling on the wake, "
         "not stop once the motion events stop");
  const std::string selected = WorkspaceShellTestAccess::ActiveEditorSelectedText(shell);
  Expect(selected.find("line 20") != std::string::npos,
         "the scrolled-into rows must be selected, not merely scrolled past");

  Expect(SendMouseUp(shell, pane.x + pane.w * 0.5f, pane.y + pane.h + 200.0f, SDL_BUTTON_LEFT),
         "releasing should be handled");
  const std::size_t scroll_at_release =
      WorkspaceShellTestAccess::ActiveEditorViewportScrollLine(shell);
  for (int tick = 0; tick < 3; ++tick) {
    (void)WorkspaceShellTestAccess::HandleScheduledWake(shell);
  }
  Expect(WorkspaceShellTestAccess::ActiveEditorViewportScrollLine(shell) == scroll_at_release,
         "a released drag must not keep autoscrolling");
}

void TestWorkspaceShellEditorDragSelectionMovesText() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "drag.txt";
  WriteFile(source, "alpha bravo charlie\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  auto& viewport = WorkspaceShellTestAccess::ActiveEditor(shell);
  const auto metrics = WorkspaceShellTestAccess::ActiveEditorMetrics(shell);
  const float row_y = metrics.first_line_y + metrics.line_height * 0.5f;
  const float char_width = std::max(1.0f, WorkspaceShellTestAccess::TextCharWidth(shell));
  const auto column_x = [&](std::size_t column) {
    return metrics.text_x + static_cast<float>(column) * char_width + 1.0f;
  };

  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(0, 6, true);
  Expect(SendMouseDown(shell, column_x(3), row_y, SDL_BUTTON_LEFT),
         "pressing inside the selection should be handled");
  Expect(viewport.selection_range().has_value(),
         "the press must NOT destroy the selection it may be about to move");

  Expect(SendMouseMotion(shell, column_x(19), row_y, SDL_BUTTON_LMASK),
         "dragging past the threshold should be handled");
  Expect(viewport.selection_range().has_value() &&
             viewport.selection_range()->end.column == 6,
         "a drag in flight leaves the source selection alone until release");
  Expect(SendMouseUp(shell, column_x(19), row_y, SDL_BUTTON_LEFT), "release should be handled");

  Expect(viewport.lines().LineView(0) == "bravo charliealpha ",
         "the dragged selection moves to the drop point");
  const auto moved_selection = viewport.selection_range();
  Expect(moved_selection.has_value() && moved_selection->start.column == 13,
         "the moved text stays selected where it landed");

  Expect(viewport.Undo(), "the move is undoable");
  Expect(viewport.lines().LineView(0) == "alpha bravo charlie",
         "a single undo puts the text back where it was");
}

void TestWorkspaceShellClickInsideSelectionStillCollapsesCaret() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "click.txt";
  WriteFile(source, "alpha bravo charlie\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  auto& viewport = WorkspaceShellTestAccess::ActiveEditor(shell);
  const auto metrics = WorkspaceShellTestAccess::ActiveEditorMetrics(shell);
  const float row_y = metrics.first_line_y + metrics.line_height * 0.5f;
  const float char_width = std::max(1.0f, WorkspaceShellTestAccess::TextCharWidth(shell));
  const float press_x = metrics.text_x + 3.0f * char_width + 1.0f;

  viewport.MoveCursorTo(0, 0);
  viewport.MoveCursorTo(0, 6, true);
  Expect(SendMouseDown(shell, press_x, row_y, SDL_BUTTON_LEFT), "the press is handled");
  Expect(SendMouseMotion(shell, press_x + 1.0f, row_y, SDL_BUTTON_LMASK),
         "sub-threshold motion is handled");
  Expect(viewport.selection_range().has_value(),
         "sub-threshold motion leaves the selection alone rather than moving text");
  Expect(SendMouseUp(shell, press_x + 1.0f, row_y, SDL_BUTTON_LEFT), "release is handled");

  Expect(viewport.lines().LineView(0) == "alpha bravo charlie",
         "a click inside a selection edits nothing");
  Expect(!viewport.selection_range().has_value(),
         "a click inside a selection collapses it, as it always has");
  Expect(viewport.cursor_column() == 3, "the caret lands where the click was");
}

void TestWorkspaceShellEditorDragAutoscrollStopsOnFocusLoss() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "long.txt";
  std::string content;
  for (int i = 0; i < 400; ++i) {
    content += "line " + std::to_string(i) + " of the document\n";
  }
  WriteFile(source, content);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  const SDL_FRect pane = WorkspaceShellTestAccess::ActiveEditorPaneRect(shell);
  const auto metrics = WorkspaceShellTestAccess::ActiveEditorMetrics(shell);
  Expect(SendMouseDown(shell, metrics.text_x + 0.1f,
                       metrics.first_line_y + metrics.line_height * 0.5f, SDL_BUTTON_LEFT),
         "pressing inside the editor should start a selection");
  Expect(SendMouseMotion(shell, pane.x + pane.w * 0.5f, pane.y + pane.h + 200.0f,
                         SDL_BUTTON_LMASK),
         "dragging below the editor should be handled");
  (void)WorkspaceShellTestAccess::HandleScheduledWake(shell);

  SendWindowFocus(shell, false);
  const std::size_t scroll_at_focus_loss =
      WorkspaceShellTestAccess::ActiveEditorViewportScrollLine(shell);
  for (int tick = 0; tick < 4; ++tick) {
    (void)WorkspaceShellTestAccess::HandleScheduledWake(shell);
  }
  Expect(WorkspaceShellTestAccess::ActiveEditorViewportScrollLine(shell) == scroll_at_focus_loss,
         "losing focus mid-drag must stop the autoscroll, not leave it running");
  Expect(!WorkspaceShellTestAccess::TransientMouseSelecting(shell),
         "losing focus mid-drag must end the selection gesture");
}

void TestWorkspaceShellEditorDragEndsWhenAPromptTakesTheRelease() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "long.txt";
  std::string content;
  for (int i = 0; i < 400; ++i) {
    content += "line " + std::to_string(i) + " of the document\n";
  }
  WriteFile(source, content);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  const SDL_FRect pane = WorkspaceShellTestAccess::ActiveEditorPaneRect(shell);
  const auto metrics = WorkspaceShellTestAccess::ActiveEditorMetrics(shell);
  Expect(SendMouseDown(shell, metrics.text_x + 0.1f,
                       metrics.first_line_y + metrics.line_height * 0.5f, SDL_BUTTON_LEFT),
         "pressing inside the editor should start a selection");
  const float below_y = pane.y + pane.h + 200.0f;
  Expect(SendMouseMotion(shell, pane.x + pane.w * 0.5f, below_y, SDL_BUTTON_LMASK),
         "dragging below the editor should be handled");
  (void)WorkspaceShellTestAccess::HandleScheduledWake(shell);

  Expect(SendKeyDown(shell, SDLK_W, SDL_KMOD_CTRL), "Ctrl+W mid-drag is handled");
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "closing the unsaved file asks first (the case under test)");
  (void)SendMouseUp(shell, pane.x + pane.w * 0.5f, below_y, SDL_BUTTON_LEFT);
  Expect(!WorkspaceShellTestAccess::TransientMouseSelecting(shell),
         "the release ends the selection gesture, prompt or not");

  const std::size_t scroll_at_release = WorkspaceShellTestAccess::ActiveEditorViewportScrollLine(shell);
  const auto selection_at_release = WorkspaceShellTestAccess::ActiveEditor(shell).selection_range();
  for (int tick = 0; tick < 4; ++tick) {
    (void)WorkspaceShellTestAccess::HandleScheduledWake(shell);
  }
  Expect(WorkspaceShellTestAccess::ActiveEditorViewportScrollLine(shell) == scroll_at_release,
         "with the button up the editor must not keep scrolling behind the prompt (from " +
             std::to_string(scroll_at_release) + " to " +
             std::to_string(WorkspaceShellTestAccess::ActiveEditorViewportScrollLine(shell)) + ")");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).selection_range() == selection_at_release,
         "with the button up the selection must not keep growing");
}

void TestWorkspaceShellEditorMultiClickDragKeepsItsGranularity() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "words.txt";
  WriteFile(source, "alpha bravo charlie delta\nsecond line here\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  const auto metrics = WorkspaceShellTestAccess::ActiveEditorMetrics(shell);
  const float row0 = metrics.first_line_y + metrics.line_height * 0.5f;
  const float char_width =
      std::max(1.0f, WorkspaceShellTestAccess::TextCharWidth(shell));
  const auto column_x = [&](int column) {
    return metrics.text_x + static_cast<float>(column) * char_width + 1.0f;
  };

  Expect(SendMouseDown(shell, column_x(2), row0, SDL_BUTTON_LEFT, 2),
         "a double click should be handled");
  Expect(WorkspaceShellTestAccess::ActiveEditorSelectedText(shell) == "alpha",
         "a double click should select the word under it");
  Expect(SendMouseMotion(shell, column_x(14), row0, SDL_BUTTON_LMASK),
         "dragging after a double click should be handled");
  const std::string word_drag = WorkspaceShellTestAccess::ActiveEditorSelectedText(shell);
  Expect(word_drag == "alpha bravo charlie",
         std::string("a double-click drag must extend by whole words, got '") + word_drag + "'");
  Expect(SendMouseUp(shell, column_x(14), row0, SDL_BUTTON_LEFT), "release should be handled");

  Expect(SendMouseDown(shell, column_x(2), row0, SDL_BUTTON_LEFT, 3),
         "a triple click should be handled");
  Expect(SendMouseMotion(shell, column_x(3), row0 + metrics.line_height, SDL_BUTTON_LMASK),
         "dragging after a triple click should be handled");
  const std::string line_drag = WorkspaceShellTestAccess::ActiveEditorSelectedText(shell);
  Expect(line_drag.find("alpha bravo charlie delta") != std::string::npos &&
             line_drag.find("second line here") != std::string::npos,
         std::string("a triple-click drag must extend by whole lines, got '") + line_drag + "'");
  Expect(SendMouseUp(shell, column_x(3), row0 + metrics.line_height, SDL_BUTTON_LEFT),
         "release should be handled");

  Expect(SendMouseDown(shell, column_x(2), row0, SDL_BUTTON_LEFT, 1),
         "a click inside the selection should be handled");
  Expect(SendMouseUp(shell, column_x(2), row0, SDL_BUTTON_LEFT),
         "releasing without moving collapses the selection to a caret");

  Expect(SendMouseDown(shell, column_x(2), row0, SDL_BUTTON_LEFT, 1),
         "a single click should be handled");
  Expect(SendMouseMotion(shell, column_x(4), row0, SDL_BUTTON_LMASK),
         "dragging after a single click should be handled");
  Expect(WorkspaceShellTestAccess::ActiveEditorSelectedText(shell) == "ph",
         "a single-click drag must stay character-granular after a word/line drag");
}

void TestWorkspaceShellCursorChangeRequestsPresent() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::SetWindowChromeEnabled(shell, true);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);

  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  const float border_x = 2.0f;
  const float border_y = layout.menu_bar.y + layout.menu_bar.h + 200.0f;

  (void)WorkspaceShellTestAccess::ConsumePendingRedraw(shell);

  WorkspaceShellTestAccess::UpdateMouseCursor(shell, border_x, border_y);
  Expect(!WorkspaceShellTestAccess::CachedCursorIsDefault(shell),
         "the left window frame border should resolve to a resize cursor");
  Expect(WorkspaceShellTestAccess::ConsumePendingRedraw(shell),
         "an event-time cursor change must request a present to re-latch the cursor plane");

  WorkspaceShellTestAccess::UpdateMouseCursor(shell, border_x, border_y);
  Expect(!WorkspaceShellTestAccess::ConsumePendingRedraw(shell),
         "an unchanged cursor must not request a present");
}

void TestWorkspaceShellNotificationToastIsClickable() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  std::string body;
  for (int i = 0; i < 400; ++i) {
    body += "int line_" + std::to_string(i) + " = " + std::to_string(i) + ";\n";
  }
  WriteFile(source, body);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::ShowNotification(
      shell, microide::workspace::NotificationService::Tone::Error, "build failed");
  Expect(WorkspaceShellTestAccess::ActiveNotifications(shell).size() == 1,
         "the toast fixture should post one notification");

  const SDL_FRect toast = WorkspaceShellTestAccess::NotificationToastRect(shell, 0);
  Expect(toast.w > 0.0f && toast.h > 0.0f, "the toast should have a real card rect");
  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  Expect(Contains(layout.editor_surface, toast.x + toast.w * 0.5f, toast.y + toast.h * 0.5f),
         "the toast fixture should float over the editor, so a fall-through is observable");

  const float toast_x = toast.x + toast.w * 0.5f;
  const float toast_y = toast.y + toast.h * 0.5f;
  Expect(WorkspaceShellTestAccess::CursorKindAtIsPointer(shell, toast_x, toast_y),
         "a dismissable toast should show the pointer cursor");

  const std::size_t line_before =
      WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).cursor_line();
  const std::size_t column_before =
      WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).cursor_column();
  Expect(SendMouseDown(shell, toast_x, toast_y, SDL_BUTTON_LEFT),
         "clicking a toast should be handled");
  Expect(WorkspaceShellTestAccess::ActiveNotifications(shell).empty(),
         "clicking a toast should dismiss it");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).cursor_line() == line_before &&
             WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).cursor_column() ==
                 column_before,
         "a click consumed by a toast must not fall through to the editor underneath");
}


void TestWorkspaceShellNotificationActionButtonRunsItsAction() {
  using microide::workspace::ActionId;
  using microide::workspace::NotificationService;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  std::string body;
  for (int i = 0; i < 400; ++i) {
    body += "int line_" + std::to_string(i) + " = " + std::to_string(i) + ";\n";
  }
  WriteFile(source, body);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  NotificationService::Request request{.tone = NotificationService::Tone::Warning,
                                       .message = "formatter failed"};
  request.actions.push_back({.label = "Ignore", .id = ActionId::Goto, .args = {"7"}});
  request.actions.push_back({.label = "Go to Line 42", .id = ActionId::Goto, .args = {"42"}});
  WorkspaceShellTestAccess::ShowNotificationRequest(shell, std::move(request));

  const SDL_FRect card = WorkspaceShellTestAccess::NotificationToastRect(shell, 0);
  const SDL_FRect ignore = WorkspaceShellTestAccess::NotificationButtonRect(shell, 0, 0);
  const SDL_FRect go = WorkspaceShellTestAccess::NotificationButtonRect(shell, 0, 1);
  Expect(ignore.w > 0.0f && go.w > 0.0f && ignore.x + ignore.w <= go.x,
         "buttons are laid out left to right without overlapping");
  Expect(go.x + go.w <= card.x + card.w && ignore.x >= card.x && go.y >= card.y &&
             go.y + go.h <= card.y + card.h,
         "buttons sit inside the card");
  Expect(card.x + card.w - (go.x + go.w) < 20.0f,
         "the primary (last) button is right-aligned in the card's corner");

  const float gx = go.x + go.w * 0.5f;
  const float gy = go.y + go.h * 0.5f;
  Expect(WorkspaceShellTestAccess::CursorKindAtIsPointer(shell, gx, gy),
         "a button shows the pointer cursor");
  (void)SendMouseMotion(shell, gx, gy, static_cast<SDL_MouseButtonFlags>(0));
  const auto& rows = WorkspaceShellTestAccess::ActiveNotifications(shell);
  Expect(rows.size() == 1 && rows[0].hovered && rows[0].hovered_action == std::size_t{1},
         "motion over a button marks the row and that button hovered");
  Expect(!WorkspaceShellTestAccess::ExpireNotificationsAt(shell, 1'000'000),
         "a hovered toast does not expire");

  Expect(SendMouseDown(shell, gx, gy, SDL_BUTTON_LEFT), "a button click is handled");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).cursor_line() == 41,
         "the click ran Goto with the button's argument");
  Expect(WorkspaceShellTestAccess::ActiveNotifications(shell).empty(),
         "a transient toast is dismissed after its action runs");
}

void TestWorkspaceShellNotificationActionsReachableByKeyboard() {
  using microide::workspace::ActionId;
  using microide::workspace::NotificationService;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  std::string body;
  for (int i = 0; i < 100; ++i) {
    body += "int line_" + std::to_string(i) + " = " + std::to_string(i) + ";\n";
  }
  WriteFile(source, body);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "focus-notifications"),
         "focusing an empty stack is refused");

  NotificationService::Request request{.message = "formatter failed"};
  request.actions.push_back({.label = "Go to 10", .id = ActionId::Goto, .args = {"10"}});
  request.actions.push_back({.label = "Go to 42", .id = ActionId::Goto, .args = {"42"}});
  WorkspaceShellTestAccess::ShowNotificationRequest(shell, std::move(request));
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "focus-notifications"),
         "focus-notifications focuses the stack");
  Expect(WorkspaceShellTestAccess::NotificationsVm(shell).entries[0].buttons[1].focused,
         "the primary button is focused and the view model says so");

  const std::size_t line_before =
      WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).cursor_line();
  Expect(SendKeyDown(shell, SDLK_LEFT, SDL_KMOD_NONE), "Left is the stack's");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).cursor_line() == line_before,
         "an arrow on the focused stack does not move the caret");
  Expect(SendKeyDown(shell, SDLK_RETURN, SDL_KMOD_NONE), "Enter is the stack's");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).cursor_line() == 9,
         "Enter ran the focused (first) button's Goto");
  Expect(WorkspaceShellTestAccess::ActiveNotifications(shell).empty(),
         "and the transient toast closed");
}

void TestWorkspaceShellNotificationLongMessageWraps() {
  using microide::workspace::NotificationService;
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 640, 600);
  const std::string message =
      "Not saved: REMOTE_TEST.md changed on disk since it was opened. Compare, Reload or "
      "Overwrite in the banner above it";
  WorkspaceShellTestAccess::ShowNotificationRequest(shell, NotificationService::Request{.message = message});
  const auto vm = WorkspaceShellTestAccess::NotificationsVm(shell);
  Expect(vm.entries.size() == 1, "one row");
  const auto& entry = vm.entries[0];
  Expect(entry.lines.size() >= 2, "the long message wraps onto more than one line");
  std::string joined;
  for (std::size_t i = 0; i < entry.lines.size(); ++i) {
    joined += (i > 0 ? " " : "") + std::string(entry.lines[i]);
  }
  Expect(joined == message, "and every word of it is on a line, in order: " + joined);
  WorkspaceShellTestAccess::ShowNotificationRequest(shell, NotificationService::Request{.message = "short"});
  const auto short_vm = WorkspaceShellTestAccess::NotificationsVm(shell);
  Expect(short_vm.entries[0].lines.size() == 1 && short_vm.entries[0].layout.rect.h < entry.layout.rect.h,
         "a short message stays one line, in a shorter card");
}

void TestWorkspaceShellNotificationButtonsShareANarrowRow() {
  using microide::workspace::ActionId;
  using microide::workspace::NotificationService;
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 480, 600);
  NotificationService::Request request{.message = "Remote host unreachable"};
  for (int i = 0; i < 3; ++i) {
    request.actions.push_back({.label = "A rather long button label number " + std::to_string(i),
                               .id = ActionId::Goto});
  }
  WorkspaceShellTestAccess::ShowNotificationRequest(shell, std::move(request));

  const auto vm = WorkspaceShellTestAccess::NotificationsVm(shell);
  Expect(vm.entries.size() == 1 && vm.entries[0].buttons.size() == 3, "one row, three buttons");
  const auto& entry = vm.entries[0];
  for (std::size_t i = 0; i < entry.buttons.size(); ++i) {
    const SDL_FRect& rect = entry.buttons[i].rect;
    Expect(rect.x >= entry.layout.rect.x && rect.x + rect.w <= entry.layout.rect.x + entry.layout.rect.w + 0.01f,
           "every button stays inside the card");
    if (i > 0) {
      const SDL_FRect& previous = entry.buttons[i - 1].rect;
      Expect(previous.x + previous.w <= rect.x, "buttons do not overlap");
    }
    Expect(entry.buttons[i].label.size() > 20, "the view model keeps the whole label");
  }

#if MICROIDE_PERF_HARNESS_BUILD
  const SDL_FRect button = entry.buttons[1].rect;
  (void)WorkspaceShellTestAccess::NotificationsVm(shell);
  const microide::tests::perf::AllocationSnapshot before =
      microide::tests::perf::Allocations::Snapshot();
  for (int i = 0; i < 32; ++i) {
    const auto frame_vm = WorkspaceShellTestAccess::NotificationsVm(shell);
    (void)microide::workspace::NotificationHitAt(frame_vm, button.x + 1.0f, button.y + 1.0f);
  }
  const microide::tests::perf::AllocationDelta delta =
      microide::tests::perf::Allocations::DeltaSince(before);
  Expect(delta.allocations == 0,
         "building and hit-testing the notification view model must not allocate");
#endif
}

void TestWorkspaceShellNotificationActionCommandRunsTheButton() {
  using microide::workspace::ActionId;
  using microide::workspace::NotificationService;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  std::string body;
  for (int i = 0; i < 100; ++i) {
    body += "int line_" + std::to_string(i) + " = " + std::to_string(i) + ";\n";
  }
  WriteFile(source, body);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  NotificationService::Request request{.key = "remote.link", .message = "Connection lost",
                                       .sticky = true};
  request.actions.push_back({.label = "Show Log", .id = ActionId::Goto, .args = {"5"}});
  request.actions.push_back({.label = "Reconnect", .id = ActionId::Goto, .args = {"30"}});
  WorkspaceShellTestAccess::ShowNotificationRequest(shell, std::move(request));

  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "notification-action nope Reconnect"),
         "an unknown row is refused");
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell,
                                                       "notification-action remote.link Nope"),
         "an unknown action is refused");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell,
                                                      "notification-action remote.link reconnect"),
         "a row by key and a button by (case-insensitive) label runs");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).cursor_line() == 29,
         "the button's action ran with its arguments");
  Expect(WorkspaceShellTestAccess::ActiveNotifications(shell).size() == 1,
         "a sticky row stays after its action, as on a click");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "notification-action 0 0"),
         "a row and a button by index runs too");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).cursor_line() == 4,
         "the first button's action ran");
}
}

void TestWorkspaceShellEditorCtrlArrowsAreWordGranular() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "alpha beta gamma\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  editor::TextViewport& viewport = WorkspaceShellTestAccess::ActiveEditor(shell);
  viewport.MoveCursorTo(0, 0);

  Expect(SendKeyDown(shell, SDLK_RIGHT, SDL_KMOD_CTRL), "ctrl+right should be handled");
  Expect(viewport.cursor_column() == 5,
         "ctrl+right should land past the first word, not one character in");

  Expect(SendKeyDown(shell, SDLK_RIGHT, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT)),
         "ctrl+shift+right should be handled");
  const auto selection = viewport.selection_range();
  Expect(selection.has_value() && selection->start.column == 5 && selection->end.column == 10,
         "ctrl+shift+right should extend the selection by a whole word");

  viewport.ClearSelection();
  viewport.MoveCursorTo(0, 10);
  Expect(SendKeyDown(shell, SDLK_BACKSPACE, SDL_KMOD_CTRL), "ctrl+backspace should be handled");
  Expect(viewport.lines().LineView(0) == "alpha  gamma",
         "ctrl+backspace should remove the whole word, not one character");

  viewport.MoveCursorTo(0, 0);
  Expect(SendKeyDown(shell, SDLK_DELETE, SDL_KMOD_CTRL), "ctrl+delete should be handled");
  Expect(viewport.lines().LineView(0) == "  gamma",
         "ctrl+delete should remove the whole word forward");

  viewport.MoveCursorTo(0, 3);
  Expect(SendKeyDown(shell, SDLK_LEFT, SDL_KMOD_NONE), "plain left should be handled");
  Expect(viewport.cursor_column() == 2, "plain left must remain character-granular");
}

void TestWorkspaceShellEditorLineOpenChordsReachTheEditor() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "    body;\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  editor::TextViewport& viewport = WorkspaceShellTestAccess::ActiveEditor(shell);
  viewport.MoveCursorTo(0, 6);
  Expect(SendKeyDown(shell, SDLK_RETURN, SDL_KMOD_CTRL), "ctrl+enter should be handled");
  Expect(viewport.lines()[0] == "    body;",
         "ctrl+enter must open a line below, not split the current one");
  Expect(viewport.cursor_line() == 1, "the caret should be on the opened line");

  viewport.MoveCursorTo(0, 6);
  Expect(SendKeyDown(shell, SDLK_RETURN, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT)),
         "ctrl+shift+enter should be handled");
  Expect(viewport.lines()[1] == "    body;", "ctrl+shift+enter should push the line down");
  Expect(viewport.cursor_line() == 0, "the caret should be on the line opened above");

  editor::TextViewport& copy_viewport = WorkspaceShellTestAccess::ActiveEditor(shell);
  const std::size_t before = copy_viewport.line_count();
  Expect(SendKeyDown(shell, SDLK_UP, static_cast<SDL_Keymod>(SDL_KMOD_SHIFT | SDL_KMOD_ALT)),
         "shift+alt+up should be handled");
  Expect(copy_viewport.line_count() == before + 1, "shift+alt+up should copy the line up");
}

void TestWorkspaceShellEditorMultiCaretCollapsesOnEscapeAndDocumentJump() {
  EnsureDummySdlVideoInitialized();

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "value one\nvalue two\nvalue three\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  editor::TextViewport& viewport = WorkspaceShellTestAccess::ActiveEditor(shell);
  viewport.MoveCursorTo(0, 0);
  viewport.AddSecondaryCaret(1, 0);
  viewport.AddSecondaryCaret(2, 0);
  Expect(viewport.has_multiple_carets(), "the fixture should start with three carets");

  Expect(SendKeyDown(shell, SDLK_ESCAPE, SDL_KMOD_NONE),
         "Esc with secondary carets should be handled, not fall through");
  Expect(!viewport.has_multiple_carets(), "Esc should collapse back to the primary caret");
  Expect(!SendKeyDown(shell, SDLK_ESCAPE, SDL_KMOD_NONE),
         "a second Esc with one caret should not be claimed by the caret collapse");

  viewport.MoveCursorTo(0, 0);
  viewport.AddSecondaryCaret(1, 0);
  Expect(viewport.has_multiple_carets(), "two carets for the document-jump case");
  Expect(SendKeyDown(shell, SDLK_END, SDL_KMOD_CTRL), "ctrl+end should be handled");
  Expect(!viewport.has_multiple_carets(),
         "a jump to the end of the document should collapse to one caret");
  Expect(viewport.cursor_line() == viewport.line_count() - 1,
         "ctrl+end should still land on the last line");
}

void TestWorkspaceShellTypeVerbReportsAReadOnlyRefusal() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "hello\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "type x"),
         "typing into a writable buffer succeeds");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty(), "and the text landed");

  WorkspaceShellTestAccess::ActiveEditor(shell).SetReadOnly(true);
  const std::string before = WorkspaceShellTestAccess::ActiveEditor(shell).SerializeDocumentText();
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "type y"),
         "a refused edit is not reported as success");
  Expect(WorkspaceShellTestAccess::CommandFeedbackText(shell) == "Cannot edit in read-only editor",
         "the reply says why: '" + WorkspaceShellTestAccess::CommandFeedbackText(shell) + "'");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).SerializeDocumentText() == before, "and nothing changed");
}

void RegisterWorkspaceShellCursorTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceShell/NotificationToastIsClickable",
          TestWorkspaceShellNotificationToastIsClickable);
  AddTest(tests, "WorkspaceShell/NotificationActionButtonRunsItsAction",
          TestWorkspaceShellNotificationActionButtonRunsItsAction);
  AddTest(tests, "WorkspaceShell/NotificationActionsReachableByKeyboard",
          TestWorkspaceShellNotificationActionsReachableByKeyboard);
  AddTest(tests, "WorkspaceShell/NotificationLongMessageWraps", TestWorkspaceShellNotificationLongMessageWraps);
  AddTest(tests, "WorkspaceShell/NotificationButtonsShareANarrowRow",
          TestWorkspaceShellNotificationButtonsShareANarrowRow);
  AddTest(tests, "WorkspaceShell/NotificationActionCommandRunsTheButton",
          TestWorkspaceShellNotificationActionCommandRunsTheButton);
  AddTest(tests, "WorkspaceShell/CursorUpdatesWhenBottomPanelHidesWithoutMotion",
          TestWorkspaceShellCursorUpdatesWhenBottomPanelHidesWithoutMotion);
  AddTest(tests, "WorkspaceShell/CursorRestoresAfterMouseLeave",
          TestWorkspaceShellCursorRestoresAfterMouseLeave);
  AddTest(tests, "WorkspaceShell/SettingsOverlayCursorKind",
          TestWorkspaceShellSettingsOverlayCursorKind);
  AddTest(tests, "WorkspaceShell/ResizeCursorFallsBackOutsideVisibleSeams",
          TestWorkspaceShellResizeCursorFallsBackOutsideVisibleSeams);
  AddTest(tests, "WorkspaceShell/WindowControlCursorUsesPaddedHitRect",
          TestWorkspaceShellWindowControlCursorUsesPaddedHitRect);
  AddTest(tests, "WorkspaceShell/CustomFrameResizeCursorsMatchHitTest",
          TestWorkspaceShellCustomFrameResizeCursorsMatchHitTest);
  AddTest(tests, "WorkspaceShell/StatusBarSegmentsDispatchTheirCommands",
          TestWorkspaceShellStatusBarSegmentsDispatchTheirCommands);
  AddTest(tests, "WorkspaceShell/CursorUpdatesWhenProjectSearchResultsArriveWithoutMotion",
          TestWorkspaceShellCursorUpdatesWhenProjectSearchResultsArriveWithoutMotion);
  AddTest(tests, "WorkspaceShell/CursorSplitNonFocusedGroupTabUsesPointer",
          TestWorkspaceShellCursorSplitNonFocusedGroupTabUsesPointer);
  AddTest(tests, "WorkspaceShell/CursorRecomputesWhenCommandPaletteOpensWithoutMotion",
          TestWorkspaceShellCursorRecomputesWhenCommandPaletteOpensWithoutMotion);
  AddTest(tests, "WorkspaceShell/CommandPaletteMatchesIndexIntoItems",
          TestWorkspaceShellCommandPaletteMatchesIndexIntoItems);
  AddTest(tests, "WorkspaceShell/RenderDoesNotPollLivePointer",
          TestWorkspaceShellRenderDoesNotPollLivePointer);
  AddTest(tests, "WorkspaceShell/CursorChangeRequestsPresent",
          TestWorkspaceShellCursorChangeRequestsPresent);
  AddTest(tests, "WorkspaceShell/EditorDragSelectionSurvivesLeavingTheEditorArea",
          TestWorkspaceShellEditorDragSelectionSurvivesLeavingTheEditorArea);
  AddTest(tests, "WorkspaceShell/EditorDragSelectionMovesText",
          TestWorkspaceShellEditorDragSelectionMovesText);
  AddTest(tests, "WorkspaceShell/ClickInsideSelectionStillCollapsesCaret",
          TestWorkspaceShellClickInsideSelectionStillCollapsesCaret);
  AddTest(tests, "WorkspaceShell/EditorDragAutoscrollsPastTheEdge",
          TestWorkspaceShellEditorDragAutoscrollsPastTheEdge);
  AddTest(tests, "WorkspaceShell/EditorDragEndsWhenAPromptTakesTheRelease",
          TestWorkspaceShellEditorDragEndsWhenAPromptTakesTheRelease);
  AddTest(tests, "WorkspaceShell/EditorDragAutoscrollStopsOnFocusLoss",
          TestWorkspaceShellEditorDragAutoscrollStopsOnFocusLoss);
  AddTest(tests, "WorkspaceShell/EditorMultiClickDragKeepsItsGranularity",
          TestWorkspaceShellEditorMultiClickDragKeepsItsGranularity);
  AddTest(tests, "WorkspaceShell/EditorCtrlArrowsAreWordGranular",
          TestWorkspaceShellEditorCtrlArrowsAreWordGranular);
  AddTest(tests, "WorkspaceShell/EditorLineOpenChordsReachTheEditor",
          TestWorkspaceShellEditorLineOpenChordsReachTheEditor);
  AddTest(tests, "WorkspaceShell/EditorMultiCaretCollapsesOnEscapeAndDocumentJump",
          TestWorkspaceShellEditorMultiCaretCollapsesOnEscapeAndDocumentJump);
  AddTest(tests, "WorkspaceShell/TypeVerbReportsAReadOnlyRefusal",
          TestWorkspaceShellTypeVerbReportsAReadOnlyRefusal);
}

}
