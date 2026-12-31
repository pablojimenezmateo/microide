#include "TestSupport.h"
#include "support/CurrentGitBranch.h"
#include "TestSupportSdl.h"
#include "support/RetainedRedraw.h"

#include "editor/TextBuffer.h"
#include "project/GitCompareService.h"
#include "workspace/UiMetrics.h"
#include "workspace/StripTabGlyph.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/lsp/WorkspaceLspClient.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <algorithm>
#include <iterator>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include "WorkspaceShellEventHelpers.h"
#include "support/GitSidebarWait.h"
#include "support/RetainedRedraw.h"
#include "support/SoftwareCanvas.h"
#include "workspace/git/GitSidebarHeaderLayout.h"

namespace microide::tests {
namespace {

using microide::workspace::TabEntry;
using microide::workspace::WorkspaceShell;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;

bool ChooseFromGitRowMenu(WorkspaceShell& shell, std::string_view label) {
  if (!SendKeyDown(shell, SDLK_F10, SDL_KMOD_SHIFT) || !WorkspaceShellTestAccess::GitEntryContextMenuOpen(shell)) {
    return false;
  }
  for (int step = 0; step < 16 && WorkspaceShellTestAccess::TreeContextMenuActiveLabel(shell) != label; ++step) {
    (void)SendKeyDown(shell, SDLK_DOWN, SDL_KMOD_NONE);
  }
  return WorkspaceShellTestAccess::TreeContextMenuActiveLabel(shell) == label &&
         SendKeyDown(shell, SDLK_RETURN, SDL_KMOD_NONE);
}

std::optional<microide::editor::EditorBlameOverlay> WaitForActiveEditorBlameOverlay(
    WorkspaceShell& shell,
    std::size_t minimum_line_count = 1) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline) {
    WorkspaceShellTestAccess::ApplyGitBlameResults(shell);
    const auto overlay = WorkspaceShellTestAccess::ActiveEditorBlameOverlay(shell);
    if (overlay.has_value() && overlay->lines.size() >= minimum_line_count) {
      return overlay;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return WorkspaceShellTestAccess::ActiveEditorBlameOverlay(shell);
}

void TestWorkspaceShellGitRefreshDuringInFlightRefreshPublishes() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "in-flight refresh fixture");
  WriteFile(root / "a.txt", "two\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), "open the project");
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  WorkspaceShellTestAccess::RefreshGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "the parked refresh publishes once the superseded one finishes");
  Expect(!WorkspaceShellTestAccess::GitSidebarRefreshing(shell), "and the sidebar leaves refreshing");
}

void TestWorkspaceShellGitRefreshCommandAsksGitFromAnyView() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "git refresh fixture");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), "open the project");
  Expect(WaitUntil(
             [&] {
               WorkspaceShellTestAccess::DrainProjectBackgroundExecutor(shell);
               WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell);
               return !WorkspaceShellTestAccess::GitSidebarRefreshing(shell);
             },
             std::chrono::seconds(10), std::chrono::milliseconds(5)),
         "whatever the open started settles");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "git-refresh"), "git-refresh runs");
  Expect(WorkspaceShellTestAccess::GitSidebarRefreshing(shell),
         "and asks git again with the explorer showing");
}

bool SettleComparePicker(WorkspaceShell& shell) {
  return WaitUntil(
      [&shell]() { return !WorkspaceShellTestAccess::ComparePickerLoading(shell); },
      std::chrono::seconds(2), std::chrono::milliseconds(5),
      [&shell]() { WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell); });
}

void TestWorkspaceShellGitSidebarRefreshPreservesActiveEditorBlameCache() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "main.cpp";
  WriteFile(source, "int alpha() {\n  return 1;\n}\nint beta() {\n  return 2;\n}\n");

  InitializeGitRepo(root);
  CommitAll(root, "Add editor blame fixture", "editor blame fixture");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(2, 0);

  const auto loaded_overlay = WaitForActiveEditorBlameOverlay(shell, 1);
  Expect(loaded_overlay.has_value() && loaded_overlay->lines.size() == 1,
         "refresh-preservation fixture should start with loaded blame lines");

  WorkspaceShellTestAccess::RefreshGitSidebar(shell);

  const auto refreshed_overlay = WorkspaceShellTestAccess::ActiveEditorBlameOverlay(shell);
  Expect(refreshed_overlay.has_value() && refreshed_overlay->lines.size() == 1,
         "refreshing the git sidebar should not flush an unrelated active editor blame cache");
  Expect(refreshed_overlay->lines[0].author == "Microide Tests",
         "refreshing the git sidebar should preserve blame metadata for the active editor");
}

void TestWorkspaceShellGitSidebarEntryRightClickOpensContextMenu() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path alpha = root / "src" / "alpha.cpp";
  const std::filesystem::path beta = root / "src" / "beta.cpp";
  WriteFile(alpha, "int alpha() {\n  return 1;\n}\n");
  WriteFile(beta, "int beta() {\n  return 2;\n}\n");

  InitializeGitRepo(root);
  CommitAll(root, "context menu fixture", "context menu fixture");
  WriteFile(alpha, "int alpha() {\n  return 10;\n}\n");
  WriteFile(beta, "int beta() {\n  return 20;\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2),
         "context menu fixture should expose two changed entries");

  const SDL_FRect row_rect = WorkspaceShellTestAccess::GitSidebarEntryRowRect(shell, 1);
  Expect(SendMouseDown(shell, row_rect.x + row_rect.w - 12.0f, row_rect.y + row_rect.h * 0.5f,
                       SDL_BUTTON_RIGHT),
         "right-clicking a git sidebar entry should be handled");

  Expect(WorkspaceShellTestAccess::GitEntryContextMenuOpen(shell),
         "right-clicking a git sidebar entry should open the entry context menu");
  Expect(WorkspaceShellTestAccess::GitSidebarSelectedIndex(shell) == 1,
         "right-clicking should select the clicked entry");
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).empty(),
         "right-clicking should not open a compare/editor tab on its own");

  const auto labels = WorkspaceShellTestAccess::GitEntryContextMenuLabels(shell);
  const std::vector<std::string> expected = {"Open Changes",       "Open File",
                                             "Stage",              "Discard…",
                                             "Accept Local",     "Accept Remote",
                                             "Copy Relative Path", "Copy Absolute Path",
                                             "Copy Review Comments", "Send Review Comments to Terminal"};
  Expect(labels == expected,
         "the git entry context menu should expose the expected action labels");
}

void TestWorkspaceShellGitSidebarFolderCollapseRepaintsTheRowsBelow() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "src" / "alpha.cpp", "int alpha = 1;\n");
  WriteFile(root / "src" / "beta.cpp", "int beta = 1;\n");
  WriteFile(root / "README.md", "readme\n");
  InitializeGitRepo(root);
  CommitAll(root, "collapse fixture", "collapse fixture");
  WriteFile(root / "src" / "alpha.cpp", "int alpha = 2;\n");
  WriteFile(root / "src" / "beta.cpp", "int beta = 2;\n");
  WriteFile(root / "README.md", "readme, edited\n");

  static constexpr int kWidth = 1280;
  static constexpr int kHeight = 720;
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, kWidth, kHeight);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 3), "the fixture shows three changed entries");
  SoftwareCanvas canvas(kWidth, kHeight);
  shell.Render(canvas.renderer(), kWidth, kHeight);
  (void)shell.ConsumePendingRenderInvalidation();

  const std::size_t lines_before = WorkspaceShellTestAccess::GitSidebarLineLabels(shell).size();
  Expect(WorkspaceShellTestAccess::ToggleGitSidebarFolder(shell, "src"), "the src folder toggles");
  Expect(WorkspaceShellTestAccess::GitSidebarLineLabels(shell).size() < lines_before,
         "and collapses, hiding its files");
  const auto diff = PaintAndDiffWithFullRepaint(shell, canvas, kWidth, kHeight,
                                                shell.ConsumePendingRenderInvalidation());
  Expect(diff.identical(), "the rows below the folder repaint: " + DescribePixelDiff(diff));
}

void TestWorkspaceShellGitSidebarLeftClickDoesNotFireActions() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "left_click.cpp";
  WriteFile(source, "int value() {\n  return 1;\n}\n");

  InitializeGitRepo(root);
  CommitAll(root, "left-click fixture", "left-click fixture");
  WriteFile(source, "int value() {\n  return 2;\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "left-click fixture should expose one changed entry");

  const SDL_FRect row_rect = WorkspaceShellTestAccess::GitSidebarEntryRowRect(shell, 0);
  Expect(SendMouseDown(shell, row_rect.x + row_rect.w - 8.0f, row_rect.y + row_rect.h * 0.5f,
                       SDL_BUTTON_LEFT),
         "left-clicking a git sidebar entry should be handled");

  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  Expect(entries.size() == 1 &&
             entries[0].section == WorkspaceShell::GitSidebarEntry::Section::Changed &&
             !entries[0].staged,
         "left-clicking a git sidebar entry must not stage it");
  Expect(WorkspaceShellTestAccess::ActiveCompare(shell).path == std::filesystem::path(entries[0].path).lexically_normal(),
         "left-clicking a git sidebar entry should open its comparison");
  Expect(!WorkspaceShellTestAccess::GitEntryContextMenuOpen(shell),
         "left-clicking a git sidebar entry should not open the context menu");
}

void TestWorkspaceShellGitSidebarContextMenuActionsActOnSelectedEntry() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "menu_action.cpp";
  WriteFile(source, "int value() {\n  return 1;\n}\n");

  InitializeGitRepo(root);
  CommitAll(root, "menu action fixture", "menu action fixture");
  WriteFile(source, "int value() {\n  return 2;\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "menu action fixture should expose one changed entry");
  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, 0);

  Expect(WorkspaceShellTestAccess::GitEntryContextMenuLabels(shell)[2] == "Stage",
         "an unstaged entry's toggle item should read Stage");
  Expect(WorkspaceShellTestAccess::IsActionEnabled(shell, WorkspaceShell::ActionId::GitDiscardEntry),
         "Discard should be enabled for a working-tree entry");
  Expect(WorkspaceShellTestAccess::ExecuteContextMenuAction(
             shell, WorkspaceShell::ActionId::GitStageToggleEntry),
         "the stage toggle context-menu action should be handled");
  WorkspaceShellTestAccess::SettleGitWork(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "git sidebar should settle after the stage refresh");
  const auto& staged_entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  Expect(std::any_of(staged_entries.begin(), staged_entries.end(),
                     [](const WorkspaceShell::GitSidebarEntry& entry) {
                       return entry.section == WorkspaceShell::GitSidebarEntry::Section::Staged;
                     }),
         "the stage toggle action should move the entry into the staged section");

  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, 0);
  Expect(WorkspaceShellTestAccess::GitEntryContextMenuLabels(shell)[2] == "Unstage",
         "a staged entry's toggle item should read Unstage");

  Expect(WorkspaceShellTestAccess::ExecuteContextMenuAction(
             shell, WorkspaceShell::ActionId::GitDiscardEntry),
         "the discard context-menu action should be handled");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "the discard context-menu action should open a confirmation prompt");
}

void TestWorkspaceShellAQuitWaitsForTheGitWorkItWasAskedFor() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "stashed.txt";
  WriteFile(source, "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "quit fixture", "quit fixture");
  WriteFile(source, "two\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "the change is listed");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "git-stash"), "the stash is accepted");
  shell.Shutdown(std::chrono::hours(1));
  Expect(ReadFile(source) == "one\n" && RunGitCommand(root, {"rev-parse", "--verify", "--quiet", "refs/stash"}) == 0,
         "the change is stashed once the quit has settled");
}

bool IsStaged(const std::filesystem::path& root, const std::string& file) {
  return RunGitCommand(root, {"diff", "--cached", "--quiet", "--", file}) == 1;
}

void TestWorkspaceShellStagingNeverWaitsForGit() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  for (const char* file : {"a.txt", "b.txt"}) {
    WriteFile(root / file, "one\n");
  }
  InitializeGitRepo(root);
  CommitAll(root, "stage fixture", "stage fixture");
  for (const char* file : {"a.txt", "b.txt"}) {
    WriteFile(root / file, "two\n");
  }
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2), "both changes are listed");

  const auto held = WorkspaceShellTestAccess::HoldProjectBackgroundExecutor(shell);
  Expect(WorkspaceShellTestAccess::StageGitSidebarEntry(shell, 0) && WorkspaceShellTestAccess::StageGitSidebarEntry(shell, 1),
         "a second stage is accepted while the first waits");
  Expect(!IsStaged(root, "a.txt") && !IsStaged(root, "b.txt"), "and git has not run when the clicks return");
  held->set_value();
  WorkspaceShellTestAccess::SettleGitWork(shell);
  Expect(IsStaged(root, "a.txt") && IsStaged(root, "b.txt"), "both files are staged once the work has run");
}

void TestWorkspaceShellAStageThatFailsAfterAProjectChangeNamesItsProject() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "first";
  const std::filesystem::path other = temp_dir.path() / "second";
  WriteFile(root / "locked.txt", "one\n");
  WriteFile(other / "other.txt", "other\n");
  InitializeGitRepo(root);
  CommitAll(root, "project fixture", "project fixture");
  WriteFile(root / "locked.txt", "two\n");
  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, other) && WorkspaceShellTestAccess::OpenProjectTab(shell, root),
         "two projects are open");
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "the change is listed");
  WriteFile(root / ".git" / "index.lock", "");
  const auto held = WorkspaceShellTestAccess::HoldProjectBackgroundExecutor(shell);
  Expect(WorkspaceShellTestAccess::StageGitSidebarEntry(shell, 0), "the stage is asked for");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0), "the other project comes to the front");
  held->set_value();
  WorkspaceShellTestAccess::SettleGitWork(shell);
  const auto& notes = WorkspaceShellTestAccess::ActiveNotifications(shell);
  Expect(!notes.empty() && notes.back().message.starts_with("Failed to stage locked.txt in first: "),
         "the failure says which project it is about: " + (notes.empty() ? std::string("nothing") : notes.back().message));
}

void TestWorkspaceShellTextTypedWhileADiscardWaitsIsKept() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "typed.txt";
  WriteFile(source, "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "discard fixture", "discard fixture");
  WriteFile(source, "two\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "the change is listed");
  const auto held = WorkspaceShellTestAccess::HoldProjectBackgroundExecutor(shell);
  WorkspaceShellTestAccess::PrepareDiscardAllGitPrompt(shell);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  Expect(ReadFile(source) == "two\n", "the discard has not run when the confirmation returns");
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("typed ");
  held->set_value();
  WorkspaceShellTestAccess::SettleGitWork(shell);
  Expect(ReadFile(source) == "one\n", "the file on disk is discarded");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty() &&
             WorkspaceShellTestAccess::ActiveEditor(shell).lines()[0] == "typed two",
         "the text typed after the confirmation stays in the editor");
}

void TestWorkspaceShellAFileSavedWhileADiscardWaitsIsNotDiscarded() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "saved.txt";
  WriteFile(source, "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "discard fixture", "discard fixture");
  WriteFile(source, "two\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "the change is listed");
  const auto held = WorkspaceShellTestAccess::HoldProjectBackgroundExecutor(shell);
  WorkspaceShellTestAccess::PrepareDiscardAllGitPrompt(shell);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  WriteFile(source, "two and work saved since\n");
  held->set_value();
  WorkspaceShellTestAccess::SettleGitWork(shell);
  Expect(ReadFile(source) == "two and work saved since\n", "what was saved after the confirmation is kept");
  const auto& notes = WorkspaceShellTestAccess::ActiveNotifications(shell);
  Expect(!notes.empty() && notes.back().message.find("saved.txt changed after you confirmed") != std::string::npos,
         "and the user is told why nothing was discarded");
}

void TestWorkspaceShellAFailedStageSaysWhatGitSaidOnce() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "locked.txt";
  WriteFile(source, "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "lock fixture", "lock fixture");
  WriteFile(source, "two\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "the lock fixture lists one changed entry");
  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, 0);
  WriteFile(root / ".git" / "index.lock", "");
  (void)WorkspaceShellTestAccess::ExecuteContextMenuAction(shell, WorkspaceShell::ActionId::GitStageToggleEntry);
  WorkspaceShellTestAccess::SettleGitWork(shell);
  std::vector<std::string> said;
  for (const auto& note : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    said.push_back(note.message);
  }
  const auto joined = [&] {
    std::string all;
    for (const std::string& line : said) {
      all += " | " + line;
    }
    return all;
  };
  Expect(said.size() == 1 && said[0].starts_with("Failed to stage locked.txt: Unable to create") &&
             said[0].find("index.lock") != std::string::npos,
         "one toast, carrying git's own words:" + joined());
}

struct GitListFixture {
  TemporaryDirectory temp_dir;
  std::filesystem::path root = temp_dir.path() / "repo";
  WorkspaceShell shell;

  static std::string Name(char prefix, int i) {
    return std::string(1, prefix) + (i < 10 ? "0" : "") + std::to_string(i) + ".txt";
  }

  GitListFixture() {
    for (int i = 0; i < 40; ++i) {
      WriteFile(root / Name('a', i), "a\n");
      WriteFile(root / Name('z', i), "z\n");
    }
    InitializeGitRepo(root);
    CommitAll(root, "anchor fixture", "anchor fixture");
    for (int i = 0; i < 40; ++i) {
      WriteFile(root / Name('z', i), "changed\n");
    }
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    WorkspaceShellTestAccess::ShowGitSidebar(shell);
    Expect(WaitForGitSidebarEntryCount(shell, 40), "forty changed files are listed");
  }

  std::size_t EntryOf(const std::string& file) {
    const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (entries[i].relative_path == file) {
        return i;
      }
    }
    return entries.size();
  }

  int RowOnScreen(const std::string& file) {
    const std::vector<std::string> labels = WorkspaceShellTestAccess::GitSidebarLineLabels(shell);
    const auto line = std::ranges::find(labels, file);
    return line == labels.end() ? -1
                                : static_cast<int>(std::distance(labels.begin(), line)) -
                                      WorkspaceShellTestAccess::SidebarScrollRow(shell);
  }

  std::string TopLabel() {
    const std::vector<std::string> labels = WorkspaceShellTestAccess::GitSidebarLineLabels(shell);
    const auto top = static_cast<std::size_t>(WorkspaceShellTestAccess::SidebarScrollRow(shell));
    return top < labels.size() ? labels[top] : std::string();
  }

  int ScrollRow() const { return WorkspaceShellTestAccess::SidebarScrollRow(shell); }

  void ChangeTwelveAbove(std::size_t listed = 52) {
    for (int i = 0; i < 12; ++i) {
      WriteFile(root / Name('a', i), "changed\n");
    }
    WorkspaceShellTestAccess::RefreshGitSidebar(shell);
    Expect(WaitForGitSidebarEntryCount(shell, listed), "twelve more changes land above the selection");
  }
};

void TestWorkspaceShellGitRefreshKeepsTheSelectedRowInPlace() {
  GitListFixture f;
  const std::string target = GitListFixture::Name('z', 30);
  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(target));
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, WorkspaceShellTestAccess::SidebarScrollRow(f.shell) + 6);
  const int before = f.RowOnScreen(target);
  Expect(before >= 0 && WorkspaceShellTestAccess::SidebarScrollRow(f.shell) > 0,
         "the selected row is on screen in a scrolled list: row " + std::to_string(before));

  f.ChangeTwelveAbove();
  Expect(WorkspaceShellTestAccess::GitSidebarSelectedIndex(f.shell) == f.EntryOf(target), "the selection is kept");
  Expect(f.RowOnScreen(target) == before,
         "the selected row stays where it was on screen: " + std::to_string(before) + " -> " +
             std::to_string(f.RowOnScreen(target)));
}

void TestWorkspaceShellGitRefreshKeepsTheTopLineWhileTheSelectionIsElsewhere() {
  GitListFixture f;
  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(GitListFixture::Name('z', 3)));
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, 10);
  const std::string before = f.TopLabel();
  Expect(f.RowOnScreen(GitListFixture::Name('z', 3)) < 0 && !before.empty(),
         "the user scrolled down past the selected row, reading from " + before);

  f.ChangeTwelveAbove();
  Expect(f.TopLabel() == before, "the line they read from stays at the top: " + before + " -> " + f.TopLabel());
  Expect(f.RowOnScreen(GitListFixture::Name('z', 3)) < 0, "the view is not pulled back to the selection");
}

void TestWorkspaceShellGitRefreshAtTheTopShowsWhatArrivesAbove() {
  GitListFixture f;
  const std::string target = GitListFixture::Name('z', 3);
  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(target));
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) == 0 && f.RowOnScreen(target) >= 0,
         "the list is at its top with a row near it selected");

  f.ChangeTwelveAbove();
  Expect(WorkspaceShellTestAccess::GitSidebarSelectedIndex(f.shell) == f.EntryOf(target),
         "the selection is kept, wherever it now is");
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) == 0,
         "a list at its top stays at its top: scroll row " +
             std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(f.shell)));
  Expect(f.RowOnScreen(GitListFixture::Name('a', 0)) >= 0, "so the first change that arrived above is in view");
}

void TestWorkspaceShellGitSelectionThatGoesAwayLeavesAScrolledListWhereItWas() {
  GitListFixture f;
  const std::string target = GitListFixture::Name('z', 30);
  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(target));
  const std::string before = f.TopLabel();
  Expect(f.ScrollRow() > 0, "the list is scrolled down to the selected row, reading from " + before);

  WriteFile(f.root / target, "z\n");
  WorkspaceShellTestAccess::RefreshGitSidebar(f.shell);
  Expect(WaitForGitSidebarEntryCount(f.shell, 39), "the selected change is reverted and its row goes");
  Expect(WorkspaceShellTestAccess::GitSidebarSelectedIndex(f.shell) == 0, "the selection falls back to the first entry");
  Expect(f.TopLabel() == before,
         "and the view does not move: the line at its top stays there: " + before + " -> " + f.TopLabel());
}

void TestWorkspaceShellGitSelectionThatGoesAwayAtTheTopStaysAtTheTop() {
  GitListFixture f;
  const std::string target = GitListFixture::Name('z', 3);
  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(target));
  Expect(f.ScrollRow() == 0, "the list is at its top with a row near it selected");

  WriteFile(f.root / target, "z\n");
  WorkspaceShellTestAccess::RefreshGitSidebar(f.shell);
  Expect(WaitForGitSidebarEntryCount(f.shell, 39), "the selected change is reverted and its row goes");
  Expect(WorkspaceShellTestAccess::GitSidebarSelectedIndex(f.shell) == 0 && f.ScrollRow() == 0,
         "the selection falls back to the first entry and the list stays at its top: scroll row " +
             std::to_string(f.ScrollRow()));
  f.ChangeTwelveAbove(51);
  Expect(f.RowOnScreen(GitListFixture::Name('a', 0)) >= 0, "so a change that arrives next is in view");
}

std::string SelectedGitFile(GitListFixture& f) {
  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(f.shell);
  const std::size_t selected = WorkspaceShellTestAccess::GitSidebarSelectedIndex(f.shell);
  return selected < entries.size() ? entries[selected].relative_path : std::string("none");
}

void ExpectTheSelectionHandsOnInPlace(GitListFixture& f, const std::string& acted_on, const std::string& successor,
                                      std::size_t listed_unstaged, WorkspaceShell::ActionId action) {
  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(acted_on));
  const std::string top = f.TopLabel();
  Expect(f.ScrollRow() > 0, "the list is scrolled down to " + acted_on + ", reading from " + top);

  Expect(WorkspaceShellTestAccess::ExecuteContextMenuAction(f.shell, action), "the user acts on the selected row");
  if (action == WorkspaceShell::ActionId::GitDiscardEntry) {
    WorkspaceShellTestAccess::ConfirmPromptSurface(f.shell);
  }
  WorkspaceShellTestAccess::SettleGitWork(f.shell);
  const auto unstaged = [&] {
    const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(f.shell);
    return static_cast<std::size_t>(std::ranges::count_if(entries, [](const WorkspaceShell::GitSidebarEntry& entry) {
      return entry.section == WorkspaceShell::GitSidebarEntry::Section::Changed;
    }));
  };
  WorkspaceShellTestAccess::SettleGitSidebarRefresh(f.shell);
  Expect(unstaged() == listed_unstaged, acted_on + " leaves the unstaged section");
  Expect(SelectedGitFile(f) == successor,
         "the selection moves to the row that took its place, " + successor + ", not " + SelectedGitFile(f));
  Expect(f.TopLabel() == top, "and the view does not move: " + top + " -> " + f.TopLabel());
}

void TestWorkspaceShellStagingTheSelectedRowSelectsTheNextRowInItsPlace() {
  GitListFixture f;
  ExpectTheSelectionHandsOnInPlace(f, GitListFixture::Name('z', 30), GitListFixture::Name('z', 31), 39,
                                   WorkspaceShell::ActionId::GitStageToggleEntry);
}

void TestWorkspaceShellStagingTheLastRowOfASectionSelectsTheRowBefore() {
  GitListFixture f;
  ExpectTheSelectionHandsOnInPlace(f, GitListFixture::Name('z', 39), GitListFixture::Name('z', 38), 39,
                                   WorkspaceShell::ActionId::GitStageToggleEntry);
}

void TestWorkspaceShellDiscardingTheSelectedRowSelectsTheNextRowInItsPlace() {
  GitListFixture f;
  ExpectTheSelectionHandsOnInPlace(f, GitListFixture::Name('z', 30), GitListFixture::Name('z', 31), 39,
                                   WorkspaceShell::ActionId::GitDiscardEntry);
}

void TestWorkspaceShellASelectionThatGoesAwayFallsBackToTheFirstRowShown() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  for (const char* file : {"CMakeLists.txt", "src/main.cpp", "src/util.cpp"}) {
    WriteFile(root / file, "base\n");
  }
  InitializeGitRepo(root);
  CommitAll(root, "fallback fixture", "fallback fixture");
  for (const char* file : {"CMakeLists.txt", "src/main.cpp", "src/util.cpp"}) {
    WriteFile(root / file, "changed\n");
  }
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 3), "three changed files are listed");
  const auto index_of = [&](std::string_view file) {
    const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (entries[i].relative_path == file) {
        return i;
      }
    }
    return entries.size();
  };
  const std::vector<std::string> labels = WorkspaceShellTestAccess::GitSidebarLineLabels(shell);
  const auto first_file = std::ranges::find_if(labels, [](const std::string& label) {
    return label == "main.cpp" || label == "CMakeLists.txt";
  });
  Expect(first_file != labels.end(), "a file row is listed");
  const std::string first_shown = *first_file == "main.cpp" ? "src/main.cpp" : "CMakeLists.txt";

  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, index_of("src/util.cpp"));
  WriteFile(root / "src/util.cpp", "base\n");
  WorkspaceShellTestAccess::RefreshGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2), "the selected change is reverted outside and its row goes");
  const std::size_t selected = WorkspaceShellTestAccess::GitSidebarSelectedIndex(shell);
  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  Expect(selected < entries.size() && entries[selected].relative_path == first_shown,
         "the selection falls back to the first file row shown, " + first_shown + ", not " +
             (selected < entries.size() ? entries[selected].relative_path : std::string("none")));
}

void TestWorkspaceShellDiagnosticsLeaveTheFilesViewScrollAlone() {
  GitListFixture f;
  WorkspaceShellTestAccess::ShowTreeSidebar(f.shell);
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, 10);
  workspace::LspClient::Diagnostic diagnostic;
  diagnostic.range = {.start = {.line = 0, .character = 0}, .end = {.line = 0, .character = 1}};
  diagnostic.message = "unused";
  WorkspaceShellTestAccess::PublishLspDiagnostics(f.shell, f.root / GitListFixture::Name('a', 0), {diagnostic});
  Expect(f.ScrollRow() == 10,
         "diagnostics arriving do not scroll the Files view: scroll row " + std::to_string(f.ScrollRow()));
}

void TestWorkspaceShellSwitchingTabsLeavesTheChangesViewScrollAlone() {
  GitListFixture f;
  WorkspaceShellTestAccess::ShowTreeSidebar(f.shell);
  WorkspaceShellTestAccess::OpenFile(f.shell, f.root / GitListFixture::Name('a', 0));
  WorkspaceShellTestAccess::OpenFile(f.shell, f.root / GitListFixture::Name('z', 0));
  WorkspaceShellTestAccess::ShowGitSidebar(f.shell);
  Expect(WaitForGitSidebarEntryCount(f.shell, 40), "two files are open and Changes is shown");
  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(GitListFixture::Name('z', 30)));
  const int before = f.ScrollRow();
  Expect(before > 0, "the Changes list is scrolled down");
  WorkspaceShellTestAccess::ActivateTab(f.shell, 0);
  Expect(f.ScrollRow() == before, "switching tabs does not scroll the Changes list to where the file is in Files: " +
                                      std::to_string(before) + " -> " + std::to_string(f.ScrollRow()));
}

void TestWorkspaceShellReopeningTheSidebarShowsWhatItShowed() {
  GitListFixture f;
  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(GitListFixture::Name('z', 39)));
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, 4);
  const std::string top = f.TopLabel();
  const int scroll_row = f.ScrollRow();
  Expect(scroll_row > 0, "the Changes list is scrolled, the selection below the view, reading from " + top);

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-toggle"), "the sidebar closes");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-toggle"), "and opens again");
  Expect(f.ScrollRow() == scroll_row && f.TopLabel() == top,
         "reopened, it shows what it showed: " + top + " -> " + f.TopLabel());

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-toggle"), "the sidebar closes");
  f.ChangeTwelveAbove();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(f.shell, "sidebar-toggle"), "and opens again");
  Expect(f.TopLabel() == top,
         "rows that arrived above while it was closed do not move what it shows: " + top + " -> " + f.TopLabel());
}

void TestWorkspaceShellSwitchingPlacesAndBackShowsWhatEachShowed() {
  GitListFixture f;
  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(GitListFixture::Name('z', 39)));
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, 4);
  const std::string top = f.TopLabel();
  const int scroll_row = f.ScrollRow();
  Expect(scroll_row > 0, "the Changes list is scrolled, the selection below the view, reading from " + top);

  WorkspaceShellTestAccess::ShowTreeSidebar(f.shell);
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, 7);
  WorkspaceShellTestAccess::ShowGitSidebar(f.shell);
  Expect(f.ScrollRow() == scroll_row && f.TopLabel() == top,
         "back from Files, Changes shows what it showed: " + top + " -> " + f.TopLabel());

  WorkspaceShellTestAccess::ShowTreeSidebar(f.shell);
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) == 7,
         "and Files shows what it showed: scroll row " + std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(f.shell)));

  f.ChangeTwelveAbove();
  WorkspaceShellTestAccess::ShowGitSidebar(f.shell);
  Expect(f.TopLabel() == top,
         "rows that arrived above while another place was shown do not move what it shows: " + top + " -> " +
             f.TopLabel());
}

void TestWorkspaceShellSearchInBetweenLeavesEachViewWhereItWas() {
  GitListFixture f;
  const auto click_rail = [&](std::string_view view_id) {
    const SDL_FRect item = WorkspaceShellTestAccess::SidebarModeTabRect(f.shell, view_id);
    Expect(item.w > 0.0f, std::string("the rail shows ") + std::string(view_id));
    const float x = item.x + item.w / 2.0f;
    const float y = item.y + item.h / 2.0f;
    (void)DispatchEvents(f.shell, {MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y),
                                   MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, x, y)});
  };
  const auto enter_search = [&](bool by_chord) {
    if (by_chord) {
      Expect(SendKeyDown(f.shell, SDLK_F, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT)), "Ctrl+Shift+F");
    } else {
      click_rail("search");
    }
    Expect(WorkspaceShellTestAccess::SidebarViewId(f.shell) == "search", "Search is shown");
  };

  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(GitListFixture::Name('z', 39)));
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, 4);
  const std::string top = f.TopLabel();
  const int changes_row = f.ScrollRow();
  for (const bool by_chord : {false, false, true, true}) {
    enter_search(by_chord);
    click_rail("git");
    Expect(f.ScrollRow() == changes_row && f.TopLabel() == top,
           std::string("back from Search (") + (by_chord ? "chord" : "click") +
               "), Changes shows what it showed: " + top + " -> " + f.TopLabel());
  }

  click_rail("tree");
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, 7);
  for (const bool by_chord : {false, false, true, true}) {
    enter_search(by_chord);
    click_rail("tree");
    Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) == 7,
           std::string("back from Search (") + (by_chord ? "chord" : "click") +
               "), Files shows what it showed: scroll row " +
               std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(f.shell)));
  }
}

void TestWorkspaceShellTheActiveFileChangingLeavesTheFilesViewWhereItWas() {
  GitListFixture f;
  const std::filesystem::path active = f.root / GitListFixture::Name('z', 39);
  WorkspaceShellTestAccess::ShowTreeSidebar(f.shell);
  WorkspaceShellTestAccess::OpenFile(f.shell, active);
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, 3);

  WriteFile(active, "rewritten outside\n");
  WorkspaceShellTestAccess::ReloadCleanEditorTabsForPath(f.shell, active);
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) == 3,
         "the active file reloaded from disk does not scroll the Files view to it: scroll row " +
             std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(f.shell)));

  WorkspaceShellTestAccess::SaveSessionState(f.shell);
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) == 3,
         "nor does the session save an edit schedules a few seconds later: scroll row " +
             std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(f.shell)));

  Expect(WorkspaceShellTestAccess::SaveTab(f.shell, 0), "the active file is saved");
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) == 3,
         "nor does saving it: scroll row " + std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(f.shell)));

  WorkspaceShellTestAccess::OpenFile(f.shell, f.root / GitListFixture::Name('a', 0));
  WorkspaceShellTestAccess::ActivateTab(f.shell, 0);
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) > 3,
         "switching to its tab still shows it in the tree: scroll row " +
             std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(f.shell)));
}

void TestWorkspaceShellAFileOpenedInANewTabIsShownInTheFilesView() {
  GitListFixture f;
  WorkspaceShellTestAccess::ShowTreeSidebar(f.shell);
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, 0);
  WorkspaceShellTestAccess::OpenFile(f.shell, f.root / GitListFixture::Name('z', 39));
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) > 0,
         "a file opened from quick open, search or a definition is shown in the Files view: scroll row " +
             std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(f.shell)));
}

void TestWorkspaceShellGitRefreshLeavesAnotherViewsScrollAlone() {
  GitListFixture f;
  const std::string target = GitListFixture::Name('z', 30);
  WorkspaceShellTestAccess::RevealGitSidebarEntry(f.shell, f.EntryOf(target));
  WorkspaceShellTestAccess::ShowTreeSidebar(f.shell);
  WorkspaceShellTestAccess::SetSidebarScrollRow(f.shell, 5);

  f.ChangeTwelveAbove();
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(f.shell) == 5,
         "a refresh of the hidden Changes list does not scroll the Files view: scroll row " +
             std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(f.shell)));
}

void TestWorkspaceShellADiffTabIsMarkedAndItsTooltipNamesBothSides() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "src" / "main.cpp", "int main() {}\n");
  InitializeGitRepo(root);
  CommitAll(root, "diff tab fixture", "diff tab fixture");
  WriteFile(root / "src" / "main.cpp", "int main() { return 1; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, root / "src" / "main.cpp");
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "main.cpp is listed as changed");
  Expect(WorkspaceShellTestAccess::OpenGitSidebarEntry(shell, 0), "its diff opens");
  Expect(WaitUntil([&] { return WorkspaceShellTestAccess::ActiveTabIsCompare(shell); }, std::chrono::seconds(10),
                   std::chrono::milliseconds(10)),
         "as a diff tab beside the file's own tab");

  const auto tabs = WorkspaceShellTestAccess::VisibleEditorTabs(shell);
  Expect(tabs.size() == 2, "two tabs: " + std::to_string(tabs.size()));
  Expect(tabs[0].leading_glyph == microide::workspace::StripTabGlyph::None &&
             tabs[1].leading_glyph == microide::workspace::StripTabGlyph::Changes,
         "the diff tab, and only it, carries the Changes mark before its title");
  const std::string sides = std::string("HEAD") + std::string(microide::workspace::kDirectionArrow) + "Working tree";
  Expect(WorkspaceShellTestAccess::TabTooltipLabel(shell, 0) == "src/main.cpp",
         "the file tab's tooltip is its path: " + WorkspaceShellTestAccess::TabTooltipLabel(shell, 0));
  Expect(WorkspaceShellTestAccess::TabTooltipLabel(shell, 1) ==
             "src/main.cpp" + std::string(microide::workspace::kFactSeparator) + sides,
         "the diff tab's tooltip names both sides, as its breadcrumb does: " +
             WorkspaceShellTestAccess::TabTooltipLabel(shell, 1));
}

void TestWorkspaceShellOpeningGitSidebarEntryAlsoInvalidatesSidebarSelection() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path alpha = root / "src" / "alpha.cpp";
  const std::filesystem::path beta = root / "src" / "beta.cpp";
  WriteFile(alpha, "int alpha() {\n  return 1;\n}\n");
  WriteFile(beta, "int beta() {\n  return 2;\n}\n");

  InitializeGitRepo(root);
  CommitAll(root, "Add git sidebar selection fixture", "git sidebar selection fixture");
  WriteFile(alpha, "int alpha() {\n  return 10;\n}\n");
  WriteFile(beta, "int beta() {\n  return 20;\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);

  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2),
         "git sidebar selection fixture should expose two modified entries");

  const SDL_FRect row_rect = WorkspaceShellTestAccess::GitSidebarEntryRowRect(shell, 1);
  Expect(row_rect.w > 0.0f && row_rect.h > 0.0f,
         "git sidebar selection fixture should expose a clickable row rect");

  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(1280, 720);
  shell.Render(canvas.renderer(), 1280, 720);
  (void)shell.ConsumePendingRenderInvalidation();
  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  event.button.button = SDL_BUTTON_LEFT;
  event.button.x = row_rect.x + 12.0f;
  event.button.y = row_rect.y + row_rect.h * 0.5f;
  const auto result = shell.HandleEvent(event);
  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  microide::workspace::RenderInvalidation requested = result.redraw;
  requested.Merge(shell.ConsumePendingRenderInvalidation());
  const auto damage = FrameDamage(shell, canvas, 1280, 720, requested);

  Expect(result.handled, "clicking a git sidebar entry should be handled");
  Expect(!damage.full && !damage.rects.empty(),
         "opening a git sidebar entry should stay on a partial redraw path");
  Expect(AnyRectIntersects(damage.rects, layout.sidebar),
         "opening a git sidebar entry should also invalidate the sidebar selection state");
  Expect(WorkspaceShellTestAccess::ActiveCompare(shell).path == std::filesystem::path(entries[1].path).lexically_normal(),
         "clicking a git sidebar entry should open the selected comparison target");
}

void TestWorkspaceShellGitSidebarUntrackedEntryOpensEditor() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path untracked_file = root / "new_file.cpp";

  WriteFile(root / "README.md", "fixture\n");
  InitializeGitRepo(root);
  CommitAll(root, "base commit", "git untracked open fixture");
  WriteFile(untracked_file, "int main() { return 0; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "git sidebar should list the untracked file");

  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  const auto untracked_index = static_cast<std::size_t>(
      std::distance(entries.begin(),
                    std::find_if(entries.begin(), entries.end(),
                                 [](const WorkspaceShell::GitSidebarEntry& entry) {
                                   return entry.section ==
                                          WorkspaceShell::GitSidebarEntry::Section::Untracked;
                                 })));
  Expect(untracked_index < entries.size(),
         "fixture should expose an untracked git sidebar entry");

  const SDL_FRect row_rect =
      WorkspaceShellTestAccess::GitSidebarEntryRowRect(shell, untracked_index);

  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  event.button.button = SDL_BUTTON_LEFT;
  event.button.x = row_rect.x + 12.0f;
  event.button.y = row_rect.y + row_rect.h * 0.5f;
  const auto result = shell.HandleEvent(event);

  Expect(result.handled, "clicking an untracked git sidebar entry should be handled");
  const auto& tabs = WorkspaceShellTestAccess::OpenTabs(shell);
  Expect(!tabs.empty(), "clicking an untracked entry should open a tab");
  Expect(tabs.back().path ==
             std::filesystem::path(entries[untracked_index].path).lexically_normal(),
         "clicking an untracked entry should open the file in an editor tab");
  Expect(tabs.back().kind == TabEntry::Kind::Editor,
         "untracked entries should open as editor tabs, not compare tabs");
}

void TestWorkspaceShellGitOutgoingBaseChoiceRefreshesOutgoingEntries() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path alpha = root / "src" / "alpha.cpp";
  const std::filesystem::path beta = root / "src" / "beta.cpp";
  WriteFile(alpha, "int alpha() {\n  return 1;\n}\n");
  WriteFile(beta, "int beta() {\n  return 2;\n}\n");

  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  RequireGitCommandSuccess(root, {"checkout", "-b", "feature/outgoing-base"},
                           "git checkout feature branch");

  WriteFile(alpha, "int alpha() {\n  return 10;\n}\n");
  CommitAll(root, "feature alpha", "feature alpha");
  WriteFile(beta, "int beta() {\n  return 20;\n}\n");
  CommitAll(root, "feature beta", "feature beta");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2),
         "git outgoing-base fixture should expose two initial outgoing entries");

  auto count_outgoing = [&]() {
    return static_cast<int>(std::count_if(
        WorkspaceShellTestAccess::GitSidebarEntries(shell).begin(),
        WorkspaceShellTestAccess::GitSidebarEntries(shell).end(),
        [](const WorkspaceShell::GitSidebarEntry& entry) {
          return entry.section == WorkspaceShell::GitSidebarEntry::Section::Outgoing;
        }));
  };

  auto& state = WorkspaceShellTestAccess::CurrentProjectState(shell);
  Expect(state.sidebar.git.base_ref == "refs/heads/main",
         "auto outgoing base should resolve the full base ref (TD-2026-07-17A-025)");
  Expect(count_outgoing() == 2,
         "auto outgoing base should include both feature-branch commits");

  state.sidebar.git.outgoing_base_choice = microide::workspace::OutgoingBaseChoice{
      .kind = microide::workspace::OutgoingBaseChoice::Kind::PreviousCommit,
      .custom_ref = {},
  };
  WorkspaceShellTestAccess::RefreshGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "previous-commit outgoing base should settle to one outgoing entry");
  Expect(state.sidebar.git.base_ref == "HEAD~1",
         "previous-commit outgoing base should use HEAD~1");
  Expect(count_outgoing() == 1,
         "previous-commit outgoing base should only include the newest commit delta");
  Expect(std::any_of(WorkspaceShellTestAccess::GitSidebarEntries(shell).begin(),
                     WorkspaceShellTestAccess::GitSidebarEntries(shell).end(),
                     [&](const WorkspaceShell::GitSidebarEntry& entry) {
                       return entry.section == WorkspaceShell::GitSidebarEntry::Section::Outgoing &&
                              entry.relative_path == std::filesystem::path("src/beta.cpp");
                     }),
         "previous-commit outgoing base should preserve the latest outgoing file");

  state.sidebar.git.outgoing_base_choice = microide::workspace::OutgoingBaseChoice{
      .kind = microide::workspace::OutgoingBaseChoice::Kind::SpecificRef,
      .custom_ref = "HEAD~2",
  };
  WorkspaceShellTestAccess::RefreshGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2),
         "specific-ref outgoing base should settle back to two outgoing entries");
  Expect(state.sidebar.git.base_ref == "HEAD~2",
         "specific-ref outgoing base should preserve the exact ref string");
  Expect(count_outgoing() == 2,
         "specific-ref outgoing base should pass the custom ref through unchanged");
}

void TestWorkspaceShellGitOutgoingBaseButtonOpensMenuAndPrompt() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "README.md", "hello\n");

  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0),
         "git outgoing-base menu fixture should settle the initial sidebar refresh");
  WorkspaceShellTestAccess::CurrentProjectState(shell).sidebar.git.outgoing_base_choice =
      microide::workspace::OutgoingBaseChoice{
          .kind = microide::workspace::OutgoingBaseChoice::Kind::SpecificRef,
          .custom_ref = "origin/release/2026-04",
      };

  const auto button_rect = WorkspaceShellTestAccess::GitSidebarOutgoingBaseButtonRect(shell);
  Expect(button_rect.has_value(),
         "git outgoing base fixture should expose the outgoing header button");

  const float click_x = button_rect->x + button_rect->w * 0.5f;
  const float click_y = button_rect->y + button_rect->h * 0.5f;
  Expect(SendMouseDown(shell, click_x, click_y, SDL_BUTTON_LEFT),
         "clicking the outgoing base button should be handled");

  const auto labels =
      WorkspaceShellTestAccess::VisiblePopupMenuLabels(shell, WorkspaceShell::MenuId::GitOutgoingBase);
  Expect(labels.size() == 3 && labels[0] == "Auto (base branch)" &&
             labels[1] == "Previous commit (HEAD~1)" && labels[2] == "Branch or commit\xE2\x80\xA6",
         "outgoing base menu should expose the three base-selection choices");

  const auto pick_ref_rect = WorkspaceShellTestAccess::PopupMenuItemRect(
      shell, WorkspaceShell::MenuId::GitOutgoingBase, "Branch or commit\xE2\x80\xA6");
  Expect(pick_ref_rect.has_value(),
         "outgoing base menu should expose the branch/commit picker entry");
  Expect(SendMouseDown(shell, pick_ref_rect->x + pick_ref_rect->w * 0.5f,
                       pick_ref_rect->y + pick_ref_rect->h * 0.5f, SDL_BUTTON_LEFT),
         "clicking the branch/commit outgoing base entry should be handled");

  Expect(WorkspaceShellTestAccess::OverlayVisible(shell) &&
             WorkspaceShellTestAccess::ActiveOverlayMode(shell) ==
                 WorkspaceShell::OverlayMode::CommitPicker,
         "branch/commit outgoing base entry should open the commit picker overlay");
  const auto& picker =
      WorkspaceShellTestAccess::CurrentProjectState(shell).overlay.workflow.compare_picker;
  Expect(picker.purpose == microide::workspace::ComparePickerPurpose::OutgoingBaseRef,
         "outgoing base picker should run in the outgoing-base purpose");
  Expect(SettleComparePicker(shell), "the async outgoing-base query should settle");
  Expect(!picker.items.empty(),
         "outgoing base picker should list at least the current branch / recent commit");
}

void TestWorkspaceShellGitSidebarKeepsOutgoingRowsWhenFilesAlsoHaveWorkingTreeChanges() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path alpha = root / "src" / "alpha.cpp";
  const std::filesystem::path beta = root / "src" / "beta.cpp";
  WriteFile(alpha, "int alpha() {\n  return 1;\n}\n");
  WriteFile(beta, "int beta() {\n  return 2;\n}\n");

  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  RequireGitCommandSuccess(root, {"checkout", "-b", "feature/outgoing-visible"},
                           "git checkout feature branch");

  WriteFile(alpha, "int alpha() {\n  return 10;\n}\n");
  CommitAll(root, "feature alpha", "feature alpha");
  WriteFile(beta, "int beta() {\n  return 20;\n}\n");
  CommitAll(root, "feature beta", "feature beta");
  WriteFile(alpha, "int alpha() {\n  return 11;\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 3),
         "outgoing-visible fixture should expose the changed file plus both outgoing rows");

  auto count_outgoing = [&]() {
    return static_cast<int>(std::count_if(
        WorkspaceShellTestAccess::GitSidebarEntries(shell).begin(),
        WorkspaceShellTestAccess::GitSidebarEntries(shell).end(),
        [](const WorkspaceShell::GitSidebarEntry& entry) {
          return entry.section == WorkspaceShell::GitSidebarEntry::Section::Outgoing;
        }));
  };
  auto count_changed = [&]() {
    return static_cast<int>(std::count_if(
        WorkspaceShellTestAccess::GitSidebarEntries(shell).begin(),
        WorkspaceShellTestAccess::GitSidebarEntries(shell).end(),
        [](const WorkspaceShell::GitSidebarEntry& entry) {
          return entry.section == WorkspaceShell::GitSidebarEntry::Section::Changed;
        }));
  };

  Expect(count_changed() >= 1,
         "fixture should still show working-tree changed entries");
  Expect(count_outgoing() == 2,
         "outgoing rows should remain visible even when one path also has working-tree changes");

  WorkspaceShellTestAccess::RequestAutomaticGitSidebarRefresh(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 3),
         "automatic refresh should preserve outgoing rows while source control is active");
  Expect(count_outgoing() == 2,
         "automatic refresh should keep the outgoing section populated for active source control");
}

void TestWorkspaceShellGitSidebarGroupsWorkflowSections() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path changed = root / "changed.cpp";
  const std::filesystem::path staged = root / "staged.cpp";
  const std::filesystem::path untracked = root / "untracked.cpp";
  const std::filesystem::path renamed_from = root / "old_name.cpp";
  WriteFile(changed, "int changed() { return 1; }\n");
  WriteFile(staged, "int staged() { return 1; }\n");
  WriteFile(renamed_from, "int renamed() { return 1; }\n");

  InitializeGitRepo(root);
  CommitAll(root, "grouping fixture", "grouping fixture");
  WriteFile(changed, "int changed() { return 2; }\n");
  WriteFile(staged, "int staged() { return 2; }\n");
  RequireGitCommandSuccess(root, {"add", "staged.cpp"}, "stage fixture file");
  RequireGitCommandSuccess(root, {"mv", "old_name.cpp", "renamed.cpp"}, "rename fixture file");
  WriteFile(untracked, "hello\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 4),
         "grouping fixture should expose changed, staged, rename, and untracked rows");

  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  auto has_section = [&](WorkspaceShell::GitSidebarEntry::Section section) {
    return std::any_of(entries.begin(), entries.end(),
                       [&](const WorkspaceShell::GitSidebarEntry& entry) {
                         return entry.section == section;
                       });
  };
  Expect(std::any_of(entries.begin(), entries.end(),
                     [](const WorkspaceShell::GitSidebarEntry& entry) {
                       return entry.relative_path == std::filesystem::path("changed.cpp") &&
                              entry.section == WorkspaceShell::GitSidebarEntry::Section::Changed;
                     }),
         "grouping fixture should classify modified unstaged files under Changed");
  Expect(has_section(WorkspaceShell::GitSidebarEntry::Section::Staged),
         "grouping fixture should include a staged section row");
  Expect(has_section(WorkspaceShell::GitSidebarEntry::Section::Untracked),
         "grouping fixture should include an untracked section row");
  Expect(std::any_of(entries.begin(), entries.end(),
                     [](const WorkspaceShell::GitSidebarEntry& entry) {
                       return entry.relative_path == std::filesystem::path("renamed.cpp");
                     }),
         "rename fixture should surface the destination path in the sidebar");
}

void TestWorkspaceShellGitSidebarHidesEmptySections() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path tracked = root / "tracked.cpp";
  WriteFile(tracked, "int value() { return 1; }\n");

  InitializeGitRepo(root);
  CommitAll(root, "clean fixture", "clean fixture");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0),
         "clean fixture should settle the initial sidebar refresh with no rows");

  const auto clean_labels = WorkspaceShellTestAccess::GitSidebarLineLabels(shell);
  const auto has_label = [](const std::vector<std::string>& labels, std::string_view needle) {
    return std::any_of(labels.begin(), labels.end(),
                       [&](const std::string& label) { return label.find(needle) == 0; });
  };
  Expect(!has_label(clean_labels, "Conflicts") && !has_label(clean_labels, "Staged") &&
             !has_label(clean_labels, "Unstaged") && !has_label(clean_labels, "Untracked"),
         "a clean tree should not stamp a header for a workflow group that is empty");
  Expect(has_label(clean_labels, "No changes."),
         "a clean tree should say so once instead of five times");
  Expect(has_label(clean_labels, "Outgoing"),
         "the outgoing group should survive a clean tree so its base button stays reachable");
  Expect(WorkspaceShellTestAccess::GitSidebarOutgoingBaseButtonRect(shell).has_value(),
         "hiding empty groups must not hide the outgoing base-branch button");

  WriteFile(tracked, "int value() { return 2; }\n");
  WorkspaceShellTestAccess::RefreshGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "editing a tracked file should surface one changed row");
  const auto dirty_labels = WorkspaceShellTestAccess::GitSidebarLineLabels(shell);
  Expect(has_label(dirty_labels, "Unstaged") &&
             std::ranges::none_of(dirty_labels, [](const std::string& label) { return label.find(" (") != std::string::npos; }),
         "a populated group renders its header, its count apart from the label and never in parentheses");
  Expect(!has_label(dirty_labels, "Staged") && !has_label(dirty_labels, "Untracked") &&
             !has_label(dirty_labels, "Conflicts"),
         "the still-empty groups should stay hidden once another group fills up");
  Expect(!has_label(dirty_labels, "No changes."),
         "the clean-tree line should disappear as soon as there is a change to show");
}

void TestWorkspaceShellGitSidebarDiscardRequiresConfirmation() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "discard.cpp";
  WriteFile(source, "int value() { return 1; }\n");

  InitializeGitRepo(root);
  CommitAll(root, "discard fixture", "discard fixture");
  WriteFile(source, "int value() { return 2; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "discard fixture should expose one changed row");

  WorkspaceShellTestAccess::SetFocusSidebar(shell);
  Expect(ChooseFromGitRowMenu(shell, "Discard…"), "Shift+F10, Discard… should run from the git list");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "discard should open a confirmation prompt");
  Expect(ReadFile(source).find("return 2") != std::string::npos,
         "choosing discard alone should not revert the working tree");

  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0),
         "confirmed discard should clear the changed row after refresh");
  Expect(ReadFile(source).find("return 1") != std::string::npos,
         "confirmed discard should restore the committed file contents");
}

void TestWorkspaceShellGitSidebarDiscardPromptKeepsTheFileItWasOpenedFor() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "tracked.cpp", "int main() { return 0; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  WriteFile(root / "b.txt", "b\n");
  WriteFile(root / "c.txt", "c\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2), "two untracked rows");
  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  Expect(entries.size() == 2 && entries[1].relative_path == "c.txt", "c.txt is the second row");

  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, 1);
  WorkspaceShellTestAccess::SetFocusSidebar(shell);
  Expect(ChooseFromGitRowMenu(shell, "Discard…"), "Shift+F10, Discard… runs on c.txt's row");
  Expect(WorkspaceShellTestAccess::PromptSurfaceMessage(shell).find("c.txt") != std::string::npos,
         "the prompt asks about c.txt");

  WriteFile(root / "a.txt", "a\n");
  WorkspaceShellTestAccess::RefreshGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 3), "the refresh lists a.txt");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "the prompt is still up");
  const std::string message = WorkspaceShellTestAccess::PromptSurfaceMessage(shell);
  Expect(message.find("c.txt") != std::string::npos && message.find("b.txt") == std::string::npos,
         "the prompt still asks about c.txt, not the row now at its index: " + message);
}

void TestWorkspaceShellGitSidebarDiscardUntrackedFileTrashesNotDeletes() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path trash_home = temp_dir.path() / "xdg-data-home";
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", trash_home.string());

  const std::filesystem::path tracked = root / "tracked.cpp";
  WriteFile(tracked, "int main() { return 0; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  const std::filesystem::path untracked = root / "notes.txt";
  WriteFile(untracked, "important untracked notes\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "the untracked file should surface as one git sidebar row");
  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  Expect(!entries.empty() &&
             entries[0].section == WorkspaceShell::GitSidebarEntry::Section::Untracked,
         "the row should be classified as untracked");

  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, 0);
  WorkspaceShellTestAccess::SetFocusSidebar(shell);
  Expect(ChooseFromGitRowMenu(shell, "Discard…"), "Shift+F10, Discard… should run from the git list");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "discarding an untracked file should open a confirmation prompt");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  Expect(WaitForGitSidebarEntryCount(shell, 0),
         "confirmed discard should remove the untracked row after refresh");
  Expect(!std::filesystem::exists(untracked),
         "the untracked file should be gone from the worktree after discard");

  const std::filesystem::path trash_files = trash_home / "Trash" / "files";
  bool trashed_content_found = false;
  std::error_code ec;
  if (std::filesystem::is_directory(trash_files, ec)) {
    for (const auto& entry : std::filesystem::directory_iterator(trash_files, ec)) {
      if (entry.is_regular_file(ec) &&
          ReadFile(entry.path()).find("important untracked notes") != std::string::npos) {
        trashed_content_found = true;
        break;
      }
    }
  }
  Expect(trashed_content_found,
         "the untracked file's content must be recoverable from trash, proving discard trashed "
         "it rather than permanently deleting it with git clean");
}

void TestWorkspaceShellGitSidebarDiscardStagedNewFileTrashesNotDeletes() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path trash_home = temp_dir.path() / "xdg-data-home";
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", trash_home.string());

  const std::filesystem::path tracked = root / "tracked.cpp";
  WriteFile(tracked, "int main() { return 0; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  const std::filesystem::path added = root / "notes.txt";
  WriteFile(added, "important staged notes\n");
  RequireGitCommandSuccess(root, {"add", "notes.txt"}, "stage the new file");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "the staged new file should surface as one row");
  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  Expect(!entries.empty() && entries[0].section == WorkspaceShell::GitSidebarEntry::Section::Staged &&
             entries[0].status == microide::project::GitFileStatus::Added,
         "the row should be a staged Added file");

  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, 0);
  WorkspaceShellTestAccess::SetFocusSidebar(shell);
  Expect(ChooseFromGitRowMenu(shell, "Discard…"), "Shift+F10, Discard… should run from the git list");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "discard asks for confirmation");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  Expect(WaitForGitSidebarEntryCount(shell, 0), "the discarded row is gone after refresh");
  Expect(!std::filesystem::exists(added), "the file is gone from the worktree");
  Expect(RunGitCommand(root, {"diff", "--cached", "--quiet"}) == 0, "nothing stays staged");

  const std::filesystem::path trash_files = trash_home / "Trash" / "files";
  bool trashed_content_found = false;
  std::error_code ec;
  if (std::filesystem::is_directory(trash_files, ec)) {
    for (const auto& entry : std::filesystem::directory_iterator(trash_files, ec)) {
      if (entry.is_regular_file(ec) &&
          ReadFile(entry.path()).find("important staged notes") != std::string::npos) {
        trashed_content_found = true;
        break;
      }
    }
  }
  Expect(trashed_content_found,
         "the staged new file's content must be recoverable from trash, not git-clean-deleted");
}

void TestWorkspaceShellGitSidebarKeyboardStageShortcut() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "stage.cpp";
  WriteFile(source, "int stage() { return 1; }\n");

  InitializeGitRepo(root);
  CommitAll(root, "stage shortcut fixture", "stage shortcut fixture");
  WriteFile(source, "int stage() { return 2; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "stage shortcut fixture should expose one changed row");

  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  std::size_t changed_index = 0;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].section == WorkspaceShell::GitSidebarEntry::Section::Changed) {
      changed_index = i;
      break;
    }
  }
  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, changed_index);

  WorkspaceShellTestAccess::SetFocusSidebar(shell);
  Expect(SendKeyDown(shell, SDLK_S, SDL_KMOD_NONE), "a letter in the git list is handled");
  Expect(std::none_of(WorkspaceShellTestAccess::GitSidebarEntries(shell).begin(),
                      WorkspaceShellTestAccess::GitSidebarEntries(shell).end(),
                      [](const WorkspaceShell::GitSidebarEntry& entry) {
                        return entry.section == WorkspaceShell::GitSidebarEntry::Section::Staged;
                      }),
         "typing s in the git list must not stage anything");
  Expect(ChooseFromGitRowMenu(shell, "Stage"), "Shift+F10, Stage should run from the git list");
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "stage shortcut fixture should settle after refresh");
  Expect(std::any_of(WorkspaceShellTestAccess::GitSidebarEntries(shell).begin(),
                     WorkspaceShellTestAccess::GitSidebarEntries(shell).end(),
                     [](const WorkspaceShell::GitSidebarEntry& entry) {
                       return entry.section == WorkspaceShell::GitSidebarEntry::Section::Staged;
                     }),
         "Stage from the keyboard-opened menu should move the row into the staged section");
}

void TestWorkspaceShellGitSidebarTypesToNavigate() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  for (const char* name : {"alpha.cpp", "beta.cpp", "gamma.cpp"}) {
    WriteFile(root / name, "int v = 1;\n");
  }
  InitializeGitRepo(root);
  CommitAll(root, "type-nav fixture", "type-nav fixture");
  for (const char* name : {"alpha.cpp", "beta.cpp", "gamma.cpp"}) {
    WriteFile(root / name, "int v = 2;\n");
  }

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 3), "the fixture should list three changed files");
  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, 0);
  WorkspaceShellTestAccess::SetFocusSidebar(shell);
  const auto selected_name = [&]() {
    const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
    const std::size_t index = WorkspaceShellTestAccess::GitSidebarSelectedIndex(shell);
    return index < entries.size() ? std::filesystem::path(entries[index].relative_path).filename().string()
                                  : std::string{};
  };

  Expect(SendKeyDown(shell, SDLK_G, SDL_KMOD_NONE), "a letter in the git list is handled");
  Expect(selected_name() == "gamma.cpp", "typing g selects gamma.cpp, got " + selected_name());
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "typing runs no command");

  Expect(ChooseFromGitRowMenu(shell, "Open File"), "Shift+F10, Open File should run from the git list");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).path().lexically_normal() == (root / "gamma.cpp").lexically_normal(),
         "Open File opens the selected row's working-tree file");

  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "git-commit"),
         "Git: Commit… is refused with nothing staged");
  Expect(WorkspaceShellTestAccess::CommandFeedbackText(shell).find("staged") != std::string::npos,
         "the refusal says why: " + WorkspaceShellTestAccess::CommandFeedbackText(shell));
}

void TestWorkspaceShellGitSidebarHomeShowsTheListTop() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  for (int i = 0; i < 60; ++i) {
    WriteFile(root / "src" / ("file" + std::to_string(100 + i) + ".cpp"), "int v = 1;\n");
  }
  InitializeGitRepo(root);
  CommitAll(root, "home fixture", "home fixture");
  for (int i = 0; i < 60; ++i) {
    WriteFile(root / "src" / ("file" + std::to_string(100 + i) + ".cpp"), "int v = 2;\n");
  }

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 60), "the fixture should list sixty changed files");
  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, 0);
  WorkspaceShellTestAccess::SetSidebarScrollRow(shell, 2);
  Expect(SendKeyDown(shell, SDLK_HOME, SDL_KMOD_NONE), "Home should be handled by the git view");
  Expect(WorkspaceShellTestAccess::SidebarScrollRow(shell) == 0,
         "Home on the first file should scroll the list to its top, got row " +
             std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(shell)));
}

void TestWorkspaceShellGitStageFailureSurfacesFeedback() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path changed = root / "changed.cpp";
  WriteFile(changed, "int changed() { return 1; }\n");

  InitializeGitRepo(root);
  CommitAll(root, "stage failure fixture", "stage failure fixture");
  WriteFile(changed, "int changed() { return 2; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "stage-failure fixture should expose the single changed row");

  std::filesystem::remove_all(root / ".git");

  Expect(WorkspaceShellTestAccess::StageGitSidebarEntry(shell, 0), "the stage is asked for");
  WorkspaceShellTestAccess::SettleGitWork(shell);
  const auto& notes = WorkspaceShellTestAccess::ActiveNotifications(shell);
  const std::string feedback = notes.empty() ? std::string() : notes.back().message;
  Expect(feedback.find("Failed to stage") != std::string::npos,
         "a failed stage must surface feedback to the user instead of failing silently");
  Expect(feedback.find("changed.cpp") != std::string::npos,
         "stage-failure feedback should name the affected file");
}

void TestGitSidebarHeaderRowsThatDoNotFitAreLeftOut() {
  namespace header = microide::workspace::git_sidebar_header;
  const SDL_FRect tall{0.0f, 25.0f, 240.0f, 400.0f};
  const header::ChangesHeader laid_out = header::LayOutChangesHeader(tall, true);
  Expect(laid_out.branch_chip.w > 0.0f && laid_out.message_field.w > 0.0f && laid_out.commit_button.w > 0.0f,
         "a sidebar with room lays out the branch chip, the message and Commit");
  Expect(laid_out.message_field.y == laid_out.commit_button.y &&
             laid_out.message_field.x + laid_out.message_field.w < laid_out.commit_button.x &&
             laid_out.commit_button.x + laid_out.commit_button.w == tall.x + tall.w - microide::workspace::ui::kGapL,
         "the message field and Commit share a row, Commit at its end");
  Expect(laid_out.branch_chip.y + laid_out.branch_chip.h <= laid_out.message_field.y,
         "the branch chip sits above the commit row");
  Expect(header::LayOutChangesHeader(tall, false).branch_chip.w == 0.0f, "no repository, no header controls");
  for (const float height : {20.0f, 40.0f, 61.0f, 80.0f}) {
    const SDL_FRect short_sidebar{0.0f, 25.0f, 120.0f, height};
    const header::ChangesHeader fitted = header::LayOutChangesHeader(short_sidebar, true);
    for (const SDL_FRect& rect : {fitted.branch_chip, fitted.message_field, fitted.commit_button}) {
      Expect(rect.w <= 0.0f || rect.y + rect.h <= short_sidebar.y + short_sidebar.h,
             "at height " + std::to_string(height) + " a header control ends inside the sidebar or is left out");
    }
  }
  const header::SectionActions actions = header::LayOutSectionActions(SDL_FRect{0.0f, 100.0f, 240.0f, 20.0f});
  Expect(actions.discard_all.x + actions.discard_all.w <= 240.0f && actions.stage_all.x < actions.discard_all.x &&
             actions.stage_all.y >= 100.0f && actions.stage_all.y + actions.stage_all.h <= 120.0f,
         "the section glyphs sit at the end of the section header row");
  Expect(header::LayOutSectionActions(SDL_FRect{0.0f, 100.0f, 40.0f, 20.0f}).stage_all.w == 0.0f,
         "a row too narrow for the glyphs leaves them out");
}

void TestWorkspaceShellChangesHeaderCommitsFromItsOwnRow() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "seed commit", "seed body");
  WriteFile(source, "int main() { return 1; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "fixture should expose a single modified entry");
  SoftwareCanvas canvas(1280, 720);
  const auto paint = [&] { WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer()); };
  paint();

  const auto header = WorkspaceShellTestAccess::GitChangesHeaderRects(shell);
  Expect(SendMouseDown(shell, header.commit_button.x + 2.0f, header.commit_button.y + 2.0f, SDL_BUTTON_LEFT) &&
             !WorkspaceShellTestAccess::CommitWorkflow(shell).open,
         "Commit with nothing staged opens nothing");

  WorkspaceShellTestAccess::SetMousePositionForTest(shell, 5.0f, 700.0f);
  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, WorkspaceShellTestAccess::GitSidebarEntries(shell).size());
  paint();
  Expect(!WorkspaceShellTestAccess::GitSectionActionsPainted(shell),
         "Stage All and Discard All stay hidden while the section is neither hovered nor selected");
  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, 0);
  paint();
  Expect(WorkspaceShellTestAccess::GitSectionActionsPainted(shell), "selecting a change shows the section's actions");

  const auto actions = WorkspaceShellTestAccess::GitSectionActionRects(shell);
  Expect(SendMouseDown(shell, actions.stage_all.x + actions.stage_all.w * 0.5f,
                       actions.stage_all.y + actions.stage_all.h * 0.5f, SDL_BUTTON_LEFT),
         "clicking the section's Stage All is handled");
  Expect(WaitUntil(
             [&] {
               const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
               return entries.size() == 1 && entries[0].section == WorkspaceShell::GitSidebarEntry::Section::Staged &&
                      !WorkspaceShellTestAccess::GitSidebarRefreshing(shell);
             },
             std::chrono::seconds(5), std::chrono::milliseconds(10),
             [&shell] { WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell); }),
         "Stage All stages the change");
  paint();

  Expect(SendMouseDown(shell, header.message_field.x + 4.0f, header.message_field.y + 4.0f, SDL_BUTTON_LEFT),
         "clicking the message field is handled");
  Expect(WorkspaceShellTestAccess::CommitWorkflow(shell).open, "the message field opens the commit draft");
  WorkspaceShellTestAccess::CommitWorkflow(shell).subject.SetText("Header commit");
  paint();
  Expect(WorkspaceShellTestAccess::CommitWorkflow(shell).subject_field_rect.y == header.message_field.y,
         "the draft's subject is the header's message field");
  Expect(SendMouseDown(shell, header.commit_button.x + 2.0f, header.commit_button.y + 2.0f, SDL_BUTTON_LEFT),
         "clicking Commit with the draft open is handled");
  Expect(WaitUntil([&] { return !WorkspaceShellTestAccess::CommitWorkflow(shell).open; }, std::chrono::seconds(10),
                   std::chrono::milliseconds(5), [&shell] { WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell); }),
         "the draft closes once the commit lands");
  Expect(RunCommand("git -C " + EscapedRepoPath(root) + " log -1 --format=%s | grep -qx \"Header commit\"") == 0,
         "Commit confirms the open draft");
}

void TestWorkspaceShellCommitButtonStaysInsideAShortSidebar() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "seed commit", "seed body");
  WriteFile(source, "int main() { return 1; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "fixture should expose a single modified entry");
  Expect(WorkspaceShellTestAccess::OpenCommitWorkflow(shell), "commit workflow should open");

  auto& draft = WorkspaceShellTestAccess::CommitWorkflow(shell);
  for (const char* message : {"Commit subject is required", "Untracked files are not included",
                              "Staged changes touch a file open with unsaved edits"}) {
    draft.checks.push_back(microide::project::CommitPreCheck{
        .severity = microide::project::CommitPreCheckSeverity::Blocking, .message = message});
  }
  draft.status_message = "Untracked files are not included in this commit";

  for (const int height : {720, 400, 340, 320, 300}) {
    SoftwareCanvas canvas(640, height);
    WorkspaceShellTestAccess::SetWindowSize(shell, 640, height);
    WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
    const SDL_FRect sidebar = WorkspaceShellTestAccess::CurrentLayout(shell).sidebar;
    const auto& workflow = WorkspaceShellTestAccess::CommitWorkflow(shell);
    const SDL_FRect button = workflow.commit_button_rect;
    Expect(workflow.body_visible_rows >= 1, "the body keeps at least one row");
    if (height <= 340 && button.w <= 0.0f) {
      continue;
    }
    Expect(button.w > 0.0f, "at 640x" + std::to_string(height) + " the Commit button is laid out");
    Expect(button.y + button.h <= sidebar.y + sidebar.h,
           "at 640x" + std::to_string(height) + " the Commit button [y " + std::to_string(button.y) +
               ", h " + std::to_string(button.h) + "] ends inside the sidebar (bottom " +
               std::to_string(sidebar.y + sidebar.h) + "), body rows " +
               std::to_string(workflow.body_visible_rows));
  }
}

void TestWorkspaceShellCommitWorkflowFieldsAreKeyboardEditable() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "seed commit", "seed body");
  WriteFile(source, "int main() { return 1; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "fixture should expose a single modified entry");

  Expect(WorkspaceShellTestAccess::OpenCommitWorkflow(shell), "commit workflow should open");
  WorkspaceShellTestAccess::RenderFrame(shell);
  Expect(WorkspaceShellTestAccess::CurrentTextInputSurface(shell) ==
             microide::workspace::TextInputSurface::CommitSubject,
         "the commit subject should be the active text-input surface");

  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "Fix the bug"),
         "typing should be accepted by the commit subject");
  Expect(WorkspaceShellTestAccess::CommitSubjectText(shell) == "Fix the bug",
         "typed text should populate the commit subject");
  WorkspaceShellTestAccess::RenderFrame(shell);

  Expect(!WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_S, SDL_KMOD_NONE),
         "'s' must not trigger Stage while the commit subject is focused");
  Expect(!WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_DOWN, SDL_KMOD_NONE),
         "Down must not move the git selection while the commit subject is focused");

  Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_TAB, SDL_KMOD_NONE),
         "Tab should be consumed by the commit panel");
  Expect(WorkspaceShellTestAccess::CommitWorkflow(shell).focus_field ==
             microide::workspace::CommitWorkflowFocusField::Body,
         "Tab should move focus to the commit body");
  Expect(WorkspaceShellTestAccess::CurrentTextInputSurface(shell) ==
             microide::workspace::TextInputSurface::CommitBody,
         "the commit body should be the active text-input surface after Tab");
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "More detail"),
         "typing should be accepted by the commit body");
  Expect(WorkspaceShellTestAccess::CommitBodyText(shell).find("More detail") != std::string::npos,
         "typed text should populate the commit body");

  for (int i = 0; i < 40; ++i) {
    Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_RETURN, SDL_KMOD_NONE),
           "Enter should insert a newline in the commit body");
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "more body text"),
           "typing should be accepted by the commit body");
  }
  WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_HOME, SDL_KMOD_CTRL);
  WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_END, SDL_KMOD_CTRL | SDL_KMOD_SHIFT);
  microide::editor::TextBuffer::reset_snapshot_build_count();
  WorkspaceShellTestAccess::RenderFrame(shell);
  Expect(microide::editor::TextBuffer::snapshot_build_count() == 0,
         "commit-body render must not materialize a whole-buffer snapshot");

  {
    const auto& body = WorkspaceShellTestAccess::CommitBodyViewport(shell);
    WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_HOME, SDL_KMOD_CTRL);
    Expect(body.cursor_line() == 0 && body.cursor_column() == 0,
           "Ctrl+Home puts the body caret at the start");
    Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_RIGHT, SDL_KMOD_NONE),
           "Right is consumed by the body");
    Expect(body.cursor_column() == 1, "Right steps one column in the body");
    Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_RIGHT, SDL_KMOD_CTRL),
           "Ctrl+Right is consumed by the body");
    Expect(body.cursor_column() > 1, "Ctrl+Right steps a whole word in the body");
    const std::size_t after_word = body.cursor_column();
    Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_LEFT, SDL_KMOD_NONE),
           "Left is consumed by the body");
    Expect(body.cursor_column() == after_word - 1, "Left steps one column back");
    Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_DOWN, SDL_KMOD_NONE),
           "Down is consumed by the body");
    Expect(body.cursor_line() == 1, "Down moves to the next body line");
    Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_UP, SDL_KMOD_NONE),
           "Up is consumed by the body");
    Expect(body.cursor_line() == 0, "Up comes back");

    const std::string before_delete = WorkspaceShellTestAccess::CommitBodyText(shell);
    Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_DELETE, SDL_KMOD_CTRL),
           "Ctrl+Delete is consumed by the body");
    Expect(WorkspaceShellTestAccess::CommitBodyText(shell).size() < before_delete.size(),
           "Ctrl+Delete removes a word from the body");
  }

  Expect(WorkspaceShellTestAccess::HandleKeyDown(shell, SDLK_TAB, SDL_KMOD_SHIFT),
         "Shift+Tab should be consumed by the commit panel");
  Expect(WorkspaceShellTestAccess::CommitWorkflow(shell).focus_field ==
             microide::workspace::CommitWorkflowFocusField::Subject,
         "Shift+Tab should move focus back to the commit subject");
}

bool SettleGitOperation(WorkspaceShell& shell) {
  return WaitUntil([&shell]() { return !WorkspaceShellTestAccess::GitOperationBusy(shell); },
                   std::chrono::seconds(10), std::chrono::milliseconds(5),
                   [&shell]() { WorkspaceShellTestAccess::DrainGitOperationCompletions(shell); });
}

void TestWorkspaceShellGitBranchActionsSwitchHead() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "git action fixture");
  const std::string base_branch = CurrentGitBranch(root);
  Expect(!base_branch.empty(), "the fixture repo should start on a branch");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0), "a clean fixture repo should list no entries");

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitCreateBranch,
                                                 {"topic"}),
         "git-create-branch should be accepted");
  Expect(SettleGitOperation(shell), "the create-branch operation should complete");
  Expect(CurrentGitBranch(root) == "topic", "git-create-branch should check out the new branch");

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitSwitchBranch,
                                                 {base_branch}),
         "git-switch-branch should be accepted");
  Expect(SettleGitOperation(shell), "the switch operation should complete");
  Expect(CurrentGitBranch(root) == base_branch, "git-switch-branch should move HEAD back");
}

void TestWorkspaceShellGitOperationFinishingInTheBackgroundStaysWithItsProject() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path alpha = temp_dir.path() / "alpha";
  const std::filesystem::path beta = temp_dir.path() / "beta";
  WriteFile(alpha / "a.txt", "base\n");
  InitializeGitRepo(alpha);
  CommitAll(alpha, "initial", "background git fixture");
  const std::string base_branch = CurrentGitBranch(alpha);
  RequireGitCommandSuccess(alpha, {"checkout", "-b", "topic"}, "branch");
  WriteFile(alpha / "a.txt", "topic\n");
  CommitAll(alpha, "topic side", "background git fixture");
  RequireGitCommandSuccess(alpha, {"checkout", base_branch}, "back to base");
  WriteFile(beta / "b.txt", "beta\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedEnvVar scoped_state("XDG_STATE_HOME", (temp_dir.path() / "state").string());
  ScopedEnvVar scoped_config("XDG_CONFIG_HOME", (temp_dir.path() / "config").string());

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, alpha, true, false), "open alpha");
  WorkspaceShellTestAccess::OpenFile(shell, alpha / "a.txt");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).lines().LineView(0) == "base",
         "alpha's a.txt is open, clean, on the base branch");
  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitSwitchBranch, {"topic"}),
         "git-switch-branch is accepted in alpha");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, beta, true, false), "beta in front");
  Expect(SettleGitOperation(shell), "the switch completes");
  Expect(CurrentGitBranch(alpha) == "topic", "alpha's HEAD moved");
  bool named = false;
  std::string seen;
  for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    seen += " | " + row.message;
    named = named || row.message == "Switched to topic in alpha";
  }
  Expect(named, "the toast names the project it ran in:" + seen);

  const std::size_t alpha_index = 0;
  Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == beta.lexically_normal(), "beta is still in front");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, alpha_index, false), "back to alpha");
  WorkspaceShellTestAccess::FlushPendingFileReads(shell);
  Expect(WaitUntil([&] {
           WorkspaceShellTestAccess::FlushPendingFileReads(shell);
           return WorkspaceShellTestAccess::ActiveEditor(shell).lines().LineView(0) == "topic";
         },
                   std::chrono::seconds(10), std::chrono::milliseconds(5)),
         [&] { return "alpha catches up on activation: its clean buffer shows the branch it switched to, not '" +
             std::string(WorkspaceShellTestAccess::ActiveEditor(shell).lines().LineView(0)) + "'"; });
}

void TestWorkspaceShellCommitFinishingAfterAProjectSwitchLeavesTheOtherDraftAlone() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path alpha = temp_dir.path() / "alpha";
  const std::filesystem::path beta = temp_dir.path() / "beta";
  WriteFile(alpha / "main.cpp", "int main() { return 0; }\n");
  InitializeGitRepo(alpha);
  CommitAll(alpha, "seed commit", "seed body");
  WriteFile(alpha / "main.cpp", "int main() { return 1; }\n");
  RequireGitCommandSuccess(alpha, {"add", "main.cpp"}, "stage the change to commit");
  WriteFile(beta / "b.txt", "beta\n");
  InitializeGitRepo(beta);
  CommitAll(beta, "beta seed", "beta body");
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedEnvVar scoped_state("XDG_STATE_HOME", (temp_dir.path() / "state").string());
  ScopedEnvVar scoped_config("XDG_CONFIG_HOME", (temp_dir.path() / "config").string());

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, alpha, true, false), "open alpha");
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "alpha lists its staged change");
  Expect(WorkspaceShellTestAccess::OpenCommitWorkflow(shell), "alpha's commit workflow opens");
  WorkspaceShellTestAccess::CommitWorkflow(shell).subject.SetText("Alpha's commit");
  Expect(WorkspaceShellTestAccess::RequestCommitWorkflowCommit(shell), "alpha's commit is dispatched");

  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, beta, true, false), "beta in front");
  WorkspaceShellTestAccess::CommitWorkflow(shell).subject.SetText("Beta's draft");
  const auto toast_with = [&](std::string_view fragment) {
    const auto& rows = WorkspaceShellTestAccess::ActiveNotifications(shell);
    return std::any_of(rows.begin(), rows.end(),
                       [&](const auto& row) { return row.message.find(fragment) != std::string::npos; });
  };
  Expect(WaitUntil([&] { return toast_with("Commit created"); }, std::chrono::seconds(10),
                   std::chrono::milliseconds(5),
                   [&shell] { WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell); }),
         "alpha's commit completes");
  Expect(RunCommand("git -C " + EscapedRepoPath(alpha) + " log -1 --format=%s | grep -qx \"Alpha's commit\"") == 0,
         "the commit landed in alpha");
  Expect(WorkspaceShellTestAccess::CommitWorkflow(shell).subject.text() == "Beta's draft",
         "beta's draft is untouched: '" + WorkspaceShellTestAccess::CommitWorkflow(shell).subject.text() + "'");
  Expect(toast_with(" in alpha"), "the toast names the project the commit was made in");

  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0, false), "back to alpha");
  Expect(WorkspaceShellTestAccess::CommitWorkflow(shell).subject.text().empty(),
         "alpha's own draft was the one cleared");
}

void TestWorkspaceShellAcceptConflictSideResolvesWholeFiles() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "base\n");
  WriteFile(root / "b.txt", "base\n");
  WriteFile(root / "img.bin", std::string("\0base\1", 6));
  InitializeGitRepo(root);
  CommitAll(root, "initial", "conflict fixture");
  const std::string base_branch = CurrentGitBranch(root);
  RequireGitCommandSuccess(root, {"checkout", "-b", "incoming"}, "branch");
  WriteFile(root / "a.txt", "incoming\n");
  WriteFile(root / "b.txt", "incoming\n");
  WriteFile(root / "img.bin", std::string("\0theirs\1", 8));
  CommitAll(root, "incoming side", "conflict fixture");
  RequireGitCommandSuccess(root, {"checkout", base_branch}, "back to base");
  WriteFile(root / "a.txt", "current\n");
  WriteFile(root / "b.txt", "current\n");
  WriteFile(root / "img.bin", std::string("\0ours\1", 6));
  CommitAll(root, "current side", "conflict fixture");
  (void)RunGitCommand(root, {"merge", "incoming"});

  using ActionId = WorkspaceShell::ActionId;
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 3), "three conflicted files are listed");

  Expect(WorkspaceShellTestAccess::OpenGitConflictMerge(shell, root / "img.bin"),
         "the binary conflict opens in a merge tab");
  WorkspaceShellTestAccess::FlushPendingFileReads(shell);
  Expect(WorkspaceShellTestAccess::ActiveTabIsMerge(shell), "the merge tab is on screen");
  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::GitAcceptCurrent, {}),
         "Accept Local is accepted in the merge tab");
  Expect(SettleGitOperation(shell), "the resolution completes");
  Expect(ReadFile(root / "img.bin") == std::string("\0ours\1", 6), "the current bytes are kept");
  Expect(!WorkspaceShellTestAccess::ActiveTabIsMerge(shell), "and the merge tab closes");

  WorkspaceShellTestAccess::RefreshGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2), "two conflicts are left");
  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  std::size_t row = entries.size();
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].relative_path == "a.txt") {
      row = i;
    }
  }
  Expect(row < entries.size() && entries[row].conflicted, "a.txt is a conflict row");
  WorkspaceShellTestAccess::RevealGitSidebarEntry(shell, row);
  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::GitAcceptIncoming, {},
                                                 WorkspaceShell::ActionSource::ContextMenu),
         "Accept Remote is accepted on the selected conflict row");
  Expect(SettleGitOperation(shell), "the resolution completes");
  Expect(ReadFile(root / "a.txt") == "incoming\n", "the incoming bytes are taken");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "git-accept-local b.txt"),
         "git-accept-local takes a path");
  Expect(SettleGitOperation(shell), "the resolution completes");
  Expect(ReadFile(root / "b.txt") == "current\n", "the named file keeps the current side");
  Expect(RunCommand("test -z \"$(git -C " + EscapedRepoPath(root) + " ls-files -u)\"") == 0,
         "every choice was staged: nothing is left unmerged");
}

class CommitWithAWarning {
 public:
  CommitWithAWarning() {
    WriteFile(root_ / "main.cpp", "int main() { return 0; }\n");
    InitializeGitRepo(root_);
    CommitAll(root_, "seed commit", "seed body");
    WriteFile(root_ / "main.cpp", "int main() { return 1; }\n");
    RequireGitCommandSuccess(root_, {"add", "main.cpp"}, "stage the change to commit");
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root_, true, false), "the project opens");
    WorkspaceShellTestAccess::ShowGitSidebar(shell);
    Expect(WaitForGitSidebarEntryCount(shell, 1), "the staged change is listed");
    Expect(WorkspaceShellTestAccess::OpenCommitWorkflow(shell), "the commit form opens");
    WorkspaceShellTestAccess::CommitWorkflow(shell).subject.SetText(std::string(80, 's'));
  }

  bool Committed() const { return RunGitCommand(root_, {"rev-parse", "--verify", "--quiet", "HEAD~1"}) == 0; }

  void WaitForQuestion(std::string_view title) {
    Expect(WaitUntil(
               [&] {
                 return WorkspaceShellTestAccess::PromptSurfaceVisible(shell) &&
                        WorkspaceShellTestAccess::PromptSurfaceTitle(shell) == title;
               },
               std::chrono::seconds(10), std::chrono::milliseconds(5),
               [&] { WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell); }),
           [title] { return "the question is asked: " + std::string(title); });
  }

 private:
  TemporaryDirectory temp_dir_;
  std::filesystem::path root_ = temp_dir_.path() / "repo";

 public:
  WorkspaceShell shell;
};

void TestWorkspaceShellCancellingACommitWithWarningsCommitsNothing() {
  CommitWithAWarning commit;
  Expect(WorkspaceShellTestAccess::RequestCommitWorkflowCommit(commit.shell), "the commit is asked for");
  commit.WaitForQuestion("Commit With Warnings");

  WorkspaceShellTestAccess::ConfirmPromptSurface(commit.shell, 1);

  const auto& workflow = WorkspaceShellTestAccess::CommitWorkflow(commit.shell);
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(commit.shell), "Cancel closes the question");
  Expect(workflow.acknowledged_warning_ids.empty() && !workflow.waiting_for_refresh.has_value() &&
             !workflow.operation_in_flight && !commit.Committed(),
         "and commits nothing, now or after the next refresh");
  Expect(workflow.pending_confirmation == workspace::CommitWorkflowPendingConfirmation::None,
         "no commit is left waiting for an answer");
}

void TestWorkspaceShellAnAmendWithWarningsStillAsksToAmend() {
  CommitWithAWarning commit;
  Expect(WorkspaceShellTestAccess::RequestCommitWorkflowAmend(commit.shell), "the amend is asked for");
  commit.WaitForQuestion("Commit With Warnings");

  WorkspaceShellTestAccess::ConfirmPromptSurface(commit.shell, 0);
  commit.WaitForQuestion("Amend Commit");
}

void TestWorkspaceShellTheGitMenuAmendsWithNothingStaged() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "main.cpp", "int main() { return 0; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "seed commit", "seed body");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, true, false), "the project opens");
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0), "nothing has changed");

  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "git-commit-without-hooks") &&
             !WorkspaceShellTestAccess::CommitWorkflow(shell).open,
         "a commit without hooks needs something staged");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "git-commit-amend") &&
             WorkspaceShellTestAccess::CommitWorkflow(shell).open,
         "an amend opens the message form with nothing staged");
  WorkspaceShellTestAccess::CommitWorkflow(shell).subject.SetText("a better subject");
  const auto ask = [&](std::string_view command) {
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, std::string(command)), "the amend is asked for");
    Await([&] {
      WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell);
      return WorkspaceShellTestAccess::PromptSurfaceVisible(shell);
    }, "the question before the amend");
    Expect(WorkspaceShellTestAccess::PromptSurfaceTitle(shell) == "Amend Commit" &&
               WorkspaceShellTestAccess::PromptSurfaceMessage(shell).find("Nothing is staged") != std::string::npos,
           "it says that only the message changes");
  };
  const auto has_subject = [&](std::string_view subject) {
    return RunCommand("test \"$(git -C " + EscapedRepoPath(root) + " log --format=%s)\" = \"" + std::string(subject) +
                      "\"") == 0;
  };

  ask("git-commit-amend");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell, 1);
  Expect(!WorkspaceShellTestAccess::CommitWorkflow(shell).operation_in_flight && has_subject("seed commit") &&
             WorkspaceShellTestAccess::CommitSubjectText(shell) == "a better subject",
         "Cancel rewrites nothing and keeps the message");

  ask("git-commit-amend");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell, 0);
  Await([&] {
    WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell);
    return !WorkspaceShellTestAccess::CommitWorkflow(shell).operation_in_flight;
  }, "the amend to finish");
  Expect(has_subject("a better subject"), "the one commit has the new message");
}

void TestWorkspaceShellCommitReportsFailedFollowUpRefresh() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "seed commit", "seed body");
  WriteFile(source, "int main() { return 1; }\n");
  RequireGitCommandSuccess(root, {"add", "main.cpp"}, "stage the change to commit");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "the staged change should list one entry");

  Expect(WorkspaceShellTestAccess::OpenCommitWorkflow(shell), "commit workflow should open");
  WorkspaceShellTestAccess::CommitWorkflow(shell).subject.SetText("Change the return value");

  WorkspaceShellTestAccess::FailGitRefreshesForTesting(shell, "simulated status failure");
  Expect(WorkspaceShellTestAccess::RequestCommitWorkflowCommit(shell),
         "a staged repo with a subject should accept the commit");

  const auto has_toast = [&shell](std::string_view fragment) {
    const auto& notifications = WorkspaceShellTestAccess::ActiveNotifications(shell);
    return std::any_of(notifications.begin(), notifications.end(),
                       [fragment](const auto& notification) {
                         return notification.message.find(fragment) != std::string::npos;
                       });
  };
  const bool reported = WaitUntil(
      [&]() { return has_toast("repository refresh failed"); }, std::chrono::seconds(3),
      std::chrono::milliseconds(5),
      [&shell]() { WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell); });

  Expect(has_toast("Commit created"),
         "the commit itself succeeded, so its success toast must still be posted");
  Expect(reported,
         "a failed post-commit refresh should post a follow-up toast, not just the banner");
  const auto& notifications = WorkspaceShellTestAccess::ActiveNotifications(shell);
  const auto refresh_toast =
      std::find_if(notifications.begin(), notifications.end(), [](const auto& notification) {
        return notification.message.find("repository refresh failed") != std::string::npos;
      });
  Expect(refresh_toast != notifications.end(), "the follow-up toast should be present");
  Expect(refresh_toast->tone == microide::workspace::NotificationService::Tone::Warning,
         "a commit that succeeded reports its refresh failure as a warning, not an error");
  Expect(refresh_toast->message.find("simulated status failure") != std::string::npos,
         "the follow-up toast should name why the refresh failed");

  const std::size_t after_first = notifications.size();
  WorkspaceShellTestAccess::RefreshGitSidebar(shell);
  WaitUntil([]() { return false; }, std::chrono::milliseconds(300),
            std::chrono::milliseconds(5),
            [&shell]() { WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell); });
  Expect(WorkspaceShellTestAccess::ActiveNotifications(shell).size() == after_first,
         "a later failing refresh must not post another commit-refresh toast");
}

void TestWorkspaceShellGitOperationFailuresAreReported() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "git failure fixture");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0), "the fixture repo should be clean");

  WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitSwitchBranch, {});
  Expect(!WorkspaceShellTestAccess::GitOperationBusy(shell),
         "a missing branch argument must be rejected without dispatching git");

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitSwitchBranch,
                                                 {"no-such-branch"}),
         "a switch to a missing branch should still dispatch");
  Expect(SettleGitOperation(shell), "the failing switch should complete");
  const auto& notifications = WorkspaceShellTestAccess::ActiveNotifications(shell);
  Expect(!notifications.empty(), "a failed git operation should post a notification");
  Expect(notifications.back().tone != microide::workspace::NotificationService::Tone::Info,
         "a failure notification should not be posted as plain info");
}

void TestWorkspaceShellFailedPushIsSaidOnceWithDetails() {
  using microide::workspace::ActionId;
  using microide::workspace::NotificationService;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "push without a remote");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0), "the fixture repo should be clean");
  const WorkspaceShell::PanelContentKind panel_before = WorkspaceShellTestAccess::PanelContent(shell);

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitPush, {}),
         "a push with no remote should still dispatch");
  Expect(SettleGitOperation(shell), "the failing push should complete");

  const auto* output = WorkspaceShellTestAccess::OutputChannelEntries(shell, "git.operation");
  Expect(output != nullptr && !output->empty(), "the push should write git's answer to its channel");
  Expect(WorkspaceShellTestAccess::PanelContent(shell) == panel_before,
         "a failed push must not switch the panel to its output");
  const auto& open_tabs = WorkspaceShellTestAccess::OutputChannelTabOrder(shell);
  Expect(std::find(open_tabs.begin(), open_tabs.end(), "git.operation") == open_tabs.end(),
         "a failed push must not open the Git output tab");

  const auto& notifications = WorkspaceShellTestAccess::ActiveNotifications(shell);
  Expect(notifications.size() == 1, "a failed push is said once");
  const NotificationService::Notification& toast = notifications.front();
  Expect(toast.tone != NotificationService::Tone::Info, "a failed push is not plain info");
  Expect(toast.actions.size() == 2, "a push with no remote offers its way out and its details");
  Expect(toast.actions[0].label == "Add Remote…" && toast.actions[0].id == ActionId::GitAddRemote &&
             toast.actions[0].args.empty(),
         "a push with no remote offers Add Remote first");
  Expect(toast.actions[1].label == "Details" && toast.actions[1].id == ActionId::ShowOutput &&
             toast.actions[1].args == std::vector<std::string>{"git.operation"},
         "the failure toast carries Details, which opens the Git channel");

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::ShowOutput,
                                                 toast.actions[1].args),
         "Details runs show-output");
  Expect(WorkspaceShellTestAccess::PanelContent(shell) == WorkspaceShell::PanelContentKind::Output,
         "Details opens the output only when asked");
}

void TestWorkspaceShellAddRemoteAsksForTheUrlThenAddsIt() {
  using microide::workspace::ActionId;
  using microide::workspace::NotificationService;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path upstream = temp_dir.path() / "upstream.git";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "add a remote");
  Expect(RunGitCommand(temp_dir.path(), {"init", "--bare", "--quiet", upstream.string()}) == 0,
         "the fixture needs a bare repository to push to");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0), "the fixture repo should be clean");

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::GitAddRemote, {}),
         "Add Remote with no url should be accepted");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "Add Remote with no url asks for one");
  Expect(WorkspaceShellTestAccess::PromptSurfaceTitle(shell) == "Git: Add Remote",
         "the prompt names the command it will run");
  Expect(RunGitCommand(root, {"remote", "get-url", "origin"}) != 0, "asking adds no remote yet");

  WorkspaceShellTestAccess::SetPromptSurfaceInput(shell, upstream.string());
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "confirming the url closes the prompt");
  Expect(SettleGitOperation(shell), "the remote should be added");
  Expect(RunGitCommand(root, {"remote", "get-url", "origin"}) == 0, "the url is added as origin");

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::GitPublishBranch, {}),
         "publishing to the new remote should dispatch");
  Expect(SettleGitOperation(shell), "the publish should complete");
  Expect(RunGitCommand(root, {"rev-parse", "--verify", "--quiet", "@{upstream}"}) == 0,
         "the branch publishes to the remote that was added");

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::GitAddRemote, {upstream.string()}),
         "adding the same remote again should dispatch");
  Expect(SettleGitOperation(shell), "the second add should complete");
  const auto& notifications = WorkspaceShellTestAccess::ActiveNotifications(shell);
  Expect(!notifications.empty() && notifications.back().tone == NotificationService::Tone::Info &&
             notifications.back().message == "Remote origin already exists",
         "a remote that is already there is said plainly, not as a failure");
}

void TestWorkspaceShellGitStashActionsRoundTrip() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path file = root / "a.txt";
  WriteFile(file, "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "stash action fixture");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0), "the fixture repo should start clean");

  WriteFile(file, "stashed edit\n");
  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitStash, {}),
         "git-stash should be accepted");
  Expect(SettleGitOperation(shell), "the stash operation should complete");
  Expect(ReadFile(file) == "one\n", "stashing should restore the committed content on disk");

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitStashPop, {}),
         "git-stash-pop should be accepted");
  Expect(SettleGitOperation(shell), "the pop operation should complete");
  Expect(ReadFile(file) == "stashed edit\n", "popping should restore the stashed edit");
}

void TestWorkspaceShellGitBranchPickerSwitchesBranch() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "branch picker fixture");
  const std::string base_branch = CurrentGitBranch(root);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0), "the fixture repo should start clean");

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitCreateBranch,
                                                 {"topic"}),
         "creating the second branch should be accepted");
  Expect(SettleGitOperation(shell), "the create-branch operation should complete");
  Expect(CurrentGitBranch(root) == "topic", "the fixture should now be on topic");

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::GitSwitchBranch,
                                                 {}),
         "argument-less git-switch-branch should be accepted");
  Expect(SettleComparePicker(shell), "the branch picker should finish loading");

  const auto refs = WorkspaceShellTestAccess::ComparePickerMatchRefs(shell);
  Expect(std::find(refs.begin(), refs.end(), base_branch) != refs.end(),
         "the picker should offer the other local branch");
  Expect(std::find(refs.begin(), refs.end(), "topic") == refs.end(),
         "the picker must not offer the branch HEAD is already on");

  const auto selected = std::find(refs.begin(), refs.end(), base_branch);
  WorkspaceShellTestAccess::SetComparePickerSelection(
      shell, static_cast<std::size_t>(selected - refs.begin()));
  WorkspaceShellTestAccess::ActivateComparePickerSelection(shell);
  Expect(SettleGitOperation(shell), "activating the picker row should run the switch");
  Expect(CurrentGitBranch(root) == base_branch,
         "activating a branch row should check that branch out");
}

void TestWorkspaceShellGitSidebarBranchRowIsClickable() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "initial", "branch row fixture");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 0), "the fixture repo should start clean");

  const SDL_FRect branch_rect = WorkspaceShellTestAccess::GitChangesHeaderRects(shell).branch_chip;
  const SDL_FRect sync_rect = WorkspaceShellTestAccess::PanelHeaderItemRect(shell, WorkspaceShell::ActionId::GitSync);
  Expect(branch_rect.w > 0.0f && sync_rect.w > 0.0f, "the branch chip and the Sync glyph should be laid out");
  Expect(!RectsIntersect(branch_rect, sync_rect) && sync_rect.y + sync_rect.h <= branch_rect.y,
         "Sync sits on the title row, above the branch chip");

  Expect(SendMouseDown(shell, branch_rect.x + branch_rect.w * 0.5f,
                       branch_rect.y + branch_rect.h * 0.5f, SDL_BUTTON_LEFT),
         "clicking the branch button should be handled");
  Expect(SettleComparePicker(shell), "the branch picker should open and finish loading");
  Expect(WorkspaceShellTestAccess::OverlayVisible(shell),
         "clicking the branch button should open the picker overlay");
}

void TestWorkspaceShellGitSidebarDiscardAllIgnoresUnrelatedDirtyTab() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path trash_home = temp_dir.path() / "xdg-data-home";
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", trash_home.string());

  const std::filesystem::path unrelated = root / "unrelated.cpp";
  WriteFile(unrelated, "int unrelated() { return 0; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  const std::filesystem::path untracked = root / "scratch.txt";
  WriteFile(untracked, "scratch\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, unrelated);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("// dirty ");
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "the untracked file should surface as the single git sidebar row");

  const SDL_FRect discard_rect = WorkspaceShellTestAccess::GitSectionActionRects(shell).discard_all;
  Expect(discard_rect.w > 0.0f, "the section's Discard All glyph should be laid out");
  Expect(SendMouseDown(shell, discard_rect.x + discard_rect.w * 0.5f,
                       discard_rect.y + discard_rect.h * 0.5f, SDL_BUTTON_LEFT),
         "clicking Discard All should be handled by the git sidebar");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "clicking Discard All should open the confirmation prompt");

  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  WorkspaceShellTestAccess::SettleGitWork(shell);

  Expect(!std::filesystem::exists(untracked),
         "an unrelated dirty buffer must not block discarding the working tree");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "the unrelated dirty buffer should keep its unsaved edits");
}

void TestWorkspaceShellGitSidebarDiscardAllBlockedByDirtyTabNotifies() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path tracked = root / "notes.txt";
  WriteFile(tracked, "original\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  WriteFile(tracked, "on disk change\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, tracked);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("dirty ");
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "the modified tracked file should surface as one git sidebar row");

  WorkspaceShellTestAccess::PrepareDiscardAllGitPrompt(shell);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  WorkspaceShellTestAccess::SettleGitWork(shell);

  Expect(ReadFile(tracked) == "on disk change\n",
         "a dirty tab for a discarded file must still block the bulk discard");
  const auto& notifications = WorkspaceShellTestAccess::ActiveNotifications(shell);
  Expect(std::any_of(notifications.begin(), notifications.end(),
                     [](const microide::workspace::NotificationService::Notification& toast) {
                       return toast.message.find("Save or close dirty tabs") != std::string::npos &&
                              toast.message.find("notes.txt") != std::string::npos;
                     }),
         "a blocked bulk discard must tell the user which tab is blocking it");
}

void TestWorkspaceShellGitSidebarDiscardAllPrunesEmptiedDirectories() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path trash_home = temp_dir.path() / "xdg-data-home";
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", trash_home.string());

  WriteFile(root / "README.md", "base\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");

  const std::filesystem::path kept_dir = root / "openspec" / "kept";
  WriteFile(kept_dir / "keep.md", "keep\n");
  CommitAll(root, "track sibling", "track sibling");

  const std::filesystem::path change_dir = root / "openspec" / "changes" / "feature";
  WriteFile(change_dir / "proposal.md", "proposal\n");
  WriteFile(change_dir / "specs" / "api" / "spec.md", "spec\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2),
         "both untracked files should surface as git sidebar rows");

  WorkspaceShellTestAccess::PrepareDiscardAllGitPrompt(shell);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  WorkspaceShellTestAccess::SettleGitWork(shell);

  Expect(!std::filesystem::exists(change_dir / "proposal.md"),
         "bulk discard should remove the untracked files");
  Expect(!std::filesystem::exists(change_dir),
         "bulk discard should not leave the emptied untracked directories behind");
  Expect(!std::filesystem::exists(root / "openspec" / "changes"),
         "pruning should walk up through every directory the trashed files emptied");
  Expect(std::filesystem::exists(kept_dir / "keep.md"),
         "pruning must stop at directories that still hold something");
  Expect(std::filesystem::exists(root / "openspec"),
         "a directory with surviving contents must not be pruned");
  Expect(std::filesystem::exists(root), "the project root itself must never be pruned");
}

void TestWorkspaceShellGitSidebarDiscardAllFailureNotifies() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path changed = root / "changed.cpp";
  WriteFile(changed, "int changed() { return 1; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "discard-all failure fixture", "discard-all failure fixture");
  WriteFile(changed, "int changed() { return 2; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "discard-all failure fixture should expose the single changed row");

  std::filesystem::remove_all(root / ".git");

  WorkspaceShellTestAccess::PrepareDiscardAllGitPrompt(shell);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  WorkspaceShellTestAccess::SettleGitWork(shell);

  Expect(WorkspaceShellTestAccess::CommandFeedbackText(shell).find("Failed to discard") !=
             std::string::npos,
         "a failed bulk discard must record feedback for the command surfaces");
  const auto& notifications = WorkspaceShellTestAccess::ActiveNotifications(shell);
  Expect(std::any_of(notifications.begin(), notifications.end(),
                     [](const microide::workspace::NotificationService::Notification& toast) {
                       return toast.message.find("Failed to discard") != std::string::npos;
                     }),
         "a failed bulk discard must raise a toast, the only channel a click can see");
}

void TestWorkspaceShellCommitWorkflowNothingStagedNotifies() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");
  InitializeGitRepo(root);
  CommitAll(root, "seed commit", "seed body");
  WriteFile(source, "int main() { return 1; }\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1),
         "fixture should expose a single unstaged entry");
  Expect(WorkspaceShellTestAccess::OpenCommitWorkflow(shell), "commit workflow should open");

  Expect(!WorkspaceShellTestAccess::RequestCommitWorkflowCommit(shell),
         "committing with nothing staged should refuse");
  const auto& notifications = WorkspaceShellTestAccess::ActiveNotifications(shell);
  Expect(std::any_of(notifications.begin(), notifications.end(),
                     [](const microide::workspace::NotificationService::Notification& toast) {
                       return toast.message.find("staged") != std::string::npos;
                     }),
         "a refused commit must say why instead of looking like a dead button");
}

void TestWorkspaceShellUiActionRejectionNotifies() {
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::ExecuteActionFromMenu(shell, WorkspaceShell::ActionId::GitSync),
         "a menu-sourced action reports handled even when the verb refuses");
  const auto& notifications = WorkspaceShellTestAccess::ActiveNotifications(shell);
  Expect(std::any_of(notifications.begin(), notifications.end(),
                     [](const microide::workspace::NotificationService::Notification& toast) {
                       return toast.message.find("No active project") != std::string::npos;
                     }),
         "a refused UI action must surface its rejection sentence as a toast");
}

}

void TestWorkspaceShellAFolderOutsideGitSaysSoOnceAndOffersToInitialize() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "plain";
  WriteFile(root / "notes.txt", "hello\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(SettleGitSidebarRefresh(shell), "the first refresh settles");
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(1280, 720);
  const auto paint = [&] { WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer()); };
  paint();

  const auto rows = WorkspaceShellTestAccess::PaintedEmptyRows(shell);
  Expect(rows.size() == 1 && rows[0].sentence == "Not a git repository." && rows[0].action == "Initialize Repository",
         "Changes says once that the folder is not a repository, and offers to make it one");
  for (const std::string& line : WorkspaceShellTestAccess::PaintedGitPanelLines(shell)) {
    Expect(line.find("failed") == std::string::npos, "no refresh failure is reported: " + line);
  }
  Expect(!WorkspaceShellTestAccess::GitSectionActionsPainted(shell) &&
             WorkspaceShellTestAccess::PanelHeaderItemRect(shell, WorkspaceShell::ActionId::GitSync).w == 0.0f,
         "no Stage All, Discard All or Sync outside a repository");

  const SDL_FRect action = rows[0].action_rect;
  Expect(SendMouseDown(shell, action.x + action.w * 0.5f, action.y + action.h * 0.5f, SDL_BUTTON_LEFT),
         "Initialize Repository takes the click");
  Expect(SettleGitOperation(shell), "git init finishes");
  Expect(std::filesystem::is_directory(root / ".git"), "the folder is now a repository");
  Expect(WaitUntil(
             [&] {
               (void)SettleGitSidebarRefresh(shell);
               paint();
               const auto after = WorkspaceShellTestAccess::PaintedEmptyRows(shell);
               return !after.empty() && after[0].sentence != "Not a git repository.";
             },
             std::chrono::seconds(10), std::chrono::milliseconds(10)),
         "Changes follows the new repository");
}

std::optional<std::size_t> GitEntryIndex(WorkspaceShell& shell, const WorkspaceShell::GitSidebarEntry::Section section) {
  const auto& entries = WorkspaceShellTestAccess::GitSidebarEntries(shell);
  const auto found = std::ranges::find(entries, section, &WorkspaceShell::GitSidebarEntry::section);
  return found == entries.end() ? std::nullopt : std::optional<std::size_t>(found - entries.begin());
}

void TestAPartlyStagedFileIsUnderStagedAndChanged() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path file = root / "a.txt";
  WriteFile(file, "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  WriteFile(file, "two\n");
  RequireGitCommandSuccess(root, {"add", "a.txt"}, "stage the first change");
  WriteFile(file, "three\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2), "the file has a row for each of its two changes");
  const auto changed = GitEntryIndex(shell, WorkspaceShell::GitSidebarEntry::Section::Changed);
  Expect(changed.has_value() && GitEntryIndex(shell, WorkspaceShell::GitSidebarEntry::Section::Staged).has_value(),
         "one under Staged and one under Changed");
  if (!changed.has_value()) {
    return;
  }
  WorkspaceShellTestAccess::DiscardGitSidebarEntry(shell, *changed);
  Expect(ReadFile(file) == "two\n", "discarding the unstaged change goes back to what is staged: " + ReadFile(file));
}

void TestADiscardTakesTheChangeItAskedAbout() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path file = root / "b.txt";
  WriteFile(root / "a.txt", "one\n");
  WriteFile(file, "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  WriteFile(file, "two\n");
  RequireGitCommandSuccess(root, {"add", "b.txt"}, "stage the first change");
  WriteFile(file, "three\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 2), "the file has two rows");
  const std::optional<std::size_t> asked = GitEntryIndex(shell, WorkspaceShell::GitSidebarEntry::Section::Changed);
  Expect(asked.has_value(), "one of them for the unstaged change");
  WorkspaceShellTestAccess::AskToDiscardGitSidebarEntry(shell, asked.value_or(0));

  WriteFile(root / "a.txt", "staged elsewhere\n");
  RequireGitCommandSuccess(root, {"add", "a.txt"}, "another file is staged in another program");
  WorkspaceShellTestAccess::RefreshGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 3), "and its row pushes the others down");
  Expect(WorkspaceShellTestAccess::GitSidebarEntries(shell)[asked.value_or(0)].section ==
             WorkspaceShell::GitSidebarEntry::Section::Staged,
         "the staged change now stands where the unstaged one was");

  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  WorkspaceShellTestAccess::SettleGitWork(shell);
  Expect(ReadFile(file) == "two\n", "only the unstaged change is discarded: " + ReadFile(file));
}

void TestDiscardAllTakesTheNewNameOfAStagedRename() {
  TemporaryDirectory temp_dir;
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", (temp_dir.path() / "data").string());
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "old.txt", "one\ntwo\nthree\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  RequireGitCommandSuccess(root, {"mv", "old.txt", "new.txt"}, "rename");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "the rename is one row");
  WorkspaceShellTestAccess::PrepareDiscardAllGitPrompt(shell);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  WorkspaceShellTestAccess::SettleGitWork(shell);
  Expect(std::filesystem::exists(root / "old.txt") && !std::filesystem::exists(root / "new.txt"),
         "the file has its old name and no copy under the new one");
}

void TestPublishingADetachedHeadIsRefused() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  RequireGitCommandSuccess(root, {"checkout", "-q", "--detach"}, "detach");
  WriteFile(root / "a.txt", "two\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "the status is read");
  (void)WorkspaceShellTestAccess::ExecuteCommandLine(shell, "git-publish-branch");
  Expect(!WorkspaceShellTestAccess::GitOperationBusy(shell) &&
             WorkspaceShellTestAccess::CommandFeedbackText(shell).find("No branch to publish") != std::string::npos,
         "there is no branch to push: " + WorkspaceShellTestAccess::CommandFeedbackText(shell));
}

void TestARenamedFileIsComparedWithItsOldName() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "old.txt", "one\ntwo\nthree\nfour\nfive\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  RequireGitCommandSuccess(root, {"mv", "old.txt", "new.txt"}, "rename");
  WriteFile(root / "new.txt", "one\ntwo\nthree\nfour\nFIVE\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  const auto shows_one_change = [&](const std::string& what) {
    const auto& compare = WorkspaceShellTestAccess::ActiveCompare(shell);
    Expect(!compare.model.left_absent && compare.model.hunks.size() == 1 && compare.left_path == root / "old.txt" &&
               *compare.left_content == "one\ntwo\nthree\nfour\nfive\n",
           what + " shows the changed line, not a new file");
  };
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, root / "new.txt", "HEAD", "HEAD"), "it opens");
  shows_one_change("the working tree's diff");
  CommitAll(root, "renamed", "renamed");
  Expect(WorkspaceShellTestAccess::OpenBranchHeadComparison(shell, root / "new.txt", "HEAD~1", "base", "HEAD", "HEAD"),
         "it opens");
  shows_one_change("the branch's diff");
}

void TestAnOutgoingDiffStartsWhereTheBranchLeftItsBase() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  WriteFile(root / "a.txt", "one\ntwo\nthree\nfour\nfive\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  const std::string base_branch = CurrentGitBranch(root);
  RequireGitCommandSuccess(root, {"checkout", "-q", "-b", "feature"}, "a branch");
  WriteFile(root / "a.txt", "ONE\ntwo\nthree\nfour\nfive\n");
  CommitAll(root, "feature", "feature");
  RequireGitCommandSuccess(root, {"checkout", "-q", base_branch}, "the base");
  WriteFile(root / "a.txt", "one\ntwo\nthree\nfour\nFIVE\n");
  CommitAll(root, "base moves on", "base moves on");
  RequireGitCommandSuccess(root, {"checkout", "-q", "feature"}, "back");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  Expect(WaitForGitSidebarEntryCount(shell, 1), "the branch's file is outgoing");
  Expect(WorkspaceShellTestAccess::OpenGitSidebarEntry(shell, 0), "its diff opens");
  WorkspaceShellTestAccess::SettleCompareLoads(shell);
  const auto& compare = WorkspaceShellTestAccess::ActiveCompare(shell);
  Expect(*compare.left_content == "one\ntwo\nthree\nfour\nfive\n",
         "it shows the branch's own change and not the base's newer one undone: " + compare.commit_hash + "\n" +
             std::string(*compare.left_content));
}

void RegisterWorkspaceShellSourceControlTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceShell/AFolderOutsideGitSaysSoOnceAndOffersToInitialize",
          TestWorkspaceShellAFolderOutsideGitSaysSoOnceAndOffersToInitialize);
  AddTest(tests, "WorkspaceShell/GitRefreshCommandAsksGitFromAnyView",
          TestWorkspaceShellGitRefreshCommandAsksGitFromAnyView);
  AddTest(tests, "WorkspaceShell/AcceptConflictSideResolvesWholeFiles",
          TestWorkspaceShellAcceptConflictSideResolvesWholeFiles);
  AddTest(tests, "WorkspaceShell/GitOperationFinishingInTheBackgroundStaysWithItsProject",
          TestWorkspaceShellGitOperationFinishingInTheBackgroundStaysWithItsProject);
  AddTest(tests, "WorkspaceShell/CommitFinishingAfterAProjectSwitchLeavesTheOtherDraftAlone",
          TestWorkspaceShellCommitFinishingAfterAProjectSwitchLeavesTheOtherDraftAlone);
  AddTest(tests, "WorkspaceShell/GitBranchActionsSwitchHead",
          TestWorkspaceShellGitBranchActionsSwitchHead);
  AddTest(tests, "WorkspaceShell/GitOperationFailuresAreReported",
          TestWorkspaceShellGitOperationFailuresAreReported);
  AddTest(tests, "WorkspaceShell/FailedPushIsSaidOnceWithDetails",
          TestWorkspaceShellFailedPushIsSaidOnceWithDetails);
  AddTest(tests, "WorkspaceShell/AddRemoteAsksForTheUrlThenAddsIt",
          TestWorkspaceShellAddRemoteAsksForTheUrlThenAddsIt);
  AddTest(tests, "WorkspaceShell/CancellingACommitWithWarningsCommitsNothing",
          TestWorkspaceShellCancellingACommitWithWarningsCommitsNothing);
  AddTest(tests, "WorkspaceShell/TheGitMenuAmendsWithNothingStaged",
          TestWorkspaceShellTheGitMenuAmendsWithNothingStaged);
  AddTest(tests, "WorkspaceShell/AnAmendWithWarningsStillAsksToAmend",
          TestWorkspaceShellAnAmendWithWarningsStillAsksToAmend);
  AddTest(tests, "WorkspaceShell/CommitReportsFailedFollowUpRefresh",
          TestWorkspaceShellCommitReportsFailedFollowUpRefresh);
  AddTest(tests, "WorkspaceShell/GitStashActionsRoundTrip",
          TestWorkspaceShellGitStashActionsRoundTrip);
  AddTest(tests, "WorkspaceShell/GitBranchPickerSwitchesBranch",
          TestWorkspaceShellGitBranchPickerSwitchesBranch);
  AddTest(tests, "WorkspaceShell/GitRefreshDuringInFlightRefreshPublishes",
          TestWorkspaceShellGitRefreshDuringInFlightRefreshPublishes);
  AddTest(tests, "WorkspaceShell/GitSidebarBranchRowIsClickable",
          TestWorkspaceShellGitSidebarBranchRowIsClickable);
  AddTest(tests, "WorkspaceShell/GitSidebarRefreshPreservesActiveEditorBlameCache",
          TestWorkspaceShellGitSidebarRefreshPreservesActiveEditorBlameCache);
  AddTest(tests, "WorkspaceShell/GitSidebarEntryRightClickOpensContextMenu",
          TestWorkspaceShellGitSidebarEntryRightClickOpensContextMenu);
  AddTest(tests, "WorkspaceShell/GitSidebarFolderCollapseRepaintsTheRowsBelow",
          TestWorkspaceShellGitSidebarFolderCollapseRepaintsTheRowsBelow);
  AddTest(tests, "WorkspaceShell/GitSidebarLeftClickDoesNotFireActions",
          TestWorkspaceShellGitSidebarLeftClickDoesNotFireActions);
  AddTest(tests, "WorkspaceShell/GitRefreshKeepsTheSelectedRowInPlace", TestWorkspaceShellGitRefreshKeepsTheSelectedRowInPlace);
  AddTest(tests, "WorkspaceShell/GitRefreshKeepsTheTopLineWhileTheSelectionIsElsewhere",
          TestWorkspaceShellGitRefreshKeepsTheTopLineWhileTheSelectionIsElsewhere);
  AddTest(tests, "WorkspaceShell/GitRefreshAtTheTopShowsWhatArrivesAbove",
          TestWorkspaceShellGitRefreshAtTheTopShowsWhatArrivesAbove);
  AddTest(tests, "WorkspaceShell/GitSelectionThatGoesAwayLeavesAScrolledListWhereItWas",
          TestWorkspaceShellGitSelectionThatGoesAwayLeavesAScrolledListWhereItWas);
  AddTest(tests, "WorkspaceShell/GitSelectionThatGoesAwayAtTheTopStaysAtTheTop",
          TestWorkspaceShellGitSelectionThatGoesAwayAtTheTopStaysAtTheTop);
  AddTest(tests, "WorkspaceShell/StagingTheSelectedRowSelectsTheNextRowInItsPlace",
          TestWorkspaceShellStagingTheSelectedRowSelectsTheNextRowInItsPlace);
  AddTest(tests, "WorkspaceShell/StagingTheLastRowOfASectionSelectsTheRowBefore",
          TestWorkspaceShellStagingTheLastRowOfASectionSelectsTheRowBefore);
  AddTest(tests, "WorkspaceShell/DiscardingTheSelectedRowSelectsTheNextRowInItsPlace",
          TestWorkspaceShellDiscardingTheSelectedRowSelectsTheNextRowInItsPlace);
  AddTest(tests, "WorkspaceShell/ASelectionThatGoesAwayFallsBackToTheFirstRowShown",
          TestWorkspaceShellASelectionThatGoesAwayFallsBackToTheFirstRowShown);
  AddTest(tests, "WorkspaceShell/DiagnosticsLeaveTheFilesViewScrollAlone",
          TestWorkspaceShellDiagnosticsLeaveTheFilesViewScrollAlone);
  AddTest(tests, "WorkspaceShell/SwitchingTabsLeavesTheChangesViewScrollAlone",
          TestWorkspaceShellSwitchingTabsLeavesTheChangesViewScrollAlone);
  AddTest(tests, "WorkspaceShell/AFileOpenedInANewTabIsShownInTheFilesView",
          TestWorkspaceShellAFileOpenedInANewTabIsShownInTheFilesView);
  AddTest(tests, "WorkspaceShell/SwitchingPlacesAndBackShowsWhatEachShowed",
          TestWorkspaceShellSwitchingPlacesAndBackShowsWhatEachShowed);
  AddTest(tests, "WorkspaceShell/SearchInBetweenLeavesEachViewWhereItWas",
          TestWorkspaceShellSearchInBetweenLeavesEachViewWhereItWas);
  AddTest(tests, "WorkspaceShell/TheActiveFileChangingLeavesTheFilesViewWhereItWas",
          TestWorkspaceShellTheActiveFileChangingLeavesTheFilesViewWhereItWas);
  AddTest(tests, "WorkspaceShell/ReopeningTheSidebarShowsWhatItShowed",
          TestWorkspaceShellReopeningTheSidebarShowsWhatItShowed);
  AddTest(tests, "WorkspaceShell/GitRefreshLeavesAnotherViewsScrollAlone",
          TestWorkspaceShellGitRefreshLeavesAnotherViewsScrollAlone);
  AddTest(tests, "WorkspaceShell/ADiffTabIsMarkedAndItsTooltipNamesBothSides",
          TestWorkspaceShellADiffTabIsMarkedAndItsTooltipNamesBothSides);
  AddTest(tests, "WorkspaceShell/GitSidebarContextMenuActionsActOnSelectedEntry",
          TestWorkspaceShellGitSidebarContextMenuActionsActOnSelectedEntry);
  AddTest(tests, "WorkspaceShell/AQuitWaitsForTheGitWorkItWasAskedFor",
          TestWorkspaceShellAQuitWaitsForTheGitWorkItWasAskedFor);
  AddTest(tests, "WorkspaceShell/StagingNeverWaitsForGit",
          TestWorkspaceShellStagingNeverWaitsForGit);
  AddTest(tests, "WorkspaceShell/AStageThatFailsAfterAProjectChangeNamesItsProject",
          TestWorkspaceShellAStageThatFailsAfterAProjectChangeNamesItsProject);
  AddTest(tests, "WorkspaceShell/TextTypedWhileADiscardWaitsIsKept",
          TestWorkspaceShellTextTypedWhileADiscardWaitsIsKept);
  AddTest(tests, "WorkspaceShell/AFileSavedWhileADiscardWaitsIsNotDiscarded",
          TestWorkspaceShellAFileSavedWhileADiscardWaitsIsNotDiscarded);
  AddTest(tests, "WorkspaceShell/AFailedStageSaysWhatGitSaidOnce", TestWorkspaceShellAFailedStageSaysWhatGitSaidOnce);
  AddTest(tests, "WorkspaceShell/OpeningGitSidebarEntryAlsoInvalidatesSidebarSelection",
          TestWorkspaceShellOpeningGitSidebarEntryAlsoInvalidatesSidebarSelection);
  AddTest(tests, "WorkspaceShell/GitSidebarUntrackedEntryOpensEditor",
          TestWorkspaceShellGitSidebarUntrackedEntryOpensEditor);
  AddTest(tests, "WorkspaceShell/GitOutgoingBaseChoiceRefreshesOutgoingEntries",
          TestWorkspaceShellGitOutgoingBaseChoiceRefreshesOutgoingEntries);
  AddTest(tests, "WorkspaceShell/GitOutgoingBaseButtonOpensMenuAndPrompt",
          TestWorkspaceShellGitOutgoingBaseButtonOpensMenuAndPrompt);
  AddTest(tests, "WorkspaceShell/GitSidebarKeepsOutgoingRowsWhenFilesAlsoHaveWorkingTreeChanges",
          TestWorkspaceShellGitSidebarKeepsOutgoingRowsWhenFilesAlsoHaveWorkingTreeChanges);
  AddTest(tests, "WorkspaceShell/GitSidebarGroupsWorkflowSections",
          TestWorkspaceShellGitSidebarGroupsWorkflowSections);
  AddTest(tests, "WorkspaceShell/GitSidebarHidesEmptySections",
          TestWorkspaceShellGitSidebarHidesEmptySections);
  AddTest(tests, "WorkspaceShell/GitSidebarDiscardRequiresConfirmation",
          TestWorkspaceShellGitSidebarDiscardRequiresConfirmation);
  AddTest(tests, "WorkspaceShell/GitSidebarDiscardPromptKeepsTheFileItWasOpenedFor",
          TestWorkspaceShellGitSidebarDiscardPromptKeepsTheFileItWasOpenedFor);
  AddTest(tests, "WorkspaceShell/GitSidebarDiscardUntrackedFileTrashesNotDeletes",
          TestWorkspaceShellGitSidebarDiscardUntrackedFileTrashesNotDeletes);
  AddTest(tests, "WorkspaceShell/GitSidebarDiscardStagedNewFileTrashesNotDeletes",
          TestWorkspaceShellGitSidebarDiscardStagedNewFileTrashesNotDeletes);
  AddTest(tests, "WorkspaceShell/GitSidebarKeyboardStageShortcut",
          TestWorkspaceShellGitSidebarKeyboardStageShortcut);
  AddTest(tests, "WorkspaceShell/GitSidebarTypesToNavigate", TestWorkspaceShellGitSidebarTypesToNavigate);
  AddTest(tests, "WorkspaceShell/GitSidebarHomeShowsTheListTop", TestWorkspaceShellGitSidebarHomeShowsTheListTop);
  AddTest(tests, "WorkspaceShell/GitSidebarDiscardAllIgnoresUnrelatedDirtyTab",
          TestWorkspaceShellGitSidebarDiscardAllIgnoresUnrelatedDirtyTab);
  AddTest(tests, "WorkspaceShell/GitSidebarDiscardAllBlockedByDirtyTabNotifies",
          TestWorkspaceShellGitSidebarDiscardAllBlockedByDirtyTabNotifies);
  AddTest(tests, "WorkspaceShell/GitSidebarDiscardAllPrunesEmptiedDirectories",
          TestWorkspaceShellGitSidebarDiscardAllPrunesEmptiedDirectories);
  AddTest(tests, "WorkspaceShell/GitSidebarDiscardAllFailureNotifies",
          TestWorkspaceShellGitSidebarDiscardAllFailureNotifies);
  AddTest(tests, "WorkspaceShell/CommitWorkflowNothingStagedNotifies",
          TestWorkspaceShellCommitWorkflowNothingStagedNotifies);
  AddTest(tests, "WorkspaceShell/UiActionRejectionNotifies",
          TestWorkspaceShellUiActionRejectionNotifies);
  AddTest(tests, "WorkspaceShell/GitStageFailureSurfacesFeedback",
          TestWorkspaceShellGitStageFailureSurfacesFeedback);
  AddTest(tests, "WorkspaceShell/CommitWorkflowFieldsAreKeyboardEditable",
          TestWorkspaceShellCommitWorkflowFieldsAreKeyboardEditable);
  AddTest(tests, "WorkspaceShell/GitSidebarHeaderRowsThatDoNotFitAreLeftOut",
          TestGitSidebarHeaderRowsThatDoNotFitAreLeftOut);
  AddTest(tests, "WorkspaceShell/ChangesHeaderCommitsFromItsOwnRow", TestWorkspaceShellChangesHeaderCommitsFromItsOwnRow);
  AddTest(tests, "WorkspaceShell/CommitButtonStaysInsideAShortSidebar",
          TestWorkspaceShellCommitButtonStaysInsideAShortSidebar);
  AddTest(tests, "WorkspaceShell/APartlyStagedFileIsUnderStagedAndChanged",
          TestAPartlyStagedFileIsUnderStagedAndChanged);
  AddTest(tests, "WorkspaceShell/ADiscardTakesTheChangeItAskedAbout", TestADiscardTakesTheChangeItAskedAbout);
  AddTest(tests, "WorkspaceShell/DiscardAllTakesTheNewNameOfAStagedRename",
          TestDiscardAllTakesTheNewNameOfAStagedRename);
  AddTest(tests, "WorkspaceShell/PublishingADetachedHeadIsRefused", TestPublishingADetachedHeadIsRefused);
  AddTest(tests, "WorkspaceShell/ARenamedFileIsComparedWithItsOldName", TestARenamedFileIsComparedWithItsOldName);
  AddTest(tests, "WorkspaceShell/AnOutgoingDiffStartsWhereTheBranchLeftItsBase",
          TestAnOutgoingDiffStartsWhereTheBranchLeftItsBase);
}

}
