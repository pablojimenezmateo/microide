#include "TestSupport.h"

#include "workspace/lsp/WorkspaceLspClient.h"
#include "workspace/lsp/WorkspaceLspManager.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::WorkspaceShell;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;
using ActionId = WorkspaceShell::ActionId;

bool LabelsContain(const std::vector<std::string>& labels, std::string_view needle) {
  return std::any_of(labels.begin(), labels.end(), [&](const std::string& label) {
    return label.find(needle) != std::string::npos;
  });
}

void TestLspActionGatingRespectsToggles() {
  TemporaryDirectory temp;
  const std::filesystem::path project = temp.path() / "proj";
  const std::filesystem::path file = project / "main.py";
  WriteFile(file, "value = 1\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project, false, false),
         "fixture project should open");
  WorkspaceShellTestAccess::OpenFile(shell, file);

  Expect(WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::FormatDocument),
         "Format Document is offered by default");
  Expect(WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RenameSymbol),
         "Rename Symbol is offered by default");
  Expect(WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::SignatureHelp),
         "Signature Help is offered by default");

  Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "lsp.formatting.enabled", "false"),
         "formatting toggle should write");
  Expect(!WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::FormatDocument),
         "disabling lsp.formatting.enabled hides Format Document");
  Expect(WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RenameSymbol),
         "disabling formatting must not affect Rename Symbol");

  Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "lsp.enabled", "false"),
         "master toggle should write");
  Expect(!WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RenameSymbol),
         "master off disables Rename Symbol");
  Expect(!WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::SignatureHelp),
         "master off disables Signature Help");

  Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "lsp.enabled", "true"),
         "master toggle should flip back");
  Expect(WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RenameSymbol),
         "re-enabling the master restores Rename Symbol");
}

void TestLspMenuItemsHideWhenDisabled() {
  TemporaryDirectory temp;
  const std::filesystem::path project = temp.path() / "proj";
  const std::filesystem::path file = project / "main.py";
  WriteFile(file, "value = 1\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project, false, false),
         "fixture project should open");

  WorkspaceShellTestAccess::OpenFile(shell, file);
  {
    const auto labels =
        WorkspaceShellTestAccess::MenuItemLabels(shell, WorkspaceShell::MenuId::EditorContext);
    Expect(!LabelsContain(labels, "Go to Definition"),
           "with no server configured, Go to Definition is hidden, not greyed");
    Expect(!LabelsContain(labels, "Rename Symbol…") && !LabelsContain(labels, "Format Document"),
           "with no server configured, Rename Symbol and Format Document are hidden");
    Expect(LabelsContain(labels, "Cut") || LabelsContain(labels, "Paste"),
           "non-LSP editor items stay present when LSP items are hidden");
  }

  auto stub = std::make_unique<workspace::LspClient>();
  stub->EnableTestStubMode();
  WorkspaceShellTestAccess::LspManagerForTesting(shell).InstallTestClientForTesting(
      "python", std::move(stub));

  {
    const auto labels =
        WorkspaceShellTestAccess::MenuItemLabels(shell, WorkspaceShell::MenuId::EditorContext);
    Expect(LabelsContain(labels, "Go to Definition"),
           "a configured server makes Go to Definition appear");
    Expect(LabelsContain(labels, "Find References"), "Find References appears too");
    Expect(LabelsContain(labels, "Quick Fix…"), "Quick Fix… appears too");
    Expect(LabelsContain(labels, "Rename Symbol…") && LabelsContain(labels, "Format Document"),
           "a configured server surfaces Rename Symbol and Format Document (VS Code's context menu)");
  }

  Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "lsp.goto_definition.enabled", "false"),
         "goto-definition toggle should write");
  {
    const auto labels =
        WorkspaceShellTestAccess::MenuItemLabels(shell, WorkspaceShell::MenuId::EditorContext);
    Expect(!LabelsContain(labels, "Go to Definition"),
           "disabling lsp.goto_definition.enabled hides Go to Definition");
    Expect(LabelsContain(labels, "Find References"),
           "sibling LSP entries stay while one feature is disabled");
  }

  Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "lsp.enabled", "false"),
         "master toggle should write");
  {
    const auto labels =
        WorkspaceShellTestAccess::MenuItemLabels(shell, WorkspaceShell::MenuId::EditorContext);
    Expect(!LabelsContain(labels, "Go to Definition") &&
               !LabelsContain(labels, "Find References") &&
               !LabelsContain(labels, "Quick Fix…") && !LabelsContain(labels, "Completions"),
           "master off hides every LSP context-menu entry");
    Expect(LabelsContain(labels, "Cut") || LabelsContain(labels, "Paste"),
           "master off leaves ordinary editor items in place");
  }
}

void TestMenuReadDoesNotStartLspServer() {
  TemporaryDirectory temp;
  const std::filesystem::path project = temp.path() / "proj";
  const std::filesystem::path file = project / "main.py";
  WriteFile(file, "value = 1\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project, false, false),
         "fixture project should open");
  WorkspaceShellTestAccess::OpenFile(shell, file);

  workspace::LspManager& manager = WorkspaceShellTestAccess::LspManagerForTesting(shell);
  manager.RegisterServer({"python"}, platform::SharedLocalProcessLauncher(), {"/bin/cat"}, "file://" + project.string(),
                         project.string(), false);
  Expect(manager.HasServer("python"), "server is registered");
  Expect(!manager.IsServerRunning("python"), "server is not started yet");

  const auto labels =
      WorkspaceShellTestAccess::MenuItemLabels(shell, WorkspaceShell::MenuId::EditorContext);
  Expect(LabelsContain(labels, "Go to Definition"),
         "a registered server surfaces the LSP menu entry");

  Expect(!manager.IsServerRunning("python"),
         "reading the menu must not start the language server");
  Expect(manager.LastServerError("python").empty(),
         "reading the menu must not even attempt to spawn the server");
}

void TestAnAnswerOfARetiredServerMayRetireOthers() {
  TemporaryDirectory temp;
  WriteFile(temp.path() / "proj" / "main.py", "value = 1\n");
  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, temp.path() / "proj", false, false), "the project opens");
  int answers = 0;
  const auto retire_with_an_answer_due = [&](const std::function<void()>& when_answered) {
    auto stub = std::make_unique<workspace::LspClient>();
    stub->EnableTestStubMode();
    stub->RequestWorkspaceSymbolAsync("x", [&answers, when_answered](const auto&) {
      ++answers;
      when_answered();
    });
    stub->Shutdown();
    WorkspaceShellTestAccess::LspManagerForTesting(shell).InstallTestClientForTesting("python", std::move(stub));
    WorkspaceShellTestAccess::RetireCurrentProjectLspServers(shell);
  };
  constexpr int kRetiredMeanwhile = 32;
  retire_with_an_answer_due([&] {
    for (int i = 0; i < kRetiredMeanwhile; ++i) {
      retire_with_an_answer_due([] {});
    }
  });
  WorkspaceShellTestAccess::ConsumeLspCallbacks(shell);
  Expect(answers == 1 + kRetiredMeanwhile, "every answer came once: " + std::to_string(answers));
  Expect(WorkspaceShellTestAccess::LspRetiringClientCount(shell) == 0, "and no server is left behind");
}

void TestLspServerRetirementRoutesThroughHostPool() {
  TemporaryDirectory temp;
  const std::filesystem::path project = temp.path() / "proj";
  const std::filesystem::path file = project / "main.py";
  WriteFile(file, "value = 1\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project, false, false),
         "fixture project should open");
  WorkspaceShellTestAccess::OpenFile(shell, file);

  auto stub = std::make_unique<workspace::LspClient>();
  stub->EnableTestStubMode();
  WorkspaceShellTestAccess::LspManagerForTesting(shell).InstallTestClientForTesting(
      "python", std::move(stub));
  Expect(WorkspaceShellTestAccess::LspManagerForTesting(shell).HasServer("python"),
         "stub server should be registered");

  WorkspaceShellTestAccess::RetireCurrentProjectLspServers(shell);

  Expect(!WorkspaceShellTestAccess::LspManagerForTesting(shell).HasServer("python"),
         "retire should clear the project manager's servers");

  bool drained = false;
  for (int i = 0; i < 100000; ++i) {
    if (WorkspaceShellTestAccess::LspRetiringClientCount(shell) == 0) {
      drained = true;
      break;
    }
    WorkspaceShellTestAccess::ConsumeLspCallbacks(shell);
    std::this_thread::yield();
  }
  Expect(drained, "the host-owned retirement pool should drain the retiring client");
}

}

void TestAnOpenMenuKeepsTheItemsItOpenedWith() {
  TemporaryDirectory temp;
  const std::filesystem::path project = temp.path() / "proj";
  const std::filesystem::path file = project / "main.py";
  WriteFile(file, "value = 1\n");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, project, false, false), "fixture project should open");
  WorkspaceShellTestAccess::OpenFile(shell, file);
  auto stub = std::make_unique<workspace::LspClient>();
  stub->EnableTestStubMode();
  WorkspaceShellTestAccess::LspManagerForTesting(shell).InstallTestClientForTesting("python", std::move(stub));

  const auto go = [&]() { return WorkspaceShellTestAccess::MenuItemLabels(shell, WorkspaceShell::MenuId::Go); };
  WorkspaceShellTestAccess::OpenMenuBarMenuForTest(shell, WorkspaceShell::MenuId::Go);
  const std::vector<std::string> opened_with = go();
  Expect(LabelsContain(opened_with, "Go to Definition"), "the Go menu opens with Go to Definition");

  Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "lsp.goto_definition.enabled", "false"),
         "goto-definition toggle should write");
  Expect(go() == opened_with, "an open menu is the list it was built with when it opened");

  WorkspaceShellTestAccess::OpenMenuBarMenuForTest(shell, WorkspaceShell::MenuId::Go);
  Expect(!LabelsContain(go(), "Go to Definition"), "the next opening builds the list again");

  WorkspaceShellTestAccess::OpenMenuBarMenuForTest(shell, WorkspaceShell::MenuId::None);
  Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "lsp.goto_definition.enabled", "true"),
         "goto-definition toggle should write back");
  Expect(LabelsContain(go(), "Go to Definition"), "and a menu that is not open is always read fresh");
}

void RegisterWorkspaceShellLspSettingsTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceShellLspSettings/AnAnswerOfARetiredServerMayRetireOthers",
          TestAnAnswerOfARetiredServerMayRetireOthers);
  AddTest(tests, "WorkspaceShellLspSettings/ServerRetirementRoutesThroughHostPool",
          TestLspServerRetirementRoutesThroughHostPool);
  AddTest(tests, "WorkspaceShellLspSettings/ActionGatingRespectsToggles",
          TestLspActionGatingRespectsToggles);
  AddTest(tests, "WorkspaceShellLspSettings/MenuItemsHideWhenDisabled",
          TestLspMenuItemsHideWhenDisabled);
  AddTest(tests, "WorkspaceShellLspSettings/MenuReadDoesNotStartLspServer",
          TestMenuReadDoesNotStartLspServer);
  AddTest(tests, "WorkspaceShellLspSettings/AnOpenMenuKeepsTheItemsItOpenedWith",
          TestAnOpenMenuKeepsTheItemsItOpenedWith);
}

}
