#include "TestSupport.h"
#include "util/CrashPointControl.h"

#include "project/FileWriteGate.h"
#include "project/GitCompareService.h"
#include "workspace/debug/LaunchConfig.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>

#include <unistd.h>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include "WorkspaceShellEventHelpers.h"
#include "support/GitSidebarWait.h"
#include "support/ProjectSearchWait.h"

namespace microide::tests {
namespace {

using microide::workspace::WorkspaceShell;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;

std::optional<std::filesystem::path> FirstRegularFileIn(const std::filesystem::path& directory) {
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
    if (error) {
      return std::nullopt;
    }
    if (entry.is_regular_file()) {
      return entry.path();
    }
  }
  return std::nullopt;
}

void TestWorkspaceShellAMenuIsAsWideAsItsOwnItems() {
  WorkspaceShell shell;
  std::vector<workspace::MenuItemSpec> items(2);
  items[0].label = "on";
  items[1].label = "off";
  const std::optional<SDL_FRect> narrow = WorkspaceShellTestAccess::PopupRectOf(shell, items);
  items[1].label = "a value whose name is far longer than the ones the last menu listed";
  const std::optional<SDL_FRect> wide = WorkspaceShellTestAccess::PopupRectOf(shell, items);
  Expect(narrow.has_value() && wide.has_value() && wide->w > narrow->w,
         "a menu listed in the memory of the last one is measured anew");
}

void TestWorkspaceShellCancellingOpenFolderOnHostOpensNothing() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, temp_dir.path());
  WorkspaceShellTestAccess::OpenPromptSurfaceForTest(shell, workspace::PromptSurfaceState::Action::RemoteFolder,
                                                     workspace::PromptSurfaceState::Kind::TextInput, {}, {},
                                                     "not a host");

  WorkspaceShellTestAccess::ConfirmPromptSurface(shell, 1);

  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "Cancel closes the question");
  Expect(WorkspaceShellTestAccess::ActiveNotifications(shell).empty() &&
             WorkspaceShellTestAccess::CurrentProjectState(shell).panel.feedback.text.empty(),
         "and nothing was tried");
}

void TestWorkspaceShellTreeClipboardCopiesAndMoves() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path notes = root / "notes.txt";
  WriteFile(notes, "base text\n");
  std::filesystem::create_directories(root / "dest");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowTreeSidebar(shell);
  WorkspaceShellTestAccess::SetFocusSidebar(shell);
  const auto press = [&](SDL_Keycode key) { return SendKeyDown(shell, key, SDL_KMOD_CTRL); };

  Expect(WorkspaceShellTestAccess::SelectTreePath(shell, notes), "notes.txt should be selectable");
  Expect(press(SDLK_C), "Ctrl+C in the tree should be handled");
  Expect(press(SDLK_V), "Ctrl+V in the tree should be handled");
  Expect(ReadFile(root / "notes copy.txt") == "base text\n",
         "pasting a copy beside its source names it 'notes copy.txt'");
  WorkspaceShellTestAccess::RefreshProjectFiles(shell);
  Expect(WorkspaceShellTestAccess::SelectTreePath(shell, root / "dest"), "dest should be selectable");
  Expect(press(SDLK_V), "a copy pastes again");
  Expect(ReadFile(root / "dest" / "notes.txt") == "base text\n", "pasting into a folder keeps the name");

  std::filesystem::create_directories(root / "dest" / "sub");
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, notes);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("edited ");
  WorkspaceShellTestAccess::ShowTreeSidebar(shell);
  WorkspaceShellTestAccess::SetFocusSidebar(shell);
  WorkspaceShellTestAccess::RefreshProjectFiles(shell);
  Expect(WorkspaceShellTestAccess::SelectTreePath(shell, notes), "notes.txt should be selectable again");
  Expect(press(SDLK_X), "Ctrl+X in the tree should be handled");
  Expect(std::filesystem::exists(notes), "cutting moves nothing yet");
  WorkspaceShellTestAccess::RefreshProjectFiles(shell);
  Expect(WorkspaceShellTestAccess::SelectTreePath(shell, root / "dest" / "sub"), "dest/sub should be selectable");
  Expect(press(SDLK_V), "Ctrl+V should paste the cut file");
  const std::filesystem::path moved = root / "dest" / "sub" / "notes.txt";
  Expect(!std::filesystem::exists(notes) && ReadFile(moved) == "base text\n",
         "the cut file moved, its saved bytes with it");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).path() == moved.lexically_normal() &&
             WorkspaceShellTestAccess::ActiveEditor(shell).dirty() &&
             WorkspaceShellTestAccess::ActiveEditor(shell).lines().LineView(0) == "edited base text",
         "its open tab followed it, unsaved text and all");
  Expect(!press(SDLK_V) || !std::filesystem::exists(root / "dest" / "sub" / "notes copy.txt"),
         "a cut pastes once");
}

void TestWorkspaceShellARefusedTreePasteToastsOnce() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root / "dir" / "inner");
  WriteFile(root / "dir" / "inner" / "a.txt", "a\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowTreeSidebar(shell);
  WorkspaceShellTestAccess::SetFocusSidebar(shell);
  const auto press = [&](SDL_Keycode key) { return SendKeyDown(shell, key, SDL_KMOD_CTRL); };
  Expect(WorkspaceShellTestAccess::SelectTreePath(shell, root / "dir"), "dir should be selectable");
  Expect(press(SDLK_X), "Ctrl+X in the tree should be handled");
  WorkspaceShellTestAccess::RefreshProjectFiles(shell);
  Expect(WorkspaceShellTestAccess::SelectTreePath(shell, root / "dir" / "inner"), "dir/inner should be selectable");
  (void)press(SDLK_V);
  Expect(std::filesystem::is_directory(root / "dir" / "inner") && !std::filesystem::exists(root / "dir" / "inner" / "dir"),
         "a folder is not moved into itself");
  std::size_t toasts = 0;
  for (const auto& notification : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    toasts += notification.message.find("into itself") != std::string::npos ? 1 : 0;
  }
  Expect(toasts == 1, "the refusal is shown once, not " + std::to_string(toasts) + " times");
}

void TestWorkspaceShellAFolderPastedOnItselfIsCopiedBesideIt() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root / "dir" / "inner");
  WriteFile(root / "dir" / "inner" / "a.txt", "a\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::ShowTreeSidebar(shell);
  WorkspaceShellTestAccess::SetFocusSidebar(shell);
  const auto press = [&](SDL_Keycode key) { return SendKeyDown(shell, key, SDL_KMOD_CTRL); };
  const auto select = [&](const std::filesystem::path& path) {
    WorkspaceShellTestAccess::RefreshProjectFiles(shell);
    Expect(WorkspaceShellTestAccess::SelectTreePath(shell, path), path.string() + " should be selectable");
  };
  select(root / "dir");
  Expect(press(SDLK_C) && press(SDLK_V), "the folder is copied and pasted with itself selected");
  Expect(ReadFile(root / "dir copy" / "inner" / "a.txt") == "a\n", "its copy, contents and all, is beside it");
  select(root / "dir");
  Expect(press(SDLK_V) && ReadFile(root / "dir copy 2" / "inner" / "a.txt") == "a\n",
         "a second paste takes the next free name");
  select(root / "dir" / "inner");
  (void)press(SDLK_V);
  Expect(!std::filesystem::exists(root / "dir" / "inner" / "dir"), "a folder is still not copied into itself");
}

void TestWorkspaceShellRenamePromptSavesDirtyTabs() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "base text\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("edited ");

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, source, "renamed.txt");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "rename prompt should remain open while waiting on dirty confirmation");
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "rename should show a dirty confirmation instead of blocking");

  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);

  const std::filesystem::path renamed = root / "renamed.txt";
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "rename save flow should close the dirty confirmation");
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "rename save flow should close the rename prompt");
  Expect(!std::filesystem::exists(source), "rename save flow should remove the source path");
  Expect(std::filesystem::is_regular_file(renamed),
         "rename save flow should create the destination path");
  Expect(ReadFile(renamed) == "edited base text\n",
         "rename save flow should persist the dirty editor content before renaming");
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).size() == 1,
         "rename save flow should keep the affected editor tab open");
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).front().path == renamed.lexically_normal(),
         "rename save flow should retarget the editor tab path");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).path() == renamed.lexically_normal(),
         "rename save flow should retarget the live editor viewport");
  Expect(!WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "rename save flow should clear the dirty flag after saving");
}

void TestWorkspaceShellDirtyPromptSaveRefusesToClobberAnExternalChange() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "base text\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("edited ");

  const std::string external = "written by something else entirely\n";
  WriteFile(source, external);

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, source, "renamed.txt");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "a dirty tab should raise the dirty confirmation");

  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);

  Expect(ReadFile(source) == external,
         "Save from the dirty prompt must not overwrite a file that changed on disk");
  Expect(!std::filesystem::exists(root / "renamed.txt"),
         "a refused save must not let the rename proceed");
  Expect(WorkspaceShellTestAccess::HasExternalChangeBanner(shell, source),
         "the refused save must surface the external-change banner, not fail silently");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "the buffer keeps its unsaved edit so the user can still choose what to do");
}

void TestWorkspaceShellSavingAReadOnlyFileAsksFirst() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "base text\n");
  std::filesystem::permissions(source, std::filesystem::perms::owner_read |
                                           std::filesystem::perms::group_read |
                                           std::filesystem::perms::others_read);
  if (!microide::project::LocalFileWriteGate().IsReadOnly(source)) {
    return;
  }

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("edited ");
  auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "save");
  Expect(!outcome.ok, "saving a read-only file is refused");
  Expect(ReadFile(source) == "base text\n", "and writes nothing");
  Expect(WorkspaceShellTestAccess::HasEditorBanner(
             shell, source, microide::workspace::EditorBannerState::Kind::ReadOnly),
         "the refusal says why, with its choices: " +
             WorkspaceShellTestAccess::DescribeEditorBanners(shell));
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty(), "the edit is kept, unsaved");

  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "banner-action Overwrite");
  Expect(outcome.ok, "the banner's Overwrite is pressable headlessly: " + outcome.error);
  Expect(ReadFile(source) == "edited base text\n", "Overwrite writes the file");
  Expect(!microide::project::LocalFileWriteGate().IsReadOnly(source),
         "after giving the owner write permission back");
  Expect(!WorkspaceShellTestAccess::ActiveEditor(shell).dirty() &&
             WorkspaceShellTestAccess::EditorBannerCount(shell) == 0,
         "the buffer is saved and the banner gone");

  std::filesystem::permissions(source, std::filesystem::perms::owner_read);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("again ");
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "save"), "saving a read-only file again is refused");
  Expect(ReadFile(source) == "edited base text\n", "and writes nothing");
  Expect(WorkspaceShellTestAccess::HasEditorBanner(
             shell, source, microide::workspace::EditorBannerState::Kind::ReadOnly),
         "it raises the read-only banner instead");
  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "banner-action save as");
  Expect(outcome.ok && WorkspaceShellTestAccess::EditorBannerCount(shell) == 0,
         "Save As (no ellipsis needed) takes the banner down and asks for a path: " +
             outcome.error);
  std::filesystem::permissions(source, std::filesystem::perms::owner_all);
}

void TestWorkspaceShellOpeningAMissingProjectSaysWhy() {
  TemporaryDirectory temp_dir;
  WriteFile(temp_dir.path() / "file.txt", "x\n");
  WorkspaceShell shell;
  auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(
      shell, "project-open " + (temp_dir.path() / "gone").string());
  Expect(!outcome.ok && outcome.error.ends_with(": no such folder"), "a missing folder: " + outcome.error);
  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(
      shell, "project-open " + (temp_dir.path() / "file.txt").string());
  Expect(!outcome.ok && outcome.error.ends_with(": it is a file, not a folder"), "a file: " + outcome.error);
}

void TestWorkspaceShellAFailedSaveSaysWhy() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path folder = root / "locked";
  std::filesystem::create_directories(folder);
  const std::filesystem::path source = folder / "notes.txt";
  WriteFile(source, "base text\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("edited ");
  std::filesystem::permissions(folder, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
  if (::access(folder.c_str(), W_OK) == 0) {
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all);
    return;
  }
  const auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "save");
  std::filesystem::permissions(folder, std::filesystem::perms::owner_all);
  Expect(!outcome.ok, "the save fails");
  bool said = false;
  std::string rows;
  for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    rows += " [" + row.message + "]";
    said = said || row.message == "Failed to save notes.txt: permission denied";
  }
  Expect(said, "its row says why:" + rows);
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty() && ReadFile(source) == "base text\n",
         "the edit is kept, the file untouched");
}

void TestWorkspaceShellAKeyThatStartsAFailingSaveIsStillDelivered() {
  util::CrashPointControl::Install();
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "base text\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("edited ");
  std::string arm_error;
  Expect(util::CrashPointControl::Arm("fail=ENOSPC:durable.writing@notes.txt (staging)", &arm_error), "armed: " + arm_error);
  const auto key = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "key ctrl+s");
  util::CrashPointControl::Disarm();
  Expect(key.ok, "the key is delivered: what a key starts is not the key's to report (" + key.error + ")");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty() && ReadFile(source) == "base text\n",
         "and the save it started failed, keeping the edit");
}

void TestWorkspaceShellADiskFailureDuringASaveKeepsTheEditAndSaysWhy() {
  util::CrashPointControl::Install();
  for (const std::string_view site : {"durable.writing", "durable.fsyncing", "durable.renaming"}) {
    TemporaryDirectory temp_dir;
    const std::filesystem::path root = temp_dir.path() / "project";
    const std::filesystem::path source = root / "notes.txt";
    WriteFile(source, "base text\n");
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("edited ");
    std::string arm_error;
    Expect(util::CrashPointControl::Arm("fail=ENOSPC:" + std::string(site), &arm_error), "armed: " + arm_error);
    const auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "save");
    util::CrashPointControl::Disarm();
    const std::string what = "a full disk at " + std::string(site);
    Expect(!outcome.ok, what + " fails the save");
    std::string rows;
    bool said = false;
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      rows += " [" + row.message + "]";
      said = said || (row.message.starts_with("Failed to save notes.txt: ") && row.message.find("space") != std::string::npos);
    }
    Expect(said, what + " says the disk is full:" + rows);
    Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty() && ReadFile(source) == "base text\n",
           what + " keeps the edit and leaves the file untouched");
    std::size_t entries = 0;
    for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator(root)) {
      ++entries;
    }
    Expect(entries == 1, what + " leaves no staging file in the project");
    Expect(WorkspaceShellTestAccess::ExecuteControlCommand(shell, "save").ok && ReadFile(source) == "edited base text\n",
           what + ": once the disk has room the next save writes it");
  }
  util::SetCrashPointHook(nullptr);
}

void TestWorkspaceShellAReplaceAllThatCannotWriteOneFileKeepsItAndSaysWhich() {
  util::CrashPointControl::Install();
  for (const std::string_view site : {"durable.writing", "durable.fsyncing", "durable.renaming"}) {
    TemporaryDirectory temp_dir;
    const std::filesystem::path root = temp_dir.path() / "project";
    WriteFile(root / "a.txt", "needle a\n");
    WriteFile(root / "b.txt", "needle b\n");
    WriteFile(root / "c.txt", "needle c\n");
    WorkspaceShell shell;
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), "the project opens");
    Expect(WaitForFileIndexSize(shell, 3, std::chrono::milliseconds(3000)), "the files are indexed");
    WorkspaceShellTestAccess::OpenFile(shell, root / "b.txt");
    WorkspaceShellTestAccess::ShowSearchSidebar(shell, "needle", false);
    Expect(WaitForProjectSearchCompletion(shell, std::chrono::milliseconds(3000)), "the search completes");
    WorkspaceShellTestAccess::SetProjectSearchReplaceText(shell, "pin");
    std::string arm_error;
    const std::string file = site == "durable.renaming" ? "b.txt" : "b.txt (staging)";
    Expect(util::CrashPointControl::Arm("fail=ENOSPC:" + std::string(site) + "@" + file, &arm_error),
           "armed: " + arm_error);
    WorkspaceShellTestAccess::ReplaceAllProjectSearchMatches(shell);
    util::CrashPointControl::Disarm();
    const std::string what = "a full disk at " + std::string(site) + " for b.txt";
    Expect(ReadFile(root / "a.txt") == "pin a\n" && ReadFile(root / "c.txt") == "pin c\n",
           what + ": the other files are replaced");
    Expect(ReadFile(root / "b.txt") == "needle b\n", what + ": b.txt keeps its bytes");
    const std::string& error = WorkspaceShellTestAccess::ProjectSearchError(shell);
    Expect(error.find("2 of 3") != std::string::npos && error.find("b.txt") != std::string::npos &&
               error.find("space") != std::string::npos,
           what + ": the search view says which file and why: " + error);
    Expect(WorkspaceShellTestAccess::ActiveEditor(shell).SerializeText() == "needle b\n" &&
               !WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
           what + ": b.txt's open tab still shows the file: " +
               WorkspaceShellTestAccess::ActiveEditor(shell).SerializeText());
    std::size_t entries = 0;
    for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator(root)) {
      ++entries;
    }
    Expect(entries == 3, what + ": no staging file is left in the project");
  }
  util::SetCrashPointHook(nullptr);
}

void TestWorkspaceShellASessionThatCannotBeSavedSaysUnsavedWorkIsUnprotected() {
  util::CrashPointControl::Install();
  TemporaryDirectory temp_dir;
  ScopedAppHomes homes(temp_dir.path() / "state", temp_dir.path() / "config");
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "notes.txt", "base text\n");
  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), "the project opens");
  WorkspaceShellTestAccess::OpenFile(shell, root / "notes.txt");
  WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  WorkspaceShellTestAccess::SaveWorkspaceSession(shell);
  const auto warning = [&shell]() -> std::string {
    (void)shell.HandleScheduledWake();
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      if (row.message.starts_with("Could not save ")) {
        return row.message;
      }
    }
    return {};
  };
  const auto failing = [](const std::string& file, const std::function<void()>& write) {
    std::string arm_error;
    Expect(util::CrashPointControl::Arm("fail=ENOSPC:durable.writing@" + file + " (staging)", &arm_error),
           "armed: " + arm_error);
    write();
    util::CrashPointControl::Disarm();
  };

  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("unsaved ");
  failing("session", [&] { WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell); });
  std::string said = warning();
  Expect(said.find("session state") != std::string::npos && said.find("space") != std::string::npos &&
             said.find("crash") != std::string::npos,
         "a session the disk cannot take says so and what it costs: '" + said + "'");
  WorkspaceShellTestAccess::FlushPendingStateWrites(shell);
  const util::JsonValue unlanded = WorkspaceShellTestAccess::ControlQuery(shell, "persistence");
  Expect(unlanded["writesSettled"].AsBool() && !unlanded["staged"].AsBool() && unlanded["writeFailing"].AsBool(),
         "a session write that settled by failing is not staged: the kill oracle reads staged as protected");
  const bool retried =
      WaitUntil([&]() { return warning().empty(); }, std::chrono::milliseconds(5000), std::chrono::milliseconds(50));
  Expect(retried, "with nothing else written and no edit, the failed session is retried until it lands, which "
                  "takes the warning down");
  WorkspaceShellTestAccess::FlushPendingStateWrites(shell);
  Expect(WorkspaceShellTestAccess::ControlQuery(shell, "persistence")["staged"].AsBool(), "and once it lands, staged");

  util::SetCrashPointHook(nullptr);
}

void TestWorkspaceShellBannerActionCommandPressesTheActiveTabsBanner() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "base text\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);

  auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "banner-action Reload");
  Expect(!outcome.ok && outcome.error.find("no banner") != std::string::npos,
         "with no banner on the tab the command rejects saying so: " + outcome.error);

  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("edited ");
  const std::string external = "written by something else entirely\n";
  WriteFile(source, external);
  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "save");
  Expect(!outcome.ok, "the save is refused by the external change");
  Expect(WorkspaceShellTestAccess::HasExternalChangeBanner(shell, source),
         "the refused save raises the banner");

  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "banner-action Merge");
  Expect(!outcome.ok && outcome.error.find("Merge") != std::string::npos,
         "a label the banner does not offer is rejected by name: " + outcome.error);
  Expect(WorkspaceShellTestAccess::HasExternalChangeBanner(shell, source),
         "a rejected press leaves the banner up");

  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "banner-action reload");
  Expect(outcome.ok, "Reload is pressed case-insensitively: " + outcome.error);
  Expect(!WorkspaceShellTestAccess::HasExternalChangeBanner(shell, source),
         "Reload takes the banner down");
  Expect(!WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "Reload replaces the buffer with the file on disk");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).SerializeDocumentText() == external,
         "the buffer holds the external content after Reload");

  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("mine ");
  WriteFile(source, "changed again, longer than before\n");
  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "save");
  Expect(!outcome.ok && WorkspaceShellTestAccess::HasExternalChangeBanner(shell, source),
         "a second external change refuses the save again");
  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "banner-action Keep my edits");
  Expect(outcome.ok, "Keep my edits is pressed: " + outcome.error + " banners=" +
                         WorkspaceShellTestAccess::DescribeEditorBanners(shell));
  Expect(!WorkspaceShellTestAccess::HasExternalChangeBanner(shell, source), "Keep my edits takes the banner down");
  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "save");
  Expect(outcome.ok, "and the next save goes through: " + outcome.error);
  Expect(ReadFile(source).find("mine ") != std::string::npos &&
             ReadFile(source).find("changed again") == std::string::npos,
         "writing the buffer over the external content: " + ReadFile(source));
  Expect(!WorkspaceShellTestAccess::ActiveEditor(shell).dirty(), "the buffer is clean after the save");
}

void TestWorkspaceShellPromptCancelButtonDoesNotExecuteAction() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.cpp";
  WriteFile(source, "l1\nl2\nl3\nl4\nl5\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false),
         "fixture project should open");
  WorkspaceShellTestAccess::OpenFile(shell, source);

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::SaveAs, {}),
         "Save As should run");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "Save As should open its prompt");
  WorkspaceShellTestAccess::SetPromptSurfaceInput(shell, "copy.cpp");

  WorkspaceShellTestAccess::ConfirmPromptSurface(shell, 1);

  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "cancelling should dismiss the modal");
  Expect(!std::filesystem::exists(root / "copy.cpp") &&
             WorkspaceShellTestAccess::ActiveEditor(shell).path() == source,
         "cancelling Save As must NOT save (the action must not execute)");
}

void TestWorkspaceShellRenamePromptRetargetsDiagnostics() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "alpha\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  Expect(WorkspaceShellTestAccess::PublishDiagnostics(
             shell, "linter", source,
             {microide::editor::Diagnostic{
                 .range =
                     microide::editor::SelectionRange{
                         .start = microide::editor::TextPosition{.line = 0, .column = 0},
                         .end = microide::editor::TextPosition{.line = 0, .column = 5},
                     },
                 .severity = microide::editor::DiagnosticSeverity::Warning,
                 .message = "rename warning",
             }}),
         "rename diagnostics fixture should publish a diagnostic for the source file");

  WorkspaceShellTestAccess::ShowProblemsSidebar(shell);
  Expect(WorkspaceShellTestAccess::ProblemsSidebarEntries(shell).size() == 2 &&
             WorkspaceShellTestAccess::ProblemsSidebarEntries(shell)[1].detail_label ==
                 "1:1",
         "rename diagnostics fixture should expose the original problems entry");

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, source, "renamed.txt");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  const std::filesystem::path renamed = root / "renamed.txt";
  Expect(std::filesystem::is_regular_file(renamed),
         "rename diagnostics flow should create the destination path");
  Expect(WorkspaceShellTestAccess::DiagnosticsForPath(shell, source) == nullptr,
         "rename diagnostics flow should remove diagnostics from the old path");
  const auto* renamed_diagnostics = WorkspaceShellTestAccess::DiagnosticsForPath(shell, renamed);
  Expect(renamed_diagnostics != nullptr && renamed_diagnostics->size() == 1 &&
             renamed_diagnostics->front().path == renamed.lexically_normal() &&
             renamed_diagnostics->front().message == "rename warning",
         "rename diagnostics flow should retarget diagnostics to the new path");
  Expect(WorkspaceShellTestAccess::ProblemsSidebarEntries(shell).size() == 2 &&
             WorkspaceShellTestAccess::ProblemsSidebarEntries(shell)[1].detail_label ==
                 "1:1" &&
             WorkspaceShellTestAccess::ProblemsSidebarEntries(shell)[0].primary_label == "renamed.txt",
         "rename diagnostics flow should refresh the Problems sidebar entry");
}

void TestWorkspaceShellRenamePromptPasteShortcutUsesSharedTextInputPath() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "alpha\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, source, "");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "rename prompt paste fixture should open the rename prompt");

  WorkspaceShellTestAccess::SetClipboardTextReader(
      shell, []() -> std::optional<std::string> { return std::string("renamed.txt"); });

  Expect(SendKeyDown(shell, SDLK_V, SDL_KMOD_CTRL),
         "Ctrl+V should be handled by the rename prompt");
  Expect(WorkspaceShellTestAccess::PromptSurfaceInput(shell) == "renamed.txt",
         "Ctrl+V should route clipboard text through the shared prompt text-input path");
}

void TestWorkspaceShellDeletePromptDiscardsDirtyTabs() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "trash-me.txt";
  WriteFile(source, "original text\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_data_home = temp_dir.path() / "xdg-data-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_data_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", xdg_data_home.string());

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("discarded ");

  WorkspaceShellTestAccess::PrepareDeletePrompt(shell, source);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "delete prompt should remain open while waiting on dirty confirmation");
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "delete should show a dirty confirmation instead of blocking");

  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 1);

  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "delete discard flow should close the dirty confirmation");
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "delete discard flow should close the delete prompt");
  Expect(!std::filesystem::exists(source),
         "delete discard flow should remove the project path");
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).empty(),
         "delete discard flow should close affected tabs");

  const std::filesystem::path trash_files = xdg_data_home / "Trash" / "files";
  const auto trashed_file = FirstRegularFileIn(trash_files);
  Expect(trashed_file.has_value(), "delete discard flow should create a trash entry");
  Expect(ReadFile(*trashed_file) == "original text\n",
         "delete discard flow should discard unsaved editor changes before trashing");
}

void TestARefusedRenameShowsWhyAfterDiscard() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "a.txt";
  WriteFile(source, "a\n");
  WriteFile(root / "taken.txt", "b\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("unsaved ");
  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, source, "taken.txt");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell), "the rename asks about the unsaved text");
  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 1);
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell) && WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "once answered, the rename prompt with its refusal is on top");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty(), "and the refused rename discarded nothing");
}

void TestAChordOverTheUnsavedChangesPromptAnswersNothing() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path source = temp_dir.path() / "project" / "a.txt";
  WriteFile(source, "a\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, source.parent_path());
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("unsaved ");
  WorkspaceShellTestAccess::RequestCloseTab(shell, 0);
  for (const SDL_Keymod held : {SDL_KMOD_CTRL, SDL_KMOD_ALT}) {
    (void)SendKeyDown(shell, SDLK_D, held);
    Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell), "a shortcut on D is not the answer Discard");
  }
  (void)SendKeyDown(shell, SDLK_D, SDL_KMOD_NONE);
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell), "the plain letter is");
}

void TestWorkspaceShellDeletePromptClearsDiagnostics() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "trash-me.txt";
  WriteFile(source, "original text\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_data_home = temp_dir.path() / "xdg-data-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_data_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedEnvVar scoped_xdg_data_home("XDG_DATA_HOME", xdg_data_home.string());

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  Expect(WorkspaceShellTestAccess::PublishDiagnostics(
             shell, "linter", source,
             {microide::editor::Diagnostic{
                 .range =
                     microide::editor::SelectionRange{
                         .start = microide::editor::TextPosition{.line = 0, .column = 0},
                         .end = microide::editor::TextPosition{.line = 0, .column = 7},
                     },
                 .severity = microide::editor::DiagnosticSeverity::Error,
                 .message = "delete error",
             }}),
         "delete diagnostics fixture should publish a diagnostic for the doomed file");

  WorkspaceShellTestAccess::ShowProblemsSidebar(shell);
  Expect(WorkspaceShellTestAccess::ProblemsSidebarEntries(shell).size() == 2,
         "delete diagnostics fixture should expose one Problems entry before deletion");

  WorkspaceShellTestAccess::PrepareDeletePrompt(shell, source);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  Expect(!std::filesystem::exists(source),
         "delete diagnostics flow should remove the doomed path");
  Expect(WorkspaceShellTestAccess::DiagnosticsForPath(shell, source) == nullptr,
         "delete diagnostics flow should clear diagnostics for the deleted path");
  Expect(WorkspaceShellTestAccess::ProblemsSidebarEntries(shell).empty(),
         "delete diagnostics flow should remove stale Problems entries");
}

void TestWorkspaceShellDiscardAllGitPromptDiscardsWorkingTreeChanges() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  CopyTree(FixturePath("diff/git/base"), root);
  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");

  const std::filesystem::path modified = root / "README.md";
  const std::filesystem::path deleted = root / "src/session.cpp";
  const std::filesystem::path staged_added = root / "src/new_panel.cpp";
  const std::filesystem::path untracked = root / "scratch.txt";
  WriteFile(modified, ReadFile(modified) + "\nthrowaway change\n");
  std::filesystem::remove(deleted);
  WriteFile(staged_added, "int meaning = 42;\n");
  WriteFile(untracked, "scratch\n");
  RequireGitCommandSuccess(root, {"add", "-A"}, "prepare staged changes");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  {
    (void)SettleGitSidebarRefresh(shell);
  }
  WorkspaceShellTestAccess::PrepareDiscardAllGitPrompt(shell);

  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "discard all should show a confirmation prompt");
  Expect(WorkspaceShellTestAccess::PromptSurfaceTitle(shell) == "Discard All Changes",
         "discard all prompt should have the expected title");
  Expect(WorkspaceShellTestAccess::PromptSurfaceMessage(shell).find("tracked, untracked, and conflicted") !=
             std::string::npos,
         "discard all prompt should describe the destructive scope");

  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  WorkspaceShellTestAccess::SettleGitWork(shell);

  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "discard all should close the confirmation prompt after success");
  Expect(ReadFile(modified) == ReadFile(FixturePath("diff/git/base/README.md")),
         "discard all should restore modified tracked files");
  Expect(std::filesystem::exists(deleted),
         "discard all should restore deleted tracked files");
  Expect(!std::filesystem::exists(staged_added),
         "discard all should remove staged added files");
  Expect(!std::filesystem::exists(untracked),
         "discard all should remove untracked files");
}

void TestWorkspaceShellDiscardAllGitPromptBlocksDirtyEditors() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  std::filesystem::create_directories(root);
  const std::filesystem::path file_path = root / "notes.txt";
  WriteFile(file_path, "original\n");
  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");

  WriteFile(file_path, "on disk change\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, file_path);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("dirty ");
  WorkspaceShellTestAccess::RefreshGitSidebar(shell);
  {
    (void)SettleGitSidebarRefresh(shell);
  }

  WorkspaceShellTestAccess::PrepareDiscardAllGitPrompt(shell);
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "discard all should show a prompt before the destructive action");

  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  WorkspaceShellTestAccess::SettleGitWork(shell);

  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "blocked discard all should close the confirmation prompt");
  Expect(ReadFile(file_path) == "on disk change\n",
         "blocked bulk discard should leave working-tree files untouched");
}

void TestWorkspaceShellDiscardAllGitPromptReconcilesOpenTabs() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  CopyTree(FixturePath("diff/git/base"), root);
  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");

  const std::filesystem::path modified = root / "README.md";
  const std::filesystem::path deleted = root / "src/session.cpp";
  const std::filesystem::path staged_added = root / "src/new_panel.cpp";
  const std::filesystem::path untracked = root / "scratch.txt";

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, modified);
  WorkspaceShellTestAccess::OpenFile(shell, deleted);

  WriteFile(modified, ReadFile(modified) + "\nthrowaway change\n");
  std::filesystem::remove(deleted);
  WriteFile(staged_added, "int meaning = 42;\n");
  WriteFile(untracked, "scratch\n");
  WorkspaceShellTestAccess::OpenFile(shell, staged_added);
  WorkspaceShellTestAccess::OpenFile(shell, untracked);
  RequireGitCommandSuccess(root, {"add", "-A"}, "prepare staged changes");

  WorkspaceShellTestAccess::ShowGitSidebar(shell);
  {
    (void)SettleGitSidebarRefresh(shell);
  }
  WorkspaceShellTestAccess::PrepareDiscardAllGitPrompt(shell);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  WorkspaceShellTestAccess::SettleGitWork(shell);

  const auto find_tab_index = [&](const std::filesystem::path& path) -> std::optional<std::size_t> {
    const auto& tabs = WorkspaceShellTestAccess::OpenTabs(shell);
    const std::filesystem::path normalized = path.lexically_normal();
    for (std::size_t i = 0; i < tabs.size(); ++i) {
      if (tabs[i].path == normalized) {
        return i;
      }
    }
    return std::nullopt;
  };

  const auto modified_tab = find_tab_index(modified);
  const auto deleted_tab = find_tab_index(deleted);

  Expect(!find_tab_index(staged_added).has_value(),
         "bulk discard should close open tabs for removed staged-added files");
  Expect(!find_tab_index(untracked).has_value(),
         "bulk discard should close open tabs for removed untracked files");
  Expect(modified_tab.has_value(),
         "bulk discard should keep tracked modified files open");
  Expect(deleted_tab.has_value(),
         "bulk discard should keep restored tracked files open");

  if (modified_tab.has_value()) {
    WorkspaceShellTestAccess::ActivateTab(shell, *modified_tab);
    const auto& modified_lines = WorkspaceShellTestAccess::ActiveEditor(shell).lines().Snapshot();
    Expect(std::find(modified_lines.begin(), modified_lines.end(), "throwaway change") ==
               modified_lines.end(),
           "bulk discard should reload open modified tabs from the restored file");
  }

  if (deleted_tab.has_value()) {
    WorkspaceShellTestAccess::ActivateTab(shell, *deleted_tab);
    Expect(WorkspaceShellTestAccess::ActiveEditor(shell).path() == deleted.lexically_normal(),
           "bulk discard should leave restored tracked files attached to their editor tabs");
  }
}

void TestWorkspaceShellRenamePreservesWorkingTreeCompareState() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "compare.txt";
  WriteFile(source, "zero\none\ntwo\nthree\n");

  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  WriteFile(source, "zero\none changed\ntwo changed\nthree changed\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"),
         "working-tree comparison should open");

  auto& compare = WorkspaceShellTestAccess::ActiveCompare(shell);
  const std::size_t expected_row =
      compare.model.rows.empty() ? 0 : std::min<std::size_t>(2, compare.model.rows.size() - 1);
  compare.selected_row = expected_row;
  compare.scroll_row = 2;
  compare.horizontal_scroll = 5;

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, root / "src", "renamed-src");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  const std::filesystem::path renamed = root / "renamed-src" / "compare.txt";
  Expect(std::filesystem::is_regular_file(renamed),
         "rename should create the working-tree compare destination path");

  const auto& rebuilt = WorkspaceShellTestAccess::ActiveCompare(shell);
  Expect(rebuilt.path == renamed.lexically_normal(),
         "working-tree compare should retarget to the renamed path");
  Expect(rebuilt.left_path == source.lexically_normal(),
         "working-tree compare should keep reading historical content from the original path");
  Expect(rebuilt.right_path == renamed.lexically_normal(),
         "working-tree compare should retarget only the working-tree side to the renamed path");
  Expect(rebuilt.commit_hash == "HEAD",
         "working-tree compare should preserve the left-side ref");
  Expect(rebuilt.right_ref == "WORKTREE",
         "working-tree compare should stay attached to the working tree");
  Expect(rebuilt.left_label == "HEAD",
         "working-tree compare should preserve the left label");
  Expect(rebuilt.right_label == "Working tree",
         "working-tree compare should preserve the right label");
  Expect(rebuilt.selected_row == expected_row,
         "working-tree compare should preserve the selected row when still valid");
  Expect(rebuilt.scroll_row == 2,
         "working-tree compare should preserve vertical scroll on rename");
  Expect(rebuilt.horizontal_scroll == 5,
         "working-tree compare should preserve horizontal scroll on rename");
  const bool kept_compare_content = std::any_of(
      rebuilt.model.rows.begin(), rebuilt.model.rows.end(), [](const auto& row) {
        return row.left_text == "one" && row.right_text == "one changed";
      });
  Expect(kept_compare_content,
         "working-tree compare should preserve the pre-rename commit-vs-working-tree content");
}

void TestWorkspaceShellRenamePreservesBranchCompareSemantics() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "history.txt";
  WriteFile(source, "base line\n");

  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  WriteFile(source, "head line\n");
  CommitAll(root, "head fixture", "head fixture");

  const auto history = microide::project::CollectGitFileHistory(root,
                                                                platform::LocalProcessLauncher(),
                                                                    source).commits;
  Expect(history.size() == 2, "branch compare fixture should have two commits");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenBranchHeadComparison(shell, source, history[1].hash, "base",
                                                            history[0].hash, "head"),
         "branch comparison should open");

  auto& compare = WorkspaceShellTestAccess::ActiveCompare(shell);
  compare.scroll_row = 3;
  compare.horizontal_scroll = 7;

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, source, "history-renamed.txt");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  const std::filesystem::path renamed = root / "src" / "history-renamed.txt";
  Expect(std::filesystem::is_regular_file(renamed),
         "rename should create the branch compare destination path");

  const auto& rebuilt = WorkspaceShellTestAccess::ActiveCompare(shell);
  Expect(rebuilt.path == renamed.lexically_normal(),
         "branch compare should retarget to the renamed path");
  Expect(rebuilt.left_path == source.lexically_normal(),
         "branch compare should keep the original left-side commit path after rename");
  Expect(rebuilt.right_path == source.lexically_normal(),
         "branch compare should keep the original right-side commit path after rename");
  Expect(rebuilt.commit_hash == history[1].hash,
         "branch compare should preserve the left-side ref");
  Expect(rebuilt.right_ref == history[0].hash,
         "branch compare should preserve the right-side ref");
  Expect(rebuilt.left_label == "base",
         "branch compare should preserve the left label");
  Expect(rebuilt.right_label == "head",
         "branch compare should preserve the right label");
  Expect(rebuilt.persistable,
         "branch compare should remain session-persistable after rename");
  Expect(rebuilt.scroll_row == 3,
         "branch compare should preserve vertical scroll on rename");
  Expect(rebuilt.horizontal_scroll == 7,
         "branch compare should preserve horizontal scroll on rename");
  const bool kept_compare_content = std::any_of(
      rebuilt.model.rows.begin(), rebuilt.model.rows.end(), [](const auto& row) {
        return row.left_text == "base line" && row.right_text == "head line";
      });
  Expect(kept_compare_content,
         "branch compare should preserve the original commit content after rename");
}

void TestWorkspaceShellRenamePreservesMergeTabState() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base,
            "alpha long content 0123456789 abcdefghijklmnopqrstuvwxyz alpha long content "
            "0123456789 abcdefghijklmnopqrstuvwxyz\none\ntwo\nthree\nfour\nshared\nsix\n");
  WriteFile(incoming,
            "incoming long content 0123456789 abcdefghijklmnopqrstuvwxyz incoming long content "
            "0123456789 abcdefghijklmnopqrstuvwxyz\none\ntwo\nthree\nfour\nshared\nsix\n");
  WriteFile(current,
            "current long content 0123456789 abcdefghijklmnopqrstuvwxyz current long content "
            "0123456789 abcdefghijklmnopqrstuvwxyz\none\ntwo\nthree\nfour\nshared\nsix\n");
  WriteFile(output,
            "alpha long content 0123456789 abcdefghijklmnopqrstuvwxyz alpha long content "
            "0123456789 abcdefghijklmnopqrstuvwxyz\none\ntwo\nthree\nfour\nshared\nsix\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open");

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  const std::size_t expected_hunk = 0;
  merge.selected_hunk = expected_hunk;
  merge.left_divider_fraction = 0.28f;
  merge.right_divider_fraction = 0.76f;
  merge.result_viewport.MoveCursorTo(5, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "manual "),
         "rename merge fixture should allow manual result edits before rename");
  merge.scroll_row = 4;
  merge.horizontal_scroll = 6;
  merge.result_viewport.SetScrollLine(4);
  merge.result_viewport.SetHorizontalScroll(6);

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, output, "resolved.txt");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  if (WorkspaceShellTestAccess::DirtyPromptVisible(shell)) {
    WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);
  }

  const std::filesystem::path renamed = root / "resolved.txt";
  Expect(std::filesystem::is_regular_file(renamed),
         "rename should create the merge output destination path");

  const auto& rebuilt = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(rebuilt.output_path == renamed.lexically_normal(),
         "merge tab should retarget the output path on rename");
  Expect(rebuilt.selected_hunk == expected_hunk,
         "merge tab should preserve the selected hunk on rename");
  Expect(rebuilt.scroll_row == 4,
         "merge tab should preserve vertical scroll on rename");
  Expect(rebuilt.horizontal_scroll == 6,
         "merge tab should preserve horizontal scroll on rename");
  Expect(std::fabs(rebuilt.left_divider_fraction - 0.28f) < 0.0001f,
         "merge tab should preserve the left divider fraction on rename");
  Expect(std::fabs(rebuilt.right_divider_fraction - 0.76f) < 0.0001f,
         "merge tab should preserve the right divider fraction on rename");
  Expect(rebuilt.persistable,
         "merge tab should preserve its persistable flag on rename");
  Expect(rebuilt.result_viewport.lines()[5] == "manual shared",
         "merge tab should preserve the live result buffer across rename");
}

void TestWorkspaceShellQuitDoesNotPromptForDirtyTabs() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root_a = temp_dir.path() / "alpha-project";
  const std::filesystem::path root_b = temp_dir.path() / "beta-project";
  const std::filesystem::path file_a = root_a / "alpha.txt";
  const std::filesystem::path file_b = root_b / "beta.txt";
  WriteFile(file_a, "alpha\n");
  WriteFile(file_b, "beta\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root_a, false, false),
         "first project should open");
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("saved ");

  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root_b, false, false),
         "second project should open");
  WorkspaceShellTestAccess::OpenFile(shell, file_b);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("saved ");

  shell.RequestQuit();

  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "quit with dirty tabs should not show the dirty prompt");
  Expect(ReadFile(file_a) == "alpha\n",
         "quit should not flush unsaved file-backed changes to disk");
  Expect(ReadFile(file_b) == "beta\n",
         "quit should leave file-backed dirty tabs unsaved on disk");
  Expect(shell.ConsumeQuitRequested(),
         "quit should set the pending quit request immediately");
}

void TestWorkspaceShellCloseInactiveDirtyProjectPreservesOriginalActiveProject() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root_a = temp_dir.path() / "alpha-project";
  const std::filesystem::path root_b = temp_dir.path() / "beta-project";
  const std::filesystem::path root_c = temp_dir.path() / "gamma-project";
  const std::filesystem::path file_a = root_a / "alpha.txt";
  WriteFile(file_a, "alpha\n");
  WriteFile(root_b / "beta.txt", "beta\n");
  WriteFile(root_c / "gamma.txt", "gamma\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root_a, false, false),
         "first project should open");
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("saved ");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root_b, false, false),
         "second project should open");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root_c, false, false),
         "third project should open");

  WorkspaceShellTestAccess::RequestCloseProject(shell, 0);
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "closing an inactive dirty project should show the dirty prompt");

  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);

  Expect(WorkspaceShellTestAccess::ProjectRoots(shell) ==
             std::vector<std::filesystem::path>{root_b.lexically_normal(),
                                                root_c.lexically_normal()},
         "closing an inactive dirty project should remove only the requested project");
  Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == root_c.lexically_normal(),
         "closing an inactive dirty project should restore the original active project");
  Expect(ReadFile(file_a) == "saved alpha\n",
         "closing an inactive dirty project should save that project's dirty tabs first");
}

void TestWorkspaceShellQuitWithSavePersistsInactiveDirtyProject() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root_a = temp_dir.path() / "alpha-project";
  const std::filesystem::path root_b = temp_dir.path() / "beta-project";
  const std::filesystem::path file_a = root_a / "alpha.txt";
  const std::filesystem::path file_b = root_b / "beta.txt";
  WriteFile(file_a, "alpha\n");
  WriteFile(file_b, "beta\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root_a, false, false),
         "first project should open");
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("saved ");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root_b, false, false),
         "second project should open");

  WorkspaceShellTestAccess::ShowDirtyPromptForQuit(shell);
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "quitting with an inactive dirty project should show the quit dirty prompt");

  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);

  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "confirming save-and-quit should dismiss the dirty prompt");
  Expect(ReadFile(file_a) == "saved alpha\n",
         "save-and-quit should persist the inactive project's dirty tab");
  Expect(ReadFile(file_b) == "beta\n",
         "save-and-quit should leave the clean project's file untouched");
  Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == root_b.lexically_normal(),
         "save-and-quit should restore the originally active project");
  Expect(shell.ConsumeQuitRequested(),
         "save-and-quit should set the pending quit request");
}

void OpenFileDirtiedOnlyInNonFocusedGroup(WorkspaceShell& shell,
                                          const std::filesystem::path& root,
                                          const std::filesystem::path& file_a,
                                          const std::filesystem::path& file_b) {
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false),
         "non-focused-group fixture should open the project");
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(
             shell, microide::workspace::EditorSplitOrientation::Vertical),
         "splitting the editor group should succeed");
  Expect(WorkspaceShellTestAccess::FocusedGroupIndex(shell) == 1, "the new group should be focused");
  WorkspaceShellTestAccess::OpenFile(shell, file_b);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("edited ");
  Expect(WorkspaceShellTestAccess::FocusOtherEditorGroup(shell), "focus should return to group 0");
  Expect(WorkspaceShellTestAccess::FocusedGroupIndex(shell) == 0, "group 0 should be focused");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 1).dirty(),
         "file_b should be dirty in the non-focused group 1");
  Expect(!WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).dirty(),
         "file_a should be clean in the focused group 0");
}

void TestWorkspaceShellQuitWithSaveFlushesNonFocusedGroupDirtyTab() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "a.txt";
  const std::filesystem::path file_b = root / "b.txt";
  WriteFile(file_a, "aaa\n");
  WriteFile(file_b, "bbb\n");

  WorkspaceShell shell;
  OpenFileDirtiedOnlyInNonFocusedGroup(shell, root, file_a, file_b);

  WorkspaceShellTestAccess::ShowDirtyPromptForQuit(shell);
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "quitting with a non-focused-group dirty tab should show the quit prompt");
  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);

  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "confirming save-and-quit should dismiss the prompt");
  Expect(ReadFile(file_b) == "edited bbb\n",
         "save-and-quit must flush the non-focused split group's dirty tab to disk");
  Expect(shell.ConsumeQuitRequested(), "save-and-quit should set the pending quit request");
}

void TestWorkspaceShellQuitPromptCountIncludesNonFocusedGroupDirtyTab() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "a.txt";
  const std::filesystem::path file_b = root / "b.txt";
  WriteFile(file_a, "aaa\n");
  WriteFile(file_b, "bbb\n");

  WorkspaceShell shell;
  OpenFileDirtiedOnlyInNonFocusedGroup(shell, root, file_a, file_b);

  WorkspaceShellTestAccess::ShowDirtyPromptForQuit(shell);
  Expect(WorkspaceShellTestAccess::DirtyPromptCount(shell) == 1,
         "the quit-prompt count must include the non-focused split group's dirty tab");
}

void TestWorkspaceShellDeletePromptsForNonFocusedGroupDirtyTab() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "a.txt";
  const std::filesystem::path file_b = root / "b.txt";
  WriteFile(file_a, "aaa\n");
  WriteFile(file_b, "bbb\n");

  WorkspaceShell shell;
  OpenFileDirtiedOnlyInNonFocusedGroup(shell, root, file_a, file_b);

  WorkspaceShellTestAccess::PrepareDeletePrompt(shell, file_b);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "deleting a path with a dirty buffer in a non-focused split must prompt first");
  Expect(std::filesystem::exists(file_b),
         "the file must not be deleted while the non-focused dirty buffer is unresolved");
}

void TestWorkspaceShellEditorBreadcrumbUsesRelativePathForLargeFixtures() {
  WorkspaceShell shell;
  const std::filesystem::path project_root = FixturePath("large");
  const std::filesystem::path file_path = FixturePath("large/code/large_sample.cpp");
  WorkspaceShellTestAccess::SetProjectRoot(shell, project_root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, file_path);

  const std::string breadcrumb = WorkspaceShellTestAccess::BreadcrumbLabel(shell);
  Expect(breadcrumb == "code/large_sample.cpp",
         "editor breadcrumbs should no longer append a large-file mode marker");
}

void TestWorkspaceShellBreadcrumbCacheInvalidatesOnTabSwitch() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root / "a");
  std::filesystem::create_directories(root / "b");
  const std::filesystem::path first = root / "a" / "first.txt";
  const std::filesystem::path second = root / "b" / "second.txt";
  WriteFile(first, "one\n");
  WriteFile(second, "two\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, first);
  Expect(WorkspaceShellTestAccess::BreadcrumbLabel(shell) == "a/first.txt",
         "breadcrumb reflects the first opened file");

  Expect(WorkspaceShellTestAccess::BreadcrumbLabel(shell) == "a/first.txt",
         "an unchanged breadcrumb repaint reuses the cached label");

  WorkspaceShellTestAccess::OpenFile(shell, second);
  Expect(WorkspaceShellTestAccess::BreadcrumbLabel(shell) == "b/second.txt",
         "switching the active tab rebuilds the breadcrumb, not served stale");
}

void TestWorkspaceShellAToolTabsPathRowReadsItsTitle() {
  using microide::workspace::ActionId;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file = root / "a" / "first.txt";
  WriteFile(file, "one\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, file);
  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::OpenSettings, {}), "Settings opens as a tab");
  Expect(WorkspaceShellTestAccess::BreadcrumbLabel(shell) == "Settings",
         "the Settings tab's path row reads Settings, not the welcome page's: '" +
             WorkspaceShellTestAccess::BreadcrumbLabel(shell) + "'");
  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::OpenKeyboardShortcuts, {}),
         "Keyboard Shortcuts opens as a tab");
  Expect(WorkspaceShellTestAccess::BreadcrumbLabel(shell) == "Keyboard Shortcuts",
         "moving from one tool tab to the other rebuilds the row: '" +
             WorkspaceShellTestAccess::BreadcrumbLabel(shell) + "'");
  WorkspaceShellTestAccess::OpenFile(shell, file);
  Expect(WorkspaceShellTestAccess::BreadcrumbLabel(shell) == "a/first.txt", "and a file's row is its path again");
}

void TestWorkspaceShellRenamePromptMouseClickPositionsCaret() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "base\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, source, "renamed-long-name.txt");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "rename prompt should be visible after setup");
  Expect(WorkspaceShellTestAccess::PromptSurfaceInput(shell) == "renamed-long-name.txt",
         "rename prompt should hold the proposed name");
  const std::size_t initial_caret = WorkspaceShellTestAccess::PromptSurfaceInputCaret(shell);
  Expect(initial_caret == std::string_view("renamed-long-name.txt").size(),
         "caret should default to end of text after PrepareRenamePrompt");

  const SDL_FRect input_rect = WorkspaceShellTestAccess::PromptSurfaceInputRect(shell);
  const float left_x = input_rect.x + 8.0f;
  const float mid_y = input_rect.y + input_rect.h * 0.5f;
  Expect(SendMouseDown(shell, left_x, mid_y, SDL_BUTTON_LEFT, 1),
         "mouse-down in prompt input should be handled");
  const std::size_t after_click_caret =
      WorkspaceShellTestAccess::PromptSurfaceInputCaret(shell);
  Expect(after_click_caret < initial_caret,
         "click near left edge should move caret toward start");
  Expect(!WorkspaceShellTestAccess::PromptSurfaceInputSelection(shell).has_value(),
         "single click should not create a selection");
  Expect(SendMouseUp(shell, left_x, mid_y, SDL_BUTTON_LEFT),
         "mouse-up after click in prompt input should be handled");

  const float double_click_x = input_rect.x + 20.0f;
  Expect(SendMouseDown(shell, double_click_x, mid_y, SDL_BUTTON_LEFT, 2),
         "double-click in prompt input should be handled");
  const auto selection = WorkspaceShellTestAccess::PromptSurfaceInputSelection(shell);
  Expect(selection.has_value(), "double-click should create a word selection");
  Expect(SendMouseUp(shell, double_click_x, mid_y, SDL_BUTTON_LEFT),
         "mouse-up after double-click should be handled");

  Expect(SendMouseDown(shell, double_click_x, mid_y, SDL_BUTTON_LEFT, 3),
         "triple-click in prompt input should be handled");
  const auto triple_selection = WorkspaceShellTestAccess::PromptSurfaceInputSelection(shell);
  Expect(triple_selection.has_value() && triple_selection->first == 0 &&
             triple_selection->second == WorkspaceShellTestAccess::PromptSurfaceInput(shell).size(),
         "triple-click should select the entire input");
  Expect(SendMouseUp(shell, double_click_x, mid_y, SDL_BUTTON_LEFT),
         "mouse-up after triple-click should be handled");
}

void TestWorkspaceShellPickRowIsClickableOverAMaximizedPanel() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::EnsureTerminalTab(shell);
  WorkspaceShellTestAccess::SetFocusPanel(shell);
  WorkspaceShellTestAccess::TogglePanelMaximizedForTest(shell);
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);
  Expect(WorkspaceShellTestAccess::PanelMaximized(shell), "the panel fills the window");

  std::vector<microide::workspace::LaunchConfig> configs;
  configs.push_back({.name = "Run pytest", .type = "debugpy", .request = "launch"});
  configs.push_back({.name = "Attach to server", .type = "debugpy", .request = "attach"});
  configs.push_back({.name = "Debug binary", .type = "lldb", .request = "launch"});
  WorkspaceShellTestAccess::SeedLaunchConfigs(shell, configs);
  WorkspaceShellTestAccess::OpenLaunchConfigPicker(shell);
  Expect(WorkspaceShellTestAccess::SelectedLaunchConfigIndex(shell) == 0, "the first config is the selected one");

  const SDL_FPoint third = WorkspaceShellTestAccess::ActiveOverlayRowCenter(shell, 2);
  Expect(SendMouseDown(shell, third.x, third.y, SDL_BUTTON_LEFT), "a click on the pick's third row");
  Expect(WorkspaceShellTestAccess::SelectedLaunchConfigIndex(shell) == 2,
         "chooses that row, where the pick is painted over the maximized panel: " +
             std::to_string(WorkspaceShellTestAccess::SelectedLaunchConfigIndex(shell)));
  Expect(!WorkspaceShellTestAccess::OverlayVisible(shell), "and the pick closes on the choice");
}

void TestWorkspaceShellLaunchConfigPicker() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);

  std::vector<microide::workspace::LaunchConfig> configs;
  configs.push_back({.name = "Run pytest", .type = "debugpy", .request = "launch"});
  configs.push_back({.name = "Attach to server", .type = "debugpy", .request = "attach"});
  configs.push_back({.name = "Debug binary", .type = "lldb", .request = "launch"});
  WorkspaceShellTestAccess::SeedLaunchConfigs(shell, configs);

  WorkspaceShellTestAccess::OpenLaunchConfigPicker(shell);
  Expect(WorkspaceShellTestAccess::QuickPickMatchLabels(shell).size() == 3,
         "opening the picker should list every launch config");

  WorkspaceShellTestAccess::SetLaunchConfigPickerQuery(shell, "debugpy");
  Expect(WorkspaceShellTestAccess::QuickPickMatchLabels(shell).size() == 2,
         "the query should filter across the type column");

  WorkspaceShellTestAccess::SetLaunchConfigPickerQuery(shell, "ATTACH");
  const auto labels = WorkspaceShellTestAccess::QuickPickMatchLabels(shell);
  Expect(labels.size() == 1 && labels[0] == "Attach to server",
         "the query should match the name column case-insensitively");

  WorkspaceShellTestAccess::SelectAndConfirmLaunchConfig(shell, 0);
  Expect(WorkspaceShellTestAccess::SelectedLaunchConfigIndex(shell) == 1,
         "confirming a filtered match persists the underlying launch-config index");
}

void TestWorkspaceShellClosingNonActiveDirtyTabDoesNotStrandFocus() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path file_a = root / "a.txt";
  const std::filesystem::path file_b = root / "b.txt";
  WriteFile(file_a, "alpha\n");
  WriteFile(file_b, "beta\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, file_a);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("edited ");
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, file_b),
         "second tab should open");
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).size() == 2, "two tabs should be open");
  Expect(WorkspaceShellTestAccess::ActiveTabIndex(shell) == 1, "tab 1 should be active");
  Expect(WorkspaceShellTestAccess::FocusIsEditor(shell), "editor should hold focus");

  WorkspaceShellTestAccess::RequestCloseTab(shell, 0);
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "closing a dirty tab should raise the dirty prompt");
  Expect(WorkspaceShellTestAccess::FocusIsOverlay(shell),
         "the dirty prompt should take focus while visible");

  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 1);

  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "confirming should dismiss the dirty prompt");
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).size() == 1,
         "the non-active tab should be closed");
  Expect(!WorkspaceShellTestAccess::FocusIsOverlay(shell),
         "closing a non-active dirty tab must not strand focus on the hidden overlay");
  Expect(WorkspaceShellTestAccess::FocusIsEditor(shell),
         "focus should return to the editor after the prompt closes");
}

}

void TestWorkspaceShellRenameRetargetsAllEditorGroups() {
  using microide::workspace::EditorSplitOrientation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "shared.txt";
  WriteFile(source, "content\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(
             shell, microide::workspace::EditorSplitOrientation::Vertical),
         "split should create a second group showing the same file");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 2, "two groups after split");
  Expect(WorkspaceShellTestAccess::FocusOtherEditorGroup(shell), "focus back to group 0");

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, source, "renamed.txt");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  const std::filesystem::path renamed = (root / "renamed.txt").lexically_normal();
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 2, "both groups survive the rename");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).path() == renamed,
         "the focused group retargets to the new path");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 1).path() == renamed,
         "the NON-focused split group must also retarget (no stale old path)");
}

void TestWorkspaceShellDeleteClosesTabInAllEditorGroups() {
  using microide::workspace::EditorSplitOrientation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "shared.txt";
  WriteFile(source, "content\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(
             shell, microide::workspace::EditorSplitOrientation::Vertical),
         "split should create a second group showing the same file");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 2, "two groups after split");
  Expect(WorkspaceShellTestAccess::FocusOtherEditorGroup(shell), "focus back to group 0");

  WorkspaceShellTestAccess::PrepareDeletePrompt(shell, source);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  Expect(!std::filesystem::exists(source), "delete should remove the file");
  const std::filesystem::path normalized = source.lexically_normal();
  for (std::size_t gi = 0; gi < WorkspaceShellTestAccess::EditorGroupCount(shell); ++gi) {
    for (const auto& path : WorkspaceShellTestAccess::GroupTabPaths(shell, gi)) {
      Expect(path != normalized, "no editor group may keep the deleted file open");
    }
  }
}

void TestWorkspaceShellRenameRetargetsBackgroundCompareTab() {
  using microide::workspace::EditorSplitOrientation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "compare.txt";
  const std::filesystem::path scratch = root / "scratch.txt";
  WriteFile(source, "zero\none\ntwo\n");
  WriteFile(scratch, "scratch\n");
  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  WriteFile(source, "zero\none changed\ntwo changed\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, scratch);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(
             shell, microide::workspace::EditorSplitOrientation::Vertical),
         "split should create a second group");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 2, "two groups after split");
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"),
         "working-tree comparison should open in the focused (soon background) group");
  Expect(WorkspaceShellTestAccess::ActiveTabIsCompare(shell),
         "the comparison should be the active tab in group 1");
  Expect(WorkspaceShellTestAccess::FocusOtherEditorGroup(shell), "focus back to group 0");
  Expect(WorkspaceShellTestAccess::FocusedGroupIndex(shell) == 0, "group 0 should be focused");

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, root / "src", "renamed-src");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);

  const std::filesystem::path renamed = (root / "renamed-src" / "compare.txt").lexically_normal();
  const std::filesystem::path stale = (root / "src" / "compare.txt").lexically_normal();
  Expect(std::filesystem::is_regular_file(renamed), "rename should create the destination path");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 2, "both groups survive the rename");
  const auto group1_paths = WorkspaceShellTestAccess::GroupTabPaths(shell, 1);
  Expect(std::any_of(group1_paths.begin(), group1_paths.end(),
                     [&](const auto& p) { return p == renamed; }),
         "the background compare tab must retarget to the renamed path");
  Expect(std::none_of(group1_paths.begin(), group1_paths.end(),
                      [&](const auto& p) { return p == stale; }),
         "no background compare tab may keep the old pre-rename path");
}

void TestWorkspaceShellRenameRetargetsBackgroundMergeTab() {
  using microide::workspace::EditorSplitOrientation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  const std::filesystem::path scratch = root / "scratch.txt";
  WriteFile(base, "alpha\none\ntwo\n");
  WriteFile(incoming, "incoming\none\ntwo\n");
  WriteFile(current, "current\none\ntwo\n");
  WriteFile(output, "alpha\none\ntwo\n");
  WriteFile(scratch, "scratch\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, scratch);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(
             shell, microide::workspace::EditorSplitOrientation::Vertical),
         "split should create a second group");
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open in the focused (soon background) group");
  Expect(WorkspaceShellTestAccess::ActiveTabIsMerge(shell),
         "the merge should be the active tab in group 1");
  Expect(WorkspaceShellTestAccess::FocusOtherEditorGroup(shell), "focus back to group 0");
  Expect(WorkspaceShellTestAccess::FocusedGroupIndex(shell) == 0, "group 0 should be focused");

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, output, "resolved.txt");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  if (WorkspaceShellTestAccess::DirtyPromptVisible(shell)) {
    WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);
  }

  const std::filesystem::path renamed = (root / "resolved.txt").lexically_normal();
  Expect(std::filesystem::is_regular_file(renamed), "rename should create the merge output path");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 2, "both groups survive the rename");
  const auto group1_paths = WorkspaceShellTestAccess::GroupTabPaths(shell, 1);
  Expect(std::any_of(group1_paths.begin(), group1_paths.end(),
                     [&](const auto& p) { return p == renamed; }),
         "the background merge tab must retarget its output path on rename");
  Expect(std::none_of(group1_paths.begin(), group1_paths.end(),
                      [&](const auto& p) { return p == output.lexically_normal(); }),
         "no background merge tab may keep the old pre-rename output path");
}

void TestWorkspaceShellDeleteClosesBackgroundCompareAndMergeTabs() {
  using microide::workspace::EditorSplitOrientation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path work = root / "work";
  const std::filesystem::path compare_file = work / "compare.txt";
  const std::filesystem::path base = work / "base.txt";
  const std::filesystem::path incoming = work / "incoming.txt";
  const std::filesystem::path current = work / "current.txt";
  const std::filesystem::path output = work / "result.txt";
  const std::filesystem::path scratch = root / "scratch.txt";
  WriteFile(compare_file, "zero\none\n");
  WriteFile(base, "alpha\none\n");
  WriteFile(incoming, "incoming\none\n");
  WriteFile(current, "current\none\n");
  WriteFile(output, "alpha\none\n");
  WriteFile(scratch, "scratch\n");
  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  WriteFile(compare_file, "zero\none changed\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, scratch);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(
             shell, microide::workspace::EditorSplitOrientation::Vertical),
         "split should create a second group");
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open in the focused (soon background) group");
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, compare_file, "HEAD", "HEAD"),
         "working-tree comparison should open in the focused (soon background) group");
  Expect(WorkspaceShellTestAccess::GroupTabCount(shell, 1) == 3,
         "background group should hold scratch + merge + compare");
  Expect(WorkspaceShellTestAccess::FocusOtherEditorGroup(shell), "focus back to group 0");

  WorkspaceShellTestAccess::PrepareDeletePrompt(shell, work);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  if (WorkspaceShellTestAccess::DirtyPromptVisible(shell)) {
    WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 1);
  }

  Expect(!std::filesystem::exists(work), "delete should remove the work folder");
  const auto group1_paths = WorkspaceShellTestAccess::GroupTabPaths(shell, 1);
  Expect(group1_paths.size() == 1 && group1_paths.front() == scratch.lexically_normal(),
         "delete must close the background compare and merge tabs, leaving only scratch");
}

void TestWorkspaceShellClosingOneViewOfASharedDirtyBufferDoesNotPrompt() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path alpha = root / "alpha.txt";
  const std::filesystem::path beta = root / "beta.txt";
  WriteFile(alpha, "alpha\n");
  WriteFile(beta, "beta\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, alpha);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(
             shell, microide::workspace::EditorSplitOrientation::Vertical),
         "split-right should clone alpha into a second pane");
  Expect(WorkspaceShellTestAccess::FocusedGroupIndex(shell) == 1, "the split is focused");
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("X");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).dirty(),
         "both panes share the dirty buffer");

  WorkspaceShellTestAccess::RequestCloseTab(shell, 0);
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "closing one view of a shared dirty buffer must not prompt");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 1, "the empty pane collapsed");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).lines().LineView(0) == "Xalpha" &&
             WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).dirty(),
         "the surviving pane still holds the edit");

  Expect(WorkspaceShellTestAccess::SplitEditorGroup(
             shell, microide::workspace::EditorSplitOrientation::Vertical),
         "split-right again");
  Expect(WorkspaceShellTestAccess::CloseEditorGroup(shell), "close-group should succeed");
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "closing a pane whose buffer another pane shows must not prompt");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 1, "back to one pane");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "split-right beta.txt"),
         "split-right beta should succeed");
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("Y");
  Expect(WorkspaceShellTestAccess::CloseEditorGroup(shell), "close-group should be accepted");
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "closing the pane holding the last view of a dirty buffer must prompt");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 2, "the pane waits on the prompt");
  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 1);
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell), "Discard dismisses the prompt");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 1, "Discard closes the pane");
  Expect(ReadFile(beta) == "beta\n", "Discard writes nothing");

  WorkspaceShellTestAccess::RequestCloseTab(shell, 0);
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "closing the last view of a dirty buffer prompts");
  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 2);
}

void TestWorkspaceShellPromptFieldSelectsByDragAndShiftClick() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "proj";
  std::filesystem::create_directories(root);
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenPromptSurfaceForTest(shell, workspace::PromptSurfaceState::Action::RenamePath,
                                                     workspace::PromptSurfaceState::Kind::TextInput, root / "a.txt",
                                                     "Rename", "drag me");
  const SDL_FRect field = WorkspaceShellTestAccess::PromptSurfaceInputRect(shell);
  const float y = field.y + field.h * 0.5f;
  const float left = field.x + 2.0f;
  const float right = field.x + field.w - 2.0f;

  Expect(SendMouseDown(shell, left, y, SDL_BUTTON_LEFT), "a press on the field is handled");
  const auto& input = WorkspaceShellTestAccess::PromptSurfaceInputEditor(shell);
  Expect(input.caret() == 0 && !input.HasSelection(), "the press places the caret, selecting nothing");
  for (int i = 1; i <= 4; ++i) {
    SendMouseMotion(shell, left + (right - left) * static_cast<float>(i) / 4.0f, y, SDL_BUTTON_LMASK);
  }
  Expect(input.HasSelection() && input.SelectedText() == "drag me",
         "a drag to the field's end selects the whole text (" + input.SelectedText() + ")");
  SendMouseUp(shell, right, y, SDL_BUTTON_LEFT);
  Expect(input.SelectedText() == "drag me", "the release keeps the selection");

  Expect(SendMouseDown(shell, left, y, SDL_BUTTON_LEFT), "a plain click collapses the selection");
  SendMouseUp(shell, left, y, SDL_BUTTON_LEFT);
  Expect(!input.HasSelection() && input.caret() == 0, "the click placed the caret at the start");
  SDL_Event shift_click{};
  shift_click.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  shift_click.button.button = SDL_BUTTON_LEFT;
  shift_click.button.x = right;
  shift_click.button.y = y;
  shift_click.button.clicks = 1;
  {
    const ScopedHeldModifiers shift(shell, SDL_KMOD_LSHIFT);
    shell.HandleEvent(shift_click);
  }
  SendMouseUp(shell, right, y, SDL_BUTTON_LEFT);
  Expect(input.SelectedText() == "drag me",
         "Shift+click extends the selection from the caret (" + input.SelectedText() + ")");
}

void TestBreakpointsFollowARenamedFileAndFolder() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "proj";
  const std::filesystem::path file = root / "src" / "main.py";
  WriteFile(file, "one = 1\ntwo = 2\nthree = 3\n");
  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), "the project opens");
  auto& breakpoints = WorkspaceShellTestAccess::BreakpointStore(shell);
  breakpoints.Set(file, 1);
  breakpoints.SetCondition(file, 1, "two > 1");

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, file, "app.py");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  const std::filesystem::path renamed = root / "src" / "app.py";
  Expect(std::filesystem::exists(renamed), "the file is renamed");
  const auto* const moved = breakpoints.FindAt(renamed, 1);
  Expect(moved != nullptr && moved->condition == "two > 1", "the breakpoint and its condition follow the file");
  Expect(!breakpoints.HasBreakpoint(file, 1), "none stays under the old name");
  Expect(WorkspaceShellTestAccess::DebugBreakpointRowCount(shell) == 2,
         "the breakpoints list shows it under its heading");

  WorkspaceShellTestAccess::PrepareRenamePrompt(shell, root / "src", "lib");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  Expect(std::filesystem::exists(root / "lib" / "app.py"), "the folder is renamed");
  Expect(breakpoints.HasBreakpoint(root / "lib" / "app.py", 1) && !breakpoints.HasBreakpoint(renamed, 1),
         "the breakpoint follows the file's folder");
}

void RegisterWorkspaceShellPromptTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceShell/ARefusedRenameShowsWhyAfterDiscard",
          TestARefusedRenameShowsWhyAfterDiscard);
  AddTest(tests, "WorkspaceShell/AChordOverTheUnsavedChangesPromptAnswersNothing",
          TestAChordOverTheUnsavedChangesPromptAnswersNothing);
  AddTest(tests, "WorkspaceShell/BreakpointsFollowARenamedFileAndFolder",
          TestBreakpointsFollowARenamedFileAndFolder);
  AddTest(tests, "WorkspaceShell/AMenuIsAsWideAsItsOwnItems", TestWorkspaceShellAMenuIsAsWideAsItsOwnItems);
  AddTest(tests, "WorkspaceShell/CancellingOpenFolderOnHostOpensNothing",
          TestWorkspaceShellCancellingOpenFolderOnHostOpensNothing);
  AddTest(tests, "WorkspaceShell/PromptFieldSelectsByDragAndShiftClick",
          TestWorkspaceShellPromptFieldSelectsByDragAndShiftClick);
  AddTest(tests, "WorkspaceShell/ClosingOneViewOfASharedDirtyBufferDoesNotPrompt",
          TestWorkspaceShellClosingOneViewOfASharedDirtyBufferDoesNotPrompt);
  AddTest(tests, "WorkspaceShell/RenameRetargetsAllEditorGroups",
          TestWorkspaceShellRenameRetargetsAllEditorGroups);
  AddTest(tests, "WorkspaceShell/DeleteClosesTabInAllEditorGroups",
          TestWorkspaceShellDeleteClosesTabInAllEditorGroups);
  AddTest(tests, "WorkspaceShell/RenameRetargetsBackgroundCompareTab",
          TestWorkspaceShellRenameRetargetsBackgroundCompareTab);
  AddTest(tests, "WorkspaceShell/RenameRetargetsBackgroundMergeTab",
          TestWorkspaceShellRenameRetargetsBackgroundMergeTab);
  AddTest(tests, "WorkspaceShell/DeleteClosesBackgroundCompareAndMergeTabs",
          TestWorkspaceShellDeleteClosesBackgroundCompareAndMergeTabs);
  AddTest(tests, "WorkspaceShell/ClosingNonActiveDirtyTabDoesNotStrandFocus",
          TestWorkspaceShellClosingNonActiveDirtyTabDoesNotStrandFocus);
  AddTest(tests, "WorkspaceShell/AReplaceAllThatCannotWriteOneFileKeepsItAndSaysWhich",
          TestWorkspaceShellAReplaceAllThatCannotWriteOneFileKeepsItAndSaysWhich);
  AddTest(tests, "WorkspaceShell/ASessionThatCannotBeSavedSaysUnsavedWorkIsUnprotected",
          TestWorkspaceShellASessionThatCannotBeSavedSaysUnsavedWorkIsUnprotected);
  AddTest(tests, "WorkspaceShell/AKeyThatStartsAFailingSaveIsStillDelivered",
          TestWorkspaceShellAKeyThatStartsAFailingSaveIsStillDelivered);
  AddTest(tests, "WorkspaceShell/ADiskFailureDuringASaveKeepsTheEditAndSaysWhy",
          TestWorkspaceShellADiskFailureDuringASaveKeepsTheEditAndSaysWhy);
  AddTest(tests, "WorkspaceShell/AFailedSaveSaysWhy", TestWorkspaceShellAFailedSaveSaysWhy);
  AddTest(tests, "WorkspaceShell/OpeningAMissingProjectSaysWhy", TestWorkspaceShellOpeningAMissingProjectSaysWhy);
  AddTest(tests, "WorkspaceShell/SavingAReadOnlyFileAsksFirst",
          TestWorkspaceShellSavingAReadOnlyFileAsksFirst);
  AddTest(tests, "WorkspaceShell/DirtyPromptSaveRefusesToClobberAnExternalChange",
          TestWorkspaceShellDirtyPromptSaveRefusesToClobberAnExternalChange);
  AddTest(tests, "WorkspaceShell/RenamePromptSavesDirtyTabs",
          TestWorkspaceShellRenamePromptSavesDirtyTabs);
  AddTest(tests, "WorkspaceShell/TreeClipboardCopiesAndMoves", TestWorkspaceShellTreeClipboardCopiesAndMoves);
  AddTest(tests, "WorkspaceShell/AFolderPastedOnItselfIsCopiedBesideIt",
          TestWorkspaceShellAFolderPastedOnItselfIsCopiedBesideIt);
  AddTest(tests, "WorkspaceShell/ARefusedTreePasteToastsOnce", TestWorkspaceShellARefusedTreePasteToastsOnce);
  AddTest(tests, "WorkspaceShell/PromptCancelButtonDoesNotExecuteAction",
          TestWorkspaceShellPromptCancelButtonDoesNotExecuteAction);
  AddTest(tests, "WorkspaceShell/RenamePromptMouseClickPositionsCaret",
          TestWorkspaceShellRenamePromptMouseClickPositionsCaret);
  AddTest(tests, "WorkspaceShell/RenamePromptRetargetsDiagnostics",
          TestWorkspaceShellRenamePromptRetargetsDiagnostics);
  AddTest(tests, "WorkspaceShell/RenamePromptPasteShortcutUsesSharedTextInputPath",
          TestWorkspaceShellRenamePromptPasteShortcutUsesSharedTextInputPath);
  AddTest(tests, "WorkspaceShell/RenamePreservesWorkingTreeCompareState",
          TestWorkspaceShellRenamePreservesWorkingTreeCompareState);
  AddTest(tests, "WorkspaceShell/RenamePreservesBranchCompareSemantics",
          TestWorkspaceShellRenamePreservesBranchCompareSemantics);
  AddTest(tests, "WorkspaceShell/RenamePreservesMergeTabState",
          TestWorkspaceShellRenamePreservesMergeTabState);
  AddTest(tests, "WorkspaceShell/QuitDoesNotPromptForDirtyTabs",
          TestWorkspaceShellQuitDoesNotPromptForDirtyTabs);
  AddTest(tests, "WorkspaceShell/CloseInactiveDirtyProjectPreservesOriginalActiveProject",
          TestWorkspaceShellCloseInactiveDirtyProjectPreservesOriginalActiveProject);
  AddTest(tests, "WorkspaceShell/QuitWithSavePersistsInactiveDirtyProject",
          TestWorkspaceShellQuitWithSavePersistsInactiveDirtyProject);
  AddTest(tests, "WorkspaceShell/QuitWithSaveFlushesNonFocusedGroupDirtyTab",
          TestWorkspaceShellQuitWithSaveFlushesNonFocusedGroupDirtyTab);
  AddTest(tests, "WorkspaceShell/QuitPromptCountIncludesNonFocusedGroupDirtyTab",
          TestWorkspaceShellQuitPromptCountIncludesNonFocusedGroupDirtyTab);
  AddTest(tests, "WorkspaceShell/DeletePromptsForNonFocusedGroupDirtyTab",
          TestWorkspaceShellDeletePromptsForNonFocusedGroupDirtyTab);
  AddTest(tests, "WorkspaceShell/EditorBreadcrumbUsesRelativePathForLargeFixtures",
          TestWorkspaceShellEditorBreadcrumbUsesRelativePathForLargeFixtures);
  AddTest(tests, "WorkspaceShell/AToolTabsPathRowReadsItsTitle", TestWorkspaceShellAToolTabsPathRowReadsItsTitle);
  AddTest(tests, "WorkspaceShell/BreadcrumbCacheInvalidatesOnTabSwitch",
          TestWorkspaceShellBreadcrumbCacheInvalidatesOnTabSwitch);
  AddTest(tests, "WorkspaceShell/DeletePromptDiscardsDirtyTabs",
          TestWorkspaceShellDeletePromptDiscardsDirtyTabs);
  AddTest(tests, "WorkspaceShell/DeletePromptClearsDiagnostics",
          TestWorkspaceShellDeletePromptClearsDiagnostics);
  AddTest(tests, "WorkspaceShell/DiscardAllGitPromptDiscardsWorkingTreeChanges",
          TestWorkspaceShellDiscardAllGitPromptDiscardsWorkingTreeChanges);
  AddTest(tests, "WorkspaceShell/DiscardAllGitPromptBlocksDirtyEditors",
          TestWorkspaceShellDiscardAllGitPromptBlocksDirtyEditors);
  AddTest(tests, "WorkspaceShell/DiscardAllGitPromptReconcilesOpenTabs",
          TestWorkspaceShellDiscardAllGitPromptReconcilesOpenTabs);
  AddTest(tests, "WorkspaceShell/PickRowIsClickableOverAMaximizedPanel",
          TestWorkspaceShellPickRowIsClickableOverAMaximizedPanel);
  AddTest(tests, "WorkspaceShell/LaunchConfigPicker", TestWorkspaceShellLaunchConfigPicker);
  AddTest(tests, "WorkspaceShell/BannerActionCommandPressesTheActiveTabsBanner",
          TestWorkspaceShellBannerActionCommandPressesTheActiveTabsBanner);
}

}
