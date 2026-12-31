#include "TestSupport.h"
#include "support/SoftwareCanvas.h"

#include "platform/ProcessLauncher.h"
#include "util/CrashPointControl.h"
#include "workspace/CompareInput.h"
#include "workspace/services/SaveFormatterService.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string_view>
#include <string>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::WorkspaceShell;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;

std::vector<std::string> UppercasingFormatter() {
  return {"sed", "s/hello/HELLO/"};
}

std::filesystem::path OpenOneFileProject(WorkspaceShell& shell,
                                         const TemporaryDirectory& temp_dir,
                                         std::string_view contents) {
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path file = root / "main.txt";
  WriteFile(file, std::string(contents));
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, file);
  return file;
}

void TestAFlushDeliversEveryRunThatWasBegun() {
  microide::workspace::SaveFormatterService service;
  const microide::platform::ProcessLauncher& launcher = microide::platform::LocalProcessLauncher();
  int delivered = 0;
  int missed = 0;
  for (int run = 0; run < 4000; ++run) {
    microide::workspace::SaveFormatterService::Request request;
    request.participants = [] {
      microide::plugin::PluginHost::SaveParticipantOutcome outcome;
      outcome.ok = true;
      return outcome;
    };
    (void)service.Begin("run " + std::to_string(run), std::move(request), launcher,
                        [&delivered](microide::workspace::SaveFormatterService::Completion) { ++delivered; });
    for (int spin = 0; spin < run % 64; ++spin) {
      std::this_thread::yield();
    }
    service.FlushPendingRuns();
    missed += delivered == run + 1 ? 0 : 1;
  }
  Expect(missed == 0, "a flush returned before " + std::to_string(missed) + " of 4000 runs were delivered");
}

void TestARunReplacedByANewerOneIsAnsweredToo() {
  microide::workspace::SaveFormatterService service;
  std::promise<void> release;
  const std::shared_future<void> released = release.get_future().share();
  std::vector<std::string> answers;
  int ran = 0;
  const auto begin = [&](const std::string& file, const std::string& name, bool wait) {
    microide::workspace::SaveFormatterService::Request request;
    request.participants = [&ran, released, wait] {
      if (wait) {
        released.wait();
      }
      ++ran;
      microide::plugin::PluginHost::SaveParticipantOutcome outcome;
      outcome.ok = true;
      return outcome;
    };
    (void)service.Begin(file, std::move(request), microide::platform::LocalProcessLauncher(),
                        [&answers, name](microide::workspace::SaveFormatterService::Completion completion) {
                          answers.push_back(name + (completion.superseded ? " replaced" : " ran"));
                        });
  };
  begin("other.txt", "other", true);
  begin("a.txt", "first", false);
  begin("a.txt", "second", false);
  release.set_value();
  service.FlushPendingRuns();
  Expect(answers == std::vector<std::string>{"other ran", "first replaced", "second ran"},
         "every save that waits for its formatter is answered, got " + std::to_string(answers.size()));
  Expect(ran == 2, "and the formatter is not run for a save a newer one replaced");
  Expect(service.PendingCount() == 0, "nothing is left counted as running");
}

void TestDeferredSaveAppliesTheFormatterWhenItReturns() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      UppercasingFormatter());
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");

  Expect(WorkspaceShellTestAccess::SaveTabDeferred(shell, 0),
         "a deferred save reports that it started");
  Expect(ReadFile(file) == "hello world\n",
         "a deferred save must not have written before its formatter returned");

  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(ReadFile(file) == "xHELLO world\n",
         "the completion applies the formatter's output and writes, got: " + ReadFile(file));
  Expect(!WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "the buffer is clean once the deferred save has written");
}

void TestACompareTabSaveDefersItsFormatter() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path file = root / "main.txt";
  WriteFile(file, "hello world\n");
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  std::optional<microide::workspace::CompareInput> right =
      microide::workspace::ReadFileCompareInput(file, true);
  Expect(right.has_value(), "the file reads as a compare side");
  Expect(WorkspaceShellTestAccess::OpenPlainComparison(
             shell, microide::workspace::CompareInput{.content = microide::compare::MakeCompareText("old\n"), .label = "old"},
             std::move(*right)),
         "the comparison opens");
  auto& right_view = WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport;
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(right_view.language_id()), UppercasingFormatter());
  right_view.MoveCursorTo(0, 0, false);
  right_view.InsertText("x");

  Expect(WorkspaceShellTestAccess::SaveTabDeferred(shell, WorkspaceShellTestAccess::ActiveTabIndex(shell)),
         "the save starts");
  Expect(ReadFile(file) == "hello world\n", "nothing is written before the formatter returns");
  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);
  Expect(ReadFile(file) == "xHELLO world\n",
         "the completion applies the formatter's output and writes, got: " + ReadFile(file));
  Expect(!WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.dirty(),
         "and the right side is clean");
}

void TestARefreshOfTheDiffKeepsItsTabAndItsSave() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path file = root / "main.txt";
  WriteFile(file, "one\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  WriteFile(file, "hello world\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, file, "HEAD", "HEAD"), "the diff opens");
  const auto settle_diff = [&] {
    SoftwareCanvas canvas(1280, 720);
    shell.Render(canvas.renderer(), 1280, 720);
    WorkspaceShellTestAccess::FlushPendingFileReads(shell);
  };
  settle_diff();
  const std::size_t index = WorkspaceShellTestAccess::ActiveTabIndex(shell);
  Expect(!WorkspaceShellTestAccess::ActiveCompare(shell).load_pending, "and loads");
  const std::uint64_t tab_id = WorkspaceShellTestAccess::OpenTabs(shell)[index].stable_id;
  Expect(tab_id != 0, "the tab in use has an id");
  auto& right_view = WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport;
  WorkspaceShellTestAccess::RegisterFormatterForTesting(shell, std::string(right_view.language_id()),
                                                        UppercasingFormatter());
  right_view.MoveCursorTo(0, 0, false);
  right_view.InsertText("x");
  Expect(WorkspaceShellTestAccess::SaveTabDeferred(shell, index), "the save starts");

  WorkspaceShellTestAccess::MarkCompareTabsStaleForPath(shell, file);
  settle_diff();
  Expect(!WorkspaceShellTestAccess::ActiveCompare(shell).refresh_owed, "the diff is refreshed while the formatter runs");
  Expect(WorkspaceShellTestAccess::OpenTabs(shell)[index].stable_id == tab_id, "it is still the same tab");

  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);
  WorkspaceShellTestAccess::SettleFileWrites(shell);
  Expect(ReadFile(file) == "xHELLO world\n", "and its save is written, got: " + ReadFile(file));
}

void TestDeferredSaveDropsTheFormatterWhenTheBufferChanged() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      UppercasingFormatter());
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");

  Expect(WorkspaceShellTestAccess::SaveTabDeferred(shell, 0), "the deferred save started");
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("y");

  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(ReadFile(file) == "xyhello world\n",
         "a buffer edited during formatting is written as it stands, unformatted, got: " +
             ReadFile(file));
  Expect(!WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "the save still completes; only the formatter's answer is dropped");
}

void TestDeferredSaveStillWritesWhenTheFormatterFails() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      {"false"});
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");

  Expect(WorkspaceShellTestAccess::SaveTabDeferred(shell, 0), "the deferred save started");
  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(ReadFile(file) == "xhello world\n",
         "a failed formatter still saves the buffer, got: " + ReadFile(file));
  Expect(!WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "a failed formatter must not leave the tab dirty");
}

void TestAFailingFormatterReportsWhatItSaid() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      {"sh", "-c", "echo 'SyntaxError: unexpected token on line 3' >&2; exit 2"});
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");

  Expect(WorkspaceShellTestAccess::SaveTabDeferred(shell, 0), "the deferred save started");
  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(ReadFile(file) == "xhello world\n",
         "a failed formatter still saves the buffer, got: " + ReadFile(file));

  bool toast_names_the_error = false;
  for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    if (row.message.find("SyntaxError: unexpected token on line 3") != std::string::npos) {
      toast_names_the_error = true;
    }
  }
  Expect(toast_names_the_error,
         "the warning must say what the formatter said, not just that it failed");

  const std::vector<std::string>* entries =
      WorkspaceShellTestAccess::OutputChannelEntries(shell, "formatter");
  Expect(entries != nullptr && !entries->empty(),
         "a failing formatter opens an output channel with its output");
  bool channel_has_the_error = false;
  for (const std::string& line : *entries) {
    if (line.find("SyntaxError: unexpected token on line 3") != std::string::npos) {
      channel_has_the_error = true;
    }
  }
  Expect(channel_has_the_error, "the channel holds the formatter's stderr");

  const auto& rows = WorkspaceShellTestAccess::ActiveNotifications(shell);
  std::size_t row_index = rows.size();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    if (rows[i].actions.size() == 1 && rows[i].actions[0].label == "Show Output") {
      row_index = i;
    }
  }
  Expect(row_index < rows.size(), "the formatter warning carries a Show Output button");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(
             shell, "notification-action " + std::to_string(row_index) + " 0"),
         "pressing Show Output runs");
  Expect(WorkspaceShellTestAccess::PanelContent(shell) == WorkspaceShell::PanelContentKind::Output &&
             WorkspaceShellTestAccess::OutputChannelTabOrder(shell).size() >= 1 &&
             WorkspaceShellTestAccess::OutputChannelTabOrder(shell).back() == "formatter",
         "Show Output opens the formatter channel in the panel");
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "show-output no-such-channel"),
         "show-output refuses a channel that does not exist");
}

void TestClosingATabFlushesItsDeferredSave() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      UppercasingFormatter());
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");

  Expect(WorkspaceShellTestAccess::SaveTabDeferred(shell, 0), "the deferred save started");
  WorkspaceShellTestAccess::CloseTab(shell, 0);

  Expect(ReadFile(file) == "xHELLO world\n",
         "closing the tab must let the in-flight save finish first, got: " + ReadFile(file));
}

void TestSaveThenCloseWaitsForTheWriteWithoutBlocking() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      UppercasingFormatter());
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
  const std::size_t tabs_before = WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell);
  Expect(tabs_before == 1, "the fixture opens exactly one tab");

  Expect(WorkspaceShellTestAccess::SaveThenCloseTab(shell, 0),
         "save-then-close reports that it started");
  Expect(ReadFile(file) == "hello world\n",
         "save-then-close must not have written before the formatter returned");
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 1,
         "the tab stays open until its write lands — closing early discards the edits");

  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(ReadFile(file) == "xHELLO world\n",
         "the completion writes the formatted buffer, got: " + ReadFile(file));
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 0,
         "and only then does the tab close");
}

void TestSaveThenCloseKeepsTextTypedWhileItWrites() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
  Expect(WorkspaceShellTestAccess::BeginSaveThenCloseTab(shell, 0), "save-then-close starts");
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("y");

  WorkspaceShellTestAccess::SettleFileWrites(shell);

  Expect(ReadFile(file) == "xhello world\n", "the write holds the text of the save, got: " + ReadFile(file));
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 1, "the tab with newer text stays open");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty() &&
             WorkspaceShellTestAccess::ActiveEditor(shell).lines().LineView(0) == "xyhello world",
         "with the text that is not on disk yet");
}

void TestClosingRightAfterASaveWaitsForIt() {
  TemporaryDirectory temp_dir;
  for (const bool formatted : {false, true}) {
    WorkspaceShell shell;
    const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
    if (formatted) {
      WorkspaceShellTestAccess::RegisterFormatterForTesting(
          shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()), UppercasingFormatter());
    }
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
    Expect(WorkspaceShellTestAccess::BeginSaveTab(shell, 0), "the save starts");
    WorkspaceShellTestAccess::RequestCloseTab(shell, 0);
    WorkspaceShellTestAccess::RequestCloseTab(shell, 0);
    Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell), "nothing is asked about a text that is being saved");
    Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 1, "the tab waits for its save");

    WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
    WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);
    WorkspaceShellTestAccess::SettleFileWrites(shell);
    Expect(ReadFile(file) == (formatted ? "xHELLO world\n" : "xhello world\n"), "the text is on disk: " + ReadFile(file));
    Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 0 &&
               !WorkspaceShellTestAccess::DirtyPromptVisible(shell),
           "and then the tab closes, asking nothing");
  }
}

void TestACloseThatWaitsAsksWhenTheTextIsNotOnDisk() {
  TemporaryDirectory temp_dir;
  {
    WorkspaceShell shell;
    (void)OpenOneFileProject(shell, temp_dir, "hello world\n");
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
    Expect(WorkspaceShellTestAccess::BeginSaveTab(shell, 0), "the save starts");
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("y");
    WorkspaceShellTestAccess::RequestCloseTab(shell, 0);
    Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell), "a text newer than the save is asked about at once");
  }
  {
    WorkspaceShell shell;
    (void)OpenOneFileProject(shell, temp_dir, "hello world\n");
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
    Expect(WorkspaceShellTestAccess::BeginSaveTab(shell, 0), "the save starts");
    WorkspaceShellTestAccess::RequestCloseTab(shell, 0);
    Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell), "the close waits");
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("y");
    WorkspaceShellTestAccess::SettleFileWrites(shell);
    Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell) &&
               WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 1,
           "what was typed while it waited is asked about");
  }
  {
    util::CrashPointControl::Install();
    WorkspaceShell shell;
    const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
    std::string arm_error;
    Expect(util::CrashPointControl::Arm("fail=ENOSPC:durable.writing@main.txt (staging)", &arm_error), "armed: " + arm_error);
    Expect(WorkspaceShellTestAccess::BeginSaveTab(shell, 0), "the save starts");
    WorkspaceShellTestAccess::RequestCloseTab(shell, 0);
    Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell), "the close waits for a save that will fail");
    WorkspaceShellTestAccess::SettleFileWrites(shell);
    util::CrashPointControl::Disarm();
    Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell) && ReadFile(file) == "hello world\n" &&
               WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 1,
           "a failed save leaves the tab open and asks");
  }
}

void BeginFormattedSave(WorkspaceShell& shell, const TemporaryDirectory& temp_dir) {
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  WriteFile(root / "main.txt", "hello world\n");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), "the project opens");
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, root / "main.txt");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()), UppercasingFormatter());
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
  Expect(WorkspaceShellTestAccess::BeginSaveTab(shell, 0), "the save starts");
}

void LandTheFormattedSave(WorkspaceShell& shell) {
  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);
  WorkspaceShellTestAccess::SettleFileWrites(shell);
}

void TestClosingAProjectDuringASaveWaitsForIt() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "project" / "main.txt";
  for (const bool split : {false, true}) {
    WorkspaceShell shell;
    BeginFormattedSave(shell, temp_dir);
    if (split) {
      Expect(WorkspaceShellTestAccess::SplitEditorGroup(shell, microide::workspace::EditorSplitOrientation::Vertical), "a second pane shows the same file");
    }
    WorkspaceShellTestAccess::RequestCloseProject(shell, 0);
    WorkspaceShellTestAccess::RequestCloseProject(shell, 0);
    Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell), "nothing is asked about a text that is being saved");
    Expect(WorkspaceShellTestAccess::ProjectCount(shell) == 1, "the project waits for the save");
    LandTheFormattedSave(shell);
    Expect(ReadFile(file) == "xHELLO world\n", "the formatted text is on disk: " + ReadFile(file));
    Expect(WorkspaceShellTestAccess::ProjectCount(shell) == 0 && !WorkspaceShellTestAccess::DirtyPromptVisible(shell),
           "and then the project closes, asking nothing");
  }
  {
    WorkspaceShell shell;
    BeginFormattedSave(shell, temp_dir);
    WorkspaceShellTestAccess::RequestCloseProject(shell, 0);
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("y");
    LandTheFormattedSave(shell);
    Expect(ReadFile(file) == "xyhello world\n", "what was typed while the formatter ran is saved too: " + ReadFile(file));
    Expect(WorkspaceShellTestAccess::ProjectCount(shell) == 0 && !WorkspaceShellTestAccess::DirtyPromptVisible(shell),
           "so there is nothing to ask about");
  }
  {
    util::CrashPointControl::Install();
    WorkspaceShell shell;
    BeginFormattedSave(shell, temp_dir);
    WorkspaceShellTestAccess::RequestCloseProject(shell, 0);
    std::string arm_error;
    Expect(util::CrashPointControl::Arm("fail=ENOSPC:durable.writing@main.txt (staging)", &arm_error), "armed: " + arm_error);
    LandTheFormattedSave(shell);
    util::CrashPointControl::Disarm();
    Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell) && WorkspaceShellTestAccess::ProjectCount(shell) == 1 &&
               ReadFile(file) == "hello world\n",
           "a failed save leaves the project open and asks");
  }
}

void TestCancellingAProjectCloseKeepsTheSaveThatWasRunning() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  BeginFormattedSave(shell, temp_dir);
  WorkspaceShellTestAccess::RequestCloseProject(shell, 0);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "cancel-save-wait 1"), "the wait can be cancelled");
  LandTheFormattedSave(shell);
  Expect(ReadFile(temp_dir.path() / "project" / "main.txt") == "xHELLO world\n", "the save itself still lands");
  Expect(WorkspaceShellTestAccess::ProjectCount(shell) == 1 && !WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "and the project stays open");
}

void TestQuittingDuringASaveWaitsForIt() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  BeginFormattedSave(shell, temp_dir);
  shell.RequestQuit();
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell), "nothing is asked about a text that is being saved");
  Expect(ReadFile(temp_dir.path() / "project" / "main.txt") == "xHELLO world\n", "the save lands before the quit");
  Expect(shell.ConsumeQuitRequested(), "and the app quits");
}

void TestSaveThenCloseIsImmediateWithoutAFormatter() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");

  Expect(WorkspaceShellTestAccess::SaveThenCloseTab(shell, 0), "save-then-close succeeds");
  Expect(ReadFile(file) == "xhello world\n",
         "the file is written before it returns, got: " + ReadFile(file));
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 0,
         "and the tab is already closed");
}

void TestABlockingSaveDoesNotCloseAnotherTabUnderItself() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path first = OpenOneFileProject(shell, temp_dir, "hello world\n");
  const std::filesystem::path second = first.parent_path() / "second.txt";
  WriteFile(second, "second\n");
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, second), "the second tab opens");
  WorkspaceShellTestAccess::FlushPendingFileReads(shell);
  WorkspaceShellTestAccess::FocusedGroupTabEditor(shell, 0).InsertText("x");
  WorkspaceShellTestAccess::FocusedGroupTabEditor(shell, 1).InsertText("y");

  Expect(WorkspaceShellTestAccess::BeginSaveThenCloseTab(shell, 0), "save-then-close of the first tab starts");
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 2,
         "the first tab waits for its write");
  Expect(WorkspaceShellTestAccess::SaveTab(shell, 1), "the blocking save of the second tab succeeds");
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 2,
         "the save lets the first tab's write land without closing that tab underneath itself");

  Expect(ReadFile(second) == "ysecond\n", "the second tab's own text is written, got: " + ReadFile(second));
  Expect(ReadFile(first) == "xhello world\n", "the first tab's write landed first, got: " + ReadFile(first));
  (void)WorkspaceShellTestAccess::ReloadProjectIfFilesChanged(shell);
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 1 &&
             WorkspaceShellTestAccess::FocusedGroupTabPath(shell, 0) == second,
         "the main loop closes the first tab once its save has settled, and the second stays");
  Expect(!WorkspaceShellTestAccess::FocusedGroupTabEditor(shell, 0).dirty(), "the second tab is clean");
}

void TestADeferredSaveLeavesTheBufferDirtyUntilItWrites() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      UppercasingFormatter());
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");

  Expect(WorkspaceShellTestAccess::SaveTabDeferred(shell, 0), "the deferred save started");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "a deferred save has not written, so the buffer is still dirty and every "
         "exit path still prompts over it");
  WorkspaceShellTestAccess::ShowDirtyPromptForQuit(shell);
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "quitting mid-deferral must still prompt over the unwritten buffer");

  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);
  Expect(!WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "and only once the write lands is it clean");
}

void TestCloseAllDirtyTabsDefersEveryFormatter() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::create_directories(root);
  const std::filesystem::path first = root / "first.txt";
  const std::filesystem::path second = root / "second.txt";
  WriteFile(first, "hello one\n");
  WriteFile(second, "hello two\n");
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, first);
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      UppercasingFormatter());
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
  WorkspaceShellTestAccess::OpenFile(shell, second);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("y");
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 2,
         "the fixture opens two dirty tabs");

  Expect(WorkspaceShellTestAccess::ExecuteCloseAllTabs(shell), "Close All runs");
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "two dirty buffers raise the unsaved-changes prompt");
  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);

  Expect(ReadFile(first) == "hello one\n" && ReadFile(second) == "hello two\n",
         "no file is written before its formatter returns");
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 2,
         "and no tab closes before its own write lands");

  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(ReadFile(first) == "xHELLO one\n",
         "the first file is written formatted, got: " + ReadFile(first));
  Expect(ReadFile(second) == "yHELLO two\n",
         "the second file is written formatted, got: " + ReadFile(second));
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 0,
         "and both tabs are closed once their writes land");
}

void TestBlockingSaveWritesFormattedBeforeItReturns() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      UppercasingFormatter());
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");

  Expect(WorkspaceShellTestAccess::SaveTab(shell, 0), "a blocking save reports success");
  Expect(ReadFile(file) == "xHELLO world\n",
         "a blocking save has written the formatted text when it returns, got: " +
             ReadFile(file));
}

struct TwoDirtyFormattedFiles {
  std::filesystem::path root;
  std::filesystem::path first;
  std::filesystem::path second;
};

TwoDirtyFormattedFiles OpenTwoDirtyFormattedFiles(WorkspaceShell& shell,
                                                  const TemporaryDirectory& temp_dir) {
  TwoDirtyFormattedFiles files{.root = temp_dir.path() / "project"};
  files.first = files.root / "first.txt";
  files.second = files.root / "second.txt";
  WriteFile(files.first, "hello one\n");
  WriteFile(files.second, "hello two\n");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, files.root, false, false),
         "the fixture opens its project");
  WorkspaceShellTestAccess::OpenFile(shell, files.first);
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      UppercasingFormatter());
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
  WorkspaceShellTestAccess::OpenFile(shell, files.second);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("y");
  return files;
}

const microide::workspace::NotificationService::Notification* RowWithKey(
    WorkspaceShell& shell, std::string_view key) {
  for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    if (row.key == key) {
      return &row;
    }
  }
  return nullptr;
}

void TestQuitWaitsForFormatterSavesBehindAProgressRow() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const TwoDirtyFormattedFiles files = OpenTwoDirtyFormattedFiles(shell, temp_dir);

  WorkspaceShellTestAccess::ShowDirtyPromptForQuit(shell);
  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);

  Expect(ReadFile(files.first) == "hello one\n" && ReadFile(files.second) == "hello two\n",
         "nothing is written before the formatters return: the shell thread came back");
  Expect(!shell.ConsumeQuitRequested(), "and the quit waits for the writes");
  const auto* row = RowWithKey(shell, "save.wait.quit");
  Expect(row != nullptr && row->sticky && row->progress.has_value() &&
             row->message.find("2 files") != std::string::npos,
         "a sticky progress row says what it is waiting for");
  Expect(row != nullptr && row->actions.size() == 1 && row->actions[0].label == "Cancel",
         "and offers Cancel");

  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(ReadFile(files.first) == "xHELLO one\n" && ReadFile(files.second) == "yHELLO two\n",
         "both files are written formatted");
  Expect(shell.ConsumeQuitRequested(), "and then the application quits");
  Expect(RowWithKey(shell, "save.wait.quit") == nullptr, "the progress row is gone");
}

void TestAFileInTwoPanesIsFormattedOnceBeforeTheQuit() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const TwoDirtyFormattedFiles files = OpenTwoDirtyFormattedFiles(shell, temp_dir);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(shell, workspace::EditorSplitOrientation::Vertical), "the second file is shown in two panes");

  WorkspaceShellTestAccess::ShowDirtyPromptForQuit(shell);
  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);
  Expect(WorkspaceShellTestAccess::PendingSaveFormatterCount(shell) <= 2, "each file is formatted once");
  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(ReadFile(files.first) == "xHELLO one\n" && ReadFile(files.second) == "yHELLO two\n",
         "both files are written formatted: " + ReadFile(files.second));
  Expect(RowWithKey(shell, "save.wait.quit") == nullptr && shell.ConsumeQuitRequested(),
         "and the application quits");
}

void TestCancellingTheQuitLeavesBuffersDirty() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const TwoDirtyFormattedFiles files = OpenTwoDirtyFormattedFiles(shell, temp_dir);

  WorkspaceShellTestAccess::ShowDirtyPromptForQuit(shell);
  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell,
                                                      "notification-action save.wait.quit Cancel"),
         "Cancel on the progress row runs");
  Expect(RowWithKey(shell, "save.wait.quit") == nullptr, "the progress row is gone");

  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(!shell.ConsumeQuitRequested(), "the application does not quit");
  Expect(ReadFile(files.first) == "hello one\n" && ReadFile(files.second) == "hello two\n",
         "the abandoned writes never land");
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 2 &&
             WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "the buffers are still open and dirty");
}

void TestServiceDestroyedMidRunJoinsItsWorker() {
  auto service = std::make_unique<workspace::SaveFormatterService>();
  const auto quick = []() {
    workspace::SaveFormatterService::Request request;
    request.text = "x";
    request.participants = []() { return plugin::PluginHost::SaveParticipantOutcome{}; };
    return request;
  };
  (void)service->Begin("first", quick(), platform::LocalProcessLauncher(),
                       [](workspace::SaveFormatterService::Completion) {});
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (service->PendingCount() > 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  std::atomic<bool> started{false};
  workspace::SaveFormatterService::Request slow;
  slow.text = "x";
  slow.participants = [&started]() {
    started.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    return plugin::PluginHost::SaveParticipantOutcome{};
  };
  (void)service->Begin("second", std::move(slow), platform::LocalProcessLauncher(),
                       [](workspace::SaveFormatterService::Completion) {});
  while (!started.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  Expect(started.load(), "the second run should be on the worker before the service goes");
  service.reset();
  Expect(true, "the teardown joins the worker before its mailbox goes (ASan checks the rest)");
}

void TestCloseProjectWaitsForItsWrites() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const TwoDirtyFormattedFiles files = OpenTwoDirtyFormattedFiles(shell, temp_dir);
  const std::size_t projects_before = WorkspaceShellTestAccess::ProjectCount(shell);

  WorkspaceShellTestAccess::RequestCloseProject(shell, projects_before - 1);
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell), "the close asks about the edits");
  WorkspaceShellTestAccess::ConfirmDirtyPrompt(shell, 0);

  Expect(WorkspaceShellTestAccess::ProjectCount(shell) == projects_before,
         "the project stays open while its formatters run");
  Expect(RowWithKey(shell, "save.wait.close-project") != nullptr,
         "behind a progress row with Cancel");
  Expect(WorkspaceShellTestAccess::FocusIsEditor(shell),
         "focus goes back to the editor while the close waits, not to the closed prompt");

  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(ReadFile(files.first) == "xHELLO one\n" && ReadFile(files.second) == "yHELLO two\n",
         "both files are written formatted");
  Expect(WorkspaceShellTestAccess::ProjectCount(shell) == projects_before - 1,
         "and then the project closes");
}

void TestARefusedSaveCancelsTheRename() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const TwoDirtyFormattedFiles files = OpenTwoDirtyFormattedFiles(shell, temp_dir);
  const std::filesystem::path renamed = files.root / "renamed.txt";

  WorkspaceShellTestAccess::OpenPromptSurfaceForTest(
      shell, workspace::PromptSurfaceState::Action::RenamePath,
      workspace::PromptSurfaceState::Kind::TextInput, files.second, "", "renamed.txt");
  WorkspaceShellTestAccess::ConfirmPromptSurfaceSavingDirtyBuffers(shell);
  Expect(std::filesystem::exists(files.second) && !std::filesystem::exists(renamed),
         "the rename waits for its write");

  WriteFile(files.second, "changed on disk by someone else, longer than before\n");
  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  Expect(WorkspaceShellTestAccess::HasExternalChangeBanner(shell, files.second),
         "the formatted save is refused and the external-change banner raised instead");
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(std::filesystem::exists(files.second) && !std::filesystem::exists(renamed),
         "the file is not renamed");
  Expect(ReadFile(files.second) == "changed on disk by someone else, longer than before\n",
         "and the other writer's bytes are not clobbered");
  bool told = false;
  for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    told = told || row.message.find("rename/delete was not applied") != std::string::npos;
  }
  Expect(told, "a notification says the rename was not applied");
}

void TestAnExternalChangeDuringFormattingIsNotOverwritten() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      UppercasingFormatter());
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
  Expect(WorkspaceShellTestAccess::SaveTabDeferred(shell, 0), "the deferred save started");

  WriteFile(file, "someone else's newer, longer content\n");
  WorkspaceShellTestAccess::FlushPendingSaveFormatters(shell);
  WorkspaceShellTestAccess::DrainSaveFormatterCompletions(shell);

  Expect(ReadFile(file) == "someone else's newer, longer content\n",
         "the other writer's bytes survive, got: " + ReadFile(file));
  Expect(WorkspaceShellTestAccess::HasExternalChangeBanner(shell, file),
         "the user is asked instead (external-change banner)");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty(), "the buffer keeps its edits");
}

void TestAnExternalChangeDuringABlockingFormatIsNotOverwritten() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  const std::filesystem::path file = OpenOneFileProject(shell, temp_dir, "hello world\n");
  WorkspaceShellTestAccess::RegisterFormatterForTesting(
      shell, std::string(WorkspaceShellTestAccess::ActiveEditor(shell).language_id()),
      {"sh", "-c", "printf 'written by someone else meanwhile\\n' > '" + file.string() +
                       "'; sed s/hello/HELLO/"});
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
  Expect(!WorkspaceShellTestAccess::SaveTab(shell, 0), "the blocking save is refused");
  Expect(ReadFile(file) == "written by someone else meanwhile\n",
         "the bytes written while the formatter ran survive, got: " + ReadFile(file));
}

}

void RegisterSaveFormatterPipelineTests(std::vector<TestCase>& tests) {
  AddTest(tests, "SaveFormatterPipeline/CloseAllDirtyTabsDefersEveryFormatter",
          TestCloseAllDirtyTabsDefersEveryFormatter);
  AddTest(tests, "SaveFormatterPipeline/ADeferredSaveLeavesTheBufferDirtyUntilItWrites",
          TestADeferredSaveLeavesTheBufferDirtyUntilItWrites);
  AddTest(tests, "SaveFormatterPipeline/AnExternalChangeDuringFormattingIsNotOverwritten",
          TestAnExternalChangeDuringFormattingIsNotOverwritten);
  AddTest(tests, "SaveFormatterPipeline/AnExternalChangeDuringABlockingFormatIsNotOverwritten",
          TestAnExternalChangeDuringABlockingFormatIsNotOverwritten);
  AddTest(tests, "SaveFormatterPipeline/ARunReplacedByANewerOneIsAnsweredToo", TestARunReplacedByANewerOneIsAnsweredToo);
  AddTest(tests, "SaveFormatterPipeline/AFileInTwoPanesIsFormattedOnceBeforeTheQuit",
          TestAFileInTwoPanesIsFormattedOnceBeforeTheQuit);
  AddTest(tests, "SaveFormatterPipeline/QuitWaitsForFormatterSavesBehindAProgressRow",
          TestQuitWaitsForFormatterSavesBehindAProgressRow);
  AddTest(tests, "SaveFormatterPipeline/CancellingTheQuitLeavesBuffersDirty",
          TestCancellingTheQuitLeavesBuffersDirty);
  AddTest(tests, "SaveFormatterPipeline/ServiceDestroyedMidRunJoinsItsWorker",
          TestServiceDestroyedMidRunJoinsItsWorker);
  AddTest(tests, "SaveFormatterPipeline/CloseProjectWaitsForItsWrites",
          TestCloseProjectWaitsForItsWrites);
  AddTest(tests, "SaveFormatterPipeline/ARefusedSaveCancelsTheRename",
          TestARefusedSaveCancelsTheRename);
  AddTest(tests, "SaveFormatterPipeline/SaveThenCloseWaitsForTheWriteWithoutBlocking",
          TestSaveThenCloseWaitsForTheWriteWithoutBlocking);
  AddTest(tests, "SaveFormatterPipeline/SaveThenCloseKeepsTextTypedWhileItWrites",
          TestSaveThenCloseKeepsTextTypedWhileItWrites);
  AddTest(tests, "SaveFormatterPipeline/ClosingRightAfterASaveWaitsForIt", TestClosingRightAfterASaveWaitsForIt);
  AddTest(tests, "SaveFormatterPipeline/ACloseThatWaitsAsksWhenTheTextIsNotOnDisk",
          TestACloseThatWaitsAsksWhenTheTextIsNotOnDisk);
  AddTest(tests, "SaveFormatterPipeline/ClosingAProjectDuringASaveWaitsForIt",
          TestClosingAProjectDuringASaveWaitsForIt);
  AddTest(tests, "SaveFormatterPipeline/CancellingAProjectCloseKeepsTheSaveThatWasRunning",
          TestCancellingAProjectCloseKeepsTheSaveThatWasRunning);
  AddTest(tests, "SaveFormatterPipeline/QuittingDuringASaveWaitsForIt", TestQuittingDuringASaveWaitsForIt);
  AddTest(tests, "SaveFormatterPipeline/SaveThenCloseIsImmediateWithoutAFormatter",
          TestSaveThenCloseIsImmediateWithoutAFormatter);
  AddTest(tests, "SaveFormatterPipeline/ABlockingSaveDoesNotCloseAnotherTabUnderItself",
          TestABlockingSaveDoesNotCloseAnotherTabUnderItself);
  AddTest(tests, "SaveFormatterPipeline/DeferredSaveAppliesTheFormatterWhenItReturns",
          TestDeferredSaveAppliesTheFormatterWhenItReturns);
  AddTest(tests, "SaveFormatterPipeline/ARefreshOfTheDiffKeepsItsTabAndItsSave",
          TestARefreshOfTheDiffKeepsItsTabAndItsSave);
  AddTest(tests, "SaveFormatterPipeline/ACompareTabSaveDefersItsFormatter",
          TestACompareTabSaveDefersItsFormatter);
  AddTest(tests, "SaveFormatterPipeline/DeferredSaveDropsTheFormatterWhenTheBufferChanged",
          TestDeferredSaveDropsTheFormatterWhenTheBufferChanged);
  AddTest(tests, "SaveFormatterPipeline/DeferredSaveStillWritesWhenTheFormatterFails",
          TestDeferredSaveStillWritesWhenTheFormatterFails);
  AddTest(tests, "SaveFormatterPipeline/AFlushDeliversEveryRunThatWasBegun",
          TestAFlushDeliversEveryRunThatWasBegun);
  AddTest(tests, "SaveFormatterPipeline/AFailingFormatterReportsWhatItSaid",
          TestAFailingFormatterReportsWhatItSaid);
  AddTest(tests, "SaveFormatterPipeline/ClosingATabFlushesItsDeferredSave",
          TestClosingATabFlushesItsDeferredSave);
  AddTest(tests, "SaveFormatterPipeline/BlockingSaveWritesFormattedBeforeItReturns",
          TestBlockingSaveWritesFormattedBeforeItReturns);
}

}
