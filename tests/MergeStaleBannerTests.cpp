#include "TestSupport.h"
#include "TestSupportSdl.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "GitMergeConflictFixtures.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/GitSidebarWait.h"
#include "support/RetainedRedraw.h"
#include "support/SoftwareCanvas.h"
#include "util/JsonValue.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

namespace microide::tests {
namespace {

using microide::workspace::EditorBannerState;
using microide::workspace::WorkspaceShell;
using TestAccess = microide::workspace::WorkspaceShell::TestAccess;

constexpr int kWidth = 1280;
constexpr int kHeight = 720;

struct OpenConflictMerge {
  explicit OpenConflictMerge(GitMergeConflictFixture conflict) : fixture(std::move(conflict)) {
    EnsureDummySdlVideoInitialized();
    TestAccess::SetProjectRoot(shell, fixture.root);
    TestAccess::SetWindowSize(shell, kWidth, kHeight);
    Expect(TestAccess::OpenGitConflictMerge(shell, fixture.output), "the conflict's merge opens");
    TestAccess::FlushPendingFileReads(shell);
    Expect(TestAccess::ActiveTabIsMerge(shell), "the merge tab is in front");
    Expect(SettleGitSidebarRefresh(shell), "the first git refresh settles");
    TestAccess::NoteLayoutInputsChanged(shell);
    Paint();
  }

  workspace::MergeTabState& merge() { return TestAccess::ActiveMerge(shell); }

  std::optional<EditorBannerState::Kind> BannerKind() const {
    const auto banner = TestAccess::ActiveEditorBanner(shell);
    return banner.has_value() ? std::optional(banner->kind) : std::nullopt;
  }

  std::optional<SDL_FRect> ElementRect(std::string_view name) {
    const util::JsonValue ui = TestAccess::ControlUi(shell);
    for (const util::JsonValue& entry : ui["elements"].AsArray()) {
      if (entry["name"].AsString() == name) {
        const auto& r = entry["rect"].AsArray();
        return SDL_FRect{static_cast<float>(r[0].AsInt()), static_cast<float>(r[1].AsInt()),
                         static_cast<float>(r[2].AsInt()), static_cast<float>(r[3].AsInt())};
      }
    }
    return std::nullopt;
  }

  void TypeIntoTheResult(std::string_view text) {
    merge().result_viewport.MoveCursorTo(0, 0);
    Expect(TestAccess::HandleTextInput(shell, text), "typing into the result");
  }

  void WriteTheResultElsewhere(const std::string& text) {
    WriteFile(fixture.output, text);
    TestAccess::InvalidateMergeTabsForPath(shell, fixture.output);
  }

  void Paint() {
    TestAccess::HoldCaretLit(shell);
    shell.Render(canvas.renderer(), kWidth, kHeight);
    (void)shell.ConsumePendingRenderInvalidation();
  }

  void ExpectFresh(const workspace::RenderInvalidation& redraw, const std::string& what) {
#if MICROIDE_HAS_SDL3_TTF
    const auto diff = PaintAndDiffWithFullRepaint(shell, canvas, kWidth, kHeight, redraw, [this]() {
      TestAccess::HoldCaretLit(shell);
    });
    Expect(diff.identical(), what + " should paint what a full repaint paints; " + DescribePixelDiff(diff));
#else
    (void)redraw;
    (void)what;
#endif
  }

  GitMergeConflictFixture fixture;
  WorkspaceShell shell;
  SoftwareCanvas canvas{kWidth, kHeight};
};

void TestAnExternalWriteRaisesTheBannerAndKeepMyEditsSavesTheInAppResult() {
  OpenConflictMerge open(CreateBothModifiedConflictRepo());
  const SDL_FRect surface_before = TestAccess::ActiveTabSurface(open.shell);
  open.TypeIntoTheResult("typed by hand\n");
  const std::string typed = open.merge().result_viewport.SerializeDocumentText();

  open.WriteTheResultElsewhere("written elsewhere\n");
  Expect(open.BannerKind() == EditorBannerState::Kind::MergeStaleResult,
         "a write by another program raises the on-disk banner");
  open.ExpectFresh(open.shell.ConsumePendingRenderInvalidation(), "the banner appearing over the merge");

  const SDL_FRect surface = TestAccess::ActiveTabSurface(open.shell);
  const std::optional<SDL_FRect> reload = open.ElementRect("button:banner/Reload");
  const std::optional<SDL_FRect> keep = open.ElementRect("button:banner/Keep my edits");
  Expect(reload.has_value() && keep.has_value(), "the banner offers Reload and Keep my edits");
  Expect(!open.ElementRect("button:banner/dismiss").has_value(), "and no dismiss: the cause stays until acted on");
  Expect(surface.y > surface_before.y && surface.y + surface.h == surface_before.y + surface_before.h,
         "the merge lays out below the banner, not under it");
  Expect(keep.has_value() && keep->y + keep->h <= surface.y, "the banner's actions sit above the merge");

  Expect(!TestAccess::ExecuteControlCommand(open.shell, "save").ok, "a save while the banner is up is refused");
  Expect(ReadFile(open.fixture.output) == "written elsewhere\n", "and leaves the other program's write alone");
  TestAccess::MarkMergeResolved(open.shell);
  Expect(open.merge().status_message.find("Keep my edits") != std::string::npos,
         "Mark Resolved names the banner's actions: '" + open.merge().status_message + "'");

  Expect(keep.has_value(), "Keep my edits can be clicked");
  if (keep.has_value()) {
    const float x = keep->x + keep->w / 2.0f;
    const float y = keep->y + keep->h / 2.0f;
    open.ExpectFresh(DispatchEvents(open.shell, {MouseMotionEvent(x, y),
                                                 MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y),
                                                 MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, x, y)}),
                     "Keep my edits taking the banner down");
  }
  Expect(!open.BannerKind().has_value(), "Keep my edits clears the banner");
  Expect(open.merge().result_viewport.dirty() && open.merge().result_viewport.SerializeDocumentText() == typed,
         "and keeps the typed result, unsaved");

  Expect(TestAccess::ExecuteControlCommand(open.shell, "save").ok, "the next save goes through");
  TestAccess::SettleFileWrites(open.shell);
  const std::string saved = ReadFile(open.fixture.output);
  Expect(saved.starts_with(typed) && saved == open.merge().result_viewport.SerializeDocumentText() &&
             !open.merge().result_viewport.dirty(),
         "and writes the in-app result over the other write, not '" + saved + "'");
  Expect(!open.BannerKind().has_value(), "with no banner raised by the merge's own write");
}

void TestReloadTakesTheResultFromDisk() {
  OpenConflictMerge open(CreateBothModifiedConflictRepo());
  open.TypeIntoTheResult("typed by hand\n");
  open.WriteTheResultElsewhere("base line\nwritten elsewhere\n");
  (void)open.shell.ConsumePendingRenderInvalidation();
  open.Paint();

  const std::optional<SDL_FRect> reload = open.ElementRect("button:banner/Reload");
  Expect(reload.has_value(), "the banner offers Reload");
  if (!reload.has_value()) {
    return;
  }
  const float x = reload->x + reload->w / 2.0f;
  const float y = reload->y + reload->h / 2.0f;
  (void)DispatchEvents(open.shell, {MouseMotionEvent(x, y), MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y),
                                    MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, x, y)});
  TestAccess::FlushPendingFileReads(open.shell);
  Expect(TestAccess::ActiveTabIsMerge(open.shell), "the merge stays in front");
  Expect(open.merge().result_viewport.SerializeDocumentText() == "base line\nwritten elsewhere\n",
         "Reload takes the disk's result, not '" + open.merge().result_viewport.SerializeDocumentText() + "'");
  Expect(!open.merge().result_viewport.dirty(), "clean");
  Expect(!open.BannerKind().has_value(), "and the banner is down");
  open.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the reloaded merge");
  Expect(!TestAccess::ExecuteCommandLine(open.shell, "merge-reload"), "an up-to-date merge has nothing to reload");
}

void TestOnlyThisFilesConflictStateRaisesTheIndexBanner() {
  OpenConflictMerge open(CreateBothModifiedConflictRepo());
  const std::filesystem::path& root = open.fixture.root;

  WriteFile(root / "unrelated.txt", "a file git has not seen\n");
  TestAccess::RefreshGitSidebar(open.shell);
  Expect(SettleGitSidebarRefresh(open.shell), "a refresh for an unrelated change settles");
  Expect(!open.merge().index_stale && !open.BannerKind().has_value(),
         "a repository change that leaves this file's conflict alone raises no banner");

  RequireGitCommandSuccess(root, {"merge", "--abort"}, "abort the merge");
  RequireGitCommandSuccess(root, {"checkout", "-b", "again", "incoming"}, "branch off the incoming side");
  WriteFile(root / "conflict.txt", "base line\nincoming again\n");
  CommitAll(root, "incoming again", "incoming again");
  RequireGitCommandSuccess(root, {"checkout", "main"}, "back to main");
  Expect(RunGitCommand(root, {"merge", "again"}) != 0, "a second merge conflicts on the same file");
  TestAccess::RefreshGitSidebar(open.shell);
  Expect(SettleGitSidebarRefresh(open.shell), "the refresh after the second merge settles");
  Expect(open.BannerKind() == EditorBannerState::Kind::MergeStaleIndex,
         "the file's conflict now comes from another merge: the index banner is up");
  Expect(open.ElementRect("button:banner/Reload").has_value() &&
             !open.ElementRect("button:banner/Keep my edits").has_value(),
         "its one action is Reload");
  TestAccess::MarkMergeResolved(open.shell);
  Expect(open.merge().status_message.find("Reload") != std::string::npos,
         "Mark Resolved is refused and names Reload: '" + open.merge().status_message + "'");

  Expect(TestAccess::ExecuteCommandLine(open.shell, "merge-reload"), "merge-reload runs on a stale merge");
  TestAccess::FlushPendingFileReads(open.shell);
  Expect(!open.BannerKind().has_value(), "Reload reopens the resolver and the banner is down");
  const std::vector<std::string_view>& remote = open.merge().model.incoming_lines;
  Expect(std::find(remote.begin(), remote.end(), "incoming again") != remote.end(),
         "the Remote side is the second merge's");

  for (std::size_t i = 0; i < open.merge().conflicts.size(); ++i) {
    open.merge().selected_hunk = i;
    TestAccess::ApplyMergeChoice(open.shell, compare::MergeChoice::Current);
  }
  TestAccess::MarkMergeResolved(open.shell);
  Expect(open.merge().marked_resolved, "Mark Resolved succeeds: '" + open.merge().status_message + "'");
  TestAccess::RefreshGitSidebar(open.shell);
  Expect(SettleGitSidebarRefresh(open.shell), "the refresh after Mark Resolved settles");
  Expect(!open.BannerKind().has_value() && open.merge().marked_resolved,
         "the resolve microide staged itself does not make the merge stale");
}

void TestAMergeOpenedBeforeAStatusSawItsConflictIsNotStale() {
  EnsureDummySdlVideoInitialized();
  const GitMergeConflictFixture conflict = CreateBothModifiedConflictRepo();
  RequireGitCommandSuccess(conflict.root, {"merge", "--abort"}, "abort the merge");
  WorkspaceShell shell;
  TestAccess::SetProjectRoot(shell, conflict.root);
  TestAccess::SetWindowSize(shell, kWidth, kHeight);
  TestAccess::RefreshGitSidebar(shell);
  Expect(SettleGitSidebarRefresh(shell), "the refresh before the merge settles");

  Expect(RunGitCommand(conflict.root, {"merge", "incoming"}) != 0, "the merge conflicts");
  Expect(TestAccess::OpenGitConflictMerge(shell, conflict.output), "the conflict's merge opens");
  TestAccess::FlushPendingFileReads(shell);
  Expect(TestAccess::ActiveTabIsMerge(shell), "the merge tab is in front");
  TestAccess::RefreshGitSidebar(shell);
  Expect(SettleGitSidebarRefresh(shell), "the first refresh that sees the conflict settles");
  Expect(!TestAccess::ActiveEditorBanner(shell).has_value(),
         "the conflict the merge was opened on is no change of git's state");

  RequireGitCommandSuccess(conflict.root, {"merge", "--abort"}, "abort the merge again");
  TestAccess::RefreshGitSidebar(shell);
  Expect(SettleGitSidebarRefresh(shell), "the refresh after the abort settles");
  Expect(TestAccess::ActiveEditorBanner(shell).has_value(), "a conflict that then went away is one");
}

void TestARenameThatDropsAConflictsEditsClosesItsMerge() {
  OpenConflictMerge open(CreateBothModifiedConflictRepo());
  open.merge().result_viewport.InsertText("typed ");
  Expect(open.merge().result_viewport.dirty(), "the merge has an edit");
  const std::filesystem::path renamed = open.fixture.output.parent_path() / "renamed.txt";
  TestAccess::PrepareRenamePrompt(open.shell, open.fixture.output, "renamed.txt");
  TestAccess::ConfirmPromptSurface(open.shell);
  Expect(TestAccess::DirtyPromptVisible(open.shell), "the rename asks about the edit");
  TestAccess::ConfirmDirtyPrompt(open.shell, 1);
  Expect(std::filesystem::exists(renamed), "discarding it renames the file");
  Expect(std::ranges::none_of(TestAccess::OpenTabs(open.shell),
                              [](const auto& tab) { return tab.merge.has_value(); }),
         "git knows the sides of the conflict by the old name alone, so no merge is made up for the new one");
}

void TestARenameThatDropsAnotherFilesEditsKeepsAConflictsSides() {
  OpenConflictMerge open(CreateBothModifiedConflictRepo());
  const auto& before = open.merge().model.incoming_lines;
  const std::vector<std::string> incoming(before.begin(), before.end());
  const std::filesystem::path renamed = open.fixture.output.parent_path() / "renamed.txt";
  TestAccess::OpenFile(open.shell, open.fixture.output);
  TestAccess::FlushPendingFileReads(open.shell);
  TestAccess::ActiveEditor(open.shell).InsertText("typed ");
  TestAccess::PrepareRenamePrompt(open.shell, open.fixture.output, "renamed.txt");
  TestAccess::ConfirmPromptSurface(open.shell);
  TestAccess::ConfirmDirtyPrompt(open.shell, 1);
  const auto& tabs = TestAccess::OpenTabs(open.shell);
  const auto merge = std::ranges::find_if(tabs, [](const auto& tab) { return tab.merge.has_value(); });
  Expect(merge != tabs.end() && merge->path == renamed, "the merge without edits follows the rename");
  Expect(std::ranges::equal(merge->merge->model.incoming_lines, incoming), "with the sides git gave it");
}

void TestARenamedConflictIsStillTheSameConflict() {
  OpenConflictMerge open(CreateBothModifiedConflictRepo());
  TestAccess::RefreshGitSidebar(open.shell);
  Expect(SettleGitSidebarRefresh(open.shell), "a refresh before the rename settles");
  const std::filesystem::path renamed = open.fixture.output.parent_path() / "renamed.txt";
  TestAccess::PrepareRenamePrompt(open.shell, open.fixture.output, "renamed.txt");
  TestAccess::ConfirmPromptSurface(open.shell);
  Expect(std::filesystem::exists(renamed) && open.merge().output_path == renamed, "the merge follows the rename");
  TestAccess::RefreshGitSidebar(open.shell);
  Expect(SettleGitSidebarRefresh(open.shell), "the refresh after the rename settles");
  Expect(!open.BannerKind().has_value(), "git still has the conflict it had, so nothing is stale");

  for (std::size_t i = 0; i < open.merge().conflicts.size(); ++i) {
    open.merge().selected_hunk = i;
    TestAccess::ApplyMergeChoice(open.shell, compare::MergeChoice::Current);
  }
  TestAccess::MarkMergeResolved(open.shell);
  Expect(open.merge().marked_resolved, "Mark Resolved succeeds: '" + open.merge().status_message + "'");
  Expect(RunCommand("test -z \"$(git -C '" + open.fixture.root.string() + "' ls-files -u)\"") == 0,
         "and git has no unmerged file left under the old name");
  Expect(RunGitCommand(open.fixture.root, {"ls-files", "--error-unmatch", renamed.filename().string()}) == 0,
         "while the new name is staged");
}

void TestAMergeUnderItsBannerIsPaintedWhereItIsClicked() {
  OpenConflictMerge open(CreateBothModifiedConflictRepo());
  open.WriteTheResultElsewhere("written elsewhere\n");
  open.Paint();
  const SDL_FRect surface = TestAccess::ActiveTabSurface(open.shell);
  const std::vector<SDL_FRect> painted =
      TestAccess::DerivedUnitRects(open.shell, workspace::DerivedSurface::EditorPane0);
  Expect(!painted.empty(), "the merge pane lays out what it paints");
  float top = surface.y + surface.h;
  for (const SDL_FRect& unit : painted) {
    top = std::min(top, unit.y);
  }
  Expect(top == surface.y, "the merge is painted from " + std::to_string(top) + " down and clicked from " +
                               std::to_string(surface.y));
  const std::optional<SDL_FRect> resolved = open.ElementRect("button:merge/merge-mark-resolved");
  Expect(resolved.has_value() && std::any_of(painted.begin(), painted.end(),
                                             [&](const SDL_FRect& unit) {
                                               return unit.x <= resolved->x && unit.y <= resolved->y &&
                                                      unit.h < 2.0f * resolved->h && unit.w < 2.0f * resolved->w;
                                             }),
         "Mark Resolved is painted where it answers a click");
}

void TestAMergeHeadWrittenAfterTheConflictIsNoOtherMerge() {
  GitMergeConflictFixture conflict = CreateBothModifiedConflictRepo();
  const std::filesystem::path merge_head = conflict.root / ".git" / "MERGE_HEAD";
  const std::filesystem::path not_yet = conflict.root / ".git" / "MERGE_HEAD.later";
  std::filesystem::rename(merge_head, not_yet);
  OpenConflictMerge open(std::move(conflict));
  TestAccess::RefreshGitSidebar(open.shell);
  Expect(SettleGitSidebarRefresh(open.shell), "a refresh between the conflict and its merge head settles");

  std::filesystem::rename(not_yet, merge_head);
  TestAccess::RefreshGitSidebar(open.shell);
  Expect(SettleGitSidebarRefresh(open.shell), "the refresh after git wrote the merge head settles");
  Expect(!open.BannerKind().has_value(), "git ending its own merge does not make the merge stale");

  WriteFile(merge_head, ReadFile(open.fixture.root / ".git" / "refs" / "heads" / "main"));
  TestAccess::RefreshGitSidebar(open.shell);
  Expect(SettleGitSidebarRefresh(open.shell), "the refresh after another merge settles");
  Expect(open.BannerKind() == EditorBannerState::Kind::MergeStaleIndex, "another merge head after that one does");
}

}

void RegisterMergeStaleBannerTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MergeStale/AnExternalWriteRaisesTheBannerAndKeepMyEditsSavesTheInAppResult",
          TestAnExternalWriteRaisesTheBannerAndKeepMyEditsSavesTheInAppResult);
  AddTest(tests, "MergeStale/ReloadTakesTheResultFromDisk", TestReloadTakesTheResultFromDisk);
  AddTest(tests, "MergeStale/OnlyThisFilesConflictStateRaisesTheIndexBanner",
          TestOnlyThisFilesConflictStateRaisesTheIndexBanner);
  AddTest(tests, "MergeStale/AMergeOpenedBeforeAStatusSawItsConflictIsNotStale",
          TestAMergeOpenedBeforeAStatusSawItsConflictIsNotStale);
  AddTest(tests, "MergeStale/ARenameThatDropsAConflictsEditsClosesItsMerge",
          TestARenameThatDropsAConflictsEditsClosesItsMerge);
  AddTest(tests, "MergeStale/ARenameThatDropsAnotherFilesEditsKeepsAConflictsSides",
          TestARenameThatDropsAnotherFilesEditsKeepsAConflictsSides);
  AddTest(tests, "MergeStale/AMergeUnderItsBannerIsPaintedWhereItIsClicked",
          TestAMergeUnderItsBannerIsPaintedWhereItIsClicked);
  AddTest(tests, "MergeStale/ARenamedConflictIsStillTheSameConflict", TestARenamedConflictIsStillTheSameConflict);
  AddTest(tests, "MergeStale/AMergeHeadWrittenAfterTheConflictIsNoOtherMerge",
          TestAMergeHeadWrittenAfterTheConflictIsNoOtherMerge);
}

}
