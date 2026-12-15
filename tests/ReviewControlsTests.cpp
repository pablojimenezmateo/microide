#include "TestSupport.h"
#include "TestSupportSdl.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "workspace/render/CompareVisibleLayoutCache.h"
#include "support/GitSidebarWait.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <functional>
#include <optional>
#include <chrono>
#include <thread>
#include <string>
#include <vector>

#include "compare/BranchReviewStateService.h"
#include "compare/BranchReviewStateTypes.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/render/CompareReviewControls.h"
#include "workspace/services/StatusBarService.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

namespace microide::tests {
namespace {

using microide::workspace::WorkspaceShell;
using TestAccess = microide::workspace::WorkspaceShell::TestAccess;
using compare::BranchReviewMarkerStatus;

std::string Lines(int count, int changed_a = -1, int changed_b = -1) {
  std::string text;
  for (int i = 1; i <= count; ++i) {
    text += (i == changed_a || i == changed_b) ? "changed " + std::to_string(i) : "line " + std::to_string(i);
    text += '\n';
  }
  return text;
}

struct ReviewScene {
  ReviewScene() : ReviewScene(Lines(30), Lines(30, 3, 25)) {}

  ReviewScene(const std::string& base, const std::string& changed, int width = FlowFixture::kWidth,
              int height = FlowFixture::kHeight)
      : fixture("calc.txt", base, width, height, [&changed](const std::filesystem::path& root) {
          InitializeGitRepo(root);
          CommitAll(root, "base", "the review's base");
          RequireGitCommandSuccess(root, {"branch", "-M", "main"}, "the base branch");
          RequireGitCommandSuccess(root, {"checkout", "-q", "-b", "agent"}, "the agent's branch");
          WriteFile(root / "calc.txt", changed);
          CommitAll(root, "agent: clamp", "the agent's commit");
        }) {
    Expect(TestAccess::ExecuteCommandLine(fixture.shell, "review-branch main"), "the review opens");
    TestAccess::FlushPendingFileReads(fixture.shell);
    TestAccess::SettleCompareLoads(fixture.shell);
    fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the review's first frame");
    TestAccess::FlushPendingFileReads(fixture.shell);
    fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the loaded review");
  }

  workspace::CompareTabState& Tab() {
    workspace::CompareTabState* tab = TestAccess::ActiveCompareOrNull(fixture.shell);
    Expect(tab != nullptr, "a diff is in front");
    return *tab;
  }

  std::optional<SDL_FRect> Button(std::string_view name) { return fixture.ElementRect("button:" + std::string(name)); }

  void Click(std::string_view name, const std::string& what) {
    const std::optional<SDL_FRect> rect = Button(name);
    Expect(rect.has_value(), std::string(name) + " should be on screen to " + what);
    if (rect.has_value()) {
      fixture.ExpectFresh(fixture.Click(*rect), what);
    }
  }

  std::optional<SDL_FRect> HunkRow(int hunk) {
    const workspace::CompareTabState& tab = Tab();
    const std::size_t row = compare::ComparePresentationRowForModelRow(
        tab.presentation, static_cast<std::size_t>(tab.model.hunks[static_cast<std::size_t>(hunk)].start_row));
    return TestAccess::ActiveCompareRowRangeRect(fixture.shell, row, row + 1);
  }

  std::size_t NoteRows() {
    std::size_t count = 0;
    for (const compare::ComparePresentationRow& row : Tab().presentation.rows) {
      count += row.kind == compare::ComparePresentationRowKind::ReviewNote ? 1 : 0;
    }
    return count;
  }

  void TypeComment(const char* text, const std::string& what) {
    Expect(TestAccess::PromptSurfaceVisible(fixture.shell) &&
               TestAccess::CurrentPromptSurface(fixture.shell).action ==
                   workspace::PromptSurfaceState::Action::ReviewComment,
           "the comment prompt is open to " + what);
    TestAccess::CurrentPromptSurface(fixture.shell).input.SetText({});
    fixture.ExpectFresh(DispatchEvents(fixture.shell, {TextInputEvent(text), KeyDownEvent(SDLK_RETURN)}), what);
  }

  FlowFixture fixture;
};

void TestReviewButtonsAreListedOnlyWhereTheDiffIsShown() {
  for (int height = 300; height >= 120; height -= 10) {
    ReviewScene scene(Lines(30), Lines(30, 1, 25), FlowFixture::kWidth, height);
    const std::optional<SDL_FRect> comment = scene.Button("compare/hunk-0/comment");
    const bool shown_whole = comment.has_value() && comment->h >= 16.0f;
    if (shown_whole) {
      scene.Click("compare/hunk-0/comment", "opening the comment prompt");
      scene.TypeComment("noted", "leaving a note under the first change");
    }
    const util::JsonValue ui = TestAccess::ControlUi(scene.fixture.shell);
    const auto& surface = ui["surfaces"]["editorSurface"].AsArray();
    const std::int64_t surface_bottom = surface.size() == 4 ? surface[1].AsInt() + surface[3].AsInt() : 0;
    for (const util::JsonValue& entry : ui["elements"].AsArray()) {
      const std::string name = entry["name"].AsString();
      if (!name.starts_with("button:compare/")) {
        continue;
      }
      const auto& rect = entry["rect"].AsArray();
      const std::int64_t bottom = rect[1].AsInt() + rect[3].AsInt();
      Expect(rect[3].AsInt() > 0 && bottom <= surface_bottom,
             name + " is listed at y " + std::to_string(rect[1].AsInt()) + ".." + std::to_string(bottom) +
                 " in a window " + std::to_string(height) + " high, where the diff's pane ends at " +
                 std::to_string(surface_bottom));
    }
  }
}

void TestAResultLandingWhileAFrameIsPreparedClosesThePickerItTakesFocusFrom() {
  ReviewScene scene;
  WorkspaceShell& shell = scene.fixture.shell;
  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint-mark"), "a checkpoint is marked");
  TestAccess::FlushPendingFileReads(shell);
  WriteFile(scene.fixture.root / "calc.txt", Lines(30, 7, 25));

  Expect(TestAccess::ExecuteCommandLine(shell, "review-checkpoint"), "the review is asked for");
  Expect(TestAccess::PendingFileReadCount(shell) > 0, "and is gathered off the shell thread");
  Expect(TestAccess::ExecuteCommandLine(shell, "language-mode"), "a picker opens meanwhile");
  util::JsonValue ui = TestAccess::ControlUi(shell);
  Expect(ui["textInput"].AsString() == "quick-pick" && ui["focus"].AsString() == "overlay",
         "the picker has the keys and the text: focus " + ui["focus"].AsString() + ", text " +
             ui["textInput"].AsString());

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (TestAccess::PendingFileReadCount(shell) > 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  shell.Render(scene.fixture.canvas.renderer(), scene.fixture.width, scene.fixture.height);

  ui = TestAccess::ControlUi(shell);
  const bool picker_has_text = ui["textInput"].AsString() == "quick-pick";
  Expect(picker_has_text == (ui["focus"].AsString() == "overlay"),
         "the review landed while the frame was prepared and took the focus: the keys go to " +
             ui["focus"].AsString() + " and typed text to " + ui["textInput"].AsString());
}

void TestAPickerTallerThanTheEditorAreaRepaintsBelowIt() {
  FlowFixture fixture("calc.txt", Lines(30), 1399, 600);
  WorkspaceShell& shell = fixture.shell;
  TestAccess::SetBottomPanelHeight(shell, 366.0f);
  TestAccess::NoteLayoutInputsChanged(shell);
  Expect(TestAccess::ExecuteCommandLine(shell, "language-mode"), "a picker opens");
  fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the picker over a short editor area");
  const SDL_FRect picker = TestAccess::ActiveOverlayRect(shell);
  const util::JsonValue ui = TestAccess::ControlUi(shell);
  const auto& area = ui["surfaces"]["editorSurface"].AsArray();
  Expect(area.size() == 4 && picker.y + picker.h > static_cast<float>(area[1].AsInt() + area[3].AsInt()),
         "the picker is taller than the editor area and reaches over the bottom panel");
  const std::vector<SDL_FRect> units = TestAccess::DerivedUnitRects(shell, workspace::DerivedSurface::Overlay);
  Expect(!units.empty(), "the picker lays out its units");
  if (units.empty()) {
    return;
  }
  const SDL_FRect& card = units.front();
  Expect(card.x <= picker.x && card.y <= picker.y && card.x + card.w >= picker.x + picker.w &&
             card.y + card.h >= picker.y + picker.h,
         "what repaints when the picker's card changes covers the card: it ends at y " +
             std::to_string(static_cast<int>(card.y + card.h)) + ", the picker at " +
             std::to_string(static_cast<int>(picker.y + picker.h)) +
             " -- the rest kept the last frame's text (the tails of an empty-state line over the panel's tabs)");
}

void TestAContextMenuTallerThanTheRoomBesideItsAnchorStaysInTheWindow() {
  constexpr int kWidth = 640;
  constexpr int kHeight = 400;
  for (const float anchor_y : {20.0f, 150.0f, 330.0f, 390.0f, 430.0f}) {
    FlowFixture fixture("calc.txt", Lines(30), kWidth, kHeight);
    TestAccess::OpenTreeContextMenuForPath(fixture.shell, workspace::TreeContextTargetKind::File, fixture.file,
                                           SDL_FRect{27.0f, anchor_y, 0.0f, 18.0f});
    fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the context menu");
    const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
    int items = 0;
    for (const util::JsonValue& entry : ui["elements"].AsArray()) {
      const std::string name = entry["name"].AsString();
      if (!name.starts_with("menu-item:context/")) {
        continue;
      }
      ++items;
      const auto& rect = entry["rect"].AsArray();
      Expect(rect[0].AsInt() >= 0 && rect[1].AsInt() >= 0 && rect[0].AsInt() + rect[2].AsInt() <= kWidth &&
                 rect[1].AsInt() + rect[3].AsInt() <= kHeight,
             name + " at y " + std::to_string(rect[1].AsInt()) + ".." +
                 std::to_string(rect[1].AsInt() + rect[3].AsInt()) + " is outside a " + std::to_string(kHeight) +
                 " px high window (menu anchored at y " + std::to_string(static_cast<int>(anchor_y)) + ")");
    }
    Expect(items > 10, "the file's context menu lists its items");
  }
}

void TestACompletionListStaysInTheEditorAreaWhateverItsCaretIs() {
  FlowFixture fixture("calc.txt", Lines(30));
  WorkspaceShell& shell = fixture.shell;
  auto& overlay = TestAccess::CurrentProjectState(shell).overlay;
  overlay.visible = true;
  overlay.mode = workspace::OverlayMode::Completion;
  const util::JsonValue ui = TestAccess::ControlUi(shell);
  const auto& area = ui["surfaces"]["editorSurface"].AsArray();
  Expect(area.size() == 4, "the editor area is laid out");
  if (area.size() != 4) {
    return;
  }
  const float area_bottom = static_cast<float>(area[1].AsInt() + area[3].AsInt());
  for (const float caret_y : {200.0f, area_bottom - 30.0f, area_bottom + 40.0f, area_bottom + 400.0f}) {
    overlay.caret_anchor = SDL_FRect{500.0f, caret_y, 2.0f, 18.0f};
    const SDL_FRect list = TestAccess::ActiveOverlayRect(shell);
    Expect(list.y >= static_cast<float>(area[1].AsInt()) && list.y + list.h <= area_bottom,
           "the list for a caret at y " + std::to_string(static_cast<int>(caret_y)) + " spans y " +
               std::to_string(static_cast<int>(list.y)) + ".." + std::to_string(static_cast<int>(list.y + list.h)) +
               "; the editor area ends at " + std::to_string(static_cast<int>(area_bottom)) +
               " (a caret scrolled out of a short pane put the list over the panel and past the window)");
  }
}

void TestADiffRowKeepsItsLayoutWhenTheCacheFillsUpWhileItsWindowIsPrepared() {
  ReviewScene scene(Lines(30), Lines(30, 3, 25));
  workspace::CompareTabState& tab = scene.Tab();
  const std::size_t visual_rows = workspace::CompareTabVisualRowCount(tab);
  Expect(visual_rows >= 6, "the diff shows several rows");
  constexpr std::size_t kLimit = workspace::CompareVisibleLayoutCache::kLimit;
  for (std::size_t columns = 200; tab.visible_layouts.live_count + 3 < kLimit; ++columns) {
    const std::size_t before = tab.visible_layouts.live_count;
    workspace::PrepareCompareVisibleLayoutsForWindow(tab, columns % visual_rows, columns % visual_rows + 1, columns,
                                                     columns);
    if (tab.visible_layouts.live_count < before) {
      break;
    }
  }
  Expect(tab.visible_layouts.live_count + 3 >= kLimit && tab.visible_layouts.live_count <= kLimit,
         "the cache is nearly full of other layouts: " + std::to_string(tab.visible_layouts.live_count));

  constexpr std::size_t kColumns = 77;
  workspace::PrepareCompareVisibleLayoutsForWindow(tab, 0, visual_rows, kColumns, kColumns);
  std::size_t checked = 0;
  for (std::size_t visual = 0; visual < visual_rows; ++visual) {
    const workspace::DiffWrapRow wrap = tab.wrap_layout.RowAt(visual);
    const compare::ComparePresentationRow* presentation = workspace::CompareTabPresentationRowAt(tab, wrap.unit);
    if (presentation == nullptr || presentation->kind != compare::ComparePresentationRowKind::Model ||
        presentation->model_row_index >= tab.model.rows.size()) {
      continue;
    }
    const compare::CompareRow& row = tab.model.rows[presentation->model_row_index];
    if (row.right_line > 0 && wrap.right_present) {
      ++checked;
      Expect(workspace::CompareVisibleLayoutForRow(tab, presentation->model_row_index, true, tab.horizontal_scroll,
                                                   kColumns) != nullptr,
             "row " + std::to_string(visual) + " of the window just prepared has its layout: without it a "
             "changed span's byte offsets are painted as columns, two cells too far past an emoji");
    }
  }
  Expect(checked >= 4, "the window's rows were checked");
}

void TestHunkButtonsMarkAndUnmarkAChange() {
  ReviewScene scene;
  Expect(scene.Button("compare/hunk-0/toggle-reviewed").has_value() && scene.Button("compare/hunk-0/comment"),
         "the change the review opened on shows its buttons");
  Expect(!scene.Button("compare/hunk-1/toggle-reviewed").has_value(),
         "a change that is neither selected nor hovered shows none");

  scene.Click("compare/hunk-0/toggle-reviewed", "marking the change reviewed");
  Expect(workspace::CompareHunkReviewStatus(scene.Tab(), 0) == BranchReviewMarkerStatus::Reviewed,
         "the change is marked reviewed");
  std::array<char, workspace::kComparePositionBytes> position_buffer{};
  const std::string position(workspace::CompareHeaderPosition(scene.Tab(), position_buffer));
  Expect(position == "Change 1 of 2 \u00b7 0 of 1 file reviewed",
         "a change's mark shows in its gutter; the header counts reviewed files: " + position);
  Expect(TestAccess::IsActionEnabled(scene.fixture.shell, WorkspaceShell::ActionId::UnmarkBranchHunkReviewed),
         "and the palette can take it back");

  scene.Click("compare/hunk-0/toggle-reviewed", "unmarking it");
  Expect(workspace::CompareHunkReviewStatus(scene.Tab(), 0) == BranchReviewMarkerStatus::Unreviewed,
         "Unmark takes the mark back");

  const std::optional<SDL_FRect> row = scene.HunkRow(1);
  Expect(row.has_value(), "the second change is on screen");
  if (!row.has_value()) {
    return;
  }
  scene.fixture.ExpectFresh(
      DispatchEvents(scene.fixture.shell, {MouseMotionEvent(row->x + 40.0f, row->y + row->h / 2.0f)}),
      "the pointer over the second change");
  Expect(scene.Button("compare/hunk-1/toggle-reviewed").has_value(), "the hovered change shows its buttons");
  scene.Click("compare/hunk-1/toggle-reviewed", "marking the hovered change");
  Expect(workspace::CompareHunkReviewStatus(scene.Tab(), 1) == BranchReviewMarkerStatus::Reviewed &&
             workspace::CompareHunkReviewStatus(scene.Tab(), 0) == BranchReviewMarkerStatus::Unreviewed,
         "the click marks the change it is on, not the selected one");
  SDL_Event leave{};
  leave.type = SDL_EVENT_WINDOW_MOUSE_LEAVE;
  scene.fixture.ExpectFresh(DispatchEvents(scene.fixture.shell, {leave}), "the pointer leaving the window");
  Expect(!scene.Button("compare/hunk-1/comment").has_value() && scene.Button("compare/hunk-1/toggle-reviewed"),
         "leaving the window takes the hovered change's Comment away; its check stays, since it is reviewed");
  scene.fixture.ExpectFresh(
      DispatchEvents(scene.fixture.shell, {MouseMotionEvent(row->x + 40.0f, row->y + row->h / 2.0f)}),
      "the pointer back over the second change");
  scene.fixture.ExpectFresh(DispatchEvents(scene.fixture.shell, {MouseMotionEvent(4.0f, 4.0f)}),
                            "the pointer leaving the diff");
  Expect(!scene.Button("compare/hunk-1/comment").has_value() && scene.Button("compare/hunk-1/toggle-reviewed"),
         "off the change its Comment goes and its check, showing the mark, stays");
}

void TestHunkGlyphsSitInTheGutterAndNeverMoveTheCode() {
  ReviewScene scene;
  const workspace::CompareSurfaceLayout before = TestAccess::ActiveCompareSurfaceLayout(scene.fixture.shell);
  const std::optional<SDL_FRect> row = scene.HunkRow(1);
  Expect(row.has_value() && !scene.Button("compare/hunk-1/toggle-reviewed").has_value(),
         "the second change shows no glyphs before the pointer reaches it");
  if (!row.has_value()) {
    return;
  }
  scene.fixture.ExpectFresh(
      DispatchEvents(scene.fixture.shell, {MouseMotionEvent(row->x + 40.0f, row->y + row->h / 2.0f)}),
      "the pointer over the second change");
  const workspace::CompareSurfaceLayout after = TestAccess::ActiveCompareSurfaceLayout(scene.fixture.shell);
  const float text_x = after.right_x + after.gutter_width;
  Expect(before.right_x == after.right_x && before.gutter_width == after.gutter_width &&
             before.right_width == after.right_width,
         "hovering a change moves and narrows no code");
  for (const std::string_view name : {"compare/hunk-1/toggle-reviewed", "compare/hunk-1/comment"}) {
    const std::optional<SDL_FRect> glyph = scene.Button(name);
    Expect(glyph.has_value() && glyph->x >= after.right_x && glyph->x + glyph->w <= text_x + 0.5f &&
               glyph->w == workspace::ui::kGlyphButtonWidth,
           std::string(name) + " is a glyph button inside the line-number gutter");
  }
}

void TestCommentsShowUnderTheirChange() {
  ReviewScene scene;
  scene.Click("compare/hunk-0/comment", "opening the comment prompt");
  Expect(TestAccess::CurrentPromptSurface(scene.fixture.shell).detail == "Comment on calc.txt, line 3.",
         "the prompt says where the comment goes: " + TestAccess::CurrentPromptSurface(scene.fixture.shell).detail);
  scene.TypeComment("is this right?", "saving the comment");
  Expect(scene.NoteRows() == 1, "the comment shows as a row under its change");
  const std::optional<SDL_FRect> edit = scene.Button("compare/note-0/edit");
  Expect(edit.has_value() && !scene.Button("compare/hunk-0/comment").has_value(),
         "the row edits it; the change's own Comment button goes");

  scene.Click("compare/note-0/edit", "editing the comment");
  Expect(TestAccess::CurrentPromptSurface(scene.fixture.shell).input.text() == "is this right?",
         "Edit opens the prompt with the comment in it");
  scene.TypeComment("clamp the low end too", "saving the edit");
  Expect(scene.Tab().review_hunk_markers[0].note_text == "clamp the low end too", "the edit replaced the comment");

  scene.Click("compare/note-0/delete", "deleting the comment");
  Expect(scene.NoteRows() == 0 && !scene.Tab().review_hunk_markers[0].has_note, "Delete removes it");
  Expect(scene.Button("compare/hunk-0/comment").has_value(), "and the change can take a comment again");
}

void TestCommentPromptPinsItsChange() {
  ReviewScene scene;
  scene.Click("compare/hunk-0/comment", "opening the comment prompt on the first change");
  workspace::CompareTabState& tab = scene.Tab();
  tab.selected_row = compare::ComparePresentationRowForModelRow(
      tab.presentation, static_cast<std::size_t>(tab.model.hunks[1].start_row));
  scene.TypeComment("first change", "saving with the selection moved");
  Expect(scene.Tab().review_hunk_markers.size() == 2 && scene.Tab().review_hunk_markers[0].note_text == "first change" &&
             !scene.Tab().review_hunk_markers[1].has_note,
         "the comment is on the change the prompt was opened on");
}

void TestHeaderStepsChangesAndMarksTheFile() {
  ReviewScene scene;
  Expect(workspace::CompareTabSelectedHunkIndex(scene.Tab()) == 0, "the review opens on its first change");
  scene.Click("compare/diff-next-change", "Next Change");
  Expect(workspace::CompareTabSelectedHunkIndex(scene.Tab()) == 1, "Next Change selects the second");
  scene.Click("compare/diff-previous-change", "Previous Change");
  Expect(workspace::CompareTabSelectedHunkIndex(scene.Tab()) == 0, "Previous Change goes back");

  scene.Click("compare/mark-branch-file-reviewed", "Reviewed");
  Expect(scene.Tab().review_reviewed_hunk_count == 2 && workspace::CompareFileFullyReviewed(scene.Tab()),
         "every change is marked");
  Expect(scene.fixture.ElementRect("button:compare/unmark-branch-file-reviewed").has_value(),
         "the toggle is on, and now unmarks");
  scene.Click("compare/unmark-branch-file-reviewed", "Reviewed again");
  Expect(scene.Tab().review_reviewed_hunk_count == 0, "Unmark File takes every mark back");
}

void TestAStagingDiffStepsButTakesNoMarks() {
  FlowFixture fixture("calc.txt", Lines(30), [](const std::filesystem::path& root) {
    InitializeGitRepo(root);
    CommitAll(root, "base", "base");
    WriteFile(root / "calc.txt", Lines(30, 3, 25));
  });
  TestAccess::OpenTreeContextMenuForPath(fixture.shell, workspace::TreeContextTargetKind::File, fixture.file);
  Expect(TestAccess::ExecuteContextMenuAction(fixture.shell, WorkspaceShell::ActionId::CompareHead),
         "the file's Compare with HEAD opens the working tree against HEAD");
  TestAccess::SettleCompareLoads(fixture.shell);
  fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the staging diff");
  TestAccess::FlushPendingFileReads(fixture.shell);
  fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the loaded staging diff");
  Expect(fixture.ElementRect("button:compare/diff-next-change").has_value(), "it steps through its changes");
  Expect(!fixture.ElementRect("button:compare/mark-branch-file-reviewed").has_value() &&
             !fixture.ElementRect("button:compare/hunk-0/toggle-reviewed").has_value(),
         "and has no review controls");
}

std::string LinesChangedFrom(int count, int first, int last) {
  std::string text;
  for (int i = 1; i <= count; ++i) {
    text += (i >= first && i <= last) ? "changed " + std::to_string(i) : "line " + std::to_string(i);
    text += '\n';
  }
  return text;
}

void PutCaretOnRightLines(workspace::CompareTabState& tab, int first_line, int last_line) {
  tab.right_viewport.MoveCursorTo(static_cast<std::size_t>(first_line - 1), 0, false);
  if (last_line != first_line) {
    tab.right_viewport.MoveCursorTo(static_cast<std::size_t>(last_line - 1), 4, true);
  }
  for (std::size_t row = 0; row < tab.model.rows.size(); ++row) {
    if (tab.model.rows[row].right_line == last_line) {
      tab.selected_row = compare::ComparePresentationRowForModelRow(tab.presentation, row);
    }
  }
}

std::optional<SDL_FRect> RightLinesRect(WorkspaceShell& shell, const workspace::CompareTabState& tab, int first,
                                        int last) {
  std::optional<std::size_t> top;
  std::optional<std::size_t> bottom;
  for (std::size_t row = 0; row < tab.model.rows.size(); ++row) {
    const int line = tab.model.rows[row].right_line;
    if (line == first) {
      top = compare::ComparePresentationRowForModelRow(tab.presentation, row);
    }
    if (line == last) {
      bottom = compare::ComparePresentationRowForModelRow(tab.presentation, row);
    }
  }
  return top.has_value() && bottom.has_value() ? TestAccess::ActiveCompareRowRangeRect(shell, *top, *bottom + 1)
                                               : std::nullopt;
}

bool OverlapVertically(const SDL_FRect& a, const SDL_FRect& b) { return a.y < b.y + b.h && b.y < a.y + a.h; }

void TestTheCommentPromptLeavesItsLinesInView() {
  for (const auto& [first, last] : {std::pair{14, 16}, std::pair{20, 22}}) {
    ReviewScene scene(Lines(40), LinesChangedFrom(40, first, last));
    WorkspaceShell& shell = scene.fixture.shell;
    PutCaretOnRightLines(scene.Tab(), first, last);
    const std::optional<SDL_FRect> lines = RightLinesRect(shell, scene.Tab(), first, last);
    Expect(lines.has_value(), "the commented lines are on screen");
    if (!lines.has_value()) {
      return;
    }
    const SDL_FRect window = TestAccess::CurrentLayout(shell).full;
    Expect(OverlapVertically(workspace::CenteredPromptGeometry(window, 2).dialog, *lines),
           "the fixture puts the lines where a centred prompt would cover them: lines " + std::to_string(lines->y) + "+" +
               std::to_string(lines->h) + ", window " + std::to_string(window.h) + ", scroll " +
               std::to_string(scene.Tab().scroll_row));
    Expect(TestAccess::ExecuteCommandLine(shell, "add-review-comment") && TestAccess::PromptSurfaceVisible(shell),
           "the comment prompt opens");
    const SDL_FRect dialog = TestAccess::PromptGeometry(shell).dialog;
    Expect(!OverlapVertically(dialog, *lines),
           "the prompt sits clear of lines " + std::to_string(first) + "-" + std::to_string(last) + ": dialog " +
               std::to_string(dialog.y) + "+" + std::to_string(dialog.h) + ", lines " + std::to_string(lines->y) + "+" +
               std::to_string(lines->h));
    Expect(dialog.y >= window.y && dialog.y + dialog.h <= window.y + window.h, "and inside the window");
    scene.fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the placed prompt");
  }
}

void TestAClickBelowAShortDiffFocusesIt() {
  ReviewScene scene(Lines(6), Lines(6, 2, 5));
  WorkspaceShell& shell = scene.fixture.shell;
  const workspace::CompareSurfaceLayout surface = TestAccess::ActiveCompareSurfaceLayout(shell);
  const std::size_t rows = workspace::CompareTabVisualRowCount(scene.Tab());
  Expect(static_cast<int>(rows) + 4 < surface.visible_rows, "the diff is short: " + std::to_string(rows) + " rows");
  TestAccess::SetFocusSidebar(shell);
  const float below_x = surface.right_x + surface.gutter_width + surface.right_width * 0.5f;
  const float below_y = surface.rows_y + (static_cast<float>(rows) + 2.5f) * surface.line_height;
  scene.fixture.ExpectFresh(scene.fixture.Click(SDL_FRect{below_x - 1.0f, below_y - 1.0f, 2.0f, 2.0f}),
                            "a click under the last row");
  Expect(TestAccess::FocusIsEditor(shell), "the click under a short diff gives the diff focus");
}

void TestAddReviewCommentOffAChangeSaysWhereCommentsGo() {
  ReviewScene scene(Lines(30), LinesChangedFrom(30, 10, 13));
  WorkspaceShell& shell = scene.fixture.shell;
  TestAccess::SetFocusSidebar(shell);
  const std::optional<SDL_FRect> line_3 = RightLinesRect(shell, scene.Tab(), 3, 3);
  Expect(line_3.has_value(), "line 3 is on screen");
  if (!line_3.has_value()) {
    return;
  }
  const workspace::CompareSurfaceLayout surface = TestAccess::ActiveCompareSurfaceLayout(shell);
  const float right_text_x = surface.right_x + surface.gutter_width + 8.0f;
  scene.fixture.ExpectFresh(
      scene.fixture.Click(SDL_FRect{right_text_x, line_3->y + line_3->h / 2.0f - 1.0f, 2.0f, 2.0f}),
      "a click on unchanged line 3 of the editable side");
  Expect(TestAccess::FocusIsEditor(shell) && scene.Tab().right_viewport.cursor_line() == 2,
         "the click puts the caret on line 3 of the editable side");
  const std::string before = scene.Tab().right_viewport.SerializeDocumentText();
  scene.fixture.ExpectFresh(
      DispatchEvents(shell, {KeyDownEvent(SDLK_K, SDL_KMOD_CTRL), KeyDownEvent(SDLK_C), TextInputEvent("c")}),
      "Ctrl+K C off a change");
  const std::string message = TestAccess::StatusBarSegmentText(shell, workspace::StatusBarSegmentId::Message);
  Expect(!TestAccess::PromptSurfaceVisible(shell) && message == "Review comments go on changed lines" &&
             TestAccess::StatusBarSegmentVisible(shell, workspace::StatusBarSegmentId::Message),
         "a comment off a change says where comments go, on the status bar: '" + message + "'");
  Expect(scene.Tab().right_viewport.SerializeDocumentText() == before,
         "and the chord's key types nothing into the file");
  Expect(TestAccess::FocusIsEditor(shell), "the diff keeps the keyboard");
}

void TestALineCommentIsWrittenOnTheCaretsLines() {
  ReviewScene scene(Lines(30), LinesChangedFrom(30, 10, 13));
  WorkspaceShell& shell = scene.fixture.shell;

  PutCaretOnRightLines(scene.Tab(), 3, 3);
  Expect(TestAccess::ExecuteCommandLine(shell, "add-review-comment") && !TestAccess::PromptSurfaceVisible(shell) &&
             TestAccess::StatusMessageText(shell) == "Review comments go on changed lines",
         "outside a change there are no lines to comment on: " + TestAccess::StatusMessageText(shell));

  PutCaretOnRightLines(scene.Tab(), 11, 13);
  const std::optional<SDL_FRect> row_12 = [&]() -> std::optional<SDL_FRect> {
    const workspace::CompareTabState& tab = scene.Tab();
    for (std::size_t row = 0; row < tab.model.rows.size(); ++row) {
      if (tab.model.rows[row].right_line == 12) {
        const std::size_t shown = compare::ComparePresentationRowForModelRow(tab.presentation, row);
        return TestAccess::ActiveCompareRowRangeRect(shell, shown, shown + 1);
      }
    }
    return std::nullopt;
  }();
  Expect(row_12.has_value(), "line 12 is on screen");
  if (!row_12.has_value()) {
    return;
  }
  SDL_Event down =
      MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, row_12->x + row_12->w * 0.75f, row_12->y + row_12->h / 2.0f);
  down.button.button = SDL_BUTTON_RIGHT;
  SDL_Event up = down;
  up.type = SDL_EVENT_MOUSE_BUTTON_UP;
  (void)DispatchEvents(shell, {down, up});
  scene.fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the diff's context menu");
  const std::optional<SDL_FRect> item = scene.fixture.ElementRect("menu-item:Diff/Add Review Comment");
  Expect(item.has_value(), "a right-click in the selection offers a comment on it");
  if (item.has_value()) {
    scene.fixture.ExpectFresh(scene.fixture.Click(*item), "adding a comment from the menu");
  }
  Expect(TestAccess::PromptSurfaceVisible(shell) && TestAccess::PromptSurfaceTitle(shell) == "Comment on lines 11-13",
         "the prompt names the selected lines: " + std::string(TestAccess::PromptSurfaceTitle(shell)));
  scene.TypeComment("these three", "the comment on the selection");

  const auto note_under = [&](std::string_view text) {
    const workspace::CompareTabState& tab = scene.Tab();
    for (std::size_t row = 1; row < tab.presentation.rows.size(); ++row) {
      const compare::ComparePresentationRow& shown = tab.presentation.rows[row];
      if (shown.kind == compare::ComparePresentationRowKind::ReviewNote && shown.summary_text == text) {
        const compare::ComparePresentationRow& above = tab.presentation.rows[row - 1];
        return above.kind == compare::ComparePresentationRowKind::Model ? tab.model.rows[above.model_row_index].right_line
                                                                         : -1;
      }
    }
    return 0;
  };
  Expect(note_under("these three") == 13, "the comment is drawn under its last line");

  PutCaretOnRightLines(scene.Tab(), 12, 12);
  scene.fixture.ExpectFresh(
      DispatchEvents(shell, {KeyDownEvent(SDLK_K, SDL_KMOD_CTRL), KeyDownEvent(SDLK_C), TextInputEvent("c")}),
      "Ctrl+K C");
  Expect(TestAccess::PromptSurfaceVisible(shell) && TestAccess::PromptSurfaceTitle(shell) == "Comment on line 12" &&
             TestAccess::CurrentPromptSurface(shell).input.text().empty(),
         "the chord comments on the caret's line: " + std::string(TestAccess::PromptSurfaceTitle(shell)));
  scene.TypeComment("just this one", "the comment on one line");
  Expect(note_under("just this one") == 12 && note_under("these three") == 13 && scene.NoteRows() == 2,
         "a change takes a comment per span, each under its own last line");

  PutCaretOnRightLines(scene.Tab(), 11, 13);
  Expect(TestAccess::ExecuteCommandLine(shell, "add-review-comment") &&
             TestAccess::CurrentPromptSurface(shell).input.text() == "these three",
         "the same lines again open their comment to edit it");
  scene.TypeComment("these three, again", "editing the comment");
  Expect(scene.NoteRows() == 2 && note_under("these three, again") == 13, "the edit replaced it");

  scene.Tab().right_viewport.MoveCursorTo(7, 0, false);
  scene.Tab().right_viewport.MoveCursorTo(10, 4, true);
  PutCaretOnRightLines(scene.Tab(), 11, 11);
  scene.Tab().right_viewport.MoveCursorTo(7, 0, false);
  scene.Tab().right_viewport.MoveCursorTo(10, 4, true);
  Expect(TestAccess::ExecuteCommandLine(shell, "add-review-comment") &&
             TestAccess::PromptSurfaceTitle(shell) == "Comment on lines 10-11",
         "a selection reaching out of the change is cut to it: " +
             std::string(TestAccess::PromptSurfaceTitle(shell)));
  scene.fixture.ExpectFresh(DispatchEvents(shell, {KeyDownEvent(SDLK_ESCAPE)}), "dismissing the prompt");

  std::string copied;
  TestAccess::SetClipboardTextWriter(shell, [&](std::string_view text) {
    copied = std::string(text);
    return true;
  });
  Expect(TestAccess::ExecuteCommandLine(shell, "copy-review-comments") &&
             copied == "calc.txt:11-13: these three, again\ncalc.txt:12: just this one",
         "the comments name their lines: " + copied);
}

void TestCommentsAreHandedOverFromTheGitMenuAndTheGitView() {
  ReviewScene scene;
  WorkspaceShell& shell = scene.fixture.shell;
  std::string copied;
  TestAccess::SetClipboardTextWriter(shell, [&](std::string_view text) {
    copied = std::string(text);
    return true;
  });
  scene.Click("compare/hunk-0/comment", "commenting on the first change");
  scene.TypeComment("first", "the first comment");
  scene.Click("compare/diff-next-change", "to the second change");
  scene.Click("compare/hunk-1/comment", "commenting on the second change");
  scene.TypeComment("second", "the second comment");

  for (std::size_t i = 0; i < TestAccess::OpenTabs(shell).size(); ++i) {
    if (TestAccess::OpenTabs(shell)[i].kind == workspace::TabEntry::Kind::Editor) {
      TestAccess::ActivateTab(shell, i);
    }
  }
  Expect(TestAccess::ActiveCompareOrNull(shell) == nullptr, "no diff is in front");
  const std::vector<std::string> git_menu = TestAccess::MenuItemLabels(shell, WorkspaceShell::MenuId::Git);
  Expect(std::find(git_menu.begin(), git_menu.end(), "Copy Review Comments (2)") != git_menu.end(),
         "the Git menu offers the review's two comments");
  Expect(!TestAccess::ExecuteCommandLine(shell, "copy-review-comments docs") && copied.empty(),
         "a path with no comments under it copies nothing, and says so");

  TestAccess::ShowGitSidebar(shell);
  Expect(SettleGitSidebarRefresh(shell), "the git view settles");
  scene.fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the git view");
  std::optional<SDL_FRect> header;
  const util::JsonValue ui = TestAccess::ControlUi(shell);
  for (const util::JsonValue& entry : ui["elements"].AsArray()) {
    if (entry["name"].AsString().starts_with("row:git/Outgoing")) {
      const auto& r = entry["rect"].AsArray();
      header = SDL_FRect{static_cast<float>(r[0].AsInt()), static_cast<float>(r[1].AsInt()),
                         static_cast<float>(r[2].AsInt()), static_cast<float>(r[3].AsInt())};
    }
  }
  Expect(header.has_value(), "the Outgoing header is a row");
  if (!header.has_value()) {
    return;
  }
  SDL_Event down = MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, header->x + 20.0f, header->y + header->h / 2.0f);
  down.button.button = SDL_BUTTON_RIGHT;
  SDL_Event up = down;
  up.type = SDL_EVENT_MOUSE_BUTTON_UP;
  (void)DispatchEvents(shell, {down, up});
  scene.fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the review's context menu");
  const std::optional<SDL_FRect> item = scene.fixture.ElementRect("menu-item:context/Copy Review Comments (2)");
  Expect(item.has_value(), "the right-click offers the review's comments");
  copied.clear();
  if (item.has_value()) {
    (void)scene.fixture.Click(*item);
  }
  Expect(copied == "calc.txt:3: first\ncalc.txt:25: second", "and copies them: " + copied);

  const std::vector<std::string> after_send = TestAccess::MenuItemLabels(shell, WorkspaceShell::MenuId::Git);
  Expect(std::find(after_send.begin(), after_send.end(), "Copy Review Comments") != after_send.end(),
         "once sent, the Git menu counts no comment");
  copied.clear();
  Expect(!TestAccess::ExecuteCommandLine(shell, "copy-review-comments") && copied.empty(),
         "and a second copy sends nothing again");
  const workspace::CompareTabState* review = nullptr;
  for (const auto& tab : TestAccess::OpenTabs(shell)) {
    if (tab.compare.has_value()) {
      review = &*tab.compare;
    }
  }
  Expect(review != nullptr && workspace::CompareNoteCaption(*review, 0) == "Comment \u00b7 sent: ",
         "a sent comment's row says it was sent");
  for (std::size_t i = 0; i < TestAccess::OpenTabs(shell).size(); ++i) {
    if (TestAccess::OpenTabs(shell)[i].kind == workspace::TabEntry::Kind::Compare) {
      TestAccess::ActivateTab(shell, i);
    }
  }
  Expect(TestAccess::ExecuteCommandLine(shell, "diff-previous-change"), "the first change is selected");
  Expect(TestAccess::ExecuteCommandLine(shell, "branch-review-comment first, again"), "the first comment is edited");
  Expect(TestAccess::ExecuteCommandLine(shell, "copy-review-comments calc.txt") &&
             copied == "calc.txt:3: first, again",
         "an edited comment is unsent again, and a file's path narrows the copy to it: " + copied);
}

std::string LinesWhere(int count, const std::function<bool(int)>& changed) {
  std::string text;
  for (int i = 1; i <= count; ++i) {
    text += (changed(i) ? "changed " : "line ") + std::to_string(i) + '\n';
  }
  return text;
}

struct ThreeChangeReview {
  ThreeChangeReview()
      : scene(Lines(60), LinesWhere(60, [](int line) { return line == 5 || line == 30 || line == 55; })) {
    Expect(scene.Tab().model.hunks.size() == 3, "the review has three changes");
    Expect(Selected() == 0, "and opens on the first");
  }

  int Selected() { return workspace::CompareTabSelectedHunkIndex(scene.Tab()); }

  int Next() {
    scene.Click("compare/diff-next-change", "Next Change");
    return Selected();
  }

  int Previous() {
    scene.Click("compare/diff-previous-change", "Previous Change");
    return Selected();
  }

  ReviewScene scene;
};

void TestNextSkipsReviewedChanges() {
  ThreeChangeReview review;
  Expect(review.Next() == 1, "with nothing reviewed Next takes the second change");
  review.scene.Click("compare/hunk-1/toggle-reviewed", "marking the second change reviewed");
  Expect(workspace::CompareHunkReviewStatus(review.scene.Tab(), 1) == BranchReviewMarkerStatus::Reviewed,
         "the second change is reviewed");

  Expect(review.Previous() == 0, "Previous goes to the first change");
  Expect(review.Next() == 2, "Next skips the reviewed change");
  Expect(review.Next() == 2, "Next on the last change stays: nothing wraps");
  Expect(review.Previous() == 0, "Previous skips the reviewed change on the way back");
  Expect(review.Previous() == 0, "and Previous on the first change stays");
}

void TestNextWalksEveryChangeOnceAllAreReviewed() {
  ThreeChangeReview review;
  review.scene.Click("compare/mark-branch-file-reviewed", "Reviewed");
  Expect(workspace::CompareFileFullyReviewed(review.scene.Tab()), "every change is reviewed");
  Expect(review.Next() == 1, "Next selects the second change");
  Expect(review.Next() == 2, "then the third");
  Expect(review.Previous() == 1, "and Previous goes back one");
}

void TestALongChangeKeepsItsButtonsOnScreen() {
  ReviewScene scene(Lines(300), LinesWhere(300, [](int line) { return line >= 5 && line <= 250; }));
  const std::optional<SDL_FRect> first = scene.Button("compare/hunk-0/toggle-reviewed");
  Expect(first.has_value(), "the change shows Mark Reviewed on its first row");
  const std::optional<SDL_FRect> row = scene.HunkRow(0);
  if (!first.has_value() || !row.has_value()) {
    return;
  }
  const int scroll_before = scene.Tab().scroll_row;
  scene.fixture.ExpectFresh(
      DispatchEvents(scene.fixture.shell, {MouseWheelEvent(row->x + 40.0f, row->y + 100.0f, -10.0f)}),
      "scrolling into the change");
  Expect(scene.Tab().scroll_row > scroll_before + 8, "the first row scrolled off above");
  const std::optional<SDL_FRect> sticky = scene.Button("compare/hunk-0/toggle-reviewed");
  const workspace::CompareSurfaceLayout layout = TestAccess::ActiveCompareSurfaceLayout(scene.fixture.shell);
  Expect(sticky.has_value() && sticky->y >= layout.rows_y - 2.0f && sticky->y < layout.rows_y + layout.line_height,
         "its buttons are on the view's top row");
  scene.Click("compare/hunk-0/toggle-reviewed", "marking the change from inside it");
  Expect(workspace::CompareHunkReviewStatus(scene.Tab(), 0) == BranchReviewMarkerStatus::Reviewed,
         "and the click marks it");
}

void TestScrollingMovesTheHoveredChange() {
  ReviewScene scene(Lines(400), LinesWhere(400, [](int line) {
    return line == 3 || line == 9 || (line >= 30 && line % 12 == 0);
  }));
  const std::optional<SDL_FRect> row = scene.HunkRow(1);
  Expect(row.has_value(), "the second change is on screen");
  if (!row.has_value()) {
    return;
  }
  const float x = row->x + 40.0f;
  const float y = row->y + row->h / 2.0f;
  scene.fixture.ExpectFresh(DispatchEvents(scene.fixture.shell, {MouseMotionEvent(x, y)}),
                            "the pointer over the second change");
  Expect(scene.Button("compare/hunk-1/toggle-reviewed").has_value(), "the hovered change shows its buttons");
  const int scroll_before = scene.Tab().scroll_row;
  scene.fixture.ExpectFresh(DispatchEvents(scene.fixture.shell, {MouseWheelEvent(x, y, -1.0f)}),
                            "one wheel notch with the pointer still");
  Expect(scene.Tab().scroll_row > scroll_before && scene.Tab().scroll_row < scroll_before + 8,
         "the rows moved a few lines: an unchanged line is under the pointer now");
  Expect(scene.HunkRow(1).has_value() && !scene.Button("compare/hunk-1/toggle-reviewed").has_value(),
         "the change still on screen but no longer under the pointer drops its buttons");
}

void TestACommentOutlivesItsChange() {
  ReviewScene scene;
  compare::BranchReviewStateService& review = TestAccess::CurrentProjectState(scene.fixture.shell).branch_review;
  const compare::BranchReviewTargetIdentity target = scene.Tab().branch_target;
  compare::BranchReviewHunkIdentity edited_since =
      compare::ComputeBranchReviewHunkIdentity(scene.Tab().model, 1, scene.Tab().path);
  edited_since.content_hash ^= 1;
  review.SetNote(target, compare::BranchReviewNoteScope::Hunk, scene.Tab().path, edited_since, "before the edit");
  compare::BranchReviewHunkIdentity gone = edited_since;
  gone.old_start = gone.new_start = 900;
  gone.content_hash = 7;
  review.SetNote(target, compare::BranchReviewNoteScope::Hunk, scene.Tab().path, gone, "on a change that is gone");
  workspace::ApplyBranchReviewPresentationMarkers(scene.Tab(), review);
  scene.fixture.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the two comments");

  Expect(scene.NoteRows() == 2 && review.NoteCount(target) == 2, "both comments show");
  Expect(scene.Tab().review_hunk_markers[1].has_note && scene.Tab().review_hunk_markers[1].note_outdated &&
             workspace::CompareNoteCaption(scene.Tab(), 1).find("code changed") != std::string_view::npos,
         "the one whose change was edited is under it, and says so");
  Expect(scene.Button("compare/note-detached-0/edit").has_value(), "the one whose change is gone has a row of its own");

  scene.Click("compare/note-1/edit", "editing the outdated comment");
  Expect(TestAccess::CurrentPromptSurface(scene.fixture.shell).input.text() == "before the edit",
         "Edit opens it");
  scene.TypeComment("still wrong", "saving it");
  Expect(review.NoteCount(target) == 2 && scene.Tab().review_hunk_markers[1].note_text == "still wrong" &&
             !scene.Tab().review_hunk_markers[1].note_outdated,
         "saved, it is the change's comment as it stands: re-pinned, not doubled");

  scene.Click("compare/note-1/edit", "editing it again");
  const std::string long_comment(400, 'w');
  scene.TypeComment(long_comment.c_str(), "saving a comment wider than the diff");
  if (const std::optional<SDL_FRect> edit = scene.Button("compare/note-1/edit"); edit.has_value()) {
    scene.fixture.ExpectFresh(
        DispatchEvents(scene.fixture.shell, {MouseMotionEvent(edit->x - 200.0f, edit->y + edit->h / 2.0f)}),
        "the pointer over the long comment");
    Expect(TestAccess::HoveredTooltipLabel(scene.fixture.shell).find("www") != std::string::npos,
           "the row's tooltip carries the comment: " + TestAccess::HoveredTooltipLabel(scene.fixture.shell));
    scene.fixture.ExpectFresh(DispatchEvents(scene.fixture.shell, {MouseMotionEvent(4.0f, 4.0f)}),
                              "the pointer away again");
  }

  scene.Click("compare/note-detached-0/delete", "deleting the detached comment");
  Expect(scene.NoteRows() == 1 && review.NoteCount(target) == 1, "Delete removes it from the review");
}

void TestANarrowDiffKeepsTheMarkAndTheProgress() {
  ReviewScene scene(Lines(30), Lines(30, 3, 25), 700, 560);
  Expect(scene.Button("compare/hunk-0/toggle-reviewed").has_value(),
         "the change keeps Mark Reviewed");
  const std::optional<SDL_FRect> toggle = scene.Button("compare/hunk-0/toggle-reviewed");
  const std::optional<SDL_FRect> comment = scene.Button("compare/hunk-0/comment");
  Expect(!comment.has_value() || (toggle.has_value() && comment->x > toggle->x),
         "Comment shows only beside it");
  const workspace::CompareSurfaceLayout layout = TestAccess::ActiveCompareSurfaceLayout(scene.fixture.shell);
  const std::optional<SDL_FRect> leftmost = scene.Button("compare/mark-branch-file-reviewed").has_value()
                                                ? scene.Button("compare/mark-branch-file-reviewed")
                                                : scene.Button("compare/diff-previous-change");
  if (leftmost.has_value()) {
    const float pane_width = layout.right_x + layout.gutter_width + layout.right_width - layout.left_x;
    Expect(leftmost->x - layout.left_x >= pane_width * 0.4f, "the header's buttons leave the summary its room");
  }
}

void TestStatusBarCountsTheWorktrees() {
  FlowFixture fixture("calc.txt", Lines(3), [](const std::filesystem::path& root) {
    InitializeGitRepo(root);
    CommitAll(root, "base", "base");
  });
  WorkspaceShell& shell = fixture.shell;
  TestAccess::ShowGitSidebar(shell);
  Expect(SettleGitSidebarRefresh(shell), "the git view settles");
  TestAccess::RefreshStatusBar(shell);
  Expect(TestAccess::StatusBarSegmentText(shell, workspace::StatusBarSegmentId::Worktrees).empty(),
         "one working tree: no segment");

  const std::filesystem::path agent = fixture.temp_dir.path() / "agent-tree";
  RequireGitCommandSuccess(fixture.root, {"worktree", "add", "-b", "agent", agent.string()}, "a linked tree");
  Expect(TestAccess::ExecuteCommandLine(shell, "git-refresh"), "a refresh");
  Expect(SettleGitSidebarRefresh(shell), "the refresh lands");
  TestAccess::RefreshStatusBar(shell);
  Expect(TestAccess::StatusBarSegmentText(shell, workspace::StatusBarSegmentId::Worktrees) == "2 worktrees",
         "two trees: " + TestAccess::StatusBarSegmentText(shell, workspace::StatusBarSegmentId::Worktrees));
  Expect(TestAccess::StatusBarSegmentTooltip(shell, workspace::StatusBarSegmentId::Worktrees) == "Switch Worktree…",
         "a click switches worktree");

  std::filesystem::remove_all(agent);
  Expect(TestAccess::ExecuteCommandLine(shell, "git-refresh"), "another refresh");
  Expect(SettleGitSidebarRefresh(shell), "it lands");
  TestAccess::RefreshStatusBar(shell);
  Expect(TestAccess::StatusBarSegmentText(shell, workspace::StatusBarSegmentId::Worktrees).empty(),
         "the prunable tree does not count");
}

}

void RegisterReviewControlsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ReviewControls/HunkGlyphsSitInTheGutterAndNeverMoveTheCode",
          TestHunkGlyphsSitInTheGutterAndNeverMoveTheCode);
  AddTest(tests, "ReviewControls/ReviewButtonsAreListedOnlyWhereTheDiffIsShown",
          TestReviewButtonsAreListedOnlyWhereTheDiffIsShown);
  AddTest(tests, "ReviewControls/AResultLandingWhileAFrameIsPreparedClosesThePickerItTakesFocusFrom",
          TestAResultLandingWhileAFrameIsPreparedClosesThePickerItTakesFocusFrom);
  AddTest(tests, "ReviewControls/APickerTallerThanTheEditorAreaRepaintsBelowIt",
          TestAPickerTallerThanTheEditorAreaRepaintsBelowIt);
  AddTest(tests, "ReviewControls/AContextMenuTallerThanTheRoomBesideItsAnchorStaysInTheWindow",
          TestAContextMenuTallerThanTheRoomBesideItsAnchorStaysInTheWindow);
  AddTest(tests, "ReviewControls/ACompletionListStaysInTheEditorAreaWhateverItsCaretIs",
          TestACompletionListStaysInTheEditorAreaWhateverItsCaretIs);
  AddTest(tests, "ReviewControls/ADiffRowKeepsItsLayoutWhenTheCacheFillsUpWhileItsWindowIsPrepared",
          TestADiffRowKeepsItsLayoutWhenTheCacheFillsUpWhileItsWindowIsPrepared);
  AddTest(tests, "ReviewControls/HunkButtonsMarkAndUnmarkAChange", TestHunkButtonsMarkAndUnmarkAChange);
  AddTest(tests, "ReviewControls/CommentsShowUnderTheirChange", TestCommentsShowUnderTheirChange);
  AddTest(tests, "ReviewControls/CommentPromptPinsItsChange", TestCommentPromptPinsItsChange);
  AddTest(tests, "ReviewControls/HeaderStepsChangesAndMarksTheFile", TestHeaderStepsChangesAndMarksTheFile);
  AddTest(tests, "ReviewControls/AStagingDiffStepsButTakesNoMarks", TestAStagingDiffStepsButTakesNoMarks);
  AddTest(tests, "ReviewControls/NextSkipsReviewedChanges", TestNextSkipsReviewedChanges);
  AddTest(tests, "ReviewControls/NextWalksEveryChangeOnceAllAreReviewed",
          TestNextWalksEveryChangeOnceAllAreReviewed);
  AddTest(tests, "ReviewControls/ALongChangeKeepsItsButtonsOnScreen", TestALongChangeKeepsItsButtonsOnScreen);
  AddTest(tests, "ReviewControls/ScrollingMovesTheHoveredChange", TestScrollingMovesTheHoveredChange);
  AddTest(tests, "ReviewControls/ACommentOutlivesItsChange", TestACommentOutlivesItsChange);
  AddTest(tests, "ReviewControls/ANarrowDiffKeepsTheMarkAndTheProgress", TestANarrowDiffKeepsTheMarkAndTheProgress);
  AddTest(tests, "ReviewControls/AddReviewCommentOffAChangeSaysWhereCommentsGo",
          TestAddReviewCommentOffAChangeSaysWhereCommentsGo);
  AddTest(tests, "ReviewControls/ALineCommentIsWrittenOnTheCaretsLines", TestALineCommentIsWrittenOnTheCaretsLines);
  AddTest(tests, "ReviewControls/AClickBelowAShortDiffFocusesIt", TestAClickBelowAShortDiffFocusesIt);
  AddTest(tests, "ReviewControls/TheCommentPromptLeavesItsLinesInView", TestTheCommentPromptLeavesItsLinesInView);
  AddTest(tests, "ReviewControls/CommentsAreHandedOverFromTheGitMenuAndTheGitView",
          TestCommentsAreHandedOverFromTheGitMenuAndTheGitView);
  AddTest(tests, "ReviewControls/StatusBarCountsTheWorktrees", TestStatusBarCountsTheWorktrees);
}

}
