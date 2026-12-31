#include "TestSupport.h"
#include "project/FileWriteGate.h"
#include "GitMergeConflictFixtures.h"

#include "editor/TextBuffer.h"
#include "util/PerformanceCounters.h"
#include "TerminalSessionTestAccess.h"
#include "support/RetainedRedraw.h"
#include "support/SoftwareCanvas.h"
#include "TestSupportSdl.h"

#include "platform/AppDirectories.h"
#include "render/BuiltinThemeText.h"
#include "persistence/PersistedRecord.h"
#include "persistence/PersistedRecordWriter.h"
#include "project/NoteHistory.h"
#include "project/NotesLibrary.h"
#include "workspace/render/DiffDividerGeometry.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"
#include "workspace/persistence/PersistenceService.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "project/GitCompareService.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <optional>
#include <limits>
#include <string>
#include <string_view>
#include <vector>
#include "WorkspaceShellEventHelpers.h"
#include <sys/inotify.h>
#include <unistd.h>

namespace microide::tests {
namespace {


using microide::workspace::PersistenceCoordinator;
using microide::workspace::WorkspaceShell;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;

std::array<SDL_FRect, 2> MergeDividerRectsOf(microide::workspace::WorkspaceShell& shell) {
  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  return microide::workspace::MergeDividerHitRects(
      layout.editor_surface, WorkspaceShellTestAccess::ActiveMergeSurfaceLayout(shell));
}
using microide::compare::MergeChoice;

void TestWorkspaceShellTerminalLayoutRevivesAcrossSessions() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "README.md", "readme\n");
  WriteFile(root / "src" / "main.c", "int main;\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  using ActionId = WorkspaceShell::ActionId;

  {
    WorkspaceShell shell;
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, true, false), "the project opens");
    Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == 1, "with its default terminal");
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::TerminalSplit, {}), "split");
    TerminalSessionTestAccess::AppendOutput(
        WorkspaceShellTestAccess::TerminalPaneSession(shell, 1),
        "\x1b]7;file://localhost" + (root / "src").string() + "\x1b\\");
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::TerminalSplit, {}),
           "split the moved pane");
    Expect(WorkspaceShellTestAccess::ActiveTerminalPaneLaunchDirectory(shell) == root / "src",
           "a split starts where the pane it splits is now");
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::TerminalFocusPaneLeft, {}),
           "back to the middle pane");
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::Term, {}), "a second tab");
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::TerminalPrev, {}),
           "back to the split tab");
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::PanelToggleMaximized, {}),
           "maximize the panel");
    WorkspaceShellTestAccess::SaveSessionState(shell);
  }

  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(restored, root, true, false),
         "the project reopens");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(restored) == 2, "both terminal tabs come back");
  Expect(WorkspaceShellTestAccess::ActiveTerminalTabIndex(restored) == 0, "on the tab that was active");
  Expect(WorkspaceShellTestAccess::TerminalPaneCount(restored) == 3, "with its three panes");
  Expect(WorkspaceShellTestAccess::ActiveTerminalPaneIndex(restored) == 1,
         "and the pane that was active");
  Expect(WorkspaceShellTestAccess::ActiveTerminalPaneLaunchDirectory(restored) == root / "src",
         "each shell starts in the directory it was in");
  const std::vector<float> weights = WorkspaceShellTestAccess::TerminalPaneWeights(restored);
  Expect(weights.size() == 3 && std::fabs(weights[0] - 0.5f) < 1e-4f &&
             std::fabs(weights[1] - 0.25f) < 1e-4f,
         "the splits keep their shares");
  Expect(WorkspaceShellTestAccess::PanelMaximized(restored), "the panel comes back maximized");
  Expect(WorkspaceShellTestAccess::PanelContent(restored) ==
             WorkspaceShell::PanelContentKind::Terminal,
         "showing the terminals");
  Expect(WorkspaceShellTestAccess::FocusIsPanel(restored),
         "a maximized panel comes back holding the keyboard");
  {
    SoftwareCanvas canvas(1280, 720);
    WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
    WorkspaceShellTestAccess::RenderFrameWithRenderer(restored, canvas.renderer());
    WorkspaceShellTestAccess::RenderFrameWithRenderer(restored, canvas.renderer());
    Expect(WorkspaceShellTestAccess::PanelMaximized(restored) &&
               WorkspaceShellTestAccess::CurrentLayout(restored).panel_maximized,
           "the restored panel is still maximized after its first frames");
  }

  Expect(WorkspaceShellTestAccess::SetSettingValue(restored, "terminal.restore_sessions", "false"),
         "the setting is accepted");
  WorkspaceShellTestAccess::SaveUserConfig(restored);
  WorkspaceShellTestAccess::SaveSessionState(restored);
  WorkspaceShell plain;
  Expect(plain.Initialize(root), "a fresh launch opens the project without reviving");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(plain) == 1 &&
             WorkspaceShellTestAccess::TerminalPaneCount(plain) == 1,
         "terminal.restore_sessions off opens the default terminal only");
}

void TestWorkspaceShellTheSettingsTabComesBackWithTheSession() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "main.c", "int main;\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", temp_dir.path() / "xdg-config-home");

  {
    WorkspaceShell shell;
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, true, false), "the project opens");
    WorkspaceShellTestAccess::OpenSingleEditorTab(shell, root / "main.c");
    WorkspaceShellTestAccess::OpenShortcutsTab(shell);
    WorkspaceShellTestAccess::OpenSettingsTab(shell);
    WorkspaceShellTestAccess::SaveSessionState(shell);
  }

  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(restored, root, true, false), "the project reopens");
  const auto& group = WorkspaceShellTestAccess::CurrentProjectState(restored).focused_group();
  Expect(group.open_tabs.size() == 3 && group.open_tabs[0].path == root / "main.c",
         "the file's tab comes back first");
  Expect(group.open_tabs[1].kind == workspace::TabEntry::Kind::Shortcuts &&
             group.open_tabs[1].title == "Keyboard Shortcuts",
         "the Keyboard Shortcuts tab comes back after it");
  Expect(group.open_tabs[2].kind == workspace::TabEntry::Kind::Settings && group.active_tab_index == 2,
         "and the Settings tab last, still the active one");
  Expect(WorkspaceShellTestAccess::SettingsViewShown(restored), "showing the settings view");
}

void TestWorkspaceShellProjectsQueryCountsEveryProjectsTerminalPanes() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path alpha = temp_dir.path() / "alpha";
  const std::filesystem::path beta = temp_dir.path() / "beta";
  WriteFile(alpha / "README.md", "alpha\n");
  WriteFile(beta / "README.md", "beta\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home",
                                         temp_dir.path() / "xdg-config-home");
  WorkspaceShell shell;
  const auto panes = [&shell] {
    const util::JsonValue projects = WorkspaceShellTestAccess::ExecuteControlQuery(shell, "projects");
    std::vector<std::int64_t> counts;
    for (const util::JsonValue& project : projects.AsArray()) {
      counts.push_back(project["terminalPanes"].AsInt(-1));
    }
    return counts;
  };
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, alpha, false, false), "alpha opens");
  const std::int64_t alpha_opened_with = panes().at(0);
  WorkspaceShellTestAccess::AddTerminalTab(shell);
  WorkspaceShellTestAccess::AddTerminalTab(shell);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, beta, false, false), "beta opens beside it");
  const std::int64_t beta_opened_with = panes().at(1);
  WorkspaceShellTestAccess::AddTerminalTab(shell);
  const std::vector<std::int64_t> expected{alpha_opened_with + 2, beta_opened_with + 1};
  Expect(alpha_opened_with >= 0 && beta_opened_with >= 0 && panes() == expected,
         "a project in the background still names the terminals it keeps running");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0, false), "back to alpha");
  Expect(panes() == expected, "and so does the one just left");
}

void TestWorkspaceShellProjectSwitchKeepsAMaximizedPanel() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path alpha = temp_dir.path() / "alpha";
  const std::filesystem::path beta = temp_dir.path() / "beta";
  WriteFile(alpha / "README.md", "alpha\n");
  WriteFile(beta / "README.md", "beta\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home",
                                         temp_dir.path() / "xdg-config-home");
  using ActionId = WorkspaceShell::ActionId;

  WorkspaceShell shell;
  SoftwareCanvas canvas(1280, 720);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  const auto frame = [&] { WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer()); };
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, alpha, true, false), "open alpha");
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) > 0,
         "alpha has an editor tab for re-activation to hydrate");
  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::PanelToggleMaximized, {}),
         "maximize alpha's panel");
  frame();
  Expect(WorkspaceShellTestAccess::PanelMaximized(shell), "alpha's panel is maximized");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, beta, true, false), "open beta");
  frame();
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0, false), "back to alpha");
  Expect(WorkspaceShellTestAccess::FocusIsPanel(shell),
         "re-activating alpha leaves the keyboard in its maximized panel");
  frame();
  frame();
  Expect(WorkspaceShellTestAccess::PanelMaximized(shell) &&
             WorkspaceShellTestAccess::CurrentLayout(shell).panel_maximized,
         "alpha's panel is still maximized after the switch back");
}

void TestWorkspaceShellEveryProjectSwitchKeepsAMaximizedPanel() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path alpha = temp_dir.path() / "alpha";
  const std::filesystem::path beta = temp_dir.path() / "beta";
  WriteFile(alpha / "README.md", "alpha\n");
  WriteFile(beta / "README.md", "beta\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home",
                                         temp_dir.path() / "xdg-config-home");
  using ActionId = WorkspaceShell::ActionId;

  WorkspaceShell shell;
  SoftwareCanvas canvas(1280, 720);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  const auto frame = [&] { WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer()); };
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, alpha, true, false), "open alpha");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, beta, true, false), "open beta");
  frame();
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0, false), "alpha in front");
  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::PanelToggleMaximized, {}),
         "maximize alpha's panel");
  frame();
  const auto alpha_maximized = [&](const std::string& how) {
    frame();
    frame();
    Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == alpha.lexically_normal(), how + ": alpha is in front");
    Expect(WorkspaceShellTestAccess::PanelMaximized(shell) &&
               WorkspaceShellTestAccess::CurrentLayout(shell).panel_maximized,
           how + ": alpha's panel is still maximized");
  };
  const auto click_project_tab = [&](std::size_t index) {
    const SDL_FRect tab = WorkspaceShellTestAccess::ProjectTabRect(shell, index);
    Expect(tab.w > 0.0f, "project tab " + std::to_string(index) + " is on screen");
    (void)SendMouseDown(shell, tab.x + tab.w * 0.5f, tab.y + tab.h * 0.5f, SDL_BUTTON_LEFT);
    SendMouseUp(shell, tab.x + tab.w * 0.5f, tab.y + tab.h * 0.5f, SDL_BUTTON_LEFT);
    frame();
  };

  click_project_tab(1);
  click_project_tab(0);
  alpha_maximized("a click on beta's tab and back on alpha's");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "project-next"), "Next Project");
  frame();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "project-prev"), "Previous Project");
  alpha_maximized("Next Project and Previous Project");

  click_project_tab(1);
  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::PanelToggleMaximized, {}),
         "maximize beta's panel");
  frame();
  click_project_tab(0);
  alpha_maximized("both maximized, back from beta");
  click_project_tab(1);
  frame();
  Expect(WorkspaceShellTestAccess::PanelMaximized(shell), "beta's panel is still maximized");

  click_project_tab(0);
  const SDL_FRect panel = WorkspaceShellTestAccess::CurrentLayout(shell).bottom_panel;
  (void)SendMouseDown(shell, panel.x + panel.w * 0.5f, panel.y + panel.h * 0.6f, SDL_BUTTON_LEFT);
  SendMouseUp(shell, panel.x + panel.w * 0.5f, panel.y + panel.h * 0.6f, SDL_BUTTON_LEFT);
  frame();
  click_project_tab(1);
  click_project_tab(0);
  alpha_maximized("a click in the terminal, then away and back");
}

void TestWorkspaceShellRestoreSessionPreservesBranchCompareState() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "history.txt";
  WriteFile(source, "base line\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  WriteFile(source, "head line\n");
  CommitAll(root, "head fixture", "head fixture");

  const auto history = microide::project::CollectGitFileHistory(root,
                                                                platform::LocalProcessLauncher(),
                                                                    source).commits;
  Expect(history.size() == 2, "session restore fixture should have two commits");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenBranchHeadComparison(shell, source, history[1].hash, "base",
                                                            history[0].hash, "head"),
         "branch comparison should open");

  auto& compare = WorkspaceShellTestAccess::ActiveCompare(shell);
  const std::size_t expected_row =
      compare.model.rows.empty() ? 0 : std::min<std::size_t>(1, compare.model.rows.size() - 1);
  compare.selected_row = expected_row;
  compare.scroll_row = 2;
  compare.horizontal_scroll = 4;
  compare.divider_fraction = 0.68f;
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "project-local session restore should succeed");
  Expect(WorkspaceShellTestAccess::OpenTabs(restored).size() == 1,
         "restored branch comparison should reopen as a single tab");

  const auto& rebuilt = WorkspaceShellTestAccess::ActiveCompare(restored);
  Expect(rebuilt.path == source.lexically_normal(),
         "restored branch comparison should keep the original path");
  Expect(rebuilt.commit_hash == history[1].hash,
         "restored branch comparison should preserve the left-side ref");
  Expect(rebuilt.right_ref == history[0].hash,
         "restored branch comparison should preserve the right-side ref");
  Expect(rebuilt.left_label == "base",
         "restored branch comparison should preserve the left label");
  Expect(rebuilt.right_label == "head",
         "restored branch comparison should preserve the right label");
  Expect(rebuilt.selected_row == expected_row,
         "restored branch comparison should preserve the selected row");
  Expect(rebuilt.scroll_row == 2,
         "restored branch comparison should preserve vertical scroll");
  Expect(rebuilt.horizontal_scroll == 4,
         "restored branch comparison should preserve horizontal scroll");
  Expect(std::fabs(rebuilt.divider_fraction - 0.68f) < 0.0001f,
         "restored branch comparison should preserve divider fraction");
  Expect(rebuilt.persistable,
         "restored branch comparison should preserve its session-persistable flag");
}


void TestWorkspaceShellASavedRetiredSidebarViewRestoresAsFiles() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "notes.txt", "notes\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  const std::pair<std::string_view, std::string_view> retired_views[] = {
      {"agents", "tree"}, {"host", "host"}, {"host-changes", "git"}, {"conflicts", "git"}};
  for (const auto& [retired, opens] : retired_views) {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    const bool expands_the_dock_with_nothing_in_it = retired == "agents";
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "sidebar-show " + std::string(retired)) !=
                   expands_the_dock_with_nothing_in_it &&
               WorkspaceShellTestAccess::SidebarVisible(shell) && WorkspaceShellTestAccess::SidebarViewId(shell) == opens,
           "sidebar-show " + std::string(retired) + " still resolves, to " + std::string(opens) + ": " +
               WorkspaceShellTestAccess::SidebarViewId(shell));
    WorkspaceShellTestAccess::CurrentProjectState(shell).sidebar.view_id = std::string(retired);
    WorkspaceShellTestAccess::SaveSessionState(shell);

    WorkspaceShell restored;
    WorkspaceShellTestAccess::SetProjectRoot(restored, root);
    Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "the session restores");
    Expect(WorkspaceShellTestAccess::SidebarViewId(restored) == "tree" &&
               WorkspaceShellTestAccess::SidebarMode(restored) == WorkspaceShell::SidebarMode::Tree,
           "a session saved on " + std::string(retired) + " restores on Files: " +
               WorkspaceShellTestAccess::SidebarViewId(restored));
  }

  WorkspaceShell fresh;
  WorkspaceShellTestAccess::SetProjectRoot(fresh, temp_dir.path() / "never-saved");
  Expect(WorkspaceShellTestAccess::SidebarViewId(fresh) == "tree", "a project with no session starts on Files");
}

void TestWorkspaceShellTheLiveDockKeepsItsFoldPerProjectAcrossARestart() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "notes.txt", "notes\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  for (const bool expanded : {true, false}) {
    const float share = expanded ? 0.7f : 0.25f;
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::CurrentProjectState(shell).sidebar.dock_expanded = expanded;
    WorkspaceShellTestAccess::CurrentProjectState(shell).sidebar.dock_share = share;
    WorkspaceShellTestAccess::SaveSessionState(shell);

    WorkspaceShell restored;
    WorkspaceShellTestAccess::SetProjectRoot(restored, root);
    Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "the session restores");
    Expect(WorkspaceShellTestAccess::CurrentProjectState(restored).sidebar.dock_expanded == expanded,
           std::string("a dock saved ") + (expanded ? "expanded" : "folded") + " restores that way");
    Expect(WorkspaceShellTestAccess::CurrentProjectState(restored).sidebar.dock_share == share,
           "and keeps the share of the sidebar it was dragged to");
  }
}

void TestWorkspaceShellTheDebugPaneKeepsItsCollapsedSectionsPerProjectAcrossARestart() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "notes.txt", "notes\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  using microide::workspace::DebugPaneMode;

  {
    WorkspaceShell fresh;
    WorkspaceShellTestAccess::SetProjectRoot(fresh, temp_dir.path() / "never-saved");
    const auto& pane = WorkspaceShellTestAccess::CurrentProjectState(fresh).debug_pane;
    Expect(!pane.Collapsed(DebugPaneMode::CallStack) && !pane.Collapsed(DebugPaneMode::Variables) &&
               pane.Collapsed(DebugPaneMode::Watch) && pane.Collapsed(DebugPaneMode::Breakpoints),
           "a project with no session shows Call Stack and Variables, with Watch and Breakpoints collapsed");
  }

  const std::array<bool, microide::workspace::kDebugPaneSectionCount> saved = {true, false, false, true};
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::CurrentProjectState(shell).debug_pane.collapsed = saved;
    WorkspaceShellTestAccess::SaveSessionState(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "the session restores");
  Expect(WorkspaceShellTestAccess::CurrentProjectState(restored).debug_pane.collapsed == saved,
         "the sections a project saved collapsed restore collapsed, and the others expanded");
}

void TestWorkspaceShellRestoreWorkspaceSessionAcrossProjects() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path repo_root = temp_dir.path() / "repo";
  const std::filesystem::path repo_file = repo_root / "src" / "compare.txt";
  WriteFile(repo_file, "base line\n");

  const std::filesystem::path second_root = temp_dir.path() / "notes-project";
  const std::filesystem::path second_file = second_root / "notes.txt";
  WriteFile(second_file, "notes\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  InitializeGitRepo(repo_root);
  CommitAll(repo_root, "base fixture", "base fixture");
  WriteFile(repo_file, "head line\n");
  CommitAll(repo_root, "head fixture", "head fixture");

  const auto history = microide::project::CollectGitFileHistory(repo_root,
                                                                platform::LocalProcessLauncher(),
                                                                    repo_file).commits;
  Expect(history.size() == 2, "workspace restore fixture should have two commits");

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, repo_root, false, false),
         "first project should open");
  Expect(WorkspaceShellTestAccess::OpenBranchHeadComparison(shell, repo_file, history[1].hash, "base",
                                                            history[0].hash, "head"),
         "branch comparison should open in the first project");
  auto& compare = WorkspaceShellTestAccess::ActiveCompare(shell);
  const std::size_t expected_row =
      compare.model.rows.empty() ? 0 : std::min<std::size_t>(1, compare.model.rows.size() - 1);
  compare.selected_row = expected_row;
  compare.scroll_row = 3;
  compare.horizontal_scroll = 6;

  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, second_root, false, false),
         "second project should open");
  WorkspaceShellTestAccess::OpenFile(shell, second_file);
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).size() == 1,
         "second project should persist one editor tab");
  WorkspaceShellTestAccess::SaveSessionState(shell);
  WorkspaceShellTestAccess::SaveWorkspaceSession(shell);

  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::RestoreWorkspaceSession(restored),
         "workspace session restore should succeed");
  Expect(WorkspaceShellTestAccess::ProjectCount(restored) == 2,
         "workspace restore should reopen both projects");
  Expect(WorkspaceShellTestAccess::ActiveProjectIndex(restored) == 1,
         "workspace restore should preserve the active project index");
  Expect(WorkspaceShellTestAccess::ProjectRoot(restored) == second_root.lexically_normal(),
         "workspace restore should reactivate the second project");
  Expect(WorkspaceShellTestAccess::ActiveEditor(restored).path() == second_file.lexically_normal(),
         "workspace restore should reopen the active project's editor tab");

  Expect(WorkspaceShellTestAccess::SwitchProject(restored, 0, false),
         "switching to the restored first project should succeed");
  Expect(WorkspaceShellTestAccess::ProjectRoot(restored) == repo_root.lexically_normal(),
         "switch should activate the first restored project");
  Expect(WorkspaceShellTestAccess::OpenTabs(restored).size() == 1,
         "first restored project should reopen the compare tab");

  const auto& rebuilt = WorkspaceShellTestAccess::ActiveCompare(restored);
  Expect(rebuilt.path == repo_file.lexically_normal(),
         "restored first project should keep the compare path");
  Expect(rebuilt.commit_hash == history[1].hash,
         "restored first project should preserve the compare left ref");
  Expect(rebuilt.right_ref == history[0].hash,
         "restored first project should preserve the compare right ref");
  Expect(rebuilt.left_label == "base",
         "restored first project should preserve the compare left label");
  Expect(rebuilt.right_label == "head",
         "restored first project should preserve the compare right label");
  Expect(rebuilt.selected_row == expected_row,
         "restored first project should preserve the compare selected row");
  Expect(rebuilt.scroll_row == 3,
         "restored first project should preserve compare vertical scroll");
  Expect(rebuilt.horizontal_scroll == 6,
         "restored first project should preserve compare horizontal scroll");
}

void TestWorkspaceShellRestoreRemapsActiveIndexAfterMissingProjectCulled() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path first_root = temp_dir.path() / "alpha";
  const std::filesystem::path second_root = temp_dir.path() / "beta";
  const std::filesystem::path third_root = temp_dir.path() / "gamma";
  WriteFile(first_root / "a.txt", "a\n");
  WriteFile(second_root / "b.txt", "b\n");
  WriteFile(third_root / "c.txt", "c\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, first_root, false, false), "open alpha");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, second_root, false, false), "open beta");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, third_root, false, false), "open gamma");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 1, false), "activate beta");
  Expect(WorkspaceShellTestAccess::ActiveProjectIndex(shell) == 1, "beta is active pre-save");
  WorkspaceShellTestAccess::SaveSessionState(shell);
  WorkspaceShellTestAccess::SaveWorkspaceSession(shell);

  std::filesystem::remove_all(first_root);

  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::RestoreWorkspaceSession(restored), "restore should succeed");
  Expect(WorkspaceShellTestAccess::ProjectCount(restored) == 2,
         "the two surviving projects are restored");
  Expect(WorkspaceShellTestAccess::ProjectRoot(restored) == second_root.lexically_normal(),
         "the originally-active project (beta) must stay active after culling alpha");
  Expect(WorkspaceShellTestAccess::ActiveProjectIndex(restored) == 0,
         "beta's remapped active index is 0 after the missing predecessor is culled");
}

void TestWorkspaceShellRestoreKeepsAMissingProjectWithUnsavedWork() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path first_root = temp_dir.path() / "alpha";
  const std::filesystem::path second_root = temp_dir.path() / "beta";
  const std::filesystem::path third_root = temp_dir.path() / "gamma";
  WriteFile(first_root / "a.txt", "a\n");
  WriteFile(second_root / "b.txt", "b\n");
  WriteFile(third_root / "c.txt", "c\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  {
    WorkspaceShell shell;
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, first_root, false, false), "open alpha");
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, third_root, false, false), "open gamma");
    WorkspaceShellTestAccess::SaveSessionState(shell);
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, second_root, false, false), "open beta");
    WorkspaceShellTestAccess::OpenFile(shell, second_root / "b.txt");
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("unsaved ");
    Expect(WorkspaceShellTestAccess::ActiveEditor(shell).dirty(), "beta's buffer is unsaved");
    WorkspaceShellTestAccess::SaveSessionState(shell);
    Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0, false), "back to alpha");
    WorkspaceShellTestAccess::SaveSessionState(shell);
    WorkspaceShellTestAccess::SaveWorkspaceSession(shell);
  }

  std::filesystem::remove_all(second_root);
  std::filesystem::remove_all(third_root);

  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::RestoreWorkspaceSession(restored), "restore should succeed");
  Expect(WorkspaceShellTestAccess::ProjectCount(restored) == 2,
         "alpha, and beta for its unsaved work; gamma had none and is culled: " +
             std::to_string(WorkspaceShellTestAccess::ProjectCount(restored)));
  Expect(WorkspaceShellTestAccess::ProjectRoot(restored) == first_root.lexically_normal(),
         "the active project stays alpha");
  Expect(WorkspaceShellTestAccess::SwitchProject(restored, 1, false),
         "the missing project opens all the same");
  Expect(WorkspaceShellTestAccess::ProjectRoot(restored) == second_root.lexically_normal(),
         "and it is beta, at its own root");
  Expect(WorkspaceShellTestAccess::CurrentProjectState(restored).root_missing,
         "marked as missing its folder");
  Expect(WorkspaceShellTestAccess::OpenTabs(restored).size() == 1 &&
             WorkspaceShellTestAccess::ActiveEditor(restored).dirty() &&
             WorkspaceShellTestAccess::ActiveEditor(restored).lines().LineView(0) == "unsaved b",
         "its unsaved buffer is back");
  WorkspaceShellTestAccess::SetWindowSize(restored, 1400, 900);
  const auto beta_tab = WorkspaceShellTestAccess::VisibleProjectTab(restored, 1);
  Expect(beta_tab.has_value() && beta_tab->secondary_title.find("folder missing") != std::string::npos,
         "its project tab says the folder is missing");
  Expect(WorkspaceShellTestAccess::SwitchProject(restored, 0, false), "and alpha opens again");
}

void TestWorkspaceShellCrashSafetyKeepsASecondProjectAndItsActiveIndex() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path first_root = temp_dir.path() / "alpha";
  WriteFile(first_root / "README.md", "alpha\n");
  WriteFile(first_root / "weird" / "notes.txt", "beta\n");
  std::filesystem::create_directory_symlink(".", first_root / "weird" / "loop");
  const std::filesystem::path second_root = first_root / "weird" / "loop";
  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  {
    WorkspaceShell shell;
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, first_root, false, false), "open alpha");
    WorkspaceShellTestAccess::SaveSessionState(shell);
    WorkspaceShellTestAccess::SaveWorkspaceSession(shell);
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, second_root, false, false), "open loop");
    Expect(WorkspaceShellTestAccess::ActiveProjectIndex(shell) == 1, "loop is active");
    Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0, false), "activate alpha");
    WorkspaceShellTestAccess::SaveSessionState(shell);
    WorkspaceShellTestAccess::SaveWorkspaceSession(shell);
    Expect(WorkspaceShellTestAccess::SwitchProject(shell, 1, false), "activate loop again");
    WorkspaceShellTestAccess::OpenFile(shell, second_root / "notes.txt");
    auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
    editor.MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "the fixture takes text input");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::RestoreWorkspaceSession(restored), "restore succeeds");
  Expect(WorkspaceShellTestAccess::ProjectCount(restored) == 2,
         "both projects come back (" + std::to_string(WorkspaceShellTestAccess::ProjectCount(restored)) + ")");
  Expect(WorkspaceShellTestAccess::ProjectRoot(restored) == second_root.lexically_normal(),
         "the project active at the crash comes back active (" +
             WorkspaceShellTestAccess::ProjectRoot(restored).string() + ")");
  const auto& view = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(view.dirty() && !view.lines().empty() && view.lines()[0] == "unsaved beta",
         "its unsaved buffer comes back (" + view.path().string() + ")");
  const util::JsonValue projects = WorkspaceShellTestAccess::ExecuteControlQuery(restored, "projects");
  std::string loaded;
  for (const util::JsonValue& project : projects.AsArray()) {
    loaded += project["loaded"].IsBool() && project["loaded"].AsBool() ? '1' : '0';
  }
  Expect(loaded == "01", "only the active project reads loaded before any switch (" + loaded + ")");
  Expect(WorkspaceShellTestAccess::SwitchProject(restored, 0, false), "activate alpha");
  Expect(WorkspaceShellTestAccess::SwitchProject(restored, 1, false), "back to loop");
  loaded.clear();
  const util::JsonValue switched = WorkspaceShellTestAccess::ExecuteControlQuery(restored, "projects");
  for (const util::JsonValue& project : switched.AsArray()) {
    loaded += project["loaded"].IsBool() && project["loaded"].AsBool() ? '1' : '0';
  }
  Expect(loaded == "11", "a project once activated stays loaded (" + loaded + ")");
}

void TestWorkspaceShellARestoredUnsavedBufferIsNotAutosaved() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "alpha";
  WriteFile(root / "README.md", "alpha\n");
  WriteFile(root / "empty.txt", "");
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", temp_dir.path() / "xdg-config-home");
  EnsureDummySdlVideoInitialized();
  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), "open alpha");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "set-setting editor.autosave on_focus_change"),
         "autosave on focus change");
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  SoftwareCanvas canvas(1280, 720);
  const auto frame = [&]() {
    shell.Render(canvas.renderer(), 1280, 720);
    (void)shell.ConsumePendingRenderInvalidation();
    WorkspaceShellTestAccess::SettleFileWrites(shell);
  };
  frame();
  WorkspaceShellTestAccess::OpenFile(shell, root / "empty.txt");
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("Mé");
  frame();
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, root / "README.md"), "another tab in front");
  frame();
  Expect(ReadFile(root / "empty.txt").empty(),
         "nothing the user did moved focus, so nothing is saved: empty.txt holds [" +
             ReadFile(root / "empty.txt") + "]");
  (void)shell.HandleEvent(KeyDownEvent(SDLK_RIGHT));
  frame();
  WorkspaceShellTestAccess::ActivateTab(shell, 1 - WorkspaceShellTestAccess::GroupActiveTabIndex(shell, 0));
  frame();
  std::string tabs;
  for (std::size_t tab = 0; tab < WorkspaceShellTestAccess::GroupTabCount(shell, 0); ++tab) {
    const editor::TextViewport* view = WorkspaceShellTestAccess::GroupTabViewport(shell, 0, tab);
    tabs += view == nullptr ? std::string(" -") : " " + view->path().filename().string() + (view->dirty() ? "*" : "");
  }
  Expect(!ReadFile(root / "empty.txt").empty(), "after the user's input, a focus change saves as before; tabs:" + tabs +
         " autosave=" + WorkspaceShellTestAccess::GetSettingValue(shell, "editor.autosave").value_or("?"));
}

void TestWorkspaceShellRestoredProjectTabBadgeColorsHydrateOnStartup() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path first_root = temp_dir.path() / "alpha-project";
  const std::filesystem::path second_root = temp_dir.path() / "beta-project";
  WriteFile(first_root / "README.md", "alpha\n");
  WriteFile(second_root / "README.md", "beta\n");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", temp_dir.path() / "xdg-config-home");
  const auto colors_match = [](SDL_Color lhs, SDL_Color rhs) {
    return lhs.r == rhs.r && lhs.g == rhs.g && lhs.b == rhs.b && lhs.a == rhs.a;
  };
  const render::Theme& theme = render::MakeDefaultTheme();

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, first_root, false, false),
         "project badge restore fixture should open the first project");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, second_root, false, false),
         "project badge restore fixture should open the second project");
  WorkspaceShellTestAccess::SaveWorkspaceSession(shell);

  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::RestoreWorkspaceSession(restored),
         "workspace session restore should succeed for badge color hydration");
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::ProjectCount(restored) == 2, "restored workspace should reopen both projects");
  Expect(colors_match(WorkspaceShellTestAccess::ProjectTabBadgeColor(restored, 1),
                      theme.project_colors[workspace::ProjectColorIndex(second_root)]),
         "a restored project's badge is the theme colour its root picks");
  Expect(colors_match(WorkspaceShellTestAccess::ProjectTabBadgeColor(restored, 0),
                      theme.project_colors[workspace::ProjectColorIndex(first_root)]),
         "a restored inactive project's badge too, without reading its config");
}

void PlantProjectConfigFromBeforeGlobalThemes(const std::filesystem::path& root, std::string_view scheme) {
  std::vector<std::byte> body;
  Expect(workspace::EncodeProjectConfigRecord(workspace::PersistedProjectConfigState{}, &body), "an empty project config encodes");
  std::vector<std::byte> name;
  microide::persistence::PrimitiveWriter writer(&name);
  Expect(writer.WriteString(scheme), "the scheme name encodes");
  constexpr std::uint16_t kLegacyColorschemeTag = 5;
  Expect(microide::persistence::AppendTaggedRecord(kLegacyColorschemeTag, name, &body),
         "the project config carries a scheme name as older versions wrote it");
  Expect(microide::persistence::PersistedRecordWriter::WriteFile(workspace::ProjectConfigStatePath(root), body, 2u),
         "the older project config is on disk");
}

std::string ColorschemeAfterOpening(std::string_view saved_in_project, std::optional<std::string> user_level) {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "front-project";
  WriteFile(root / "README.md", "front\n");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", temp_dir.path() / "xdg-config-home");
  if (!saved_in_project.empty()) {
    PlantProjectConfigFromBeforeGlobalThemes(root.lexically_normal(), saved_in_project);
  }
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  if (user_level.has_value()) {
    WorkspaceShellTestAccess::SetRawUserSetting(shell, "editor.colorscheme", *user_level);
    WorkspaceShellTestAccess::SaveUserConfig(shell);
    WorkspaceShellTestAccess::LoadThemes(shell);
  }
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, true, false), "the front project opens");
  const std::string chosen = WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?");
  const bool light_painted = WorkspaceShellTestAccess::PaintTheme(shell).editor_background.r ==
                             render::MakeLightTheme().editor_background.r;
  Expect(light_painted == (chosen == "light"), "the window paints the theme the setting names: " + chosen);
  WorkspaceShellTestAccess::FlushPendingStateWrites(shell);
  WorkspaceShell next_start;
  Expect(WorkspaceShellTestAccess::RestoreUserConfig(next_start) == user_level.has_value(),
         "the user config is written when the user chose something");
  WorkspaceShellTestAccess::LoadThemes(next_start);
  Expect(WorkspaceShellTestAccess::GetSettingValue(next_start, "editor.colorscheme").value_or("?") == chosen,
         "the choice is the global value from now on");
  return chosen;
}

std::string BuiltinThemeFileText(std::string_view id) {
  for (const render::BuiltinThemeText& builtin : render::BuiltinThemeTexts()) {
    if (builtin.id == id) {
      return std::string(builtin.text);
    }
  }
  return {};
}

std::string WithThemeKey(std::string text, std::string_view key, std::string_view colour) {
  const std::size_t line = text.find("\n" + std::string(key) + " ");
  const std::size_t value = text.find('#', line);
  return line == std::string::npos ? text : text.replace(value, 7, colour);
}

std::string WithWindowBackground(std::string text, std::string_view colour) {
  return WithThemeKey(std::move(text), "window_background", colour);
}

std::size_t CountToastsWith(const WorkspaceShell& shell, std::string_view text) {
  std::size_t count = 0;
  for (const auto& notification : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    count += notification.message.find(text) != std::string::npos ? 1 : 0;
  }
  return count;
}

void TestThemeReloadAppliesAnEditedUserThemeAndTellsARefusedOneOnce() {
  TemporaryDirectory temp_dir;
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  const std::filesystem::path config_home = temp_dir.path() / "xdg-config-home";
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", config_home);
  const std::filesystem::path themes = config_home / "microide" / "themes";
  std::string dark = BuiltinThemeFileText("dark");
  WriteFile(themes / "dark.theme", dark);
  std::string broken = dark;
  broken.replace(broken.find("dark Dark"), 9, "light Broken");
  broken.replace(broken.find("border "), 7, "boarder ");
  WriteFile(themes / "broken.theme", broken);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::LoadThemes(shell);
  Expect(CountToastsWith(shell, "broken.theme") == 0, "a refused theme that is not selected is not told at startup");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme dark") &&
             WorkspaceShellTestAccess::PaintTheme(shell).window_background.r == 0x08,
         "the user's dark is the dark built-in's copy");

  WriteFile(themes / "dark.theme", WithWindowBackground(dark, "#303030"));
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "theme-reload"), "theme-reload runs");
  Expect(WorkspaceShellTestAccess::PaintTheme(shell).window_background.r == 0x30,
         "theme-reload re-reads the folder and applies the edited role");
  Expect(CountToastsWith(shell, "broken.theme: line 26: unknown key 'boarder'") == 1,
         "theme-reload tells the refused file once, with its line and key");

  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme broken");
  Expect(WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?") == "dark",
         "picking a refused theme keeps the current one");
  Expect(CountToastsWith(shell, "broken.theme: line 26") >= 1, "and tells why it was refused");
}

struct ThemeFolderFixture {
  TemporaryDirectory temp_dir;
  ScopedEnvVar scoped_home{"HOME", (temp_dir.path() / "home").string()};
  std::filesystem::path config_home = temp_dir.path() / "xdg-config-home";
  ScopedAppHomes scoped_app_homes{temp_dir.path() / "xdg-state-home", config_home};
  std::filesystem::path themes = config_home / "microide" / "themes";

  void Write(std::string_view id, std::string_view header, std::string_view window_background,
             std::string_view appended = {}) {
    const bool light = header.starts_with("light");
    std::string text = BuiltinThemeFileText(light ? "light" : "dark");
    const std::string_view built_in_header = light ? "light Light" : "dark Dark";
    text.replace(text.find(built_in_header), built_in_header.size(), header);
    WriteFile(themes / (std::string(id) + ".theme"), WithWindowBackground(text, window_background) + std::string(appended));
  }
  void SaveChoice(std::string_view id) {
    WorkspaceShell writer;
    WorkspaceShellTestAccess::SetRawUserSetting(writer, "editor.colorscheme", std::string(id));
    WorkspaceShellTestAccess::SaveUserConfig(writer);
    WorkspaceShellTestAccess::FlushPendingStateWrites(writer);
  }
};

std::uint8_t PaintedWindowRed(const WorkspaceShell& shell) {
  return WorkspaceShellTestAccess::PaintTheme(shell).window_background.r;
}

void TestReloadWithTheChosenThemeBrokenKeepsItsLastGoodColours() {
  ThemeFolderFixture folder;
  folder.Write("moss", "dark Moss", "#202040");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::LoadThemes(shell);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme moss") && PaintedWindowRed(shell) == 0x20,
         "moss is chosen and painted");
  folder.Write("moss", "dark Moss", "#202040", "bogus #000000\n");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "theme-reload"), "theme-reload runs");
  Expect(PaintedWindowRed(shell) == 0x20, "a typo in the chosen theme changes nothing on screen, painted " +
                                              std::to_string(PaintedWindowRed(shell)));
  Expect(WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?") == "moss" &&
             WorkspaceShellTestAccess::SettingsRowDisplay(shell, "editor.colorscheme") == "Moss",
         "moss stays the theme in use, in the setting and the Settings row: " +
             WorkspaceShellTestAccess::SettingsRowDisplay(shell, "editor.colorscheme"));
  Expect(CountToastsWith(shell, "Theme not loaded: moss.theme: line 93: unknown key 'bogus'") == 1,
         "the toast names the file alone, the line and the key");
  folder.Write("moss", "dark Moss", "#303050");
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "theme-reload");
  Expect(PaintedWindowRed(shell) == 0x30, "the fixed file applies on the next reload");
}

void TestReloadAppliesTheSavedThemeOnceItsFileIsBack() {
  ThemeFolderFixture folder;
  folder.SaveChoice("paper");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreUserConfig(shell), "the saved choice is read");
  WorkspaceShellTestAccess::LoadThemes(shell);
  Expect(PaintedWindowRed(shell) == render::MakeDefaultTheme().window_background.r,
         "no paper file: the default, Soft Dark, paints");
  Expect(WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?") == "dark-soft" &&
             WorkspaceShellTestAccess::SettingsRowDisplay(shell, "editor.colorscheme") == "Soft Dark",
         "the setting and the Settings row name Soft Dark, the theme on screen: " +
             WorkspaceShellTestAccess::SettingsRowDisplay(shell, "editor.colorscheme"));
  folder.Write("paper", "light Paper", "#fafaf0");
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "theme-reload");
  Expect(PaintedWindowRed(shell) == 0xfa, "with its file back, theme-reload paints the saved theme");
  Expect(WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?") == "paper" &&
             WorkspaceShellTestAccess::SettingsRowDisplay(shell, "editor.colorscheme") == "Paper",
         "and the setting and the Settings row name it");
}

void OpenThemePickAndCancel(WorkspaceShell& shell, const char* typed) {
  (void)shell.HandleEvent(KeyDownEvent(SDLK_K, SDL_KMOD_CTRL));
  (void)shell.HandleEvent(KeyDownEvent(SDLK_T, SDL_KMOD_CTRL));
  Expect(WorkspaceShellTestAccess::ControlUi(shell)["overlay"]["kind"].AsString() == "color-theme",
         "Ctrl+K Ctrl+T opens the theme pick");
  if (typed != nullptr) {
    (void)shell.HandleEvent(TextInputEvent(typed));
  }
  (void)shell.HandleEvent(KeyDownEvent(SDLK_ESCAPE));
}

void TestCancellingThePickKeepsTheSavedTheme() {
  ThemeFolderFixture folder;
  folder.SaveChoice("paper");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreUserConfig(shell), "the saved choice is read");
  WorkspaceShellTestAccess::LoadThemes(shell);
  OpenThemePickAndCancel(shell, nullptr);
  folder.Write("paper", "light Paper", "#fafaf0");
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "theme-reload");
  Expect(PaintedWindowRed(shell) == 0xfa &&
             WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?") == "paper",
         "a cancelled pick leaves paper the saved theme, painted once its file is back: " +
             WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?"));
}

void TestCancellingAPreviewKeepsTheToggleTarget() {
  ThemeFolderFixture folder;
  folder.Write("dusk", "dark Dusk", "#101820");
  folder.Write("paper", "light Paper", "#fafaf0");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::LoadThemes(shell);
  const auto active = [&] { return WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?"); };
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme dusk");
  OpenThemePickAndCancel(shell, "paper");
  Expect(active() == "dusk", "Escape puts dusk back: " + active());
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "toggle-theme");
  Expect(active() == "light", "a previewed theme is not a used one: toggle-theme goes to light, got " + active());
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "toggle-theme");
  Expect(active() == "dusk", "and back to dusk, got " + active());
}

void TestAThemeKeptAfterARefusedReloadStaysInNameOrder() {
  ThemeFolderFixture folder;
  folder.Write("moss", "dark Moss", "#202040");
  folder.Write("paper", "light Paper", "#fafaf0");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::LoadThemes(shell);
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme moss");
  folder.Write("moss", "dark Moss", "#202040", "bogus #000000\n");
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "theme-reload");
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme list");
  const std::string listed = WorkspaceShellTestAccess::CommandFeedbackText(shell);
  Expect(listed == "Themes: Soft Dark (dark-soft), Dark (dark), Light (light), High Contrast Dark (dark-contrast), "
                   "Moss (moss), Paper (paper)",
         "the kept theme keeps its place by name: " + listed);
}

void TestASavedThemeWithNoFileSaysSoOnceAtStartup() {
  ThemeFolderFixture folder;
  folder.SaveChoice("paper");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreUserConfig(shell), "the saved choice is read");
  WorkspaceShellTestAccess::LoadThemes(shell);
  Expect(CountToastsWith(shell, "Theme 'paper' was not found in the themes folder; using Soft Dark.") == 1,
         "a saved theme with no file is told once at startup");
}

void TestToggleThemeFlipsToTheLastUsedThemeOfTheOtherPolarity() {
  TemporaryDirectory temp_dir;
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  const std::filesystem::path config_home = temp_dir.path() / "xdg-config-home";
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", config_home);
  std::string dusk = BuiltinThemeFileText("dark");
  dusk.replace(dusk.find("dark Dark"), 9, "dark Dusk");
  WriteFile(config_home / "microide" / "themes" / "dusk.theme", dusk);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::LoadThemes(shell);
  const auto active = [&] { return WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?"); };
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme dusk") && active() == "dusk", "dusk is picked");
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "toggle-theme");
  Expect(active() == "light", "from a dark theme, toggle-theme goes to light: " + active());
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "toggle-theme");
  Expect(active() == "dusk", "and back to the dark theme used last, not dark: " + active());
}

void TestNoSavedSchemeGivesSoftDark() {
  const std::string chosen = ColorschemeAfterOpening({}, std::nullopt);
  Expect(chosen == "dark-soft", "with nothing saved the global theme is the default, dark-soft, got " + chosen);
}

void TestASchemeSavedInAProjectIsNotRead() {
  const std::string chosen = ColorschemeAfterOpening("light", std::nullopt);
  Expect(chosen == "dark-soft", "the theme is not project state, so the default stands, got " + chosen);
}

void TestTheSettingsQueryNamesEachThemeAsTheRowShowsIt() {
  ThemeFolderFixture folder;
  folder.Write("moss", "dark Moss", "#202040");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::LoadThemes(shell);
  const util::JsonValue settings = WorkspaceShellTestAccess::ControlQuery(shell, "settings");
  const util::JsonValue* row = nullptr;
  for (const util::JsonValue& candidate : settings.AsArray()) {
    if (candidate["id"].AsString() == "editor.colorscheme") {
      row = &candidate;
    }
  }
  Expect(row != nullptr, "the settings query lists editor.colorscheme");
  if (row == nullptr) {
    return;
  }
  std::vector<std::string> values;
  std::vector<std::string> labels;
  for (const util::JsonValue& value : (*row)["enumValues"].AsArray()) {
    values.push_back(value.AsString());
  }
  for (const util::JsonValue& label : (*row)["enumLabels"].AsArray()) {
    labels.push_back(label.AsString());
  }
  Expect(values == std::vector<std::string>{"dark-soft", "dark", "light", "dark-contrast", "moss"} &&
             labels == std::vector<std::string>{"Soft Dark", "Dark", "Light", "High Contrast Dark", "Moss"},
         "enumLabels names each theme as the Settings row shows it, in enumValues' order");
  const auto current = std::find(values.begin(), values.end(), (*row)["value"].AsString());
  const std::size_t at = static_cast<std::size_t>(current - values.begin());
  Expect(at < labels.size() &&
             WorkspaceShellTestAccess::SettingsRowDisplay(shell, "editor.colorscheme") == labels[at],
         "the label for the current value is the one the Settings row paints");
}

constexpr std::string_view kOneContrastWarning =
    "red.theme: 1 contrast warning: no project open: diff_deleted on diff_deleted's wash over surface_background "
    "4.38 < 4.50";

void WriteThemeFailingOnePair(const ThemeFolderFixture& folder, std::string_view id, std::string_view name) {
  std::string text = BuiltinThemeFileText("dark");
  text.replace(text.find("dark Dark"), 9, "dark " + std::string(name));
  WriteFile(folder.themes / (std::string(id) + ".theme"), WithThemeKey(text, "diff_deleted", "#e06060"));
}

std::size_t CountContrastToasts(const WorkspaceShell& shell) {
  std::size_t count = 0;
  for (const auto& notification : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    const std::string& message = notification.message;
    count += message.find(".theme: ") != std::string::npos && message.find("contrast warning") != std::string::npos ? 1 : 0;
  }
  return count;
}

std::vector<std::string> ContrastChannel(const WorkspaceShell& shell) {
  const std::vector<std::string>* lines = WorkspaceShellTestAccess::OutputChannelEntries(shell, "themes.contrast");
  return lines != nullptr ? *lines : std::vector<std::string>{};
}

void TestAThemeFailingTheContrastCheckLoadsAndWarnsOnceWhenChosen() {
  ThemeFolderFixture folder;
  WriteThemeFailingOnePair(folder, "red", "Red");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::LoadThemes(shell);
  Expect(CountContrastToasts(shell) == 0, "loading the themes folder warns about nothing");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme red") &&
             WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme") == "red",
         "a theme failing one contrast pair is in the catalog and can be chosen");
  Expect(CountContrastToasts(shell) == 1 && CountToastsWith(shell, kOneContrastWarning) == 1,
         "choosing it gives exactly one warning naming the count and the first pair");
  bool details = false;
  for (const auto& notification : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    if (notification.message == kOneContrastWarning) {
      for (const auto& action : notification.actions) {
        details = details || (action.id == workspace::ActionId::ShowOutput && action.args == std::vector<std::string>{"themes.contrast"});
      }
    }
  }
  Expect(details, "the warning's Details opens the theme contrast channel");
  Expect(ContrastChannel(shell) ==
             std::vector<std::string>{"red.theme: no project open: diff_deleted on diff_deleted's wash over "
                                      "surface_background 4.38 < 4.50"},
         "the channel lists every failing pair as microide_theme_check prints it");
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme dark");
  Expect(CountContrastToasts(shell) == 1, "choosing a theme with no warnings adds none");
}

void TestAChosenThemeWithContrastWarningsStartsSilently() {
  ThemeFolderFixture folder;
  WriteThemeFailingOnePair(folder, "red", "Red");
  folder.SaveChoice("red");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreUserConfig(shell), "the saved choice is read");
  WorkspaceShellTestAccess::LoadThemes(shell);
  const SDL_Color deleted = WorkspaceShellTestAccess::PaintTheme(shell).diff_deleted;
  Expect(deleted.r == 0xe0 && deleted.g == 0x60 && deleted.b == 0x60, "the saved theme paints at startup");
  Expect(CountContrastToasts(shell) == 0, "and startup says nothing about its contrast");
}

void TestAReloadWarnsPerFileUpToThreeThenOnce() {
  ThemeFolderFixture folder;
  WriteThemeFailingOnePair(folder, "red", "Red");
  WriteThemeFailingOnePair(folder, "rose", "Rose");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::LoadThemes(shell);
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "theme-reload");
  Expect(CountContrastToasts(shell) == 2 && CountToastsWith(shell, "rose.theme: 1 contrast warning") == 1,
         "a reload warns once for each file with failing pairs");
  Expect(ContrastChannel(shell).size() == 2, "and the channel lists both");
  WriteThemeFailingOnePair(folder, "ruby", "Ruby");
  WriteThemeFailingOnePair(folder, "rust", "Rust");
  (void)WorkspaceShellTestAccess::ExpireNotificationsAt(shell, std::numeric_limits<std::uint64_t>::max() / 2);
  Expect(CountContrastToasts(shell) == 0, "the first reload's warnings are gone before the second");
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "theme-reload");
  Expect(CountContrastToasts(shell) == 0 && CountToastsWith(shell, "4 themes have contrast warnings") == 1,
         "more than three files give one toast instead of one each");
  Expect(ContrastChannel(shell).size() == 4, "the channel lists every file's pairs, not the previous reload's too");
  for (const char* id : {"red", "rose", "ruby", "rust"}) {
    std::filesystem::remove(folder.themes / (std::string(id) + ".theme"));
  }
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "theme-reload");
  Expect(ContrastChannel(shell).empty(), "a reload with no warnings leaves the channel empty");
}

void TestALiteralDarkStaysDark() {
  const std::string saved = ColorschemeAfterOpening({}, std::string("dark"));
  Expect(saved == "dark", "a user-level dark stays Dark, got " + saved);
}

void TestTheColorschemeDefaultIsSoftDark() {
  ThemeFolderFixture folder;
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::LoadThemes(shell);
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme light");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "colorscheme default") &&
             WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?") == "dark-soft",
         "colorscheme default picks Soft Dark: " +
             WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?"));
}

void TestToggleFromLightWithNoDarkUsedGoesToSoftDark() {
  ThemeFolderFixture folder;
  folder.SaveChoice("light");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreUserConfig(shell), "the saved choice is read");
  WorkspaceShellTestAccess::LoadThemes(shell);
  const auto active = [&] { return WorkspaceShellTestAccess::GetSettingValue(shell, "editor.colorscheme").value_or("?"); };
  Expect(active() == "light", "the saved light is painted: " + active());
  WorkspaceShellTestAccess::ExecuteCommandLine(shell, "toggle-theme");
  Expect(active() == "dark-soft", "with no dark theme used yet, toggle-theme goes to the default dark: " + active());
}

void TestAUserLevelSchemeWinsOverTheProjectRecord() {
  const std::string chosen = ColorschemeAfterOpening("one-dark", std::string("light"));
  Expect(chosen == "light", "a user-level value already present wins and the project record is ignored, got " + chosen);
}

void TestWorkspaceShellShutdownPreservesDistinctWorkspaceProjectRoots() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path first_root = temp_dir.path() / "project-a";
  const std::filesystem::path first_file = first_root / "a.txt";
  WriteFile(first_file, "alpha\n");

  const std::filesystem::path second_root = temp_dir.path() / "project-b";
  const std::filesystem::path second_file = second_root / "b.txt";
  WriteFile(second_file, "beta\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, first_root, false, false),
         "first workspace project should open");
  WorkspaceShellTestAccess::OpenFile(shell, first_file);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, second_root, false, false),
         "second workspace project should open");
  WorkspaceShellTestAccess::OpenFile(shell, second_file);
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0, false),
         "fixture should make the first project active before shutdown");

  shell.Shutdown();

  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::RestoreWorkspaceSession(restored),
         "workspace session restore after shutdown should succeed");
  Expect(WorkspaceShellTestAccess::ProjectCount(restored) == 2,
         "workspace restore should keep both project entries");
  Expect(WorkspaceShellTestAccess::ProjectRoot(restored) == first_root.lexically_normal(),
         "workspace restore should reactivate the first project");

  const auto restored_roots = WorkspaceShellTestAccess::ProjectRoots(restored);
  Expect(restored_roots.size() == 2,
         "restored workspace should expose two distinct project roots");
  Expect(restored_roots[0] == first_root.lexically_normal(),
         "restored workspace should preserve the first saved project root");
  Expect(restored_roots[1] == second_root.lexically_normal(),
         "restored workspace should preserve the second saved project root");
}

void TestWorkspaceShellMergeBlameInvalidationRepaintsTheResultPane() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "output.txt";
  WriteFile(base, "line 1\nline 2\nline 3\n");
  WriteFile(incoming, "line 1\nincoming 2\nline 3\n");
  WriteFile(current, "line 1\ncurrent 2\nline 3\n");
  WriteFile(output, "<<<<<<< ours\ncurrent 2\n=======\nincoming 2\n>>>>>>> theirs\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge blame fixture should open");
  (void)shell.ConsumePendingRenderInvalidation();
  SoftwareCanvas canvas{1280, 720};
  shell.Render(canvas.renderer(), 1280, 720);
  (void)shell.ConsumePendingRenderInvalidation();

  WorkspaceShellTestAccess::InvalidateEditorBlamePath(shell, output);
  const auto request = shell.ConsumePendingRenderInvalidation();
  Expect(request.HasAnyRedraw(), "invalidating the merge result's blame should owe a frame");
  (void)FrameDamage(shell, canvas, 1280, 720, request);
}

void TestWorkspaceShellMergeHorizontalNavigationInvalidatesResultPane() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "output.txt";
  WriteFile(base, "line 1\nline 2\nline 3\n");
  WriteFile(incoming, "line 1\nincoming 2\nline 3\n");
  WriteFile(current, "line 1\ncurrent 2\nline 3\n");
  WriteFile(output, "<<<<<<< ours\ncurrent 2\n=======\nincoming 2\n>>>>>>> theirs\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge invalidation fixture should open");
  (void)shell.ConsumePendingRenderInvalidation();

  const auto surface = WorkspaceShellTestAccess::ActiveMergeSurfaceLayout(shell);
  const SDL_FRect result_rect = WorkspaceShellTestAccess::ActiveMergeResultRect(shell);
  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  const SDL_FRect left_rect =
      microide::workspace::MakeRect(surface.left_x, layout.editor_surface.y,
                                    surface.gutter_width + surface.left_width,
                                    layout.editor_surface.h);

  SoftwareCanvas canvas{1280, 720};
  shell.Render(canvas.renderer(), 1280, 720);
  (void)shell.ConsumePendingRenderInvalidation();
  SDL_Event event{};
  event.type = SDL_EVENT_KEY_DOWN;
  event.key.key = SDLK_RIGHT;
  const auto result = shell.HandleEvent(event);
  const auto damage = FrameDamage(shell, canvas, 1280, 720, result.redraw);

  Expect(result.handled, "merge horizontal navigation should be handled");
  Expect(!damage.full && !damage.rects.empty(), "merge horizontal navigation should stay on a partial redraw path");
  bool result_pane = false;
  bool incoming_pane = false;
  for (const SDL_FRect& rect : damage.rects) {
    result_pane = result_pane || RectsIntersect(rect, result_rect);
    incoming_pane = incoming_pane || RectsIntersect(rect, left_rect);
  }
  Expect(result_pane, "merge horizontal navigation should repaint the result pane");
  Expect(!incoming_pane, "merge horizontal navigation should avoid repainting the incoming pane");
}

void TestWorkspaceShellMergeNextSkipsResolvedConflicts() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "output.txt";
  WriteFile(base, "line 1\nline 2\nline 3\nline 4\nline 5\nline 6\nline 7\n");
  WriteFile(incoming, "line 1\nincoming 2\nline 3\nincoming 4\nline 5\nincoming 6\nline 7\n");
  WriteFile(current, "line 1\ncurrent 2\nline 3\ncurrent 4\nline 5\ncurrent 6\nline 7\n");
  WriteFile(output,
            "line 1\n"
            "<<<<<<< ours\ncurrent 2\n=======\nincoming 2\n>>>>>>> theirs\n"
            "line 3\n"
            "<<<<<<< ours\ncurrent 4\n=======\nincoming 4\n>>>>>>> theirs\n"
            "line 5\n"
            "<<<<<<< ours\ncurrent 6\n=======\nincoming 6\n>>>>>>> theirs\n"
            "line 7\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "the three-conflict merge opens");
  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(merge.conflicts.size() == 3, "the fixture has three conflicts");
  if (merge.conflicts.size() != 3) {
    return;
  }
  const auto step = [&](int delta) {
    WorkspaceShellTestAccess::MoveMergeSelection(shell, delta);
    return merge.selected_hunk;
  };

  merge.selected_hunk = 1;
  WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::Incoming);
  Expect(!merge.conflicts[0].resolved && merge.conflicts[1].resolved && !merge.conflicts[2].resolved,
         "conflicts 1 and 3 of 3 are unresolved");

  merge.selected_hunk = 0;
  Expect(step(1) == 2, "Next skips the resolved conflict");
  Expect(step(1) == 0, "Next again wraps to the first unresolved conflict");
  Expect(step(-1) == 2, "Previous wraps back to the last unresolved conflict");
  Expect(step(-1) == 0, "and skips the resolved conflict on the way back");

  merge.selected_hunk = 1;
  Expect(step(1) == 2, "from a resolved conflict Next takes the nearest unresolved one");

  merge.selected_hunk = 0;
  WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::Incoming);
  Expect(step(1) == 2 && step(1) == 2, "the one conflict left keeps the selection");

  WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::Incoming);
  Expect(merge.conflicts[0].resolved && merge.conflicts[1].resolved && merge.conflicts[2].resolved,
         "every conflict is resolved");
  merge.selected_hunk = 0;
  Expect(step(1) == 1, "with none left Next walks every conflict");
  Expect(step(1) == 2 && step(-1) == 1, "in both directions");
}

std::optional<SDL_FRect> MergeConflictResultRows(WorkspaceShell& shell, std::size_t conflict_index) {
  const auto interaction = WorkspaceShellTestAccess::ActiveMergeInteractionLayout(shell);
  const auto& conflict = WorkspaceShellTestAccess::ActiveMerge(shell).conflicts[conflict_index];
  return microide::workspace::ComputeVisibleLineRangeRect(
      interaction.result.rect, interaction.result.lines, conflict.start_line,
      std::max(conflict.end_line, conflict.start_line + std::size_t{1}));
}

void TestWorkspaceShellMoveMergeSelectionInvalidatesConflictBand() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "output.txt";
  WriteFile(base, "line 1\nline 2\nline 3\nline 4\nline 5\n");
  WriteFile(incoming, "line 1\nincoming 2\nline 3\nincoming 4\nline 5\n");
  WriteFile(current, "line 1\ncurrent 2\nline 3\ncurrent 4\nline 5\n");
  WriteFile(output,
            "<<<<<<< ours\ncurrent 2\n=======\nincoming 2\n>>>>>>> theirs\n"
            "line 3\n"
            "<<<<<<< ours\ncurrent 4\n=======\nincoming 4\n>>>>>>> theirs\n"
            "line 5\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge conflict invalidation fixture should open");
  (void)shell.ConsumePendingRenderInvalidation();

  SoftwareCanvas canvas{1280, 720};
  shell.Render(canvas.renderer(), 1280, 720);
  (void)shell.ConsumePendingRenderInvalidation();
  const std::optional<SDL_FRect> previous_conflict_rect = MergeConflictResultRows(shell, 0);
  WorkspaceShellTestAccess::MoveMergeSelection(shell, 1);
  const auto request = shell.ConsumePendingRenderInvalidation();
  const std::optional<SDL_FRect> next_conflict_rect = MergeConflictResultRows(shell, 1);
  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  const auto redraw = FrameDamage(shell, canvas, 1280, 720, request);

  Expect(!redraw.full && !redraw.rects.empty(), "merge conflict navigation should stay on a partial redraw path");
  Expect(previous_conflict_rect.has_value() && AnyRectIntersects(redraw.rects, *previous_conflict_rect),
         "merge conflict navigation should repaint the previously selected conflict");
  Expect(next_conflict_rect.has_value() && AnyRectIntersects(redraw.rects, *next_conflict_rect),
         "merge conflict navigation should repaint the newly selected conflict");
  Expect(MaxRectHeight(redraw.rects) < layout.editor_surface.h,
         "merge conflict navigation should redraw less than the full merge surface height");
}

void TestWorkspaceShellARestoredDiffReadsNothingUntilShown() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "compare.txt";
  WriteFile(source, "zero\none\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  WriteFile(source, "zero\none changed\n");
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"), "the diff opens");
    WorkspaceShellTestAccess::SaveSessionState(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  const std::uint64_t reads_before = WorkspaceShellTestAccess::PostedFileReadCount(restored);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "the session restores");
  const auto& stand_in = WorkspaceShellTestAccess::ActiveCompare(restored);
  Expect(stand_in.load_pending && stand_in.model.rows.empty(),
         "the restored diff is a stand-in: nothing of git was read before the first frame");
  Expect(WorkspaceShellTestAccess::PostedFileReadCount(restored) == reads_before, "and no read is posted yet");
  WorkspaceShellTestAccess::SettleCompareLoads(restored);
  const auto& loaded = WorkspaceShellTestAccess::ActiveCompare(restored);
  Expect(!loaded.load_pending && !loaded.right_viewport.read_only() &&
             std::any_of(loaded.model.rows.begin(), loaded.model.rows.end(),
                         [](const auto& row) { return row.left_text == "one" && row.right_text == "one changed"; }),
         "once shown it loads the same diff, editable");
}

void TestWorkspaceShellAnUnsavedDiffSideSurvivesASecondCrashBeforeItIsShown() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "CMakeLists.txt";
  WriteFile(source, "one\ntwo\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", temp_dir.path() / "xdg-config-home");
  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  WriteFile(source, "one\ntwo changed\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"), "the diff opens");
  WorkspaceShellTestAccess::SettleCompareLoads(shell);
  std::filesystem::remove(source);
  auto& right = WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport;
  right.MoveCursorTo(0, 0);
  right.InsertText("kept ");
  Expect(right.dirty(), "the working side holds an edit of a file that is gone from disk");
  const std::string unsaved = right.SerializeDocumentText();
  WorkspaceShellTestAccess::SaveSessionState(shell);

  {
    WorkspaceShell once;
    WorkspaceShellTestAccess::SetProjectRoot(once, root);
    Expect(WorkspaceShellTestAccess::RestoreSessionState(once), "the session restores");
    WorkspaceShellTestAccess::SaveSessionState(once);
  }

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "and restores again after a second crash");
  bool listed = false;
  const util::JsonValue documents = WorkspaceShellTestAccess::ControlQuery(restored, "documents");
  for (const util::JsonValue& document : documents.AsArray()) {
    listed = listed || (document["surface"].AsString() == "compare" && document["dirty"].AsBool());
  }
  Expect(listed, "before the diff is shown, the documents query lists its unsaved side: the QA oracles read it");
  WorkspaceShellTestAccess::SettleCompareLoads(restored);
  bool back = false;
  std::string seen;
  for (std::size_t tab = 0; tab < WorkspaceShellTestAccess::GroupTabCount(restored, 0); ++tab) {
    if (const editor::TextViewport* view = WorkspaceShellTestAccess::GroupTabViewport(restored, 0, tab)) {
      seen += " [" + view->path().filename().string() + (view->dirty() ? "*" : "") + "]";
      back = back || (view->dirty() && view->SerializeDocumentText() == unsaved);
    }
  }
  Expect(back, "the unsaved edit comes back, in a diff or an editor, from a restore not yet shown:" + seen);
}

void TestWorkspaceShellARestoredDiffSavedWhileItLoadsKeepsItsText() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "a.txt";
  WriteFile(source, "one\ntwo\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", temp_dir.path() / "xdg-config-home");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  WriteFile(source, "one\ntwo changed\n");
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"), "the diff opens");
    WorkspaceShellTestAccess::SettleCompareLoads(shell);
    auto& right = WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport;
    right.MoveCursorTo(0, 0);
    right.InsertText("kept ");
    WorkspaceShellTestAccess::SaveSessionState(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "the session restores");
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  SoftwareCanvas canvas{1280, 720};
  WorkspaceShellTestAccess::RenderFrameWithRenderer(restored, canvas.renderer());
  auto& loading = WorkspaceShellTestAccess::ActiveCompare(restored);
  Expect(loading.pending_load.armed() && loading.right_viewport.dirty(), "it loads, holding the unsaved text");
  Expect(loading.right_viewport.Save(project::LocalFileWriteGate()), "which is saved before the load lands");
  WorkspaceShellTestAccess::FlushPendingFileReads(restored);
  const auto& loaded = WorkspaceShellTestAccess::ActiveCompare(restored);
  Expect(!loaded.load_pending && !loaded.right_viewport.read_only() && loaded.right_viewport.path() == source &&
             loaded.right_viewport.SerializeDocumentText() == "kept one\ntwo changed\n",
         "the load leaves the saved text in the diff: " + loaded.right_viewport.SerializeDocumentText());
}

void TestWorkspaceShellRestoreSessionPreservesRenamedWorkingTreeCompareState() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "compare.txt";
  WriteFile(source, "zero\none\ntwo\nthree\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  WriteFile(source, "zero\none changed\ntwo changed\nthree changed\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"),
         "working-tree comparison should open before rename");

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
         "renamed working-tree compare fixture should create the destination file");
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "session restore should rebuild the renamed working-tree compare");
  Expect(WorkspaceShellTestAccess::OpenTabs(restored).size() == 1,
         "renamed working-tree compare should restore as a single tab");
  WorkspaceShellTestAccess::SettleCompareLoads(restored);

  const auto& rebuilt = WorkspaceShellTestAccess::ActiveCompare(restored);
  Expect(rebuilt.path == renamed.lexically_normal(),
         "restored compare should preserve the renamed live path");
  Expect(rebuilt.left_path == source.lexically_normal(),
         "restored compare should preserve the original commit-side path");
  Expect(rebuilt.right_path == renamed.lexically_normal(),
         "restored compare should preserve the renamed working-tree path");
  Expect(rebuilt.commit_hash == "HEAD",
         "restored compare should preserve the left-side ref");
  Expect(rebuilt.right_ref == "WORKTREE",
         "restored compare should preserve the working-tree right-side ref");
  Expect(rebuilt.selected_row == expected_row,
         "restored compare should preserve the selected row");
  Expect(rebuilt.scroll_row == 2,
         "restored compare should preserve vertical scroll");
  Expect(rebuilt.horizontal_scroll == 5,
         "restored compare should preserve horizontal scroll");
  const bool kept_compare_content = std::any_of(
      rebuilt.model.rows.begin(), rebuilt.model.rows.end(), [](const auto& row) {
        return row.left_text == "one" && row.right_text == "one changed";
      });
  Expect(kept_compare_content,
         "restored compare should preserve the pre-rename commit-vs-working-tree content");
}

void TestWorkspaceShellRestoreClampsOutOfRangeSelectedLaunchConfig() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "main.py";
  WriteFile(source, "print('hi')\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  microide::workspace::PersistedDebugState persisted;
  persisted.launch_configs.push_back(microide::workspace::PersistedLaunchConfig{
      .name = "Debug main",
      .type = "debugpy",
      .request = "launch",
      .arguments_json = {},
  });
  persisted.selected_launch_config_index = 2;
  std::vector<std::byte> body;
  Expect(microide::workspace::EncodeDebugStateRecord(persisted, &body),
         "stale debug state should encode");
  const std::filesystem::path debug_path =
      microide::workspace::ProjectStateDirectory(root) / "debug";
  Expect(microide::persistence::PersistedRecordWriter::WriteFile(debug_path, body, 5u),
         "stale debug state file should write to the project state directory");

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "session restore should succeed with a stale debug file present");
  WorkspaceShellTestAccess::OpenLaunchConfigPicker(restored);
  Expect(WorkspaceShellTestAccess::QuickPickMatchLabels(restored).size() == 1,
         "the single persisted launch config should restore");
  Expect(WorkspaceShellTestAccess::SelectedLaunchConfigIndex(restored) == 0,
         "an out-of-range persisted selected launch index should clamp to 0 on restore");
}

void TestWorkspaceShellTheChosenLaunchConfigOutlivesAMissingPlugin() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "main.py", "print('hi')\n");
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugins = config_home / "microide" / "plugins";
  ScopedPluginConfigHomeEnv scoped_plugins(config_home);
  const auto offers = [&](std::string_view plugin, std::initializer_list<std::string_view> names) {
    std::string text = "local ide = require(\"microide\")\nreturn ide.plugin({ id = \"" + std::string(plugin) +
                       "\", capabilities = { process = { exec = true } }, setup = function(ctx)\n";
    for (const std::string_view name : names) {
      text += "ctx.debug.addConfig({ id = \"" + std::string(name) + "\", name = \"" + std::string(name) +
              "\", type = \"debugpy\" })\n";
    }
    WritePluginInit(plugins, plugin, text + "end })\n");
  };
  const auto chosen = [](const WorkspaceShell& shell) {
    const util::JsonValue status = WorkspaceShellTestAccess::ExecuteControlQuery(shell, "launch-configs");
    for (const util::JsonValue& config : status.AsArray()) {
      if (config["selected"].AsBool(false)) {
        return config["name"].AsString();
      }
    }
    return std::string("none");
  };
  offers("python", {"Run", "Attach"});
  {
    WorkspaceShell shell;
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), "the project opens");
    (void)WorkspaceShellTestAccess::ReloadPluginsIfPluginAssetsChanged(shell, true);
    WorkspaceShellTestAccess::OpenLaunchConfigPicker(shell);
    WorkspaceShellTestAccess::SelectAndConfirmLaunchConfig(shell, 1);
    Expect(chosen(shell) == "Attach", "the second configuration is chosen: " + chosen(shell));
    WritePluginInit(plugins, "python", "error(\"broken\")\n");
    offers("other", {"Other"});
    Expect(WorkspaceShellTestAccess::ReloadPluginsIfPluginAssetsChanged(shell, true), "the plugin breaks");
    Expect(chosen(shell) == "Other", "only another plugin's is offered: " + chosen(shell));
    WorkspaceShellTestAccess::SaveSessionState(shell);
  }
  WorkspaceShell again;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(again, root, true, false), "the project opens again");
  (void)WorkspaceShellTestAccess::ReloadPluginsIfPluginAssetsChanged(again, true);
  Expect(chosen(again) == "Other", "the broken plugin's are still not offered: " + chosen(again));
  offers("python", {"Run", "Attach"});
  Expect(WorkspaceShellTestAccess::ReloadPluginsIfPluginAssetsChanged(again, true), "the plugin is mended");
  Expect(chosen(again) == "Attach", "and the user's choice is chosen again: " + chosen(again));
}

void TestWorkspaceShellCompareSyntaxTokensAreDeferredUntilRender() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "compare.txt";
  WriteFile(source, "alpha\nbeta\ngamma\n");

  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  WriteFile(source, "alpha changed\nbeta changed\ngamma changed\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"),
         "working-tree comparison should open for deferred syntax-token fixture");

  const auto& compare = WorkspaceShellTestAccess::ActiveCompare(shell);
  Expect(compare.left_token_window.line_count() == compare.left_line_rows.size() &&
             compare.left_token_window.line_count() >= 3,
         "deferred compare syntax should size the left token window to the left pane's lines");
  Expect(compare.right_token_window.line_count() == compare.right_line_rows.size() &&
             compare.right_token_window.line_count() >= 3,
         "deferred compare syntax should size the right token window to the right pane's lines");
  Expect(compare.left_token_window.frontier() == 0 && compare.right_token_window.frontier() == 0,
         "deferred compare syntax should avoid eager tokenization during tab open");
}

void TestWorkspaceShellReopenFileReloadsCleanEditorTab() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "alpha long editor line\nbeta long editor line\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.SetViewportSize(1, 8);
  editor.MoveCursorTo(1, 2);
  editor.SetScrollLine(1);
  editor.SetHorizontalScroll(1);

  WriteFile(source, "alpha refreshed editor line\nbeta refreshed editor line\n");
  WorkspaceShellTestAccess::OpenFile(shell, source);

  const auto& reopened = WorkspaceShellTestAccess::ActiveEditor(shell);
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).size() == 1,
         "reopening a clean editor should reuse the existing tab");
  Expect(reopened.lines()[0] == "alpha refreshed editor line",
         "reopening a clean editor should reload the latest disk content");
  Expect(reopened.lines()[1] == "beta refreshed editor line",
         "reopening a clean editor should refresh every line from disk");
  Expect(reopened.cursor_line() == 1 && reopened.cursor_column() == 2,
         "reopening a clean editor should preserve cursor state");
  Expect(!reopened.dirty(),
         "reopening a clean editor should keep the tab clean");
}

void TestWorkspaceShellRefreshReloadsCleanOpenEditorBuffers() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "alpha\nbeta\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.MoveCursorTo(1, 1);
  editor.SetScrollLine(1);

  WriteFile(source, "alpha refreshed\nbeta refreshed\n");
  Expect(WorkspaceShellTestAccess::ExecuteTreeRefresh(shell),
         "tree refresh should execute");

  const auto& refreshed = WorkspaceShellTestAccess::ActiveEditor(shell);
  Expect(refreshed.lines()[0] == "alpha refreshed",
         "tree refresh should reload clean open editor buffers from disk");
  Expect(refreshed.lines()[1] == "beta refreshed",
         "tree refresh should refresh every line in the clean open buffer");
  Expect(refreshed.cursor_line() == 1 && refreshed.cursor_column() == 1,
         "tree refresh should preserve cursor state while reloading the buffer");
}

void TestWorkspaceShellReopenKeepsAFoldWhoseOpenerSurvives() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.cpp";
  WriteFile(source, "void f() {\n  body();\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  auto* initial_model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(initial_model != nullptr, "folding model should be available for editor tabs");
  Expect(!initial_model->resolved_ranges().empty(), "folding model should compute a fold range");
  Expect(initial_model->Collapse(0), "test fixture should collapse the top-level fold");
  Expect(initial_model->IsCollapsedAtOpener(0),
         "collapsed state should be present before reopen");

  WriteFile(source, "void f() {\n  refreshed();\n}\n");
  WorkspaceShellTestAccess::OpenFile(shell, source);

  auto* reopened_model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(reopened_model != nullptr, "reopened editor should rebuild the folding model");
  Expect(!reopened_model->resolved_ranges().empty(),
         "reopened editor should still expose fold ranges");
  Expect(reopened_model->IsCollapsedAtOpener(0),
         "reopening a clean editor keeps a fold whose first line survived the change on disk");

  WriteFile(source, "void g() {\n  refreshed();\n}\n");
  WorkspaceShellTestAccess::OpenFile(shell, source);
  auto* rewritten_model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(rewritten_model != nullptr && !rewritten_model->IsCollapsedAtOpener(0),
         "and drops one whose first line was rewritten");
}

void TestWorkspaceShellCaretMovedIntoCollapsedFoldRevealsIt() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.cpp";
  WriteFile(source, "void f() {\n  body();\n  more();\n}\nafter();\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  SoftwareCanvas canvas(1280, 720);
  const auto frame = [&] { WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer()); };
  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.MoveCursorTo(4, 0);
  frame();

  auto* model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(model != nullptr && model->Collapse(0), "the fixture collapses the top-level fold");
  frame();
  Expect(model->IsCollapsedAtOpener(0), "a fold collapsed away from the caret stays collapsed");

  editor.JumpCursorTo(2, 2);
  frame();
  Expect(!model->IsCollapsedAtOpener(0), "the fold hiding the caret is revealed on the next frame");
  Expect(editor.cursor_line() == 2 && editor.cursor_column() == 2, "the caret stays where it landed");

  Expect(model->Collapse(0), "the fold collapses around the caret");
  frame();
  frame();
  Expect(model->IsCollapsedAtOpener(0), "a caret that did not move does not undo the fold");

  editor.InsertCharacter('x');
  frame();
  Expect(!model->IsCollapsedAtOpener(0), "an edit inside the fold reveals it");
}

void TestWorkspaceShellAReloadedViewWithFoldsPendingKeepsItsTopLineAcrossSessions() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "funcs.cpp";
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", temp_dir.path() / "xdg-config-home");
  const auto functions = [](int first, int last) {
    std::string text;
    for (int function = first; function < last; ++function) {
      text += "int f" + std::to_string(function) + "() {\n  return 1;\n}\n";
    }
    return text;
  };
  WriteFile(source, functions(0, 60));
  const auto top_line = [](WorkspaceShell& shell) {
    const editor::TextViewport& view = WorkspaceShellTestAccess::ActiveEditor(shell);
    return std::string(view.lines().LineView(view.VisualRowLineIndex(view.scroll_line())));
  };

  {
    WorkspaceShell shell;
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, true, false), "the project opens");
    WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
    editor::FoldingModel* folds = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
    Expect(folds != nullptr && folds->Collapse(0) && folds->Collapse(3) && folds->Collapse(6), "three folds collapse");
    editor::TextViewport& view = WorkspaceShellTestAccess::ActiveEditor(shell);
    view.SetViewportSize(20, 80);
    view.ApplyRestoredViewState(0, 0, view.VisualRowForLine(105), 0);
    Expect(top_line(shell) == "int f35() {", "the view's top is f35");

    WriteFile(source, functions(0, 34) + functions(100, 105) + functions(34, 60));
    WorkspaceShellTestAccess::ReloadCleanEditorTabsForPath(shell, source);
    Expect(top_line(shell) == "int f35() {", "the reload keeps it, with the folds still to collapse");
    WorkspaceShellTestAccess::SaveSessionState(shell);
  }

  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(restored, root, true, false), "the project reopens");
  WorkspaceShellTestAccess::ActiveEditor(restored).SetViewportSize(20, 80);
  editor::FoldingModel* folds = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(restored);
  Expect(folds != nullptr && folds->IsCollapsedAtOpener(6), "the folds come back collapsed");
  Expect(top_line(restored) == "int f35() {", "and the view's top is still f35, not " + top_line(restored));
}

void TestWorkspaceShellRefreshKeepsAFoldWhoseOpenerSurvives() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.cpp";
  WriteFile(source, "void f() {\n  body();\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  auto* initial_model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(initial_model != nullptr, "folding model should be available for refresh fixture");
  Expect(initial_model->Collapse(0), "test fixture should collapse the top-level fold");
  Expect(initial_model->IsCollapsedAtOpener(0),
         "collapsed state should be present before refresh");

  WriteFile(source, "void f() {\n  refreshed();\n}\n");
  Expect(WorkspaceShellTestAccess::ExecuteTreeRefresh(shell),
         "tree refresh should execute for folding refresh fixture");

  auto* refreshed_model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(refreshed_model != nullptr, "refreshed editor should rebuild the folding model");
  Expect(!refreshed_model->resolved_ranges().empty(),
         "refreshed editor should still expose fold ranges");
  Expect(refreshed_model->IsCollapsedAtOpener(0),
         "a tree refresh keeps a fold whose first line survived the change on disk");

  WriteFile(source, "void g() {\n  refreshed();\n}\n");
  Expect(WorkspaceShellTestAccess::ExecuteTreeRefresh(shell), "a second tree refresh executes");
  auto* rewritten_model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(rewritten_model != nullptr && !rewritten_model->IsCollapsedAtOpener(0),
         "and drops one whose first line was rewritten");
}

void TestWorkspaceShellEditorEditInvalidatesFoldingFingerprint() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.cpp";
  WriteFile(source, "void f() {\n  body();\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  auto* model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(model != nullptr, "folding model should be available for edit fixture");
  const auto fingerprint_before = model->fingerprint();
  Expect(model->IsFresh(fingerprint_before),
         "fresh folding model should report fresh before edits");

  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.MoveCursorTo(1, 2);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "extra_"),
         "editor should accept text input for folding invalidation fixture");

  Expect(!model->IsFresh(fingerprint_before),
         "editing the viewport should invalidate the prior folding fingerprint");

  auto* refreshed_model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(refreshed_model != nullptr, "folding model should refresh after edit invalidation");
  Expect(refreshed_model->fingerprint().layout_revision != fingerprint_before.layout_revision,
         "post-edit folding fingerprint should pick up the new layout revision");
}

void TestWorkspaceShellBufferSearchRevealsCollapsedMatchAndKeepsItOnClose() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.cpp";
  WriteFile(source, "void f() {\n  target();\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  auto* model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(model != nullptr, "buffer-search fold fixture should build a folding model");
  Expect(model->Collapse(0), "buffer-search fold fixture should collapse the top-level fold");
  Expect(model->IsCollapsedAtOpener(0),
         "buffer-search fold fixture should start with the top-level fold collapsed");

  Expect(SendKeyDown(shell, SDLK_F, SDL_KMOD_CTRL),
         "Ctrl+F should open the buffer-search overlay");
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "target"),
         "buffer-search fold fixture should accept a query");

  Expect(!model->IsCollapsedAtOpener(0),
         "buffer-search should auto-expand a collapsed fold that hides the selected match");
  const auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  Expect(editor.selection_range().has_value() && editor.selection_range()->start.line == 1 &&
             editor.selection_range()->start.column == 2 && editor.cursor_column() == 8,
         "buffer-search should select the revealed match (VS Code's find)");

  Expect(SendKeyDown(shell, SDLK_ESCAPE, SDL_KMOD_NONE),
         "Escape should close the non-modal find widget");
  Expect(!WorkspaceShellTestAccess::OverlayVisible(shell),
         "Escape should hide the find widget");
  Expect(!model->IsCollapsedAtOpener(0),
         "closing the find widget keeps the revealed fold expanded under the caret");
}

void TestWorkspaceShellBufferSearchKeepsRevealAfterClose() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.cpp";
  WriteFile(source, "void f() {\n  target();\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  auto* model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(model != nullptr, "buffer-search activate fixture should build a folding model");
  Expect(model->Collapse(0), "buffer-search activate fixture should collapse the top-level fold");

  Expect(SendKeyDown(shell, SDLK_F, SDL_KMOD_CTRL),
         "Ctrl+F should open the buffer-search overlay for activate fixture");
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "target"),
         "buffer-search activate fixture should accept a query");
  Expect(!model->IsCollapsedAtOpener(0),
         "buffer-search activate fixture should auto-expand the collapsed match");

  Expect(SendKeyDown(shell, SDLK_RETURN, SDL_KMOD_NONE),
         "Enter should advance the buffer-search match");
  Expect(WorkspaceShellTestAccess::OverlayVisible(shell),
         "Enter must keep the non-modal find widget open");
  Expect(!model->IsCollapsedAtOpener(0),
         "cycling matches should keep the revealed fold expanded");

  Expect(SendKeyDown(shell, SDLK_ESCAPE, SDL_KMOD_NONE),
         "Escape should close the non-modal find widget");
  Expect(!WorkspaceShellTestAccess::OverlayVisible(shell),
         "closing the find widget should hide the overlay");
  Expect(!model->IsCollapsedAtOpener(0),
         "closing the widget should keep the fold the search revealed expanded");
}

void TestWorkspaceShellEnsureActiveFoldingModelFreshBinding() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path plain = root / "plain.txt";
  const std::filesystem::path folded = root / "folded.cpp";
  WriteFile(plain, "hello\n");
  WriteFile(folded, "void f() {\n  body();\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, plain);

  auto& plain_editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(plain_editor.folding_revision() == 0,
         "plain buffer without fold ranges should detach viewport folding model");

  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, folded),
         "folded editor tab should open");
  auto* folded_model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(folded_model != nullptr, "folded tab should expose a folding model");
  Expect(!folded_model->resolved_ranges().empty(), "folded tab should compute fold ranges");
  auto& folded_editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  Expect(folded_editor.folding_revision() != 0,
         "non-empty folding model should bind to the active viewport");

  Expect(folded_model->Collapse(0), "folded tab should accept collapse");
  WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  const int collapsed_visual_rows = folded_editor.VisualRowCount();
  Expect(collapsed_visual_rows < static_cast<int>(folded_editor.line_count()),
         "collapsed fold should reduce visible rows after refresh");

  folded_model->ExpandAll();
  WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(!folded_model->IsCollapsedAtOpener(0),
         "expand-all should clear collapsed fold state");
  Expect(folded_editor.VisualRowCount() == static_cast<int>(folded_editor.line_count()),
         "expanded folds should restore full visible rows after refresh");
}

void TestWorkspaceShellFoldingSurvivesTabVectorReallocationAndLayout() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "fold_target.cpp";
  WriteFile(source, "void f() {\n  hidden();\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);

  auto* model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(model != nullptr, "folding integration fixture should build a folding model");
  const void* model_ptr_before = model;
  Expect(model->Collapse(0), "integration fixture should collapse the top-level fold");
  WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  const int collapsed_visual_rows = editor.VisualRowCount();
  Expect(collapsed_visual_rows < static_cast<int>(editor.line_count()),
         "collapsed fold should hide interior rows before opening more tabs");

  for (int i = 0; i < 24; ++i) {
    const std::filesystem::path extra =
        root / ("extra_" + std::to_string(i) + ".txt");
    WriteFile(extra, "line\n");
    Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, extra),
           "extra tabs should open to force open_tabs reallocation");
  }

  WorkspaceShellTestAccess::ActivateTab(shell, 0);
  const auto& tabs = WorkspaceShellTestAccess::OpenTabs(shell);
  Expect(tabs.front().editor_state.has_value(),
         "first editor tab should still exist after opening many tabs");
  Expect(tabs.front().editor_state->folding_model.get() == model_ptr_before,
         "active tab folding model heap address must survive open_tabs reallocation");

  auto* model_after = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(model_after == model_ptr_before,
         "EnsureActiveFoldingModelFresh must return the stable folding model pointer");
  Expect(model_after->IsLineHidden(1),
         "collapsed fold visibility must remain valid after tab churn");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).VisualRowCount() == collapsed_visual_rows,
         "layout after tab churn must still honor collapsed fold visibility");
}

void TestWorkspaceShellFoldAllUnfoldAllCtrlKChord() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.cpp";
  WriteFile(source, "void f() {\n  body();\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  auto* model = WorkspaceShellTestAccess::EnsureActiveFoldingModelFresh(shell);
  Expect(model != nullptr, "fold-all chord fixture should build a folding model");
  Expect(!model->resolved_ranges().empty(),
         "fold-all chord fixture should expose at least one fold range");
  Expect(!model->IsCollapsedAtOpener(0),
         "fold-all chord fixture should start with folds expanded");

  Expect(SendKeyDown(shell, SDLK_K, SDL_KMOD_CTRL),
         "Ctrl+K should arm the editor fold chord sequence");
  Expect(SendKeyDown(shell, SDLK_0, SDL_KMOD_CTRL),
         "Ctrl+K Ctrl+0 should collapse all folds");
  Expect(model->IsCollapsedAtOpener(0),
         "Ctrl+K Ctrl+0 should collapse the opener fold");

  Expect(SendKeyDown(shell, SDLK_K, SDL_KMOD_CTRL),
         "Ctrl+K should arm the editor fold chord sequence");
  Expect(SendKeyDown(shell, SDLK_0, SDL_KMOD_CTRL),
         "Ctrl+K Ctrl+0 should collapse all folds");
  Expect(model->IsCollapsedAtOpener(0),
         "Ctrl+K Ctrl+0 should collapse the opener fold");

  Expect(SendKeyDown(shell, SDLK_K, SDL_KMOD_CTRL),
         "Ctrl+K should arm unfold-all");
  Expect(SendKeyDown(shell, SDLK_J, SDL_KMOD_CTRL),
         "Ctrl+K Ctrl+J should expand folds");
  Expect(!model->IsCollapsedAtOpener(0),
         "Ctrl+K Ctrl+J should expand collapsed folds");

  Expect(SendKeyDown(shell, SDLK_K, SDL_KMOD_CTRL),
         "Ctrl+K should arm keypad fold-all");
  Expect(SendKeyDown(shell, SDLK_KP_0, SDL_KMOD_CTRL),
         "Ctrl+K Ctrl+keypad 0 should collapse all folds");
  Expect(model->IsCollapsedAtOpener(0),
         "Ctrl+keypad 0 should complete the fold-all chord");
}

void TestWorkspaceShellCrashSafetyFlushPersistsUnsavedContent() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "alpha\nbeta\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.MoveCursorTo(1, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "),
         "crash-safety flush fixture should accept text input");
  Expect(editor.dirty(), "the buffer should be dirty before the flush");

  microide::editor::TextBuffer::reset_snapshot_build_count();
  const std::uint64_t materialized_before =
      microide::util::ReadPerformanceCounter(microide::util::PerfCounterId::DocumentFullTextMaterializations);
  WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  Expect(microide::editor::TextBuffer::snapshot_build_count() == 0 &&
             microide::util::ReadPerformanceCounter(
                 microide::util::PerfCounterId::DocumentFullTextMaterializations) == materialized_before,
         "the flush hands the unsaved buffer over without copying it on the shell thread");
  editor.MoveCursorTo(0, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "after "),
         "typing goes on while the worker encodes");

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "restore after a crash-safety flush should succeed");
  WorkspaceShellTestAccess::ActivateTab(restored, 0);
  const auto& reopened = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(reopened.lines()[0] == "alpha" && reopened.lines()[1] == "unsaved beta",
         "the crash-safety flush must persist the unsaved buffer as it was at the flush, "
         "not as typing after it changed it");
  Expect(reopened.dirty(), "restored crash-safety content must stay dirty (still unsaved to disk)");
}

void TestWorkspaceShellCrashSafetyRestoresABufferOpenedThroughASymlinkedFolder() {
  for (const bool link_first : {true, false}) {
    TemporaryDirectory temp_dir;
    const std::filesystem::path root = temp_dir.path() / "project";
    WriteFile(root / "weird" / "rtl.txt", "alpha\nbeta\n");
    std::filesystem::create_directory_symlink(".", root / "weird" / "loop");
    const std::filesystem::path through_link = root / "weird" / "loop" / "rtl.txt";
    const std::filesystem::path direct = root / "weird" / "rtl.txt";
    const std::filesystem::path first = link_first ? through_link : direct;
    const std::filesystem::path second = link_first ? direct : through_link;
    const std::string what = link_first ? "link opened first" : "direct opened first";
    const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
    const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
    std::filesystem::create_directories(temp_dir.path() / "home");
    std::filesystem::create_directories(xdg_state_home);
    std::filesystem::create_directories(xdg_config_home);
    ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
    ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
    {
      WorkspaceShell shell;
      WorkspaceShellTestAccess::SetProjectRoot(shell, root);
      WorkspaceShellTestAccess::OpenFile(shell, first);
      WorkspaceShellTestAccess::OpenFileInNewTab(shell, second);
      Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 1,
             what + ": the other path to the same file joins the open tab");
      auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
      editor.MoveCursorTo(1, 0);
      Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "the fixture takes text input");
      Expect(editor.dirty(), what + ": the buffer is dirty before the flush");
      WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
    }
    WorkspaceShell restored;
    WorkspaceShellTestAccess::SetProjectRoot(restored, root);
    Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), what + ": restore succeeds");
    WorkspaceShellTestAccess::ActivateTab(restored, 0);
    const auto& view = WorkspaceShellTestAccess::ActiveEditor(restored);
    const std::string seen = view.path().string() + (view.dirty() ? " dirty " : " clean ") +
                             (view.lines().size() >= 2 ? std::string(view.lines()[1]) : std::string("-"));
    Expect(view.dirty() && view.path() == first && view.lines().size() >= 2 && view.lines()[1] == "unsaved beta",
           what + ": the unsaved edit comes back, dirty, under the path it was made in (" + seen + ")");
  }
}

void TestWorkspaceShellCrashSafetyRestoresABufferWhoseFolderDoesNotExist() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "weird" / "bom.txt", "alpha\n");
  std::filesystem::create_directory_symlink(".", root / "weird" / "loop");
  const std::filesystem::path missing = root / "weird" / "loop" / "weird" / "bom.txt";
  WriteFile(root / "weird" / "weird" / "bom.txt", "beta\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::OpenFile(shell, missing);
    auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
    Expect(editor.path() == missing, "the fixture opens the path: " + editor.path().string());
    std::filesystem::remove_all(root / "weird" / "weird");
    editor.MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "the fixture takes text input");
    Expect(editor.dirty(), "the buffer is dirty before the flush");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore succeeds");
  WorkspaceShellTestAccess::ActivateTab(restored, 0);
  const auto& view = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(view.path() == missing && view.dirty() && !view.lines().empty() && view.lines()[0] == "unsaved beta",
         "the unsaved buffer comes back under its path, dirty, with its text (" + view.path().string() +
             (view.dirty() ? " dirty" : " clean") + ")");
}

void TestWorkspaceShellACrashRestoredBufferDoesNotOverwriteAChangeMadeWhileDown() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path changed = root / "changed.txt";
  const std::filesystem::path unchanged = root / "unchanged.txt";
  const std::filesystem::path touched = root / "touched.txt";
  WriteFile(changed, "alpha\n");
  WriteFile(unchanged, "gamma\n");
  WriteFile(touched, "delta\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    for (const auto& path : {changed, unchanged, touched}) {
      WorkspaceShellTestAccess::OpenFile(shell, path);
      Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "mine "), "an unsaved edit");
    }
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WriteFile(changed, "alpha, edited elsewhere\n");
  WriteFile(touched, "delta\n");
  std::error_code touch_error;
  std::filesystem::last_write_time(touched, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(5),
                                   touch_error);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore after the crash");
  bool saw_changed = false;
  bool saw_unchanged = false;
  bool saw_touched = false;
  for (std::size_t i = 0; i < 3; ++i) {
    WorkspaceShellTestAccess::ActivateTab(restored, i);
    auto& editor = WorkspaceShellTestAccess::ActiveEditor(restored);
    Expect(editor.dirty(), "the restored buffer is dirty");
    const auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(restored, "save");
    if (editor.path() == changed) {
      saw_changed = true;
      Expect(!outcome.ok, "the save is refused: the file changed while microide was down");
      Expect(ReadFile(changed) == "alpha, edited elsewhere\n", "the other edit is still on disk");
      Expect(editor.dirty(), "and the restored text is kept, unsaved");
      Expect(WorkspaceShellTestAccess::HasEditorBanner(
                 restored, changed, microide::workspace::EditorBannerState::Kind::ExternalChange),
             "with the changed-on-disk banner's choices: " + WorkspaceShellTestAccess::DescribeEditorBanners(restored));
    } else if (editor.path() == touched) {
      saw_touched = true;
      Expect(outcome.ok && ReadFile(touched) == "mine delta\n", "a touched file saves: " + outcome.error);
    } else {
      saw_unchanged = true;
      Expect(outcome.ok && ReadFile(unchanged) == "mine gamma\n", "an unchanged file saves: " + outcome.error);
    }
  }
  Expect(saw_changed && saw_unchanged && saw_touched, "all three tabs came back");
}

void TestWorkspaceShellCrashSafetyFlushTimerArmsOnEdit() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "alpha\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);

  WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
  Expect(!WorkspaceShellTestAccess::SessionFlushArmed(shell),
         "the flush timer should not arm before any edit");

  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
  WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
  Expect(WorkspaceShellTestAccess::SessionFlushArmed(shell),
         "an edit on a dirty buffer should arm the crash-safety flush debounce");
}

void ExpectTextUndoneIsGoneAfterACrash(const std::function<void(WorkspaceShell&)>& undo) {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "alpha\n");
  std::filesystem::create_directories(temp_dir.path() / "home");
  std::filesystem::create_directories(temp_dir.path() / "state");
  std::filesystem::create_directories(temp_dir.path() / "config");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "state", temp_dir.path() / "config");
  const auto flush_when_armed = [](WorkspaceShell& shell) {
    WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
    if (WorkspaceShellTestAccess::SessionFlushArmed(shell)) {
      WorkspaceShellTestAccess::RunArmedSessionFlush(shell);
    }
  };
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::OpenFile(shell, source);
    flush_when_armed(shell);
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
    flush_when_armed(shell);
    undo(shell);
    flush_when_armed(shell);
  }

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  WorkspaceShellTestAccess::RestoreSessionState(restored);
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  for (const auto& tab : WorkspaceShellTestAccess::OpenTabs(restored)) {
    Expect(!tab.editor_state.has_value() || !tab.editor_state->viewport.dirty(),
           "text the user took back does not return as an unsaved edit after a crash");
  }
}

void TestWorkspaceShellAnUndoneEditIsGoneAfterACrash() {
  ExpectTextUndoneIsGoneAfterACrash([](WorkspaceShell& shell) {
    auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
    Expect(editor.Undo() && !editor.dirty(), "the undo leaves the file clean");
  });
}

void TestWorkspaceShellADiscardedEditIsGoneAfterACrash() {
  ExpectTextUndoneIsGoneAfterACrash([](WorkspaceShell& shell) {
    WorkspaceShellTestAccess::CloseTab(shell, 0);
  });
}

void TestWorkspaceShellASavedEditIsNotUnsavedAfterACrash() {
  ExpectTextUndoneIsGoneAfterACrash([](WorkspaceShell& shell) {
    Expect(WorkspaceShellTestAccess::SaveTab(shell, 0) && !WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
           "the save leaves the file clean");
  });
}

void TestWorkspaceShellCrashSafetyFlushArmsForAnEditBeforeATabSwitch() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path first = root / "first.txt";
  const std::filesystem::path second = root / "second.txt";
  WriteFile(first, "alpha\n");
  WriteFile(second, "beta\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, second);
  WorkspaceShellTestAccess::OpenFile(shell, first);
  WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
  Expect(!WorkspaceShellTestAccess::SessionFlushArmed(shell),
         "the flush timer should not arm before any edit");

  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("x");
  WorkspaceShellTestAccess::OpenFile(shell, second);
  WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
  Expect(WorkspaceShellTestAccess::SessionFlushArmed(shell),
         "an edit followed by a tab switch in the same batch must still arm the flush");
}

void TestWorkspaceShellRestoreSessionPreservesDirtyEditorBufferContent() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "alpha\nbeta\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.MoveCursorTo(1, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "dirty "),
         "dirty editor-session fixture should accept text input");
  editor.SetScrollLine(1);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WriteFile(source, "alpha disk replacement\nbeta disk replacement\n");

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "dirty editor-session restore should succeed");
  WorkspaceShellTestAccess::ActivateTab(restored, 0);

  const auto& reopened = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(reopened.lines()[1] == "dirty beta",
         "dirty editor-session restore should prefer the unsaved in-memory buffer over disk changes");
  Expect(reopened.dirty(),
         "dirty editor-session restore should preserve the dirty state");
  Expect(reopened.cursor_line() == 1 && reopened.cursor_column() == 6,
         "dirty editor-session restore should preserve the caret location");
  Expect(reopened.scroll_line() == 1,
         "dirty editor-session restore should preserve the scroll position");
}

struct ScopedSessionTextLimits {
  explicit ScopedSessionTextLimits(microide::workspace::SessionTextBudget::Limits limits) {
    microide::workspace::SessionTextBudget::SetLimitsForTesting(limits);
  }
  ~ScopedSessionTextLimits() { microide::workspace::SessionTextBudget::SetLimitsForTesting(std::nullopt); }
  ScopedSessionTextLimits(const ScopedSessionTextLimits&) = delete;
  ScopedSessionTextLimits& operator=(const ScopedSessionTextLimits&) = delete;
};

std::string UnsavedTextLeftOutNotice(WorkspaceShell& shell) {
  for (const auto& notification : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    if (notification.message.starts_with("Unsaved text too large to protect against a crash")) {
      return notification.message;
    }
  }
  return {};
}

void TestWorkspaceShellSessionKeepsTheUnsavedTextsThatFitItTogether() {
  const ScopedSessionTextLimits limits({.buffer_bytes = 4096, .total_bytes = 300});
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path small = root / "small.txt";
  const std::filesystem::path middle = root / "middle.txt";
  const std::filesystem::path large = root / "large.txt";
  WriteFile(small, "saved\n");
  WriteFile(middle, "saved\n");
  WriteFile(large, "saved\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  const auto type_into = [](WorkspaceShell& shell, const std::filesystem::path& file, std::size_t bytes) {
    WorkspaceShellTestAccess::OpenFile(shell, file);
    WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, std::string(bytes, 'x')), "an unsaved edit");
  };
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    type_into(shell, large, 200);
    type_into(shell, small, 20);
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
    Expect(UnsavedTextLeftOutNotice(shell).empty(), "two texts that fit the session together need no notice");
    type_into(shell, middle, 150);
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
    Expect(UnsavedTextLeftOutNotice(shell) ==
               "Unsaved text too large to protect against a crash: large.txt. Save to keep it.",
           "the user is told which text the session leaves out, got: " + UnsavedTextLeftOutNotice(shell));
    shell.RequestQuit();
    Expect(WorkspaceShellTestAccess::DirtyPromptVisible(shell) && !shell.ConsumeQuitRequested(),
           "and a quit asks, since the session does not keep every text");
    Expect(shell.HandleEvent(KeyDownEvent(SDLK_ESCAPE)).handled, "Escape stays in the editor");
  }
  microide::workspace::PersistenceService persistence;
  microide::workspace::PersistedProjectSessionState session;
  Expect(persistence.LoadProjectSession(microide::workspace::ProjectStateDirectory(root) / "session", &session, root),
         "the session was written (three unsaved texts with a budget each and none together were one record over "
         "the limit: the write failed and none of them was kept)");
  std::vector<std::string> kept;
  for (const auto& group : session.groups) {
    for (const auto& tab : group.tabs) {
      if (tab.dirty_snapshot) {
        kept.push_back(tab.path.filename().string());
      }
    }
  }
  std::ranges::sort(kept);
  Expect(kept == std::vector<std::string>{"middle.txt", "small.txt"},
         "the smaller texts are kept and the largest is left out, so the most files are protected; kept " +
             std::to_string(kept.size()));
}

void TestWorkspaceShellSessionTextNoticeEndsWhenEveryTextFits() {
  const ScopedSessionTextLimits limits({.buffer_bytes = 4096, .total_bytes = 300});
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path small = root / "small.txt";
  const std::filesystem::path large = root / "large.txt";
  WriteFile(small, "saved\n");
  WriteFile(large, "saved\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, small);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, std::string(20, 'x')), "an unsaved edit");
  WorkspaceShellTestAccess::OpenFile(shell, large);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, std::string(400, 'x')), "an unsaved edit over the total");
  WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  Expect(!UnsavedTextLeftOutNotice(shell).empty(), "the text over the total is named");
  Expect(WorkspaceShellTestAccess::SaveTab(shell, 1), "the large file is saved");
  WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  Expect(UnsavedTextLeftOutNotice(shell).empty(), "saved, nothing is left out and the notice is gone");
  shell.Shutdown();
}

void TestWorkspaceShellSessionSaveOmitsOverBudgetDirtySnapshot() {
  const ScopedSessionTextLimits limits({.buffer_bytes = 8, .total_bytes = 1024});

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "alpha\nbeta\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.MoveCursorTo(1, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved bigger than budget "),
         "fixture should accept text input (making the buffer dirty and over budget)");
  Expect(editor.dirty(), "the buffer is dirty before save");
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WriteFile(source, "DISK-ALPHA\nDISK-BETA\n");

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "session restore should succeed");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  const auto& reopened = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(reopened.lines()[0] == "DISK-ALPHA",
         "an over-budget dirty tab restores from disk (the snapshot was omitted)");
  Expect(!reopened.dirty(),
         "an over-budget dirty tab restores clean (path-only, no persisted snapshot)");
}

void TestWorkspaceShellRestoreSessionKeepsEveryTabItCouldOpen() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::size_t tab_count = 205;
  std::vector<std::filesystem::path> files;
  for (std::size_t i = 0; i < tab_count; ++i) {
    const std::filesystem::path path = root / ("f" + std::to_string(i) + ".txt");
    WriteFile(path, "x\n");
    files.push_back(path);
  }

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, files.front());
  for (std::size_t i = 1; i < files.size(); ++i) {
    Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, files[i]), "the fixture opens each tab");
  }
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "the last tab takes unsaved text");
  WorkspaceShellTestAccess::ActivateTab(shell, 0);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "the session restores");
  const std::size_t restored_tabs = WorkspaceShellTestAccess::OpenTabs(restored).size();
  Expect(restored_tabs == tab_count, [&] {
    return "a group of " + std::to_string(tab_count) + " tabs, within what a group may open, comes back whole, not " +
           std::to_string(restored_tabs) + " (soak e22c2d3c0807)";
  });
  WorkspaceShellTestAccess::ActivateTab(restored, restored_tabs - 1);
  const auto& last = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(last.dirty() && last.lines()[0] == "unsaved x", [&] {
    return "the last tab's unsaved text comes back, not '" + last.lines()[0] + "'";
  });
}

void TestWorkspaceShellRestoreSessionPreservesIndependentScrollPosition() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "deep.py";
  std::string content;
  for (int i = 0; i < 200; ++i) {
    content += "  line\n";
  }
  WriteFile(source, content);

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.SetScrollLine(40);
  Expect(editor.cursor_line() == 0,
         "scroll-independence fixture should leave the caret at line 0");
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "scroll-independence restore should succeed");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);

  const auto& reopened = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(reopened.cursor_line() == 0,
         "restore should preserve the line-0 caret");
  Expect(reopened.scroll_line() == 40,
         "restore should preserve the scroll position independent of the caret");
}

void TestWorkspaceShellActivatingDeletedDeferredTabPreservesIdentity() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "alpha.txt";
  const std::filesystem::path file_b = root / "beta.txt";
  WriteFile(file_a, "alpha\n");
  WriteFile(file_b, "beta\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  WorkspaceShellTestAccess::OpenFileInNewTab(shell, file_b);
  {
    const auto& tabs = WorkspaceShellTestAccess::OpenTabs(shell);
    std::size_t alpha_index = tabs.size();
    for (std::size_t i = 0; i < tabs.size(); ++i) {
      if (tabs[i].path == file_a.lexically_normal()) alpha_index = i;
    }
    Expect(alpha_index < tabs.size(), "alpha tab should exist before save");
    WorkspaceShellTestAccess::ActivateTab(shell, alpha_index);
  }
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "two-tab session restore should succeed");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);

  std::size_t beta_index = 0;
  {
    const auto& tabs = WorkspaceShellTestAccess::OpenTabs(restored);
    beta_index = tabs.size();
    for (std::size_t i = 0; i < tabs.size(); ++i) {
      if (tabs[i].path == file_b.lexically_normal()) beta_index = i;
    }
    Expect(beta_index < tabs.size(), "beta tab should be restored (deferred)");
  }

  std::filesystem::remove(file_b);
  WorkspaceShellTestAccess::ActivateTab(restored, beta_index);

  const auto& tabs = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(beta_index < tabs.size() && tabs[beta_index].path == file_b.lexically_normal(),
         "a deleted deferred tab must keep its real path, not the empty welcome path");
  Expect(tabs[beta_index].title == "beta.txt",
         "a deleted deferred tab must keep its filename title, not 'Welcome'");
}

void TestWorkspaceShellRestoredBackgroundTabSharesALiveBuffer() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "alpha.txt";
  const std::filesystem::path file_b = root / "beta.txt";
  WriteFile(file_a, "alpha\n");
  WriteFile(file_b, "beta\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  WorkspaceShellTestAccess::OpenFileInNewTab(shell, file_b);
  WorkspaceShellTestAccess::ActivateTab(shell, 0);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "the session restores");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  std::size_t beta_index = 0;
  {
    const auto& tabs = WorkspaceShellTestAccess::OpenTabs(restored);
    beta_index = tabs.size();
    for (std::size_t i = 0; i < tabs.size(); ++i) {
      if (tabs[i].path == file_b.lexically_normal()) beta_index = i;
    }
    Expect(beta_index < tabs.size() && !tabs[beta_index].editor_state.has_value(),
           "beta comes back as a handle, never hydrated");
  }

  Expect(WorkspaceShellTestAccess::SplitEditorGroup(
             restored, microide::workspace::EditorSplitOrientation::Vertical),
         "split");
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(restored, file_b), "beta opens in the new pane");
  const microide::editor::TextViewport& live = WorkspaceShellTestAccess::ActiveEditor(restored);

  WorkspaceShellTestAccess::FocusEditorGroup(restored, 0);
  WorkspaceShellTestAccess::ActivateTab(restored, beta_index);
  Expect(WorkspaceShellTestAccess::ActiveEditor(restored).SharesDocumentWith(live),
         "the restored tab shares the live buffer instead of reading a second one");
}

void TestWorkspaceShellRestoreSessionPreservesTreeExpansion() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path leaf = root / "dir_a" / "sub" / "leaf.txt";
  WriteFile(root / "README.md", "root\n");
  WriteFile(leaf, "leaf\n");
  WriteFile(root / "dir_b" / "other.txt", "other\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::SelectTreePath(shell, leaf),
         "tree fixture should be able to select the nested leaf");
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "tree-expansion restore should succeed");

  const auto& entries = WorkspaceShellTestAccess::TreeEntries(restored);
  const auto expanded_dir = [&](const std::filesystem::path& path) {
    const auto normalized = path.lexically_normal();
    for (const auto& entry : entries) {
      if (entry.path.lexically_normal() == normalized) {
        return entry.is_directory && entry.expanded;
      }
    }
    return false;
  };
  const auto leaf_visible = [&]() {
    const auto normalized = leaf.lexically_normal();
    for (const auto& entry : entries) {
      if (entry.path.lexically_normal() == normalized) {
        return true;
      }
    }
    return false;
  };
  Expect(expanded_dir(root / "dir_a"),
         "restore should re-expand dir_a");
  Expect(expanded_dir(root / "dir_a" / "sub"),
         "restore should re-expand dir_a/sub");
  Expect(leaf_visible(),
         "restore should reveal the nested leaf under the restored expansion");
  Expect(WorkspaceShellTestAccess::SelectedTreePath(restored).lexically_normal() ==
             leaf.lexically_normal(),
         "restore should re-select the saved tree node");
}

void TestWorkspaceShellRestoreSessionPreservesDirtyUntitledBufferContent() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "README.md", "root\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "tab"),
         "untitled session fixture should open a new untitled tab");
  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "scratch buffer"),
         "untitled session fixture should accept text input");
  editor.SetScrollLine(0);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "untitled session restore should succeed");
  WorkspaceShellTestAccess::ActivateTab(restored, 0);

  const auto& reopened = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(reopened.path().empty(),
         "untitled session restore should preserve the missing file path");
  Expect(reopened.lines().size() == 1 && reopened.lines()[0] == "scratch buffer",
         "untitled session restore should reopen the unsaved untitled buffer contents");
  Expect(reopened.dirty(),
         "untitled session restore should preserve the dirty state");
}

void TestWorkspaceShellRestoreSessionKeepsAnUntitledBuffersNumber() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "README.md", "root\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    for (const char* text : {"one", "", "three"}) {
      Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "tab"), "a new untitled tab");
      if (*text != '\0') {
        Expect(WorkspaceShellTestAccess::HandleTextInput(shell, text), "typing into it");
      }
    }
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore succeeds");
  std::string seen;
  bool three_kept_its_name = false;
  for (std::size_t tab = 0; tab < WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored); ++tab) {
    WorkspaceShellTestAccess::ActivateTab(restored, tab);
    const auto& view = WorkspaceShellTestAccess::ActiveEditor(restored);
    const std::string title = WorkspaceShellTestAccess::TabDisplayTitle(restored, tab);
    const std::string text = view.lines().empty() ? std::string() : std::string(view.lines()[0]);
    seen += title + "=" + text + "; ";
    three_kept_its_name = three_kept_its_name || (text == "three" && title.ends_with("Untitled-3"));
  }
  Expect(three_kept_its_name, "the unsaved Untitled-3 comes back as Untitled-3 (" + seen + ")");
}

void TestWorkspaceShellRestoreSessionRejoinsTheSplitPanesOfAnUntitledBuffer() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "README.md", "root\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "tab"), "a new untitled tab");
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "scratch"), "typing into it");
    Expect(WorkspaceShellTestAccess::SplitEditorGroup(
               shell, microide::workspace::EditorSplitOrientation::Vertical),
           "split");
    const auto& right = WorkspaceShellTestAccess::ActiveEditor(shell);
    WorkspaceShellTestAccess::FocusEditorGroup(shell, 0);
    Expect(WorkspaceShellTestAccess::ActiveEditor(shell).SharesDocumentWith(right),
           "the split shows the one buffer in both panes");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore succeeds");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  WorkspaceShellTestAccess::FocusEditorGroup(restored, 1);
  const auto& right = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(right.path().empty() && right.dirty(), "the right pane shows the unsaved buffer");
  WorkspaceShellTestAccess::FocusEditorGroup(restored, 0);
  const auto& left = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(left.path().empty() && left.dirty(), "the left pane shows the unsaved buffer");
  Expect(left.SharesDocumentWith(right),
         "both panes come back on ONE buffer, as they were before the kill");
}

void TestWorkspaceShellSessionStoresTheUnsavedTextOfASplitBufferOnce() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "saved\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    WorkspaceShellTestAccess::OpenFile(shell, source);
    WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an unsaved edit");
    Expect(WorkspaceShellTestAccess::SplitEditorGroup(
               shell, microide::workspace::EditorSplitOrientation::Vertical),
           "a second pane on the same buffer");
    Expect(WorkspaceShellTestAccess::SplitEditorGroup(
               shell, microide::workspace::EditorSplitOrientation::Vertical),
           "and a third");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  {
    microide::workspace::PersistenceService persistence;
    microide::workspace::PersistedProjectSessionState session;
    Expect(persistence.LoadProjectSession(microide::workspace::ProjectStateDirectory(root) / "session", &session, root) &&
               session.groups.size() == 3,
           "the session holds the three panes");
    std::size_t records_with_unsaved_text = 0;
    std::size_t records_of_the_unsaved_buffer = 0;
    for (const auto& group : session.groups) {
      for (const auto& tab : group.tabs) {
        records_of_the_unsaved_buffer += tab.dirty_snapshot ? 1 : 0;
        records_with_unsaved_text += tab.buffer.empty() ? 0 : 1;
      }
    }
    Expect(records_of_the_unsaved_buffer == 3, "every pane's record says its buffer is unsaved");
    Expect(records_with_unsaved_text == 1,
           "the unsaved text is stored once, not once per pane that shows it (soak 81f89cebe325: three panes on "
           "two 50 MB buffers were a session over the record limit, and no unsaved text was kept at all), got " +
               std::to_string(records_with_unsaved_text) + " copies");
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore succeeds");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  WorkspaceShellTestAccess::FocusEditorGroup(restored, 0);
  const auto& first = WorkspaceShellTestAccess::ActiveEditor(restored);
  for (std::size_t pane = 0; pane < 3; ++pane) {
    WorkspaceShellTestAccess::FocusEditorGroup(restored, pane);
    const auto& shown = WorkspaceShellTestAccess::ActiveEditor(restored);
    Expect(shown.dirty() && shown.lines().LineView(0) == "unsaved saved" && shown.SharesDocumentWith(first),
           "pane " + std::to_string(pane) + " comes back on the one unsaved buffer, got " +
               std::string(shown.lines().LineView(0)));
  }
}

void TestWorkspaceShellAFileOpenedThroughALinkJoinsTheBufferItsTargetHolds() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path target = root / "crlf.txt";
  const std::filesystem::path link = root / "link-to-crlf.txt";
  WriteFile(target, "first\r\n");
  std::filesystem::create_symlink("crlf.txt", link);
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, target);
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an unsaved edit in the target's tab");
  WorkspaceShellTestAccess::OpenFile(shell, link);
  const auto& group = WorkspaceShellTestAccess::CurrentProjectState(shell).focused_group();
  Expect(group.open_tabs.size() == 1,
         "opening the link focuses the tab that holds its target, not a second buffer of the same file whose "
         "save would overwrite the first (soak 44f627613868), got " +
             std::to_string(group.open_tabs.size()) + " tabs");
  const editor::TextViewport& shown = WorkspaceShellTestAccess::ActiveEditor(shell);
  Expect(shown.lines().LineView(0) == "unsaved first",
         "so it shows the unsaved edit, got " + std::string(shown.lines().LineView(0)));
}

void TestWorkspaceShellAReopenedEditorJoinsTheBufferItsDiffHolds() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "README.md";
  WriteFile(source, "# readme\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  InitializeGitRepo(root);
  CommitAll(root, "Add the fixture", "fixture");
  WriteFile(source, "# readme, changed\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::OpenFile(shell, source);
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an unsaved edit in the editor tab");
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"),
         "the working-tree diff opens beside it");
  WorkspaceShellTestAccess::CloseTab(shell, 0);
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 1 &&
             WorkspaceShellTestAccess::ActiveTabIsCompare(shell),
         "the editor tab is closed; the diff keeps the unsaved buffer");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "reopen-closed-editor"), "reopen the editor tab");
  const auto& group = WorkspaceShellTestAccess::CurrentProjectState(shell).focused_group();
  Expect(group.has_active_tab() && group.active_tab().path == source.lexically_normal(),
         "the reopened tab is active");
  const editor::TextViewport* reopened = WorkspaceShellTestAccess::ActiveNavigableViewport(shell);
  const auto& compare_tab = group.open_tabs[0];
  Expect(reopened != nullptr && compare_tab.compare.has_value() &&
             compare_tab.compare->right_viewport.SharesDocumentWith(*reopened),
         "the reopened editor is the diff's buffer, not a second one read from disk (soak 8d52e6176b32)");
  Expect(reopened != nullptr && reopened->lines().LineView(0) == "unsaved # readme, changed",
         "so it shows the unsaved edit, got " +
             (reopened ? std::string(reopened->lines().LineView(0)) : std::string("none")));
  const util::JsonValue held = WorkspaceShellTestAccess::ControlQuery(shell, "invariants");
  Expect(held["ok"].AsBool(), "and the workspace's own rules hold: " + util::SerializeJson(held));
  WorkspaceShellTestAccess::CloseTab(shell, 1);
  WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore succeeds");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored) == 1 &&
             WorkspaceShellTestAccess::ActiveTabIsCompare(restored),
         "after a relaunch only the diff is open");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(restored, "reopen-closed-editor"),
         "the closed editor is still remembered");
  const auto& restored_group = WorkspaceShellTestAccess::CurrentProjectState(restored).focused_group();
  const editor::TextViewport* again = WorkspaceShellTestAccess::ActiveNavigableViewport(restored);
  const auto& restored_compare = restored_group.open_tabs[0];
  Expect(again != nullptr && restored_compare.compare.has_value() &&
             restored_compare.compare->right_viewport.SharesDocumentWith(*again),
         "after a relaunch too, the reopened editor is the diff's buffer");
  Expect(again != nullptr && again->lines().LineView(0) == "unsaved # readme, changed",
         "with the unsaved edit, got " + (again ? std::string(again->lines().LineView(0)) : std::string("none")));
  const util::JsonValue restored_held = WorkspaceShellTestAccess::ControlQuery(restored, "invariants");
  Expect(restored_held["ok"].AsBool(), "and the rules hold: " + util::SerializeJson(restored_held));
}

void TestWorkspaceShellRestoreSessionRejoinsADiffWithItsEditorTabsBuffer() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "main.cpp";
  WriteFile(source, "int alpha() {\n  return 1;\n}\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  InitializeGitRepo(root);
  CommitAll(root, "Add the fixture", "fixture");
  WriteFile(source, "int beta() {\n  return 2;\n}\n");
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    WorkspaceShellTestAccess::OpenFile(shell, source);
    WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "// unsaved\n"), "an unsaved edit in the editor tab");
    Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"),
           "the working-tree diff opens beside it");
    Expect(WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.SharesDocumentWith(
               WorkspaceShellTestAccess::FocusedGroupTabEditor(shell, 0)),
           "before the relaunch the diff's editable side is the editor tab's buffer");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore succeeds");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored) == 2 &&
             WorkspaceShellTestAccess::ActiveTabIsCompare(restored),
         "both tabs come back, the diff in front");
  const editor::TextViewport& editor = WorkspaceShellTestAccess::FocusedGroupTabEditor(restored, 0);
  const auto& compare = WorkspaceShellTestAccess::ActiveCompare(restored);
  Expect(editor.dirty() && editor.lines().LineView(0) == "// unsaved",
         "the editor tab comes back with its unsaved edit");
  Expect(compare.right_editable, "the diff's working-tree side is editable again");
  Expect(compare.right_viewport.SharesDocumentWith(editor),
         "and is the editor tab's buffer again, not a second one read from disk");
  Expect(compare.right_viewport.lines().LineView(0) == "// unsaved",
         "so the diff shows the unsaved edit, got " + std::string(compare.right_viewport.lines().LineView(0)));
  const util::JsonValue held = WorkspaceShellTestAccess::ControlQuery(restored, "invariants");
  Expect(held["ok"].AsBool(), "and the workspace's own rules hold: " + util::SerializeJson(held));

  const std::filesystem::path other = root / "notes.txt";
  WriteFile(other, "notes\n");
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    WorkspaceShellTestAccess::OpenFile(shell, other);
    Expect(WorkspaceShellTestAccess::SplitEditorGroup(
               shell, microide::workspace::EditorSplitOrientation::Vertical),
           "a second pane");
    Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"),
           "the diff opens in the second pane");
    const editor::TextViewport* second = &WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport;
    WorkspaceShellTestAccess::FocusEditorGroup(shell, 0);
    Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"),
           "and again in the first");
    WorkspaceShellTestAccess::FocusEditorGroup(shell, 1);
    second = &WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport;
    WorkspaceShellTestAccess::FocusEditorGroup(shell, 0);
    Expect(WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.SharesDocumentWith(*second),
           "before the relaunch the two diffs edit one buffer");
    WorkspaceShellTestAccess::SaveSessionState(shell);
  }
  WorkspaceShell again;
  WorkspaceShellTestAccess::SetProjectRoot(again, root);
  WorkspaceShellTestAccess::SetWindowSize(again, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(again), "the second restore succeeds");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(again);
  WorkspaceShellTestAccess::SettleCompareLoads(again);
  Expect(WorkspaceShellTestAccess::EditorGroupCount(again) == 2, "both panes come back");
  WorkspaceShellTestAccess::FocusEditorGroup(again, 1);
  Expect(WorkspaceShellTestAccess::ActiveTabIsCompare(again), "the second pane's diff is in front");
  const editor::TextViewport* second = &WorkspaceShellTestAccess::ActiveCompare(again).right_viewport;
  WorkspaceShellTestAccess::FocusEditorGroup(again, 0);
  Expect(WorkspaceShellTestAccess::ActiveTabIsCompare(again), "and the first pane's");
  Expect(WorkspaceShellTestAccess::ActiveCompare(again).right_viewport.SharesDocumentWith(*second),
         "the two diffs come back on one buffer");
}

void TestWorkspaceShellRestoreSessionKeepsUnsavedEditsMadeOnlyInADiff() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "src" / "main.cpp";
  const std::filesystem::path changed = root / "changed.txt";
  WriteFile(source, "int alpha() {\r\n  return 1;\r\n}\r\n");
  WriteFile(changed, "one\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  InitializeGitRepo(root);
  CommitAll(root, "Add the fixture", "fixture");
  WriteFile(source, "int beta() {\r\n  return 2;\r\n}\r\n");
  WriteFile(changed, "two\n");
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
    for (const auto& path : {changed, source}) {
      Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, path, "HEAD", "HEAD"),
             "the working-tree diff opens, no editor tab on the file");
      WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.MoveCursorTo(0, 0);
      Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "// unsaved\n"), "a line typed into its editable side");
      Expect(WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.dirty(), "which is now unsaved");
    }
    WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
    Expect(WorkspaceShellTestAccess::SessionFlushArmed(shell),
           "an edit in a diff arms the crash-safety flush as one in an editor tab does");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WriteFile(changed, "two, edited elsewhere\n");

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore after the crash");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored) == 2 &&
             WorkspaceShellTestAccess::ActiveTabIsCompare(restored),
         "both diffs come back, the last in front");
  {
    auto& compare = WorkspaceShellTestAccess::ActiveCompare(restored);
    Expect(compare.right_editable && compare.right_viewport.path() == source, "the diff of main.cpp, editable again");
    Expect(compare.right_viewport.dirty(), "its side comes back unsaved");
    Expect(compare.right_viewport.SerializeDocumentText() == "// unsaved\r\nint beta() {\r\n  return 2;\r\n}\r\n",
           "with the typed line and the file's own line ending, got " +
               compare.right_viewport.SerializeDocumentText());
    WorkspaceShellTestAccess::RefreshActiveCompareDerivedState(restored);
    Expect(compare.model.right_source->view().find("// unsaved") != std::string::npos,
           "and the diff is of that text, not of the file on disk");
    const util::JsonValue held = WorkspaceShellTestAccess::ControlQuery(restored, "invariants");
    Expect(held["ok"].AsBool(), "the workspace's own rules hold: " + util::SerializeJson(held));
    const auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(restored, "save");
    Expect(outcome.ok && ReadFile(source) == "// unsaved\r\nint beta() {\r\n  return 2;\r\n}\r\n",
           "a file nobody touched saves: " + outcome.error);
  }
  WorkspaceShellTestAccess::ActivateTab(restored, 0);
  {
    auto& compare = WorkspaceShellTestAccess::ActiveCompare(restored);
    Expect(compare.right_viewport.path() == changed && compare.right_viewport.dirty() &&
               compare.right_viewport.lines().LineView(0) == "// unsaved",
           "the other diff's unsaved line is back too");
    const auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(restored, "save");
    Expect(!outcome.ok, "its save is refused: the file changed while microide was down");
    Expect(ReadFile(changed) == "two, edited elsewhere\n", "the other edit is still on disk");
    Expect(compare.right_viewport.dirty(), "and the restored text is kept, unsaved");
  }
}

void TestWorkspaceShellRestoreSessionKeepsUnsavedEditsMadeInAFileCompare() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path left = root / "left.txt";
  const std::filesystem::path right = root / "right.txt";
  const std::filesystem::path other = root / "other.txt";
  WriteFile(left, "one\n");
  WriteFile(right, "two\n");
  WriteFile(other, "other\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  const std::string compare_files = "compare-files " + left.string() + " " + right.string();
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, compare_files), "compare-files opens the diff");
    WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an edit in its editable side");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  {
    WorkspaceShell restored;
    WorkspaceShellTestAccess::SetProjectRoot(restored, root);
    WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
    Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore after the crash");
    WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
    Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored) == 1 &&
               !WorkspaceShellTestAccess::ActiveTabIsCompare(restored),
           "one tab comes back, an editor tab");
    const editor::TextViewport& editor = WorkspaceShellTestAccess::ActiveEditor(restored);
    Expect(editor.path() == right && editor.dirty() && editor.lines().LineView(0) == "unsaved two",
           "on the right-hand file, holding the unsaved text");
    Expect(WorkspaceShellTestAccess::ExecuteControlCommand(restored, "save").ok, "the restored text saves");
    WorkspaceShellTestAccess::OpenFile(restored, other);
    WorkspaceShellTestAccess::SaveSessionState(restored);
  }
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    Expect(WorkspaceShellTestAccess::RestoreSessionState(shell), "the session with right.txt in the background");
    WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(shell);
    Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 2, "right.txt and other.txt");
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, compare_files), "compare-files opens the diff");
    WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "again "), "an edit in its editable side");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore after the second crash");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored) == 2,
         "the two editor tabs come back, and no third on right.txt (" +
             std::to_string(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored)) + ")");
  const editor::TextViewport& editor = WorkspaceShellTestAccess::FocusedGroupTabEditor(restored, 0);
  Expect(editor.path() == right && editor.dirty() && editor.lines().LineView(0) == "again unsaved two",
         "right.txt's tab holds the unsaved text, got " + std::string(editor.lines().LineView(0)));
}

struct LooseDiffWithNoProject {
  TemporaryDirectory temp_dir;
  std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::path left = temp_dir.path() / "loose" / "left.txt";
  std::filesystem::path right = temp_dir.path() / "loose" / "right.txt";
  std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::path home = (WriteFile(root / "a.txt", "a\n"), WriteFile(left, "one\n"), WriteFile(right, "two\n"),
                                std::filesystem::create_directories(xdg_state_home),
                                std::filesystem::create_directories(xdg_config_home),
                                std::filesystem::create_directories(temp_dir.path() / "home"), temp_dir.path() / "home");
  ScopedEnvVar scoped_home{"HOME", home.string()};
  ScopedAppHomes scoped_app_homes{xdg_state_home, xdg_config_home};

  void EditTheRightSide(WorkspaceShell& shell) const {
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    Expect(WorkspaceShellTestAccess::CurrentProjectState(shell).root.empty(), "no project is open");
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "compare-files " + left.string() + " " + right.string()),
           "compare-files opens the diff with no project");
    WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an edit in its editable side");
  }

  void ExpectTheUnsavedTextIsBack(WorkspaceShell& shell, const std::string& when) const {
    Expect(WorkspaceShellTestAccess::CurrentProjectState(shell).root.empty(), when + ": no project is open");
    Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 1 &&
               !WorkspaceShellTestAccess::ActiveTabIsCompare(shell),
           when + ": one tab is there, an editor tab (" +
               std::to_string(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell)) + ")");
    if (WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) != 1 ||
        WorkspaceShellTestAccess::ActiveTabIsCompare(shell)) {
      return;
    }
    const editor::TextViewport& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
    Expect(editor.path() == right && editor.dirty() && editor.lines().LineView(0) == "unsaved two",
           when + ": on the right-hand file, holding the unsaved text");
  }
};

void TestWorkspaceShellADiffsUnsavedTextWithNoProjectComesBackAfterACrash() {
  const LooseDiffWithNoProject loose;
  {
    WorkspaceShell shell;
    loose.EditTheRightSide(shell);
    WorkspaceShellTestAccess::SaveWorkspaceSession(shell);
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreWorkspaceSession(restored), "the workspace with no project comes back");
  loose.ExpectTheUnsavedTextIsBack(restored, "after the crash");
}

void TestWorkspaceShellADiffsUnsavedTextWithNoProjectComesBackAtAFirstLaunch() {
  const LooseDiffWithNoProject loose;
  {
    WorkspaceShell shell;
    loose.EditTheRightSide(shell);
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(restored.Initialize({}), "a launch with no project and no workspace on record");
  loose.ExpectTheUnsavedTextIsBack(restored, "after the crash");
}

void TestWorkspaceShellADiffsUnsavedTextWithNoProjectOutlivesAProjectOpenedOverIt() {
  const LooseDiffWithNoProject loose;
  WorkspaceShell shell;
  loose.EditTheRightSide(shell);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, loose.root, false, false), "a project opens over it");
  Expect(WorkspaceShellTestAccess::CurrentProjectState(shell).root == loose.root, "and is the window's project");
  WorkspaceShellTestAccess::CloseProject(shell, 0);
  loose.ExpectTheUnsavedTextIsBack(shell, "once the project is closed again");
}

struct LaunchWithSessionRestoreOff {
  TemporaryDirectory temp_dir;
  std::filesystem::path edited_root = temp_dir.path() / "edited";
  std::filesystem::path edited_file = edited_root / "draft.txt";
  std::filesystem::path clean_root = temp_dir.path() / "clean";
  std::filesystem::path clean_file = clean_root / "kept.txt";
  std::filesystem::path launch_root = temp_dir.path() / "launch";
  std::filesystem::path launch_file = launch_root / "other.txt";
  std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::path home = (WriteFile(edited_file, "draft\n"), WriteFile(clean_file, "kept\n"),
                                WriteFile(launch_file, "other\n"), std::filesystem::create_directories(xdg_state_home),
                                std::filesystem::create_directories(xdg_config_home),
                                std::filesystem::create_directories(temp_dir.path() / "home"), temp_dir.path() / "home");
  ScopedEnvVar scoped_home{"HOME", home.string()};
  ScopedAppHomes scoped_app_homes{xdg_state_home, xdg_config_home};

  static void TurnRestoreOff(WorkspaceShell& shell) {
    Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "session.restore_on_launch", "false"),
           "Restore Session on Launch turns off");
    WorkspaceShellTestAccess::SaveUserConfig(shell);
  }

  void OpenWithOneFile(WorkspaceShell& shell, const std::filesystem::path& root,
                       const std::filesystem::path& file) const {
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false), root.filename().string() + " opens");
    WorkspaceShellTestAccess::OpenFile(shell, file);
  }

  void TypeInTheEditedProject(WorkspaceShell& shell) const {
    OpenWithOneFile(shell, edited_root, edited_file);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an edit that is not saved");
  }

  static void CrashWithTheSessionStaged(WorkspaceShell& shell) {
    WorkspaceShellTestAccess::SaveWorkspaceSession(shell);
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }

  void ExpectTheUnsavedTextIsBack(WorkspaceShell& shell, const std::string& when) const {
    Expect(WorkspaceShellTestAccess::ProjectCount(shell) == 1 &&
               WorkspaceShellTestAccess::ProjectRoot(shell) == edited_root.lexically_normal(),
           when + ": the project holding unsaved text is the one open (" +
               WorkspaceShellTestAccess::ProjectRoot(shell).string() + ", " +
               std::to_string(WorkspaceShellTestAccess::ProjectCount(shell)) + " open)");
    const editor::TextViewport& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
    Expect(editor.path() == edited_file.lexically_normal() && editor.dirty() &&
               editor.lines().LineView(0) == "unsaved draft",
           when + ": its buffer holds the unsaved text");
  }
};

void LaunchInSafeMode(WorkspaceShell& shell, const std::filesystem::path& root) {
  workspace::WorkspaceStartupOptions options;
  options.safe_mode = true;
  shell.SetStartupOptions(std::move(options));
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(shell.Initialize(root), "a safe-mode launch");
}

enum class ConfigDamage { None, Primary, PrimaryAndBackup, PrimaryGone, PrimaryGoneAndBackup };
enum class EarlierStart { None, AfterTheDamage, AfterTheDamageWhoseFileIsGone };

struct HistoryStart {
  std::string_view what;
  std::optional<std::string> stored_days;
  bool old_version_stays = true;
  ConfigDamage damage = ConfigDamage::None;
  bool safe_mode = false;
  std::optional<std::string> set_days;
  EarlierStart earlier = EarlierStart::None;
};

void ExpectHistoryAfterAStart(const HistoryStart& start) {
  namespace notes = project::notes;
  TemporaryDirectory temp_dir;
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedEnvVar scoped_data("XDG_DATA_HOME", (temp_dir.path() / "data").string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", temp_dir.path() / "xdg-config-home");
  const std::filesystem::path root = notes::NotesRoot();
  Expect(notes::KeepVersion(root, "plan.md", "old", std::chrono::system_clock::now() - std::chrono::days{100}),
         "a version 100 days old");
  std::filesystem::path config;
  {
    WorkspaceShell writer;
    config = platform::ResolveAppDirectory(platform::UserDirectoryKind::Config, "microide") / "config";
    WorkspaceShellTestAccess::SaveUserConfig(writer);
    WorkspaceShellTestAccess::FlushPendingStateWrites(writer);
    if (start.stored_days.has_value()) {
      WorkspaceShellTestAccess::SetRawUserSetting(writer, "notes.history_days", *start.stored_days);
    }
    WorkspaceShellTestAccess::SetRawUserSetting(writer, "editor.tab_size", "3");
    WorkspaceShellTestAccess::SaveUserConfig(writer);
    WorkspaceShellTestAccess::FlushPendingStateWrites(writer);
  }
  const std::filesystem::path backup = persistence::PersistedRecordWriter::BackupPathFor(config);
  Expect(std::filesystem::exists(config) && std::filesystem::exists(backup), "the config and its backup are on disk");
  if (start.damage == ConfigDamage::PrimaryGone || start.damage == ConfigDamage::PrimaryGoneAndBackup) {
    std::filesystem::remove(config);
  } else if (start.damage != ConfigDamage::None) {
    WriteFile(config, "not a config");
  }
  if (start.damage == ConfigDamage::PrimaryAndBackup || start.damage == ConfigDamage::PrimaryGoneAndBackup) {
    WriteFile(backup, "nor this");
  }
  if (start.earlier != EarlierStart::None) {
    WorkspaceShell earlier;
    WorkspaceShellTestAccess::SetWindowSize(earlier, 1280, 720);
    Expect(earlier.Initialize({}), "an earlier shell starts");
    WorkspaceShellTestAccess::SaveUserConfig(earlier);
    WorkspaceShellTestAccess::FlushPendingStateWrites(earlier);
    WorkspaceShellTestAccess::DrainProjectBackgroundExecutor(earlier);
    earlier.Shutdown();
    Expect(std::filesystem::exists(config), "which writes the config again");
  }
  if (start.earlier == EarlierStart::AfterTheDamageWhoseFileIsGone) {
    std::vector<std::filesystem::path> damaged;
    for (const auto& entry : std::filesystem::directory_iterator(config.parent_path())) {
      if (entry.path().filename().string().find(".damaged-") != std::string::npos) {
        damaged.push_back(entry.path());
      }
    }
    Expect(!damaged.empty(), "the damaged config was set aside");
    for (const std::filesystem::path& file : damaged) {
      std::filesystem::remove(file);
    }
  }
  WorkspaceShell shell;
  workspace::WorkspaceStartupOptions options;
  options.safe_mode = start.safe_mode;
  if (start.set_days.has_value()) {
    options.setting_overrides.emplace_back("notes.history_days", *start.set_days);
  }
  shell.SetStartupOptions(std::move(options));
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  const auto release_background = WorkspaceShellTestAccess::HoldProjectBackgroundExecutor(shell);
  Expect(shell.Initialize({}), "the shell starts while its background worker is busy");
  release_background->set_value();
  WorkspaceShellTestAccess::ApplyLiveSettings(shell);
  WorkspaceShellTestAccess::DrainProjectBackgroundExecutor(shell);
  Expect(notes::ListVersions(root, "plan.md").size() == (start.old_version_stays ? 1U : 0U),
         std::string(start.what) + (start.old_version_stays ? ": the old version stays" : ": the old version goes"));
}

void TestAStartDropsOldNoteVersionsOnlyByAnAgeItReallyRead() {
  ExpectHistoryAfterAStart({.what = "no age chosen", .stored_days = {}, .old_version_stays = false});
  ExpectHistoryAfterAStart({.what = "99 days", .stored_days = "99", .old_version_stays = false});
  ExpectHistoryAfterAStart({.what = "3650 days", .stored_days = "3650"});
  ExpectHistoryAfterAStart({.what = "an age that is no number", .stored_days = "36x0"});
  ExpectHistoryAfterAStart(
      {.what = "an unreadable config", .stored_days = "3650", .damage = ConfigDamage::PrimaryAndBackup});
  ExpectHistoryAfterAStart({.what = "an older backup", .stored_days = "3650", .damage = ConfigDamage::Primary});
  for (const ConfigDamage damage : {ConfigDamage::Primary, ConfigDamage::PrimaryAndBackup, ConfigDamage::PrimaryGoneAndBackup}) {
    ExpectHistoryAfterAStart({.what = "the start after a damaged config",
                              .stored_days = "3650",
                              .damage = damage,
                              .earlier = EarlierStart::AfterTheDamage});
  }
  ExpectHistoryAfterAStart({.what = "a start after the user removed the damaged config",
                            .stored_days = "3650",
                            .old_version_stays = false,
                            .damage = ConfigDamage::PrimaryAndBackup,
                            .earlier = EarlierStart::AfterTheDamageWhoseFileIsGone});
  ExpectHistoryAfterAStart({.what = "only the backup left", .stored_days = "3650", .damage = ConfigDamage::PrimaryGone});
  ExpectHistoryAfterAStart({.what = "safe mode, 3650 days", .stored_days = "3650", .safe_mode = true});
  ExpectHistoryAfterAStart({.what = "safe mode, no age chosen", .stored_days = {}, .safe_mode = true});
  ExpectHistoryAfterAStart({.what = "--set 1 for this run", .stored_days = "3650", .set_days = "1"});
}

void TestSafeModeLeavesWhatWasStoredForTheNextLaunch() {
  const LaunchWithSessionRestoreOff launch;
  {
    WorkspaceShell shell;
    launch.TypeInTheEditedProject(shell);
    launch.CrashWithTheSessionStaged(shell);
  }
  {
    WorkspaceShell safe;
    LaunchInSafeMode(safe, launch.edited_root);
    WorkspaceShellTestAccess::OpenFile(safe, launch.edited_file);
    Expect(!WorkspaceShellTestAccess::ActiveEditor(safe).dirty(), "safe mode shows the file, not the stored text");
    Expect(WorkspaceShellTestAccess::HandleTextInput(safe, "typed in safe mode "), "an edit in safe mode");
    WorkspaceShellTestAccess::SaveConfigState(safe);
    launch.CrashWithTheSessionStaged(safe);
    safe.Shutdown();
  }
  WorkspaceShell relaunched;
  WorkspaceShellTestAccess::SetWindowSize(relaunched, 1280, 720);
  Expect(relaunched.Initialize({}), "the next normal launch");
  launch.ExpectTheUnsavedTextIsBack(relaunched, "after a safe-mode run");
}

void TestSafeModeLeavesTheUnsavedTextOfNoProject() {
  const LooseDiffWithNoProject loose;
  {
    WorkspaceShell shell;
    loose.EditTheRightSide(shell);
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  {
    WorkspaceShell safe;
    LaunchInSafeMode(safe, {});
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(safe);
    safe.Shutdown();
  }
  WorkspaceShell relaunched;
  WorkspaceShellTestAccess::SetWindowSize(relaunched, 1280, 720);
  Expect(relaunched.Initialize({}), "the next normal launch");
  loose.ExpectTheUnsavedTextIsBack(relaunched, "after a safe-mode run");
}

void TestQuittingSafeModeAsksAboutTextNoSessionKeeps() {
  const LaunchWithSessionRestoreOff launch;
  WorkspaceShell safe;
  LaunchInSafeMode(safe, launch.edited_root);
  WorkspaceShellTestAccess::OpenFile(safe, launch.edited_file);
  Expect(WorkspaceShellTestAccess::HandleTextInput(safe, "unsaved "), "an edit in safe mode");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(safe, launch.clean_root, false, false), "a second project in front");
  safe.RequestQuit();
  Expect(WorkspaceShellTestAccess::DirtyPromptVisible(safe) && !safe.ConsumeQuitRequested(),
         "the quit waits for an answer about the project behind");
  safe.RequestQuit(true);
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(safe) && safe.ConsumeQuitRequested(),
         "a termination signal does not wait");
}

void TestAQuitWhoseSessionKeepsTheTextDoesNotAsk() {
  const LaunchWithSessionRestoreOff launch;
  WorkspaceShell shell;
  launch.TypeInTheEditedProject(shell);
  shell.RequestQuit();
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell) && shell.ConsumeQuitRequested(),
         "the session keeps the text");
}

void TestAProjectRestoredDuringASafeModeRunIsSaved() {
  const LaunchWithSessionRestoreOff launch;
  {
    WorkspaceShell shell;
    launch.OpenWithOneFile(shell, launch.edited_root, launch.edited_file);
    launch.CrashWithTheSessionStaged(shell);
  }
  {
    WorkspaceShell safe;
    LaunchInSafeMode(safe, {});
    Expect(WorkspaceShellTestAccess::OpenProjectTab(safe, launch.edited_root, true, false), "opened with its session");
    WorkspaceShellTestAccess::OpenFile(safe, launch.edited_file);
    Expect(WorkspaceShellTestAccess::HandleTextInput(safe, "unsaved "), "an edit");
    safe.RequestQuit();
    Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(safe), "its session keeps the text, so nothing asks");
    safe.Shutdown();
  }
  WorkspaceShell relaunched;
  WorkspaceShellTestAccess::SetWindowSize(relaunched, 1280, 720);
  Expect(relaunched.Initialize({}), "the next normal launch");
  launch.ExpectTheUnsavedTextIsBack(relaunched, "after the project was restored in safe mode");
}

void TestWorkspaceShellUnsavedTextComesBackAtALaunchThatDoesNotRestoreTheSession() {
  const LaunchWithSessionRestoreOff launch;
  {
    WorkspaceShell shell;
    launch.OpenWithOneFile(shell, launch.clean_root, launch.clean_file);
    launch.TypeInTheEditedProject(shell);
    launch.TurnRestoreOff(shell);
    launch.CrashWithTheSessionStaged(shell);
  }
  WorkspaceShell relaunched;
  WorkspaceShellTestAccess::SetWindowSize(relaunched, 1280, 720);
  Expect(relaunched.Initialize(launch.launch_root), "the launch from another folder");
  launch.ExpectTheUnsavedTextIsBack(relaunched, "started in another folder");
}

void TestWorkspaceShellUnsavedTextComesBackInANamedProjectThatDoesNotRestoreItsSession() {
  const LaunchWithSessionRestoreOff launch;
  {
    WorkspaceShell shell;
    launch.TypeInTheEditedProject(shell);
    launch.TurnRestoreOff(shell);
    launch.CrashWithTheSessionStaged(shell);
  }
  WorkspaceShell relaunched;
  WorkspaceShellTestAccess::SetWindowSize(relaunched, 1280, 720);
  microide::workspace::WorkspaceStartupOptions options;
  options.project_path = launch.edited_root;
  relaunched.SetStartupOptions(std::move(options));
  Expect(relaunched.Initialize(launch.edited_root), "the launch that names the project");
  launch.ExpectTheUnsavedTextIsBack(relaunched, "named on the command line");
}

void TestWorkspaceShellALaunchThatDoesNotRestoreTheSessionStartsCleanAndKeepsProjectSettings() {
  const LaunchWithSessionRestoreOff launch;
  {
    WorkspaceShell shell;
    launch.OpenWithOneFile(shell, launch.clean_root, launch.clean_file);
    launch.OpenWithOneFile(shell, launch.launch_root, launch.launch_file);
    WorkspaceShellTestAccess::SetSettingsWriteScope(shell, microide::workspace::SettingScope::Project);
    Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "editor.tab_size", "3"), "a project setting");
    WorkspaceShellTestAccess::SetSettingsWriteScope(shell, microide::workspace::SettingScope::User);
    launch.TurnRestoreOff(shell);
    WorkspaceShellTestAccess::SaveConfigState(shell);
    WorkspaceShellTestAccess::SaveSessionState(shell);
    WorkspaceShellTestAccess::SaveWorkspaceSession(shell);
  }
  {
    WorkspaceShell relaunched;
    WorkspaceShellTestAccess::SetWindowSize(relaunched, 1280, 720);
    Expect(relaunched.Initialize(launch.launch_root), "the launch in the project's folder");
    Expect(WorkspaceShellTestAccess::ProjectCount(relaunched) == 1 &&
               WorkspaceShellTestAccess::ProjectRoot(relaunched) == launch.launch_root.lexically_normal(),
           "only the launch folder is open: no project of the last run comes back");
    Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(relaunched) == 0, "with none of its tabs");
    Expect(WorkspaceShellTestAccess::GetSettingValue(relaunched, "editor.tab_size") == std::optional<std::string>("3"),
           "and its own settings still apply");
    WorkspaceShellTestAccess::SaveConfigState(relaunched);
    WorkspaceShellTestAccess::SaveSessionState(relaunched);
  }
  WorkspaceShell later;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(later, launch.launch_root, true, false), "the project opens again");
  Expect(WorkspaceShellTestAccess::GetSettingValue(later, "editor.tab_size") == std::optional<std::string>("3"),
         "the clean launch did not write the project's settings away");
}

void TestWorkspaceShellUnsavedTextWithNoProjectComesBackAtALaunchThatDoesNotRestoreTheSession() {
  const LooseDiffWithNoProject loose;
  {
    WorkspaceShell shell;
    loose.EditTheRightSide(shell);
    LaunchWithSessionRestoreOff::TurnRestoreOff(shell);
    LaunchWithSessionRestoreOff::CrashWithTheSessionStaged(shell);
  }
  WorkspaceShell relaunched;
  WorkspaceShellTestAccess::SetWindowSize(relaunched, 1280, 720);
  Expect(relaunched.Initialize(loose.root), "the launch from a folder");
  loose.ExpectTheUnsavedTextIsBack(relaunched, "with session restore off");
}

void TestWorkspaceShellRestoreSessionKeepsADiffsUnsavedTextWhenTheDiffIsGone() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "one\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  InitializeGitRepo(root);
  CommitAll(root, "Add the fixture", "fixture");
  WriteFile(source, "two\n");
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"), "the diff opens");
    WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "unsaved "), "an edit in its editable side");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  {
    const std::filesystem::path session_path = microide::workspace::ProjectStateDirectory(root) / "session";
    microide::workspace::PersistenceService persistence;
    microide::workspace::PersistedProjectSessionState session;
    Expect(persistence.LoadProjectSession(session_path, &session, {}) && session.groups.size() == 1 &&
               session.groups[0].tabs.size() == 1 && session.groups[0].tabs[0].kind == "compare",
           "the session holds the one compare record");
    Expect(session.groups[0].tabs[0].dirty_snapshot, "which carries the unsaved text");
    session.groups[0].tabs[0].compare_commit_hash.clear();
    Expect(persistence.SaveProjectSession(session_path, std::move(session)), "the doctored record is written");
    persistence.FlushPendingWrites();
  }

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore after the crash");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored) == 1 &&
             !WorkspaceShellTestAccess::ActiveTabIsCompare(restored),
         "one tab comes back, and it is not a diff");
  const editor::TextViewport& editor = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(editor.path() == source && editor.dirty() && editor.lines().LineView(0) == "unsaved two",
         "an editor tab on the file, holding the unsaved text");
}

void TestWorkspaceShellQuitShutdownPersistsDirtyEditorBuffers() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = root / "notes.txt";
  WriteFile(source, "alpha\nbeta\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false),
         "quit session fixture should open the project");
  WorkspaceShellTestAccess::OpenFile(shell, source);
  auto& file_editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  file_editor.MoveCursorTo(1, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "dirty "),
         "quit session fixture should dirty the file-backed editor");
  file_editor.SetScrollLine(1);

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "tab"),
         "quit session fixture should open an untitled tab");
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "scratch buffer"),
         "quit session fixture should dirty the untitled editor");

  shell.RequestQuit();
  Expect(!WorkspaceShellTestAccess::DirtyPromptVisible(shell),
         "quit should not show the dirty prompt for dirty editors");
  Expect(shell.ConsumeQuitRequested(),
         "quit should signal shutdown immediately");

  shell.Shutdown();

  Expect(ReadFile(source) == "alpha\nbeta\n",
         "quit session persistence should not write dirty file-backed buffers to disk");

  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::RestoreWorkspaceSession(restored),
         "workspace session restore after quit should succeed");
  Expect(WorkspaceShellTestAccess::ProjectCount(restored) == 1,
         "workspace session restore after quit should reopen the saved project");
  Expect(WorkspaceShellTestAccess::ProjectRoot(restored) == root.lexically_normal(),
         "workspace session restore after quit should reactivate the original project");

  const auto& tabs = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(tabs.size() == 2,
         "workspace session restore after quit should reopen both dirty editor tabs");

  std::size_t file_tab_index = tabs.size();
  std::size_t untitled_tab_index = tabs.size();
  for (std::size_t i = 0; i < tabs.size(); ++i) {
    if (tabs[i].path == source.lexically_normal()) {
      file_tab_index = i;
    }
    if (tabs[i].path.empty()) {
      untitled_tab_index = i;
    }
  }

  Expect(file_tab_index < tabs.size(),
         "workspace session restore after quit should reopen the dirty file-backed editor");
  Expect(untitled_tab_index < tabs.size(),
         "workspace session restore after quit should reopen the dirty untitled editor");

  WorkspaceShellTestAccess::ActivateTab(restored, file_tab_index);
  const auto& reopened_file = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(reopened_file.lines()[1] == "dirty beta",
         "workspace session restore after quit should preserve the unsaved file-backed buffer");
  Expect(reopened_file.dirty(),
         "workspace session restore after quit should keep the file-backed editor dirty");
  Expect(reopened_file.cursor_line() == 1 && reopened_file.cursor_column() == 6,
         "workspace session restore after quit should preserve the file-backed caret position");
  Expect(reopened_file.scroll_line() == 1,
         "workspace session restore after quit should preserve the file-backed scroll position");

  WorkspaceShellTestAccess::ActivateTab(restored, untitled_tab_index);
  const auto& reopened_untitled = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(reopened_untitled.path().empty(),
         "workspace session restore after quit should preserve the untitled editor path");
  Expect(reopened_untitled.lines().size() == 1 &&
             reopened_untitled.lines()[0] == "scratch buffer",
         "workspace session restore after quit should preserve the untitled buffer contents");
  Expect(reopened_untitled.dirty(),
         "workspace session restore after quit should keep the untitled editor dirty");
}

void TestWorkspaceShellReopenWorkingTreeComparisonRefreshesExistingTab() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path source = root / "compare.txt";
  WriteFile(source, "alpha\nbeta\n");

  InitializeGitRepo(root);
  CommitAll(root, "base fixture", "base fixture");
  WriteFile(source, "alpha working\nbeta\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"),
         "working-tree comparison should open");

  auto& compare = WorkspaceShellTestAccess::ActiveCompare(shell);
  compare.selected_row = compare.model.rows.empty()
                             ? 0
                             : std::min<std::size_t>(1, compare.model.rows.size() - 1);
  compare.scroll_row = 1;
  compare.horizontal_scroll = 3;
  const std::size_t expected_selected_row = compare.selected_row;

  WriteFile(source, "alpha refreshed\nbeta\n");
  Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"),
         "reopening the same working-tree comparison should succeed");

  const auto& reopened = WorkspaceShellTestAccess::ActiveCompare(shell);
  const bool saw_refreshed_right_side =
      std::any_of(reopened.model.rows.begin(), reopened.model.rows.end(), [](const auto& row) {
        return row.right_text == "alpha refreshed";
      });
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).size() == 1,
         "reopening a comparison should refresh the existing tab in place");
  Expect(saw_refreshed_right_side,
         "reopening a comparison should rebuild the working-tree side from disk");
  Expect(reopened.selected_row == expected_selected_row,
         "reopening a comparison should preserve the selected row");
  Expect(reopened.scroll_row == 1 && reopened.horizontal_scroll == 3,
         "reopening a comparison should preserve scroll state");
}

void TestWorkspaceShellMergeSyntaxTokensAreDeferredUntilRender() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.cpp";
  const std::filesystem::path incoming = root / "incoming.cpp";
  const std::filesystem::path current = root / "current.cpp";
  const std::filesystem::path output = root / "result.cpp";
  WriteFile(base, "int main() {\n  return 0;\n}\n");
  WriteFile(incoming, "int main() {\n  return 1;\n}\n");
  WriteFile(current, "int main() {\n  return 2;\n}\n");
  WriteFile(output, "int main() {\n  return 0;\n}\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for deferred syntax-token fixture");

  const auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(merge.incoming_token_window.line_count() == merge.model.incoming_lines.size(),
         "deferred merge syntax should size incoming token cache to incoming lines");
  Expect(merge.current_token_window.line_count() == merge.model.current_lines.size(),
         "deferred merge syntax should size current token cache to current lines");
  Expect(merge.incoming_token_window.frontier() == 0,
         "deferred merge syntax should avoid eager incoming tokenization during tab open");
  Expect(merge.current_token_window.frontier() == 0,
         "deferred merge syntax should avoid eager current tokenization during tab open");
}

void TestWorkspaceShellReopenMergeEditorRefreshesCleanTabFromOutput() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  WriteFile(base, "header\nshared\nfooter\n");
  WriteFile(incoming, "header\nincoming line 1\nincoming line 2\nfooter\n");
  WriteFile(current, "header\ncurrent line 1\ncurrent line 2\nfooter\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, current),
         "merge editor should open when the output path is the current file");

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(!merge.result_viewport.dirty(),
         "merge output seeded from disk should start clean");
  Expect(merge.result_viewport.lines()[1] == "current line 1",
         "merge result should load the existing output buffer from disk");
  Expect(!merge.conflicts.empty() && merge.conflicts.front().last_choice == MergeChoice::Current,
         "merge result loaded from disk should infer the matching conflict choice");
  merge.result_viewport.SetViewportSize(1, 8);
  merge.selected_hunk = 0;
  merge.scroll_row = 1;
  merge.horizontal_scroll = 2;
  merge.left_divider_fraction = 0.29f;
  merge.right_divider_fraction = 0.73f;
  merge.result_viewport.SetScrollLine(1);
  merge.result_viewport.SetHorizontalScroll(2);

  WriteFile(current, "header\ncurrent line 1 updated\ncurrent line 2 updated\ncurrent line 3 updated\nfooter\n");
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, current),
         "reopening the same merge editor should succeed");

  const auto& reopened = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).size() == 1,
         "reopening a clean merge tab should refresh the existing tab in place");
  Expect(!reopened.result_viewport.dirty(),
         "reopening a clean merge tab should keep the result clean");
  Expect(reopened.result_viewport.lines()[1] == "current line 1 updated",
         "reopening a clean merge tab should reload the latest output content");
  Expect(reopened.result_viewport.lines()[3] == "current line 3 updated",
         "reopening a clean merge tab should handle multiline current-side output");
  Expect(!reopened.conflicts.empty() && reopened.conflicts.front().last_choice == MergeChoice::Current,
         "reopened merge output should continue to infer the current-side conflict choice");
  Expect(reopened.selected_hunk == 0,
         "reopening a clean merge tab should preserve the selected conflict");
  Expect(reopened.scroll_row == 1 && reopened.horizontal_scroll == 2,
         "reopening a clean merge tab should preserve scroll state");
  Expect(std::fabs(reopened.left_divider_fraction - 0.29f) < 0.0001f &&
             std::fabs(reopened.right_divider_fraction - 0.73f) < 0.0001f,
         "reopening a clean merge tab should preserve divider positions");
}

void TestWorkspaceShellMergeEditorUsesWorkingTreeConflictMarkers() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "section 1\nvalue: base 1\ncontext: unchanged1\n");
  WriteFile(incoming, "section 1\nvalue: feature 1\ncontext: unchanged1\n");
  WriteFile(current, "section 1\nvalue: main 1\ncontext: unchanged1\n");
  WriteFile(output,
            "section 1\n"
            "<<<<<<< HEAD\n"
            "value: main 1\n"
            "let's see what happens with many conflicts\n"
            "this is multiline by design\n"
            "=======\n"
            "value: feature 1\n"
            ">>>>>>> feature-branch\n"
            "context: unchanged1\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for conflict-marker fixture");

  const auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(!merge.result_viewport.dirty(),
         "opening from working-tree conflict markers should not dirty the merge tab");
  Expect(merge.result_viewport.SerializeText() ==
             "section 1\nvalue: main 1\nlet's see what happens with many conflicts\n"
             "this is multiline by design\ncontext: unchanged1\n",
         "working-tree conflict markers collapse into a markerless result that keeps the final newline");
  Expect(merge.result_viewport.lines()[1] == "value: main 1",
         "working-tree conflict markers should preserve the current block");
  Expect(merge.result_viewport.lines()[2] == "let's see what happens with many conflicts",
         "working-tree conflict markers should preserve multiline edits in the current block");
  Expect(merge.result_viewport.lines()[3] == "this is multiline by design",
         "working-tree conflict markers should preserve every extra current-side line");
  Expect(!merge.conflicts.empty() && merge.conflicts.front().valid,
         "working-tree conflict markers should keep the conflict span actionable");
  Expect(merge.conflicts.front().last_choice == MergeChoice::Current,
         "working-tree conflict markers with current-side edits should infer the current choice");
  Expect(merge.conflicts.front().start_line == 1 && merge.conflicts.front().end_line == 4,
         "working-tree conflict markers should size the tracked conflict span to the edited block");
}

void TestWorkspaceShellMergeEditorParsesLargeWorkingTreeConflictBlock() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base,
            "section 1\nvalue: base 1\ncontext: unchanged1\n\n"
            "section 2\nvalue: base 2\ncontext: unchanged2\n");
  WriteFile(incoming,
            "section 1\nvalue: feature 1\ncontext: unchanged1\n\n"
            "section 2\nvalue: feature 2\ncontext: unchanged2\n");
  WriteFile(current,
            "section 1\nvalue: main 1\ncontext: unchanged1\n\n"
            "section 2\nvalue: main 2\ncontext: unchanged2\n");
  WriteFile(output,
            "section 1\n"
            "<<<<<<< HEAD\n"
            "value: main 1\n"
            "this is multiline by design\n"
            "context: unchanged1\n"
            "\n"
            "section 2\n"
            "value: main 2\n"
            "context: unchanged2\n"
            "=======\n"
            "value: feature 1\n"
            "context: unchanged1\n"
            "\n"
            "section 2\n"
            "value: feature 2\n"
            "context: unchanged2\n"
            ">>>>>>> feature-branch\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for large conflict-block fixture");

  const auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(!merge.result_viewport.dirty(),
         "large working-tree conflict blocks should open clean");
  Expect(merge.result_viewport.lines()[1] == "value: main 1",
         "large working-tree conflict blocks should preserve current-side content");
  Expect(merge.result_viewport.lines()[2] == "this is multiline by design",
         "large working-tree conflict blocks should preserve extra current-side lines");
  Expect(merge.result_viewport.lines()[6] == "value: main 2",
         "large working-tree conflict blocks should continue with later current-side conflicts");
  Expect(merge.result_viewport.lines()[7] == "context: unchanged2",
         "large working-tree conflict blocks should keep later context lines in place");
  Expect(merge.conflicts.size() == 2,
         "large working-tree conflict blocks should still map back to individual merge conflicts");
  Expect(merge.conflicts[0].valid,
         "large working-tree conflict blocks should keep the first conflict actionable");
  Expect(merge.conflicts[0].start_line == 1 && merge.conflicts[0].end_line == 3,
         "large working-tree conflict blocks should expand the first conflict span around inserted lines");
  Expect(merge.conflicts[1].valid,
         "large working-tree conflict blocks should keep later conflicts actionable");
  Expect(merge.conflicts[1].last_choice == MergeChoice::Current,
         "later conflicts in a large block should infer the current-side choice");
}

void TestWorkspaceShellMergeBothOrdersAndBaseToggle() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "zero\none\ntwo\n");
  WriteFile(incoming, "zero\none incoming\ntwo\n");
  WriteFile(current, "zero\none current\ntwo\n");
  WriteFile(output, "zero\none\ntwo\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for both-order fixture");

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  merge.selected_hunk = 0;
  WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::BothCurrentFirst);
  Expect(merge.result_viewport.lines()[1] == "one current" &&
             merge.result_viewport.lines()[2] == "one incoming",
         "both-current-first should place current text before incoming text");
  WorkspaceShellTestAccess::ResetMergeHunk(shell);
  Expect(!merge.conflicts.empty() && !merge.conflicts.front().resolved,
         "reset hunk should return the conflict to unresolved");
  Expect(!merge.base_pane_visible, "base pane should start hidden");
  WorkspaceShellTestAccess::ToggleMergeBasePane(shell);
  Expect(merge.base_pane_visible, "base pane toggle should expose the ancestor pane");
  WorkspaceShellTestAccess::ToggleMergeBasePane(shell);
  Expect(!merge.base_pane_visible, "base pane toggle should hide the ancestor pane again");
}

void TestWorkspaceShellMergeChoosingBaseResolvesAConflictThatShowsIt() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "zero\none\ntwo\n");
  WriteFile(incoming, "zero\none incoming\ntwo\n");
  WriteFile(current, "zero\none current\ntwo\n");
  WriteFile(output,
            "zero\n<<<<<<< ours\none current\n||||||| base\none\n=======\none incoming\n>>>>>>> theirs\ntwo\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open");
  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(merge.conflicts.size() == 1 && !merge.conflicts[0].resolved,
         "one unresolved conflict: " + std::to_string(merge.conflicts.size()) + " resolved=" +
             std::to_string(merge.conflicts.empty() ? -1 : int(merge.conflicts[0].resolved)) + " choice=" + (merge.conflicts.empty() ? "" : microide::compare::MergeChoiceLabel(merge.conflicts[0].last_choice)));
  Expect(merge.result_viewport.lines()[1] == "one", "the result shows the base line: " + std::string(merge.result_viewport.lines()[1]));
  merge.selected_hunk = 0;
  WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::Base);
  Expect(merge.result_viewport.lines()[1] == "one", "the result still reads as the base");
  Expect(merge.conflicts[0].resolved, "choosing Base resolves the conflict");
  Expect(merge.conflicts[0].last_choice == MergeChoice::Base &&
             merge.model.hunks[merge.conflicts[0].hunk_index].choice == MergeChoice::Base,
         "and records Base as its choice");
}

void TestWorkspaceShellMergeResetConflictFromTheKeyAndTheCommand() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "zero\none\ntwo\n");
  WriteFile(incoming, "zero\none incoming\ntwo\n");
  WriteFile(current, "zero\none current\ntwo\n");
  WriteFile(output, "zero\none\ntwo\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for the reset fixture");
  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  merge.selected_hunk = 0;
  WorkspaceShellTestAccess::SetFocusEditor(shell);

  WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::Incoming);
  Expect(merge.conflicts.front().resolved, "accepting incoming resolves the conflict");
  Expect(SendKeyDown(shell, SDLK_R, SDL_KMOD_ALT), "Alt+R is handled in the merge editor");
  Expect(!merge.conflicts.front().resolved, "Alt+R resets the conflict to unresolved");

  WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::Current);
  Expect(merge.conflicts.front().resolved, "accepting current resolves it again");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "merge-reset-conflict"),
         "merge-reset-conflict runs in a merge");
  Expect(!merge.conflicts.front().resolved, "the command resets the conflict too");
}

void TestWorkspaceShellMarkResolvedAsksAboutUnresolvedConflicts() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "zero\none\ntwo\nthree\nfour\n");
  WriteFile(incoming, "zero\none incoming\ntwo\nthree incoming\nfour\n");
  WriteFile(current, "zero\none current\ntwo\nthree current\nfour\n");
  WriteFile(output,
            "zero\n<<<<<<< HEAD\none current\n=======\none incoming\n>>>>>>> incoming\ntwo\n"
            "<<<<<<< HEAD\nthree current\n=======\nthree incoming\n>>>>>>> incoming\nfour\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for the unresolved fixture");
  Expect(WorkspaceShellTestAccess::ActiveMerge(shell).conflicts.size() == 2 &&
             !WorkspaceShellTestAccess::ActiveMerge(shell).conflicts[0].resolved,
         "git's markers open as unresolved conflicts");
  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(merge.conflicts.size() == 2, "the fixture has two conflicts");
  merge.selected_hunk = 0;
  WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::Incoming);
  Expect(merge.conflicts[0].resolved && !merge.conflicts[1].resolved, "one of two is resolved");

  WorkspaceShellTestAccess::MarkMergeResolved(shell);
  Expect(!merge.marked_resolved, "Mark Resolved with a conflict left does not mark the file");
  Expect(merge.status_message.find("1 conflict is still unresolved") != std::string::npos,
         "and says how many are left, not '" + merge.status_message + "'");
  Expect(merge.selected_hunk == 1, "and selects the one left");

  WorkspaceShellTestAccess::ResetMergeHunk(shell);
  WorkspaceShellTestAccess::MarkMergeResolved(shell);
  Expect(merge.status_message.find("1 conflict is still unresolved") != std::string::npos,
         "a reset since the question withdraws the override");
  WorkspaceShellTestAccess::MarkMergeResolved(shell);
  Expect(merge.status_message.find("unresolved") == std::string::npos,
         "the second Mark Resolved keeps the result as shown, not '" + merge.status_message + "'");
}

void TestMarkResolvedAsksAboutTheMarkersOfTheResultAsItIs() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "base.txt", "zero\none\ntwo\n");
  WriteFile(root / "incoming.txt", "zero\none incoming\ntwo\n");
  WriteFile(root / "current.txt", "zero\none current\ntwo\n");
  WriteFile(root / "result.txt", "zero\n<<<<<<< HEAD\none current\n=======\none incoming\n>>>>>>> incoming\ntwo\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, root / "base.txt", root / "incoming.txt",
                                                   root / "current.txt", root / "result.txt"),
         "the merge editor opens");
  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  const auto mark_and_expect_question = [&](const std::string& about, const std::string& when) {
    merge.status_message.clear();
    WorkspaceShellTestAccess::MarkMergeResolved(shell);
    Expect(merge.status_message.find(about) != std::string::npos,
           when + " asks about \"" + about + "\", not '" + merge.status_message + "'");
  };
  const auto type_at_top = [&](const char* text) {
    merge.result_viewport.MoveCursorTo(0, 0);
    merge.result_viewport.InsertText(text);
  };
  type_at_top("<<<<<<< HEAD\n");
  mark_and_expect_question("still unresolved", "the first Mark Resolved");
  mark_and_expect_question("markers remain", "the second Mark Resolved");
  type_at_top(">>>>>>> other\n");
  mark_and_expect_question("still unresolved", "Mark Resolved after an edit");
  mark_and_expect_question("markers remain", "Mark Resolved after another marker was typed");
  merge.status_message.clear();
  WorkspaceShellTestAccess::MarkMergeResolved(shell);
  Expect(merge.status_message.find("Choose Mark Resolved again") == std::string::npos,
         "both questions are answered, so nothing is asked: '" + merge.status_message + "'");
}

void TestWorkspaceShellSavingASettingKeepsACommitDraftNotShownYet() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "file.txt", "text\n");
  std::filesystem::create_directories(temp_dir.path() / "home");
  std::filesystem::create_directories(temp_dir.path() / "state");
  std::filesystem::create_directories(temp_dir.path() / "config");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "state", temp_dir.path() / "config");
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::CurrentProjectState(shell).sidebar.git.commit_workflow.subject.SetText("Half a message");
    WorkspaceShellTestAccess::SaveConfigState(shell);
  }
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    Expect(WorkspaceShellTestAccess::RestoreConfigState(shell), "the project's settings are read");
    WorkspaceShellTestAccess::SaveConfigState(shell);
  }
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::RestoreConfigState(shell), "and read again");
  const auto& draft = WorkspaceShellTestAccess::CurrentProjectState(shell).sidebar.git.commit_workflow.loaded_persisted_draft;
  Expect(draft.has_value() && draft->subject == "Half a message",
         "a save made before the commit form was opened keeps the message in it");
}

void TestWorkspaceShellRestoreSessionKeepsATypedMergeResultWhoseFilesAreGone() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "zero\none\n");
  WriteFile(incoming, "zero\none incoming\n");
  WriteFile(current, "zero\none current\n");
  WriteFile(output, "zero\none\n");
  std::filesystem::create_directories(temp_dir.path() / "home");
  std::filesystem::create_directories(temp_dir.path() / "state");
  std::filesystem::create_directories(temp_dir.path() / "config");
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "state", temp_dir.path() / "config");
  std::string typed;
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
    Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output), "the merge opens");
    auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
    merge.result_viewport.MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "typed\n"), "typing into the result");
    typed = merge.result_viewport.SerializeDocumentText();
    WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  std::filesystem::remove(incoming);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore after the merge's file went away");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  const auto& tabs = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(tabs.size() == 1 && tabs[0].kind == microide::workspace::TabEntry::Kind::Editor &&
             tabs[0].editor_state.has_value(),
         "the typed result opens as a file: " + std::to_string(tabs.size()) + " tabs");
  const auto& view = tabs[0].editor_state->viewport;
  Expect(view.dirty() && view.path() == output && view.SerializeDocumentText() == typed,
         "with what was typed, unsaved: '" + view.SerializeDocumentText() + "'");
}

void TestWorkspaceShellRestoreSessionKeepsATypedMergeResult() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "zero\none\ntwo\nthree\nfour\n");
  WriteFile(incoming, "zero\none incoming\ntwo\nthree incoming\nfour\n");
  WriteFile(current, "zero\none current\ntwo\nthree current\nfour\n");
  WriteFile(output, "zero\none\ntwo\nthree\nfour\n");
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(temp_dir.path() / "home");
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", (temp_dir.path() / "home").string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);
  std::string typed;
  std::vector<microide::workspace::MergeTrackedConflict> spans;
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
    Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output), "the merge opens");
    auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
    merge.selected_hunk = 1;
    WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::Incoming);
    merge.result_viewport.MoveCursorTo(2, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "added\nadded\n"), "typing two lines into the result");
    typed = merge.result_viewport.SerializeDocumentText();
    spans = merge.conflicts;
    Expect(spans.size() == 2 && spans[1].start_line == 5, "the second conflict moved with the typing to line 5, got " +
                                                              std::to_string(spans.size() > 1 ? spans[1].start_line : 0));
    WorkspaceShellTestAccess::ArmSessionFlushTimer(shell);
    Expect(WorkspaceShellTestAccess::SessionFlushArmed(shell),
           "an edit in a merge result arms the crash-safety flush as one in an editor tab does");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }

  const auto restore = [&](WorkspaceShell& restored) -> microide::workspace::MergeTabState& {
    WorkspaceShellTestAccess::SetProjectRoot(restored, root);
    WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
    Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore after the crash");
    WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
    return WorkspaceShellTestAccess::ActiveMerge(restored);
  };
  {
    WorkspaceShell restored;
    auto& merge = restore(restored);
    Expect(merge.result_viewport.dirty(), "the result comes back unsaved");
    Expect(merge.result_viewport.SerializeDocumentText() == typed,
           "as typed, got '" + merge.result_viewport.SerializeDocumentText() + "'");
    Expect(merge.conflicts.size() == spans.size(), "with its conflicts");
    for (std::size_t i = 0; i < std::min(merge.conflicts.size(), spans.size()); ++i) {
      const auto& back = merge.conflicts[i];
      Expect(back.start_line == spans[i].start_line && back.end_line == spans[i].end_line &&
                 back.last_choice == spans[i].last_choice && back.resolved == spans[i].resolved &&
                 back.hunk_index == spans[i].hunk_index,
             "conflict " + std::to_string(i) + " where the tab tracked it: lines " + std::to_string(back.start_line) +
                 "-" + std::to_string(back.end_line) + ", expected " + std::to_string(spans[i].start_line) + "-" +
                 std::to_string(spans[i].end_line));
    }
    merge.selected_hunk = 1;
    WorkspaceShellTestAccess::ApplyMergeChoice(restored, MergeChoice::Current);
    const auto lines = merge.result_viewport.lines().Snapshot();
    Expect(lines.size() > 5 && lines[2] == "added" && lines[3] == "added" && lines[4] == "two" &&
               lines[5] == "three current",
           "a choice on the restored result patches the conflict where it is: '" +
               merge.result_viewport.SerializeDocumentText() + "'");
  }
  WriteFile(output, "zero\nwritten elsewhere\n");
  {
    WorkspaceShell restored;
    auto& merge = restore(restored);
    Expect(merge.result_viewport.SerializeDocumentText() == typed, "the typed result comes back again");
    const auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(restored, "save");
    Expect(!outcome.ok, "its save is refused: the result file changed while microide was down");
    Expect(ReadFile(output) == "zero\nwritten elsewhere\n", "the other edit is still on disk");
    Expect(merge.result_viewport.dirty(), "and the typed result is kept, unsaved");
  }
}

void TestWorkspaceShellRestoreSessionKeepsATypedGitConflictResult() {
  const microide::tests::GitMergeConflictFixture fixture = microide::tests::CreateBothModifiedConflictRepo();
  const std::filesystem::path home = fixture.root.parent_path() / "session-home";
  std::filesystem::create_directories(home / "home");
  std::filesystem::create_directories(home / "state");
  std::filesystem::create_directories(home / "config");
  ScopedEnvVar scoped_home("HOME", (home / "home").string());
  ScopedAppHomes scoped_app_homes(home / "state", home / "config");
  std::string typed;
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, fixture.root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    Expect(WorkspaceShellTestAccess::OpenGitConflictMerge(shell, fixture.output), "the conflict's merge opens");
    WorkspaceShellTestAccess::FlushPendingFileReads(shell);
    Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == 1, "the merge tab is open");
    auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
    Expect(!merge.persistable, "a git conflict's merge is not kept in the session");
    merge.result_viewport.MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "typed by hand\n"), "typing into the result");
    typed = merge.result_viewport.SerializeDocumentText();
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, fixture.root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore after the crash");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored) == 1 &&
             !WorkspaceShellTestAccess::ActiveTabIsCompare(restored),
         "one tab comes back");
  const editor::TextViewport& editor = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(editor.path() == fixture.output && editor.dirty() && editor.SerializeDocumentText() == typed,
         "an editor tab on the conflicted file, holding the typed result: '" + editor.SerializeDocumentText() + "'");
}

void TestWorkspaceShellRestoreSessionKeepsAConflictResultBesideTheFilesUnsavedBuffer() {
  const microide::tests::GitMergeConflictFixture fixture = microide::tests::CreateBothModifiedConflictRepo();
  const std::filesystem::path home = fixture.root.parent_path() / "session-home-beside";
  std::filesystem::create_directories(home / "home");
  std::filesystem::create_directories(home / "state");
  std::filesystem::create_directories(home / "config");
  ScopedEnvVar scoped_home("HOME", (home / "home").string());
  ScopedAppHomes scoped_app_homes(home / "state", home / "config");
  std::string result_text;
  std::string file_text;
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, fixture.root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    Expect(WorkspaceShellTestAccess::OpenGitConflictMerge(shell, fixture.output), "the conflict's merge opens");
    WorkspaceShellTestAccess::FlushPendingFileReads(shell);
    auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
    merge.result_viewport.MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "typed into the result\n"), "typing into the result");
    result_text = merge.result_viewport.SerializeDocumentText();
    Expect(WorkspaceShellTestAccess::OpenWorkingTreeComparison(shell, fixture.output, "HEAD", "HEAD"),
           "a diff of the conflicted file opens");
    WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.MoveCursorTo(0, 0);
    Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "typed into the file\n"), "typing into the diff's side");
    file_text = WorkspaceShellTestAccess::ActiveCompare(shell).right_viewport.SerializeDocumentText();
    Expect(file_text != result_text, "two different unsaved texts for one file");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, fixture.root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore after the crash");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  bool file_back = false;
  bool result_back = false;
  std::string seen;
  for (std::size_t i = 0; i < WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored); ++i) {
    WorkspaceShellTestAccess::ActivateTab(restored, i);
    const editor::TextViewport& view = WorkspaceShellTestAccess::ActiveTabIsCompare(restored)
                                           ? WorkspaceShellTestAccess::ActiveCompare(restored).right_viewport
                                           : WorkspaceShellTestAccess::ActiveEditor(restored);
    const std::string text = view.SerializeDocumentText();
    seen += " [" + view.path().filename().string() + (view.dirty() ? " dirty" : "") + "] " + text;
    file_back = file_back || (view.path() == fixture.output && view.dirty() && text == file_text);
    result_back = result_back || (view.path().empty() && view.dirty() && text == result_text);
  }
  Expect(file_back, "the file's unsaved buffer comes back on the file:" + seen);
  Expect(result_back, "the typed result comes back too, in an Untitled tab:" + seen);
  const util::JsonValue held = WorkspaceShellTestAccess::ControlQuery(restored, "invariants");
  Expect(held["ok"].AsBool(), "the workspace's own rules hold: " + util::SerializeJson(held));
}

void TestWorkspaceShellRestoreSessionKeepsTheResultsOfTwoMergesOfOneConflict() {
  const microide::tests::GitMergeConflictFixture fixture = microide::tests::CreateBothModifiedConflictRepo();
  const std::filesystem::path home = fixture.root.parent_path() / "session-home-two-merges";
  std::filesystem::create_directories(home / "home");
  std::filesystem::create_directories(home / "state");
  std::filesystem::create_directories(home / "config");
  ScopedEnvVar scoped_home("HOME", (home / "home").string());
  ScopedAppHomes scoped_app_homes(home / "state", home / "config");
  const std::filesystem::path other = fixture.root / "other.txt";
  WriteFile(other, "other\n");
  std::vector<std::string> results;
  {
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, fixture.root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    WorkspaceShellTestAccess::OpenFile(shell, other);
    Expect(WorkspaceShellTestAccess::SplitEditorGroup(
               shell, microide::workspace::EditorSplitOrientation::Vertical),
           "a second pane");
    for (std::size_t pane = 0; pane < 2; ++pane) {
      WorkspaceShellTestAccess::FocusEditorGroup(shell, pane);
      Expect(WorkspaceShellTestAccess::OpenGitConflictMerge(shell, fixture.output), "the conflict's merge opens");
      WorkspaceShellTestAccess::FlushPendingFileReads(shell);
      auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
      merge.result_viewport.MoveCursorTo(0, 0);
      Expect(WorkspaceShellTestAccess::HandleTextInput(shell, pane == 0 ? "typed in the left pane\n"
                                                                         : "typed in the right pane, longer\n"),
             "typing into the result");
      results.push_back(merge.result_viewport.SerializeDocumentText());
    }
    Expect(results[0] != results[1], "two merges of one conflict, each with its own unsaved result");
    WorkspaceShellTestAccess::FlushSessionStateForCrashSafety(shell);
  }
  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, fixture.root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1280, 720);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "restore after the crash");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  std::size_t on_the_file = 0;
  std::vector<bool> back(results.size(), false);
  std::string seen;
  for (std::size_t pane = 0; pane < WorkspaceShellTestAccess::CurrentProjectState(restored).editor_groups.size();
       ++pane) {
    WorkspaceShellTestAccess::FocusEditorGroup(restored, pane);
    for (std::size_t i = 0; i < WorkspaceShellTestAccess::FocusedGroupOpenTabCount(restored); ++i) {
      WorkspaceShellTestAccess::ActivateTab(restored, i);
      const editor::TextViewport& view = WorkspaceShellTestAccess::ActiveEditor(restored);
      const std::string text = view.SerializeDocumentText();
      if (!view.dirty()) {
        continue;
      }
      seen += " [" + view.path().filename().string() + "] " + text;
      on_the_file += view.path() == fixture.output ? 1 : 0;
      for (std::size_t r = 0; r < results.size(); ++r) {
        back[r] = back[r] || text == results[r];
      }
    }
  }
  Expect(back[0] && back[1],
         "both typed results come back (soak 02922e8eed90: both were written as the file's unsaved text, and the "
         "restore, one buffer per file, gave the first one's 656 bytes for the second one's 658):" + seen);
  Expect(on_the_file == 1, "one of them on the file, the other in an Untitled tab:" + seen);
  const util::JsonValue held = WorkspaceShellTestAccess::ControlQuery(restored, "invariants");
  Expect(held["ok"].AsBool(), "the workspace's own rules hold: " + util::SerializeJson(held));
}

void TestWorkspaceShellMergeChoicePreservesManualEditsAroundConflicts() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "zero\none\ntwo\nthree\nfour\n");
  WriteFile(incoming, "zero\none incoming\ntwo\nthree incoming\nfour\n");
  WriteFile(current, "zero\none current\ntwo\nthree current\nfour\n");
  WriteFile(output, "zero\none\ntwo\nthree\nfour\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for manual-edit preservation fixture");

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  merge.result_viewport.MoveCursorTo(2, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "edited "),
         "merge result should accept direct text input");

  merge.selected_hunk = 1;
  WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::Incoming);

  const auto& lines = merge.result_viewport.lines().Snapshot();
  Expect(lines[1] == "one",
         "accepting a later conflict should not rebuild earlier untouched conflicts");
  Expect(lines[2] == "edited two",
         "accepting a later conflict should preserve surrounding manual result edits");
  Expect(lines[3] == "three incoming",
         "accepting a conflict should patch only the selected conflict span");
}

void TestWorkspaceShellMergeConflictTrackingShiftsAfterInsertion() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "zero\none\ntwo\nthree\nfour\n");
  WriteFile(incoming, "zero\none incoming\ntwo\nthree incoming\nfour\n");
  WriteFile(current, "zero\none current\ntwo\nthree current\nfour\n");
  WriteFile(output, "zero\none\ntwo\nthree\nfour\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for conflict-tracking fixture");

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  merge.result_viewport.MoveCursorTo(2, 0);
  Expect(SendKeyDown(shell, SDLK_RETURN, SDL_KMOD_NONE),
         "merge result should support inserting lines");

  merge.selected_hunk = 1;
  WorkspaceShellTestAccess::ApplyMergeChoice(shell, MergeChoice::Current);

  const auto& lines = merge.result_viewport.lines().Snapshot();
  Expect(lines[2].empty(),
         "manual result insertions should remain in place after tracked-span updates");
  Expect(lines[4] == "three current",
         "later conflict accepts should follow the shifted tracked span");
}

void TestWorkspaceShellRawConflictMarkersOpenUnresolved() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "zero\none\ntwo\n");
  WriteFile(incoming, "zero\none incoming\ntwo\n");
  WriteFile(current, "zero\none current\ntwo\n");
  WriteFile(output,
            "zero\n"
            "<<<<<<< HEAD\n"
            "one current\n"
            "=======\n"
            "one incoming\n"
            ">>>>>>> feature\n"
            "two\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for raw-marker fixture");

  const auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(merge.conflicts.size() == 1, "the untouched marker block maps to one conflict");
  Expect(merge.conflicts.front().valid,
         "an untouched raw conflict must remain actionable");
  Expect(!merge.conflicts.front().resolved,
         "an untouched raw conflict must NOT be auto-marked resolved (data-loss regression)");
  Expect(!merge.marked_resolved, "the file must not be auto-marked resolved on open");
  const bool has_remaining = merge.conflicts.front().valid && !merge.conflicts.front().resolved;
  Expect(has_remaining,
         "the untouched conflict must count as remaining, not silently resolved to base");
}

void TestMarkersLeftInAFileLeaveTheirConflictToResolve() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const auto text = [](const std::string& first, const std::string& second) {
    return "section 1\n" + first + "context: unchanged1\n\nsection 2\n" + second + "context: unchanged2\n";
  };
  const auto block = [](const std::string& local, const std::string& remote) {
    return "<<<<<<< HEAD\n" + local + "=======\n" + remote + ">>>>>>> feature\n";
  };
  WriteFile(root / "base.txt", text("value: base 1\n", "value: base 2\n"));
  WriteFile(root / "incoming.txt", text("value: feature 1\n", "value: feature 2\n"));
  WriteFile(root / "current.txt", text("value: main 1\n", "value: main 2\n"));
  const std::string second_block = block("value: main 2\n", "value: feature 2\n");
  struct Case {
    const char* name;
    std::string output;
    bool first_resolved;
  };
  for (const Case& half : {
           Case{"the first taken by hand", text("value: feature 1\n", second_block), true},
           Case{"the first merged by hand", text("value: both 1\n", second_block), true},
           Case{"text typed inside the markers",
                text(block("value: main 1\nvalue: more\n", "value: feature 1\n"), second_block), false},
       }) {
    WriteFile(root / "result.txt", half.output);
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, root / "base.txt", root / "incoming.txt",
                                                     root / "current.txt", root / "result.txt"),
           "the merge opens");
    const auto& conflicts = WorkspaceShellTestAccess::ActiveMerge(shell).conflicts;
    Expect(conflicts.size() == 2 && conflicts[0].valid && conflicts[1].valid, std::string("both are there: ") + half.name);
    Expect(conflicts[0].resolved == half.first_resolved, std::string("the first: ") + half.name);
    Expect(!conflicts[1].resolved, std::string("the second still has its markers: ") + half.name);
  }
}

void TestWorkspaceShellInsertionAtConflictStartKeepsTracking() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "zero\none\ntwo\n");
  WriteFile(incoming, "zero\none incoming\ntwo\n");
  WriteFile(current, "zero\none current\ntwo\n");
  WriteFile(output, "zero\none\ntwo\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for insertion-at-start fixture");

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(merge.conflicts.size() == 1 && merge.conflicts.front().start_line == 1,
         "the conflict starts on the second result line");

  merge.result_viewport.MoveCursorTo(1, 0);
  Expect(SendKeyDown(shell, SDLK_RETURN, SDL_KMOD_NONE), "merge result should accept a line insert");

  Expect(merge.conflicts.size() == 1 && merge.conflicts.front().valid,
         "inserting before the conflict must not invalidate its tracking");
  Expect(merge.conflicts.front().start_line == 2,
         "the conflict span should shift down by the inserted line");
}

void TestWorkspaceShellMergeEveryActionKeepsConflictTrackingHonest() {
  const std::vector<WorkspaceShell::ActionId> skipped = {
      WorkspaceShell::ActionId::CloseActiveTab,
      WorkspaceShell::ActionId::CloseOtherTabs,
      WorkspaceShell::ActionId::CloseTabsToRight,
      WorkspaceShell::ActionId::CloseTabsToLeft,
      WorkspaceShell::ActionId::CloseAllTabs,
      WorkspaceShell::ActionId::CloseGroup,
      WorkspaceShell::ActionId::ProjectClose,
      WorkspaceShell::ActionId::Quit,
      WorkspaceShell::ActionId::Open,
      WorkspaceShell::ActionId::ProjectOpen,
  };

  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "aaa\nbbb\nccc\nddd\n");
  WriteFile(incoming, "aaa\nbbb\nccc incoming\nddd\n");
  WriteFile(current, "aaa\nbbb\nccc current\nddd\n");
  WriteFile(output, "aaa\nbbb\nccc\nddd\n");

  std::size_t mutating_actions = 0;
  for (const auto& spec : microide::workspace::WorkspaceCommandSpecs()) {
    if (std::find(skipped.begin(), skipped.end(), spec.id) != skipped.end()) {
      continue;
    }
    WriteFile(output, "aaa\nbbb\nccc\nddd\n");
    WorkspaceShell shell;
    WorkspaceShellTestAccess::SetProjectRoot(shell, root);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
    if (!WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output)) {
      Expect(false, std::string("the merge fixture should open for ") +
                        std::string(spec.command_name));
      return;
    }
    const auto tab = [&shell]() { return WorkspaceShellTestAccess::ActiveMergeOrNull(shell); };
    if (tab() == nullptr || tab()->conflicts.empty()) {
      Expect(false, "the merge fixture must produce a conflict to track");
      return;
    }
    const auto line_at = [&tab](std::size_t line) {
      const auto* merge = tab();
      return merge != nullptr && line < merge->result_viewport.line_count()
                 ? std::string(merge->result_viewport.lines().LineView(line))
                 : std::string("<past end>");
    };
    const auto joined = [&]() {
      std::string out;
      const auto* merge = tab();
      if (merge == nullptr) return out;
      for (std::size_t i = 0; i < merge->result_viewport.line_count(); ++i) {
        out += line_at(i);
        out += '\n';
      }
      return out;
    };

    tab()->result_viewport.MoveCursorTo(0, 0);
    tab()->result_viewport.MoveCursorTo(0, 2, true);

    std::vector<std::pair<std::size_t, std::string>> tracked_before;
    for (const auto& conflict : tab()->conflicts) {
      if (conflict.valid) {
        tracked_before.emplace_back(conflict.start_line, line_at(conflict.start_line));
      }
    }
    Expect(!tracked_before.empty(), "the fixture starts with a valid tracked conflict");

    const std::string text_before = joined();

    WorkspaceShellTestAccess::ExecuteAction(shell, spec.id, {});

    if (tab() == nullptr) {
      continue;
    }
    const std::string text_after = joined();
    if (text_after == text_before) {
      continue;
    }
    ++mutating_actions;

    std::size_t index = 0;
    for (const auto& conflict : tab()->conflicts) {
      if (!conflict.valid) {
        ++index;
        continue;
      }
      if (index >= tracked_before.size()) break;
      const std::string& expected = tracked_before[index].second;
      Expect(conflict.start_line < tab()->result_viewport.line_count(),
             std::string("`") + std::string(spec.command_name) +
                 "` left conflict " + std::to_string(index) + " tracked at line " +
                 std::to_string(conflict.start_line) + ", past the end of a " +
                 std::to_string(tab()->result_viewport.line_count()) + "-line buffer");
      Expect(line_at(conflict.start_line) == expected,
             std::string("`") + std::string(spec.command_name) +
                 "` moved the result buffer but left conflict " + std::to_string(index) +
                 " tracked at line " + std::to_string(conflict.start_line) + ", which now holds \"" +
                 line_at(conflict.start_line) + "\" instead of \"" + expected +
                 "\" -- the next accept would overwrite the wrong lines");
      ++index;
    }
  }
  Expect(mutating_actions >= 8,
         "the sweep must have found actions that actually edit the merge result pane, "
         "found only " +
             std::to_string(mutating_actions));
}

void TestWorkspaceShellMergeHoverPreviewDoesNotCommitState() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base,
            "alpha long content 0123456789 abcdefghijklmnopqrstuvwxyz alpha long content "
            "0123456789 abcdefghijklmnopqrstuvwxyz\none\ntwo\nthree\nfour\nfive\nsix\n");
  WriteFile(incoming,
            "incoming long content 0123456789 abcdefghijklmnopqrstuvwxyz incoming long content "
            "0123456789 abcdefghijklmnopqrstuvwxyz\none\ntwo\nthree\nfour\nfive\nsix\n");
  WriteFile(current,
            "current long content 0123456789 abcdefghijklmnopqrstuvwxyz current long content "
            "0123456789 abcdefghijklmnopqrstuvwxyz\none\ntwo\nthree\nfour\nfive\nsix\n");
  WriteFile(output,
            "alpha long content 0123456789 abcdefghijklmnopqrstuvwxyz alpha long content "
            "0123456789 abcdefghijklmnopqrstuvwxyz\none\ntwo\nthree\nfour\nfive\nsix\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1200, 900);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for hover-preview fixture");

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  const auto before_lines = merge.result_viewport.lines().Snapshot();
  const bool before_dirty = merge.result_viewport.dirty();
  const auto surface = WorkspaceShellTestAccess::ActiveMergeSurfaceLayout(shell);
  const auto& conflict = merge.conflicts.front();
  const float x = surface.left_x + surface.gutter_width + 12.0f;
  const float y =
      surface.rows_y +
      (static_cast<float>(conflict.incoming_start_line) - static_cast<float>(merge.scroll_row) + 0.5f) *
          surface.line_height;

  Expect(SendMouseMotion(shell, x, y, 0),
         "merge hover fixture should register pointer motion");

  const auto& hover = WorkspaceShellTestAccess::ActiveMergeHoverState(shell);
  Expect(hover.has_value(), "merge hover fixture should produce a hover state");
  Expect(WorkspaceShellTestAccess::ActiveMergeHoverIsIncomingConflict(shell),
         "hovering incoming content should preview the incoming choice");
  Expect(WorkspaceShellTestAccess::ActiveMergeHoverPreviewChoice(shell) == MergeChoice::Incoming,
         "incoming hover preview should advertise the incoming merge choice");
  Expect(merge.result_viewport.lines().Snapshot() == before_lines,
         "hover preview should not mutate the committed result buffer");
  Expect(merge.result_viewport.dirty() == before_dirty,
         "hover preview should not dirty the merge result");
}

void OpenMergeHoverFixture(WorkspaceShell& shell,
                           TemporaryDirectory& temp_dir,
                           std::filesystem::path* base_path,
                           std::filesystem::path* incoming_path,
                           std::filesystem::path* current_path,
                           std::filesystem::path* output_path) {
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "top\nbase change\nbottom\n");
  WriteFile(incoming, "top\nincoming change\nbottom\n");
  WriteFile(current, "top\ncurrent change\nbottom\n");
  WriteFile(output, "top\nbase change\nbottom\n");

  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 900);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge hover fixture should open a merge editor");

  if (base_path != nullptr) {
    *base_path = base;
  }
  if (incoming_path != nullptr) {
    *incoming_path = incoming;
  }
  if (current_path != nullptr) {
    *current_path = current;
  }
  if (output_path != nullptr) {
    *output_path = output;
  }
}

void OpenTallMergeMouseFixture(WorkspaceShell& shell, TemporaryDirectory& temp_dir) {
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";

  std::string base_text;
  std::string incoming_text;
  std::string current_text;
  for (int i = 0; i < 120; ++i) {
    const std::string line = "line " + std::to_string(i) + "\n";
    base_text += line;
    incoming_text += i == 60 ? "incoming change\n" : line;
    current_text += i == 60 ? "current change\n" : line;
  }

  WriteFile(base, base_text);
  WriteFile(incoming, incoming_text);
  WriteFile(current, current_text);
  WriteFile(output, base_text);

  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 360);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "tall merge mouse fixture should open a merge editor");
}

void TestWorkspaceShellMergeHoverPrefersIncomingAcceptButton() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  OpenMergeHoverFixture(shell, temp_dir, nullptr, nullptr, nullptr, nullptr);

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(!merge.conflicts.empty(), "incoming-accept hover fixture should expose a merge conflict");

  const SDL_FRect accept_rect = WorkspaceShellTestAccess::MergeSourceAcceptRect(shell, 0, true);
  const float hover_x = accept_rect.x + accept_rect.w * 0.5f;
  const float hover_y = accept_rect.y + accept_rect.h * 0.5f;

  Expect(SendMouseMotion(shell, hover_x, hover_y, 0),
         "hovering the incoming accept button should request a redraw");

  const auto& hover = WorkspaceShellTestAccess::ActiveMergeHoverState(shell);
  Expect(hover.has_value(), "incoming accept button hover should produce a hover state");
  Expect(hover->kind == microide::workspace::MergeHoverState::Kind::IncomingAccept,
         "incoming accept button hover should take precedence over the source conflict hover");
  Expect(hover->preview_choice == MergeChoice::Incoming,
         "incoming accept button hover should advertise the incoming merge choice");
}

void TestWorkspaceShellOnlyTheLeftButtonTakesAMergeSide() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  OpenMergeHoverFixture(shell, temp_dir, nullptr, nullptr, nullptr, nullptr);
  WorkspaceShellTestAccess::SetPrimarySelectionTextReader(
      shell, []() -> std::optional<std::string> { return std::string("pasted"); });
  const editor::TextViewport& result = WorkspaceShellTestAccess::ActiveMerge(shell).result_viewport;
  const std::uint64_t before = result.content_revision();
  const auto result_actions = WorkspaceShellTestAccess::MergeResultActionRects(shell, 0);
  for (const SDL_FRect& button :
       {WorkspaceShellTestAccess::MergeSourceAcceptRect(shell, 0, true), result_actions[3]}) {
    const float x = button.x + button.w * 0.5f;
    const float y = button.y + button.h * 0.5f;
    (void)SendMouseMotion(shell, x, y, 0);
    (void)SendMouseDown(shell, x, y, SDL_BUTTON_MIDDLE);
    (void)SendMouseUp(shell, x, y, SDL_BUTTON_MIDDLE);
    Expect(result.content_revision() == before, "a middle click on a merge button changes nothing");
  }
  const SDL_FRect accept = WorkspaceShellTestAccess::MergeSourceAcceptRect(shell, 0, true);
  (void)SendMouseMotion(shell, accept.x + accept.w * 0.5f, accept.y + accept.h * 0.5f, 0);
  (void)SendMouseDown(shell, accept.x + accept.w * 0.5f, accept.y + accept.h * 0.5f, SDL_BUTTON_LEFT);
  Expect(result.content_revision() != before, "the left button takes the side");
}

void TestWorkspaceShellMergeHoverPrefersResultActionButton() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  OpenMergeHoverFixture(shell, temp_dir, nullptr, nullptr, nullptr, nullptr);

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(!merge.conflicts.empty(), "result-action hover fixture should expose a merge conflict");

  const std::array<SDL_FRect, 4> action_rects =
      WorkspaceShellTestAccess::MergeResultActionRects(shell, 0);
  const float hover_x = action_rects[3].x + action_rects[3].w * 0.5f;
  const float hover_y = action_rects[3].y + action_rects[3].h * 0.5f;

  Expect(SendMouseMotion(shell, hover_x, hover_y, 0),
         "hovering a merge result action button should request a redraw");

  const auto& hover = WorkspaceShellTestAccess::ActiveMergeHoverState(shell);
  Expect(hover.has_value(), "result action button hover should produce a hover state");
  Expect(hover->kind == microide::workspace::MergeHoverState::Kind::ResultAction,
         "result action button hover should take precedence over generic result conflict hover");
  Expect(hover->preview_choice == MergeChoice::Both,
         "result action button hover should advertise the hovered merge choice");
}

void TestWorkspaceShellMergeResultDragSelectionTracksPointer() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  OpenMergeHoverFixture(shell, temp_dir, nullptr, nullptr, nullptr, nullptr);

  const auto interaction = WorkspaceShellTestAccess::ActiveMergeInteractionLayout(shell);
  const float y = interaction.result.text.first_line_y +
                  interaction.result.text.line_height * 0.5f;
  const float start_x = interaction.result.text.text_x +
                        interaction.result.text.char_width * 0.1f;
  const float end_x = interaction.result.text.text_x +
                      interaction.result.text.char_width * 3.1f;

  Expect(SendMouseDown(shell, start_x, y, SDL_BUTTON_LEFT),
         "pressing inside the merge result pane should start selection");
  Expect(SendMouseMotion(shell, end_x, y, SDL_BUTTON_LMASK),
         "dragging inside the merge result pane should update selection");
  Expect(SendMouseUp(shell, end_x, y, SDL_BUTTON_LEFT),
         "releasing after a merge result drag should be handled");
  Expect(WorkspaceShellTestAccess::ActiveMergeHasSelection(shell),
         "dragging across merge result text should create a selection");
  Expect(WorkspaceShellTestAccess::ActiveMergeSelectedText(shell) == "top",
         "merge result drag selection should capture the dragged text");
}

void TestWorkspaceShellMergeResultDragSelectionSurvivesLeavingThePane() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  OpenMergeHoverFixture(shell, temp_dir, nullptr, nullptr, nullptr, nullptr);

  const auto interaction = WorkspaceShellTestAccess::ActiveMergeInteractionLayout(shell);
  const float y = interaction.result.text.first_line_y +
                  interaction.result.text.line_height * 0.5f;
  const float start_x = interaction.result.text.text_x +
                        interaction.result.text.char_width * 0.1f;

  Expect(SendMouseDown(shell, start_x, y, SDL_BUTTON_LEFT),
         "pressing inside the merge result pane should start selection");
  Expect(SendMouseMotion(shell, interaction.result.rect.x - 400.0f, y, SDL_BUTTON_LMASK),
         "dragging left out of the result pane should still be handled");
  const std::string after_left = WorkspaceShellTestAccess::ActiveMergeSelectedText(shell);

  const float far_right = interaction.result.rect.x + interaction.result.rect.w + 400.0f;
  Expect(SendMouseMotion(shell, far_right, y, SDL_BUTTON_LMASK),
         "dragging right out of the result pane should still be handled");
  const std::string after_right = WorkspaceShellTestAccess::ActiveMergeSelectedText(shell);

  Expect(SendMouseUp(shell, far_right, y, SDL_BUTTON_LEFT),
         "releasing after the out-of-pane drag should be handled");
  Expect(WorkspaceShellTestAccess::ActiveMergeHasSelection(shell),
         "a drag that left the pane should still have produced a selection");
  Expect(after_right != after_left,
         "the two out-of-pane pointer positions must select different text, or the "
         "pointer is not being tracked outside the pane at all");
}

void TestWorkspaceShellMergeDividerDragUpdatesPaneFractions() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  OpenMergeHoverFixture(shell, temp_dir, nullptr, nullptr, nullptr, nullptr);

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  const float before_fraction = merge.left_divider_fraction;
  const auto divider_rects = MergeDividerRectsOf(shell);
  const float start_x = divider_rects[0].x + divider_rects[0].w * 0.5f;
  const float y = divider_rects[0].y + divider_rects[0].h * 0.5f;

  Expect(SendMouseDown(shell, start_x, y, SDL_BUTTON_LEFT),
         "pressing the merge divider should be handled");
  Expect(SendMouseMotion(shell, start_x + 80.0f, y,
                                                     SDL_BUTTON_LMASK),
         "dragging the merge divider should be handled");
  Expect(SendMouseUp(shell, start_x + 80.0f, y,
                                                       SDL_BUTTON_LEFT),
         "releasing the merge divider drag should be handled");
  Expect(merge.left_divider_fraction > before_fraction,
         "dragging the merge divider should update the left pane fraction");
}

void TestWorkspaceShellMergeWheelScrollsRows() {
  TemporaryDirectory temp_dir;
  WorkspaceShell shell;
  OpenTallMergeMouseFixture(shell, temp_dir);

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  const auto surface = WorkspaceShellTestAccess::ActiveMergeSurfaceLayout(shell);
  Expect(merge.result_viewport.lines().size() > static_cast<std::size_t>(surface.visible_rows),
         "merge wheel fixture should overflow the viewport");

  const int before_scroll = merge.scroll_row;
  const SDL_FRect result_rect = WorkspaceShellTestAccess::ActiveMergeResultRect(shell);
  const float wheel_x = result_rect.x + 24.0f;
  const float wheel_y = result_rect.y + 24.0f;
  WorkspaceShellTestAccess::SetFocusPanel(shell);
  Expect(SendMouseWheel(shell, wheel_x, wheel_y, -1),
         "scrolling the merge result pane should be handled");
  Expect(merge.scroll_row > before_scroll,
         "scrolling the merge result pane should advance the visible row");
  Expect(WorkspaceShellTestAccess::FocusIsPanel(shell),
         "scrolling the merge result pane should leave keyboard focus where it was");
}

void TestWorkspaceShellMergeToolbarButtonsNavigateConflicts() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  WriteFile(base, "top\nbase a\nmid\nbase b\nbottom\n");
  WriteFile(incoming, "top\nincoming a\nmid\nincoming b\nbottom\n");
  WriteFile(current, "top\ncurrent a\nmid\ncurrent b\nbottom\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, current),
         "merge editor should open for toolbar navigation fixture");

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(merge.conflicts.size() == 2,
         "toolbar navigation fixture should expose two merge conflicts");
  Expect(merge.selected_hunk == 0,
         "toolbar navigation fixture should start on the first conflict");

  const workspace::MergeHeader header = WorkspaceShellTestAccess::ActiveMergeHeader(shell);
  const SDL_FRect prev_rect = *header.toolbar.RectOf(0);
  const SDL_FRect next_rect = *header.toolbar.RectOf(1);
  const float next_x = next_rect.x + next_rect.w * 0.5f;
  const float next_y = next_rect.y + next_rect.h * 0.5f;
  Expect(SendMouseDown(shell, next_x, next_y, SDL_BUTTON_LEFT),
         "clicking the merge next button should be handled");
  Expect(merge.selected_hunk == 1,
         "clicking the merge next button should select the next conflict");

  const float prev_x = prev_rect.x + prev_rect.w * 0.5f;
  const float prev_y = prev_rect.y + prev_rect.h * 0.5f;
  Expect(SendMouseDown(shell, prev_x, prev_y, SDL_BUTTON_LEFT),
         "clicking the merge prev button should be handled");
  Expect(merge.selected_hunk == 0,
         "clicking the merge prev button should select the previous conflict");

  const auto click = [&](std::size_t item) {
    const SDL_FRect rect = *header.toolbar.RectOf(item);
    return SendMouseDown(shell, rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f, SDL_BUTTON_LEFT);
  };
  Expect(header.Items()[2].action == WorkspaceShell::ActionId::MergeToggleBase && click(2) &&
             merge.base_pane_visible,
         "clicking Base shows the base pane");
  Expect(header.Items()[3].action == WorkspaceShell::ActionId::MergeMarkResolved && click(3) &&
             !merge.marked_resolved && !merge.status_message.empty(),
         "clicking Resolved with conflicts open refuses and says why");
  const SDL_FRect more = WorkspaceShellTestAccess::ActiveMergeHeader(shell).toolbar.overflow_button;
  Expect(SendMouseDown(shell, more.x + more.w * 0.5f, more.y + more.h * 0.5f, SDL_BUTTON_LEFT) &&
             WorkspaceShellTestAccess::ActiveMenuId(shell) == WorkspaceShell::MenuId::TabHeaderOverflow &&
             WorkspaceShellTestAccess::MenuItemLabels(shell, WorkspaceShell::MenuId::TabHeaderOverflow) ==
                 std::vector<std::string>{"Open Result File"},
         "the header's More button opens a menu holding Open Result File");
}

void TestWorkspaceShellRestoreSessionPreservesMergeNavigationState() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base, "alpha\nshared\n");
  WriteFile(incoming, "incoming\nshared\n");
  WriteFile(current, "current\nshared\n");
  WriteFile(output, "alpha\nshared\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for session-restore fixture");

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(!merge.model.hunks.empty() && merge.model.hunks.front().conflict,
         "merge session fixture should start with a conflict hunk");
  merge.model.hunks.front().choice = MergeChoice::Current;
  WorkspaceShellTestAccess::RefreshMergeTabDerivedState(shell);
  merge.selected_hunk = 0;
  merge.scroll_row = 2;
  merge.horizontal_scroll = 5;
  merge.left_divider_fraction = 0.24f;
  merge.right_divider_fraction = 0.74f;
  merge.result_viewport.SetScrollLine(2);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "merge session restore should succeed");
  Expect(WorkspaceShellTestAccess::OpenTabs(restored).size() == 1,
         "merge session restore should reopen the merge tab");

  const auto& rebuilt = WorkspaceShellTestAccess::ActiveMerge(restored);
  Expect(rebuilt.base_path == base.lexically_normal(),
         "merge session restore should preserve the base path");
  Expect(rebuilt.incoming_path == incoming.lexically_normal(),
         "merge session restore should preserve the incoming path");
  Expect(rebuilt.current_path == current.lexically_normal(),
         "merge session restore should preserve the current path");
  Expect(rebuilt.output_path == output.lexically_normal(),
         "merge session restore should preserve the output path");
  Expect(rebuilt.selected_hunk == 0,
         "merge session restore should preserve the selected conflict");
  Expect(rebuilt.scroll_row == 2,
         "merge session restore should preserve vertical scroll");
  Expect(rebuilt.horizontal_scroll == 5,
         "merge session restore should preserve horizontal scroll");
  Expect(std::fabs(rebuilt.left_divider_fraction - 0.24f) < 0.0001f,
         "merge session restore should preserve the left divider fraction");
  Expect(std::fabs(rebuilt.right_divider_fraction - 0.74f) < 0.0001f,
         "merge session restore should preserve the right divider fraction");
  Expect(!rebuilt.model.hunks.empty() && rebuilt.model.hunks.front().choice == MergeChoice::Current,
         "merge session restore should preserve the committed conflict choice metadata");
}

void TestWorkspaceShellRestoreSessionKeepsASavedMergeResult() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "base.txt", "alpha\nshared\n");
  WriteFile(root / "incoming.txt", "incoming\nshared\n");
  WriteFile(root / "current.txt", "current\nshared\n");
  WriteFile(root / "result.txt", "alpha\nshared\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  std::filesystem::create_directories(home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(temp_dir.path() / "xdg-state-home", temp_dir.path() / "xdg-config-home");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, root / "base.txt", root / "incoming.txt",
                                                   root / "current.txt", root / "result.txt"),
         "the merge opens");
  auto& result = WorkspaceShellTestAccess::ActiveMerge(shell).result_viewport;
  result.MoveCursorTo(0, 0);
  result.InsertText("typed by hand ");
  const std::string typed = result.SerializeDocumentText();
  Expect(WorkspaceShellTestAccess::SaveTab(shell, 0) && ReadFile(root / "result.txt") == typed && !result.dirty(),
         "the merge's result is saved");
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "the session is restored");
  const auto& reopened = WorkspaceShellTestAccess::ActiveMerge(restored).result_viewport;
  Expect(reopened.SerializeDocumentText() == typed,
         "a saved result comes back as its file has it, not rebuilt from the choices: '" +
             reopened.SerializeDocumentText() + "'");
  Expect(!reopened.dirty(), "and has nothing to save");
}

void TestWorkspaceShellRestoreSessionRoundTripsMultiHunkMergeChoices() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path base = root / "base.txt";
  const std::filesystem::path incoming = root / "incoming.txt";
  const std::filesystem::path current = root / "current.txt";
  const std::filesystem::path output = root / "result.txt";
  WriteFile(base,
            "section 1\nvalue: base 1\ncontext: unchanged1\n\n"
            "section 2\nvalue: base 2\ncontext: unchanged2\n");
  WriteFile(incoming,
            "section 1\nvalue: feature 1\ncontext: unchanged1\n\n"
            "section 2\nvalue: feature 2\ncontext: unchanged2\n");
  WriteFile(current,
            "section 1\nvalue: main 1\ncontext: unchanged1\n\n"
            "section 2\nvalue: main 2\ncontext: unchanged2\n");
  WriteFile(output,
            "section 1\nvalue: main 1\ncontext: unchanged1\n\n"
            "section 2\nvalue: main 2\ncontext: unchanged2\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  Expect(WorkspaceShellTestAccess::OpenMergeEditor(shell, base, incoming, current, output),
         "merge editor should open for the two-hunk fixture");

  auto& merge = WorkspaceShellTestAccess::ActiveMerge(shell);
  Expect(merge.model.hunks.size() >= 2, "fixture should produce at least two hunks");
  merge.model.hunks[0].choice = MergeChoice::Both;
  merge.model.hunks[1].choice = MergeChoice::Incoming;
  WorkspaceShellTestAccess::RefreshMergeTabDerivedState(shell);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "merge session restore should succeed");
  const auto& rebuilt = WorkspaceShellTestAccess::ActiveMerge(restored);
  Expect(rebuilt.model.hunks.size() >= 2, "restore should rebuild both hunks");
  Expect(rebuilt.model.hunks[0].choice == MergeChoice::Both,
         "the first hunk restores to its persisted choice (positional)");
  Expect(rebuilt.model.hunks[1].choice == MergeChoice::Incoming,
         "the second hunk restores to its persisted choice (positional)");
}

void TestWorkspaceShellRestoreSessionDefersInactiveCleanEditorTabs() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  std::vector<std::filesystem::path> files;
  for (int i = 0; i < 20; ++i) {
    const std::filesystem::path path = root / ("file_" + std::to_string(i) + ".txt");
    WriteFile(path, "line 1\nline 2\nline 3\n");
    files.push_back(path);
  }

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, files.front());
  for (std::size_t i = 1; i < files.size(); ++i) {
    Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, files[i]),
           "session defer fixture should open each tab");
  }
  WorkspaceShellTestAccess::ActivateTab(shell, 0);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "session restore should succeed for deferred-tab fixture");

  const auto& tabs = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(tabs.size() == files.size(),
         "session restore should preserve the total tab count");
  std::size_t deferred_count = 0;
  for (std::size_t i = 0; i < tabs.size(); ++i) {
    if (tabs[i].deferred_handle.has_value()) {
      ++deferred_count;
      if (i != 0) {
        Expect(!tabs[i].path.empty(),
               "deferred tab entries should preserve displayable paths in tab-strip state");
      }
    }
  }
  Expect(deferred_count >= 1,
         "inactive clean editor tabs should restore as deferred handles");
}

void TestWorkspaceShellDeferredTabHydrationPreservesCursorAndScroll() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path alpha = root / "alpha.txt";
  const std::filesystem::path beta = root / "beta.txt";
  WriteFile(alpha, "a1\na2\na3\na4\na5\na6\na7\na8\na9\na10\n");
  WriteFile(beta, "b1\nb2\nb3\nb4\nb5\nb6\nb7\nb8\nb9\nb10\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, alpha);
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, beta),
         "deferred hydration fixture should open the secondary tab");
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(6, 1);
  WorkspaceShellTestAccess::ActiveEditor(shell).SetScrollLine(4);
  WorkspaceShellTestAccess::ActiveEditor(shell).SetHorizontalScroll(0);
  WorkspaceShellTestAccess::ActivateTab(shell, 0);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "deferred hydration restore should succeed");
  const auto& tabs_before = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(tabs_before.size() == 2, "deferred hydration restore should reopen both tabs");
  Expect(tabs_before[1].deferred_handle.has_value(),
         "inactive secondary tab should restore as deferred");
  Expect(tabs_before[1].deferred_handle->cursor_line == 6 &&
             tabs_before[1].deferred_handle->cursor_column == 1 &&
             tabs_before[1].deferred_handle->scroll_line == 4,
         "deferred handle should persist cursor/scroll metadata");

  WorkspaceShellTestAccess::ActivateTab(restored, 1);
  const auto& tabs_after = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(!tabs_after[1].deferred_handle.has_value() && tabs_after[1].editor_state.has_value(),
         "activating a deferred tab should hydrate and clear the deferred handle");
  const auto& hydrated = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(hydrated.path() == beta.lexically_normal(),
         "hydrated deferred tab should open the same path");
  Expect(hydrated.cursor_line() == 6 && hydrated.cursor_column() == 1 &&
             hydrated.scroll_line() == 4,
         "hydrated deferred tab should restore cursor and scroll metadata");
}

void TestWorkspaceShellRenameRetargetsDeferredEditorTab() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path alpha = root / "src" / "alpha.txt";
  const std::filesystem::path beta = root / "src" / "beta.txt";
  WriteFile(alpha, "a1\na2\na3\n");
  WriteFile(beta, "b1\nb2\nb3\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, alpha);
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, beta),
         "rename-deferred fixture should open the secondary tab");
  WorkspaceShellTestAccess::ActivateTab(shell, 0);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "rename-deferred restore should succeed");
  const auto& tabs = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(tabs.size() == 2, "rename-deferred restore should reopen both tabs");
  Expect(tabs[1].deferred_handle.has_value(),
         "inactive secondary tab should restore as deferred before rename");

  WorkspaceShellTestAccess::PrepareRenamePrompt(restored, root / "src", "renamed-src");
  WorkspaceShellTestAccess::ConfirmPromptSurface(restored);

  const std::filesystem::path renamed_beta = root / "renamed-src" / "beta.txt";
  Expect(std::filesystem::is_regular_file(renamed_beta),
         "folder rename should move beta.txt to the new directory");

  const auto& tabs_after = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(tabs_after[1].deferred_handle.has_value() &&
             tabs_after[1].deferred_handle->path == renamed_beta.lexically_normal(),
         "deferred tab's deferred_handle path must be retargeted to the renamed folder");
  Expect(tabs_after[1].path == renamed_beta.lexically_normal(),
         "deferred tab's tab-strip path must be retargeted too");

  WorkspaceShellTestAccess::ActivateTab(restored, 1);
  const auto& hydrated = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(hydrated.path() == renamed_beta.lexically_normal(),
         "activating the retargeted deferred tab must open the renamed path");
}

void TestWorkspaceShellRestoreSessionTabSwitchSelectsTreePath() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path alpha = root / "src" / "alpha.txt";
  const std::filesystem::path beta = root / "docs" / "beta.txt";
  WriteFile(alpha, "alpha\n");
  WriteFile(beta, "beta\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedEnvVar scoped_xdg_state_home("XDG_STATE_HOME", xdg_state_home.string());
  ScopedEnvVar scoped_xdg_config_home("XDG_CONFIG_HOME", xdg_config_home.string());

  WorkspaceShell shell;
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, root, false, false),
         "tree selection restore fixture should open the project");
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, alpha),
         "tree selection restore fixture should open the primary tab");
  Expect(WorkspaceShellTestAccess::OpenFileInNewTab(shell, beta),
         "tree selection restore fixture should open the secondary tab");
  WorkspaceShellTestAccess::ActivateTab(shell, 0);
  WorkspaceShellTestAccess::SaveSessionState(shell);
  WorkspaceShellTestAccess::SaveWorkspaceSession(shell);

  WorkspaceShell restored;
  Expect(WorkspaceShellTestAccess::RestoreWorkspaceSession(restored),
         "tree selection restore fixture should restore the workspace session");
  WorkspaceShellTestAccess::ShowTreeSidebar(restored);
  Expect(WorkspaceShellTestAccess::SelectedTreePath(restored) == alpha.lexically_normal(),
         "restored active tab should select its file path in the project tree");

  WorkspaceShellTestAccess::ActivateTab(restored, 1);
  Expect(WorkspaceShellTestAccess::SelectedTreePath(restored) == beta.lexically_normal(),
         "switching restored tabs should select the active file path in the project tree");
}

void TestWorkspaceShellRestoreSessionPreservesOutgoingBaseChoice() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "README.md", "hello\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  auto& state = WorkspaceShellTestAccess::CurrentProjectState(shell);
  state.sidebar.git.outgoing_base_choice = microide::workspace::OutgoingBaseChoice{
      .kind = microide::workspace::OutgoingBaseChoice::Kind::SpecificRef,
      .custom_ref = "origin/release/2026-04",
  };
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "outgoing base choice fixture should restore project session state");
  const auto& restored_state = WorkspaceShellTestAccess::CurrentProjectState(restored);
  Expect(restored_state.sidebar.git.outgoing_base_choice.kind ==
             microide::workspace::OutgoingBaseChoice::Kind::SpecificRef &&
             restored_state.sidebar.git.outgoing_base_choice.custom_ref ==
                 "origin/release/2026-04",
         "project session restore should preserve the outgoing base choice");
}

void TestWorkspaceShellRestoreSessionPreservesEditorGroupSplit() {
  using microide::workspace::EditorSplitOrientation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "a.txt";
  const std::filesystem::path file_b = root / "b.txt";
  std::string many_lines;
  for (int i = 0; i < 200; ++i) {
    many_lines += "line " + std::to_string(i) + "\n";
  }
  WriteFile(file_a, many_lines);
  WriteFile(file_b, "only b\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1000, 700);
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  WorkspaceShellTestAccess::SetGroupScrollLine(shell, 0, 40);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(shell, EditorSplitOrientation::Horizontal),
         "split-down should create the second group");
  WorkspaceShellTestAccess::OpenFile(shell, file_b);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1000, 700);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "restoring a two-group session should succeed");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  Expect(WorkspaceShellTestAccess::EditorGroupCount(restored) == 2,
         "restore should rebuild both editor groups");
  Expect(WorkspaceShellTestAccess::GroupSplitOrientation(restored) ==
             EditorSplitOrientation::Horizontal,
         "restore should preserve the stacked split orientation");
  Expect(WorkspaceShellTestAccess::FocusedGroupIndex(restored) == 1,
         "restore should preserve the focused group index");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(restored, 0).path() ==
             file_a.lexically_normal(),
         "group 0 should restore its document");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(restored, 1).path() ==
             file_b.lexically_normal(),
         "group 1 should restore its distinct document");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(restored, 0).scroll_line() == 40,
         "group 0 should restore its independent scroll position");
}

void TestWorkspaceShellRestoreSessionSharesADirtyBufferAcrossPanes() {
  using microide::workspace::EditorSplitOrientation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "a.txt";
  WriteFile(file_a, "alpha\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(shell, EditorSplitOrientation::Vertical),
         "split-right should clone a.txt into a second pane");
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "X"), "typing dirties the shared buffer");
  Expect(WorkspaceShellTestAccess::GroupActiveViewport(shell, 0).dirty() &&
             WorkspaceShellTestAccess::GroupActiveViewport(shell, 1).dirty(),
         "both panes are views of the dirty buffer before the save");
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "the session should restore");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  Expect(WorkspaceShellTestAccess::EditorGroupCount(restored) == 2, "both panes come back");
  const auto& left = WorkspaceShellTestAccess::GroupActiveViewport(restored, 0);
  const auto& right = WorkspaceShellTestAccess::GroupActiveViewport(restored, 1);
  Expect(left.lines().LineView(0) == "Xalpha" && right.lines().LineView(0) == "Xalpha",
         "both panes restore the unsaved text");
  Expect(left.SharesDocumentWith(right),
         "the two restored panes must be views of ONE document, not two copies");

  Expect(WorkspaceShellTestAccess::HandleTextInput(restored, "Y"), "typing after the restore");
  Expect(left.lines().LineView(0) == right.lines().LineView(0),
         "an edit in one restored pane shows in the other");
}

void TestWorkspaceShellAPaneWhoseOnlyFileIsGoneDoesNotComeBackEmpty() {
  using microide::workspace::EditorSplitOrientation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path kept = root / "kept.txt";
  const std::filesystem::path removed = root / "removed.txt";
  WriteFile(kept, "kept\n");
  WriteFile(removed, "removed\n");
  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, kept);
  WorkspaceShellTestAccess::OpenFile(shell, removed);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(shell, EditorSplitOrientation::Vertical),
         "the second pane holds removed.txt alone");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 2 && WorkspaceShellTestAccess::GroupTabCount(shell, 0) == 2 &&
             WorkspaceShellTestAccess::GroupTabCount(shell, 1) == 1,
         "two tabs on the left, one on the right");
  WorkspaceShellTestAccess::SaveSessionState(shell);
  std::filesystem::remove(removed);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored), "the session restores");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  Expect(WorkspaceShellTestAccess::EditorGroupCount(restored) == 1,
         "the pane whose only file is gone is closed, not restored empty beside the other (" +
             std::to_string(WorkspaceShellTestAccess::EditorGroupCount(restored)) + " panes)");
  Expect(WorkspaceShellTestAccess::EditorSplit(restored).leaf_count() == 1, "and the split has one leaf");
  Expect(WorkspaceShellTestAccess::GroupTabCount(restored, 0) == 1 &&
             WorkspaceShellTestAccess::FocusedGroupIndex(restored) == 0,
         "the file that is still there is the one tab, in the focused pane");
}

void TestWorkspaceShellRestoreSessionPreservesNestedEditorSplitShape() {
  using microide::workspace::EditorSplitOrientation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "a.txt";
  WriteFile(file_a, "only a\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1400, 900);
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(shell, EditorSplitOrientation::Vertical),
         "split right");
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(shell, EditorSplitOrientation::Horizontal),
         "split the new column downward");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 3, "three panes before saving");
  const SDL_FRect pane_one_before = WorkspaceShellTestAccess::GroupEditorSurfaceRect(shell, 1);
  const SDL_FRect pane_two_before = WorkspaceShellTestAccess::GroupEditorSurfaceRect(shell, 2);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  WorkspaceShellTestAccess::SetWindowSize(restored, 1400, 900);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "restoring a three-pane session should succeed");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  Expect(WorkspaceShellTestAccess::EditorGroupCount(restored) == 3,
         "restore should rebuild all three editor groups");
  Expect(WorkspaceShellTestAccess::EditorSplit(restored).leaf_count() == 3,
         "the restored split tree should have one leaf per group");
  Expect(WorkspaceShellTestAccess::GroupSplitOrientation(restored) ==
             EditorSplitOrientation::Vertical,
         "the outermost split should still be side-by-side");
  Expect(microide::workspace::RectsEqual(
             WorkspaceShellTestAccess::GroupEditorSurfaceRect(restored, 1), pane_one_before) &&
             microide::workspace::RectsEqual(
                 WorkspaceShellTestAccess::GroupEditorSurfaceRect(restored, 2), pane_two_before),
         "the restored panes should land exactly where they were");
}

class DirectoryWriteWatch {
 public:
  explicit DirectoryWriteWatch(const std::filesystem::path& directory)
      : descriptor_(::inotify_init1(IN_CLOEXEC | IN_NONBLOCK)) {
    Expect(descriptor_ >= 0 && ::inotify_add_watch(descriptor_, directory.c_str(), IN_MOVED_TO | IN_CLOSE_WRITE) >= 0,
           "the directory should be watchable");
  }
  DirectoryWriteWatch(const DirectoryWriteWatch&) = delete;
  DirectoryWriteWatch& operator=(const DirectoryWriteWatch&) = delete;
  ~DirectoryWriteWatch() { ::close(descriptor_); }

  int WritesOf(std::string_view name) {
    int writes = 0;
    alignas(inotify_event) std::array<char, 4096> events{};
    for (ssize_t size = ::read(descriptor_, events.data(), events.size()); size > 0;
         size = ::read(descriptor_, events.data(), events.size())) {
      for (ssize_t offset = 0; offset < size;) {
        inotify_event event{};
        std::memcpy(&event, events.data() + offset, sizeof(event));
        if (event.len > 0 && name == events.data() + offset + sizeof(event)) {
          ++writes;
        }
        offset += static_cast<ssize_t>(sizeof(event) + event.len);
      }
    }
    return writes;
  }

 private:
  int descriptor_;
};

void TestWorkspaceShellAnAutosaveOfAFileInTwoPanesWritesItOnceAndLeavesItSaved() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file = root / "CMakeLists.txt";
  WriteFile(file, "one\ntwo\nthree\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, file);
  Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "editor.autosave", "after_delay"),
         "after_delay autosave should be settable");
  auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor.MoveCursorTo(0, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "x"), "the edit should be accepted");

  Expect(WorkspaceShellTestAccess::SplitEditorGroup(shell, microide::workspace::EditorSplitOrientation::Vertical),
         "the split should show the dirty file in a second group");
  Expect(WorkspaceShellTestAccess::EditorGroupCount(shell) == 2,
         "two groups should each hold a view of the one dirty document");

  DirectoryWriteWatch watch(root);
  WorkspaceShellTestAccess::MaybeAutosaveDirtyTabs(shell, false);
  WorkspaceShellTestAccess::SettleFileWrites(shell);

  const int writes = watch.WritesOf("CMakeLists.txt");
  Expect(writes == 1, "the autosave should write the document once, not once per pane: " + std::to_string(writes));
  Expect(ReadFile(file) == "xone\ntwo\nthree\n", "the autosave should write the buffer as it is");
  Expect(!WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
         "the buffer the file now holds should read saved, not dirty");
}

void TestWorkspaceShellAfterDelayAutosaveSurvivesTabSwitch() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "a.txt";
  const std::filesystem::path file_b = root / "b.txt";
  WriteFile(file_a, "alpha\n");
  WriteFile(file_b, "beta\n");

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  WorkspaceShellTestAccess::OpenFile(shell, file_b);
  Expect(WorkspaceShellTestAccess::OpenTabs(shell).size() == 2, "both files should open as tabs");

  Expect(WorkspaceShellTestAccess::SetSettingValue(shell, "editor.autosave", "after_delay"),
         "after_delay autosave should be settable");

  WorkspaceShellTestAccess::ActivateTab(shell, 0);
  WorkspaceShellTestAccess::MaybeArmAutosaveTimer(shell);
  Expect(!WorkspaceShellTestAccess::AutosaveArmed(shell),
         "no edit yet -> the after_delay autosave timer should be idle");

  auto& editor_a = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor_a.MoveCursorTo(0, 0);
  Expect(WorkspaceShellTestAccess::HandleTextInput(shell, "x"), "editing tab A should be accepted");
  WorkspaceShellTestAccess::MaybeArmAutosaveTimer(shell);
  Expect(WorkspaceShellTestAccess::AutosaveArmed(shell),
         "editing a dirty path-backed buffer should arm the after_delay autosave");

  WorkspaceShellTestAccess::ActivateTab(shell, 1);
  WorkspaceShellTestAccess::MaybeArmAutosaveTimer(shell);
  Expect(WorkspaceShellTestAccess::AutosaveArmed(shell),
         "switching to a clean tab must not disarm tab A's pending after_delay autosave");
}

void TestWorkspaceShellClosePromotesDeferredTabWithRestoredViewState() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "a.txt";
  const std::filesystem::path file_b = root / "b.txt";
  WriteFile(file_a, "alpha\n");
  std::string b_content;
  for (int i = 0; i < 200; ++i) {
    b_content += "abcdef\n";
  }
  WriteFile(file_b, b_content);

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  WorkspaceShellTestAccess::OpenFile(shell, file_b);
  auto& editor_b = WorkspaceShellTestAccess::ActiveEditor(shell);
  editor_b.MoveCursorTo(2, 3);
  editor_b.SetScrollLine(10);
  WorkspaceShellTestAccess::ActivateTab(shell, 0);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "session restore should succeed");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);

  WorkspaceShellTestAccess::RequestCloseTab(restored, 0);

  const auto& promoted = WorkspaceShellTestAccess::ActiveEditor(restored);
  Expect(promoted.cursor_line() == 2 && promoted.cursor_column() == 3,
         "promoting a deferred tab on close must restore its persisted caret");
  Expect(promoted.scroll_line() == 10,
         "promoting a deferred tab on close must restore its persisted scroll position");
}

void TestWorkspaceShellMoveTabToGroupHydratesSourceGroupNeighbor() {
  using microide::workspace::EditorSplitOrientation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file_a = root / "alpha.txt";
  const std::filesystem::path file_b = root / "beta.txt";
  WriteFile(file_a, "alpha\n");
  WriteFile(file_b, "b1\nb2\nb3\nb4\nb5\nb6\nb7\nb8\nb9\nb10\n");

  const std::filesystem::path home = temp_dir.path() / "home";
  const std::filesystem::path xdg_state_home = temp_dir.path() / "xdg-state-home";
  const std::filesystem::path xdg_config_home = temp_dir.path() / "xdg-config-home";
  std::filesystem::create_directories(home);
  std::filesystem::create_directories(xdg_state_home);
  std::filesystem::create_directories(xdg_config_home);
  ScopedEnvVar scoped_home("HOME", home.string());
  ScopedAppHomes scoped_app_homes(xdg_state_home, xdg_config_home);

  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::OpenFile(shell, file_b);
  WorkspaceShellTestAccess::OpenFile(shell, file_a);
  WorkspaceShellTestAccess::SaveSessionState(shell);

  WorkspaceShell restored;
  WorkspaceShellTestAccess::SetProjectRoot(restored, root);
  Expect(WorkspaceShellTestAccess::RestoreSessionState(restored),
         "session restore should succeed");
  WorkspaceShellTestAccess::ActivateCurrentTabAfterStateLoad(restored);
  const auto& tabs = WorkspaceShellTestAccess::OpenTabs(restored);
  Expect(tabs.size() == 2 && tabs[0].deferred_handle.has_value(),
         "the never-activated neighbour must restore deferred for this fixture to bite");

  WorkspaceShellTestAccess::SetWindowSize(restored, 1600, 900);
  Expect(WorkspaceShellTestAccess::SplitEditorGroup(restored, EditorSplitOrientation::Vertical),
         "the fixture needs a second editor group");
  Expect(WorkspaceShellTestAccess::FocusOtherEditorGroup(restored), "focus returns to group 0");
  Expect(WorkspaceShellTestAccess::GroupActiveTabIndex(restored, 0) == 1,
         "group 0's active tab is the one the split cloned");

  Expect(WorkspaceShellTestAccess::MoveTabToGroup(restored, 0, 1, 1, 1),
         "the cross-group move should commit");
  Expect(WorkspaceShellTestAccess::GroupTabCount(restored, 0) == 1, "the tab left group 0");
  const auto& survivor = WorkspaceShellTestAccess::GroupActiveViewport(restored, 0);
  Expect(!survivor.is_placeholder(),
         "the group the tab left must render its promoted buffer, not the welcome surface");
  Expect(survivor.path() == file_b.lexically_normal(),
         "the promoted neighbour is the buffer group 0's strip is highlighting");
}

}

void RegisterWorkspaceShellSessionTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceShell/TheSettingsTabComesBackWithTheSession",
          TestWorkspaceShellTheSettingsTabComesBackWithTheSession);
  AddTest(tests, "WorkspaceShell/MoveTabToGroupHydratesSourceGroupNeighbor",
          TestWorkspaceShellMoveTabToGroupHydratesSourceGroupNeighbor);
  AddTest(tests, "WorkspaceShell/ClosePromotesDeferredTabWithRestoredViewState",
          TestWorkspaceShellClosePromotesDeferredTabWithRestoredViewState);
  AddTest(tests, "WorkspaceShell/AnAutosaveOfAFileInTwoPanesWritesItOnceAndLeavesItSaved",
          TestWorkspaceShellAnAutosaveOfAFileInTwoPanesWritesItOnceAndLeavesItSaved);
  AddTest(tests, "WorkspaceShell/AfterDelayAutosaveSurvivesTabSwitch",
          TestWorkspaceShellAfterDelayAutosaveSurvivesTabSwitch);
  AddTest(tests, "WorkspaceShell/RestoreSessionPreservesEditorGroupSplit",
          TestWorkspaceShellRestoreSessionPreservesEditorGroupSplit);
  AddTest(tests, "WorkspaceShell/RestoreSessionSharesADirtyBufferAcrossPanes",
          TestWorkspaceShellRestoreSessionSharesADirtyBufferAcrossPanes);
  AddTest(tests, "WorkspaceShell/APaneWhoseOnlyFileIsGoneDoesNotComeBackEmpty",
          TestWorkspaceShellAPaneWhoseOnlyFileIsGoneDoesNotComeBackEmpty);
  AddTest(tests, "WorkspaceShell/RestoreSessionPreservesNestedEditorSplitShape",
          TestWorkspaceShellRestoreSessionPreservesNestedEditorSplitShape);
  AddTest(tests, "WorkspaceShell/TheLiveDockKeepsItsFoldPerProjectAcrossARestart",
          TestWorkspaceShellTheLiveDockKeepsItsFoldPerProjectAcrossARestart);
  AddTest(tests, "WorkspaceShell/ASavedRetiredSidebarViewRestoresAsFiles",
          TestWorkspaceShellASavedRetiredSidebarViewRestoresAsFiles);
  AddTest(tests, "WorkspaceShell/RestoreSessionPreservesBranchCompareState",
          TestWorkspaceShellRestoreSessionPreservesBranchCompareState);
  AddTest(tests, "WorkspaceShell/ARestoredDiffReadsNothingUntilShown", TestWorkspaceShellARestoredDiffReadsNothingUntilShown);
  AddTest(tests, "WorkspaceShell/AnUnsavedDiffSideSurvivesASecondCrashBeforeItIsShown",
          TestWorkspaceShellAnUnsavedDiffSideSurvivesASecondCrashBeforeItIsShown);
  AddTest(tests, "WorkspaceShell/ARestoredDiffSavedWhileItLoadsKeepsItsText",
          TestWorkspaceShellARestoredDiffSavedWhileItLoadsKeepsItsText);
  AddTest(tests, "WorkspaceShell/RestoreSessionPreservesRenamedWorkingTreeCompareState",
          TestWorkspaceShellRestoreSessionPreservesRenamedWorkingTreeCompareState);
  AddTest(tests, "WorkspaceShell/TheChosenLaunchConfigOutlivesAMissingPlugin",
          TestWorkspaceShellTheChosenLaunchConfigOutlivesAMissingPlugin);
  AddTest(tests, "WorkspaceShell/RestoreClampsOutOfRangeSelectedLaunchConfig",
          TestWorkspaceShellRestoreClampsOutOfRangeSelectedLaunchConfig);
  AddTest(tests, "WorkspaceShell/ReopenFileReloadsCleanEditorTab",
          TestWorkspaceShellReopenFileReloadsCleanEditorTab);
  AddTest(tests, "WorkspaceShell/RefreshReloadsCleanOpenEditorBuffers",
          TestWorkspaceShellRefreshReloadsCleanOpenEditorBuffers);
  AddTest(tests, "WorkspaceShell/ReopenKeepsAFoldWhoseOpenerSurvives",
          TestWorkspaceShellReopenKeepsAFoldWhoseOpenerSurvives);
  AddTest(tests, "WorkspaceShell/CaretMovedIntoCollapsedFoldRevealsIt",
          TestWorkspaceShellCaretMovedIntoCollapsedFoldRevealsIt);
  AddTest(tests, "WorkspaceShell/AReloadedViewWithFoldsPendingKeepsItsTopLineAcrossSessions",
          TestWorkspaceShellAReloadedViewWithFoldsPendingKeepsItsTopLineAcrossSessions);
  AddTest(tests, "WorkspaceShell/RefreshKeepsAFoldWhoseOpenerSurvives",
          TestWorkspaceShellRefreshKeepsAFoldWhoseOpenerSurvives);
  AddTest(tests, "WorkspaceShell/EditorEditInvalidatesFoldingFingerprint",
          TestWorkspaceShellEditorEditInvalidatesFoldingFingerprint);
  AddTest(tests, "WorkspaceShell/EnsureActiveFoldingModelFreshBinding",
          TestWorkspaceShellEnsureActiveFoldingModelFreshBinding);
  AddTest(tests, "WorkspaceShell/FoldingSurvivesTabVectorReallocationAndLayout",
          TestWorkspaceShellFoldingSurvivesTabVectorReallocationAndLayout);
  AddTest(tests, "WorkspaceShell/BufferSearchRevealsCollapsedMatchAndKeepsItOnClose",
          TestWorkspaceShellBufferSearchRevealsCollapsedMatchAndKeepsItOnClose);
  AddTest(tests, "WorkspaceShell/BufferSearchKeepsRevealAfterClose",
          TestWorkspaceShellBufferSearchKeepsRevealAfterClose);
  AddTest(tests, "WorkspaceShell/FoldAllUnfoldAllCtrlKChord",
          TestWorkspaceShellFoldAllUnfoldAllCtrlKChord);
  AddTest(tests, "WorkspaceShell/CrashSafetyFlushPersistsUnsavedContent",
          TestWorkspaceShellCrashSafetyFlushPersistsUnsavedContent);
  AddTest(tests, "WorkspaceShell/CrashSafetyRestoresABufferOpenedThroughASymlinkedFolder",
          TestWorkspaceShellCrashSafetyRestoresABufferOpenedThroughASymlinkedFolder);
  AddTest(tests, "WorkspaceShell/CrashSafetyRestoresABufferWhoseFolderDoesNotExist",
          TestWorkspaceShellCrashSafetyRestoresABufferWhoseFolderDoesNotExist);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsAnUntitledBuffersNumber",
          TestWorkspaceShellRestoreSessionKeepsAnUntitledBuffersNumber);
  AddTest(tests, "WorkspaceShell/RestoreSessionRejoinsTheSplitPanesOfAnUntitledBuffer",
          TestWorkspaceShellRestoreSessionRejoinsTheSplitPanesOfAnUntitledBuffer);
  AddTest(tests, "WorkspaceShell/AFileOpenedThroughALinkJoinsTheBufferItsTargetHolds",
          TestWorkspaceShellAFileOpenedThroughALinkJoinsTheBufferItsTargetHolds);
  AddTest(tests, "WorkspaceShell/AReopenedEditorJoinsTheBufferItsDiffHolds",
          TestWorkspaceShellAReopenedEditorJoinsTheBufferItsDiffHolds);
  AddTest(tests, "WorkspaceShell/RestoreSessionRejoinsADiffWithItsEditorTabsBuffer",
          TestWorkspaceShellRestoreSessionRejoinsADiffWithItsEditorTabsBuffer);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsUnsavedEditsMadeOnlyInADiff",
          TestWorkspaceShellRestoreSessionKeepsUnsavedEditsMadeOnlyInADiff);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsUnsavedEditsMadeInAFileCompare",
          TestWorkspaceShellRestoreSessionKeepsUnsavedEditsMadeInAFileCompare);
  AddTest(tests, "WorkspaceShell/SessionStoresTheUnsavedTextOfASplitBufferOnce",
          TestWorkspaceShellSessionStoresTheUnsavedTextOfASplitBufferOnce);
  AddTest(tests, "WorkspaceShell/SessionKeepsTheUnsavedTextsThatFitItTogether",
          TestWorkspaceShellSessionKeepsTheUnsavedTextsThatFitItTogether);
  AddTest(tests, "WorkspaceShell/SessionTextNoticeEndsWhenEveryTextFits",
          TestWorkspaceShellSessionTextNoticeEndsWhenEveryTextFits);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsADiffsUnsavedTextWhenTheDiffIsGone",
          TestWorkspaceShellRestoreSessionKeepsADiffsUnsavedTextWhenTheDiffIsGone);
  AddTest(tests, "WorkspaceShell/ADiffsUnsavedTextWithNoProjectComesBackAfterACrash",
          TestWorkspaceShellADiffsUnsavedTextWithNoProjectComesBackAfterACrash);
  AddTest(tests, "WorkspaceShell/ADiffsUnsavedTextWithNoProjectComesBackAtAFirstLaunch",
          TestWorkspaceShellADiffsUnsavedTextWithNoProjectComesBackAtAFirstLaunch);
  AddTest(tests, "WorkspaceShell/ADiffsUnsavedTextWithNoProjectOutlivesAProjectOpenedOverIt",
          TestWorkspaceShellADiffsUnsavedTextWithNoProjectOutlivesAProjectOpenedOverIt);
  AddTest(tests, "WorkspaceShell/AStartDropsOldNoteVersionsOnlyByAnAgeItReallyRead",
          TestAStartDropsOldNoteVersionsOnlyByAnAgeItReallyRead);
  AddTest(tests, "WorkspaceShell/SafeModeLeavesWhatWasStoredForTheNextLaunch",
          TestSafeModeLeavesWhatWasStoredForTheNextLaunch);
  AddTest(tests, "WorkspaceShell/SafeModeLeavesTheUnsavedTextOfNoProject",
          TestSafeModeLeavesTheUnsavedTextOfNoProject);
  AddTest(tests, "WorkspaceShell/QuittingSafeModeAsksAboutTextNoSessionKeeps",
          TestQuittingSafeModeAsksAboutTextNoSessionKeeps);
  AddTest(tests, "WorkspaceShell/AQuitWhoseSessionKeepsTheTextDoesNotAsk",
          TestAQuitWhoseSessionKeepsTheTextDoesNotAsk);
  AddTest(tests, "WorkspaceShell/AProjectRestoredDuringASafeModeRunIsSaved",
          TestAProjectRestoredDuringASafeModeRunIsSaved);
  AddTest(tests, "WorkspaceShell/UnsavedTextComesBackAtALaunchThatDoesNotRestoreTheSession",
          TestWorkspaceShellUnsavedTextComesBackAtALaunchThatDoesNotRestoreTheSession);
  AddTest(tests, "WorkspaceShell/UnsavedTextComesBackInANamedProjectThatDoesNotRestoreItsSession",
          TestWorkspaceShellUnsavedTextComesBackInANamedProjectThatDoesNotRestoreItsSession);
  AddTest(tests, "WorkspaceShell/ALaunchThatDoesNotRestoreTheSessionStartsCleanAndKeepsProjectSettings",
          TestWorkspaceShellALaunchThatDoesNotRestoreTheSessionStartsCleanAndKeepsProjectSettings);
  AddTest(tests, "WorkspaceShell/UnsavedTextWithNoProjectComesBackAtALaunchThatDoesNotRestoreTheSession",
          TestWorkspaceShellUnsavedTextWithNoProjectComesBackAtALaunchThatDoesNotRestoreTheSession);
  AddTest(tests, "WorkspaceShell/ACrashRestoredBufferDoesNotOverwriteAChangeMadeWhileDown",
          TestWorkspaceShellACrashRestoredBufferDoesNotOverwriteAChangeMadeWhileDown);
  AddTest(tests, "WorkspaceShell/CrashSafetyFlushTimerArmsOnEdit",
          TestWorkspaceShellCrashSafetyFlushTimerArmsOnEdit);
  AddTest(tests, "WorkspaceShell/AnUndoneEditIsGoneAfterACrash", TestWorkspaceShellAnUndoneEditIsGoneAfterACrash);
  AddTest(tests, "WorkspaceShell/ASavedEditIsNotUnsavedAfterACrash", TestWorkspaceShellASavedEditIsNotUnsavedAfterACrash);
  AddTest(tests, "WorkspaceShell/ADiscardedEditIsGoneAfterACrash", TestWorkspaceShellADiscardedEditIsGoneAfterACrash);
  AddTest(tests, "WorkspaceShell/CrashSafetyFlushArmsForAnEditBeforeATabSwitch",
          TestWorkspaceShellCrashSafetyFlushArmsForAnEditBeforeATabSwitch);
  AddTest(tests, "WorkspaceShell/RestoreSessionPreservesDirtyEditorBufferContent",
          TestWorkspaceShellRestoreSessionPreservesDirtyEditorBufferContent);
  AddTest(tests, "WorkspaceShell/RestoreSessionPreservesIndependentScrollPosition",
          TestWorkspaceShellRestoreSessionPreservesIndependentScrollPosition);
  AddTest(tests, "WorkspaceShell/RestoreSessionPreservesTreeExpansion",
          TestWorkspaceShellRestoreSessionPreservesTreeExpansion);
  AddTest(tests, "WorkspaceShell/ActivatingDeletedDeferredTabPreservesIdentity",
          TestWorkspaceShellActivatingDeletedDeferredTabPreservesIdentity);
  AddTest(tests, "WorkspaceShell/RestoredBackgroundTabSharesALiveBuffer",
          TestWorkspaceShellRestoredBackgroundTabSharesALiveBuffer);
  AddTest(tests, "WorkspaceShell/RestoreSessionPreservesDirtyUntitledBufferContent",
          TestWorkspaceShellRestoreSessionPreservesDirtyUntitledBufferContent);
  AddTest(tests, "WorkspaceShell/QuitShutdownPersistsDirtyEditorBuffers",
          TestWorkspaceShellQuitShutdownPersistsDirtyEditorBuffers);
  AddTest(tests, "WorkspaceShell/ReopenWorkingTreeComparisonRefreshesExistingTab",
          TestWorkspaceShellReopenWorkingTreeComparisonRefreshesExistingTab);
  AddTest(tests, "WorkspaceShell/CompareSyntaxTokensAreDeferredUntilRender",
          TestWorkspaceShellCompareSyntaxTokensAreDeferredUntilRender);
  AddTest(tests, "WorkspaceShell/MergeSyntaxTokensAreDeferredUntilRender",
          TestWorkspaceShellMergeSyntaxTokensAreDeferredUntilRender);
  AddTest(tests, "WorkspaceShell/ReopenMergeEditorRefreshesCleanTabFromOutput",
          TestWorkspaceShellReopenMergeEditorRefreshesCleanTabFromOutput);
  AddTest(tests, "WorkspaceShell/MergeEditorUsesWorkingTreeConflictMarkers",
          TestWorkspaceShellMergeEditorUsesWorkingTreeConflictMarkers);
  AddTest(tests, "WorkspaceShell/MergeEditorParsesLargeWorkingTreeConflictBlock",
          TestWorkspaceShellMergeEditorParsesLargeWorkingTreeConflictBlock);
  AddTest(tests, "WorkspaceShell/RawConflictMarkersOpenUnresolved",
          TestWorkspaceShellRawConflictMarkersOpenUnresolved);
  AddTest(tests, "WorkspaceShell/MarkersLeftInAFileLeaveTheirConflictToResolve",
          TestMarkersLeftInAFileLeaveTheirConflictToResolve);
  AddTest(tests, "WorkspaceShell/InsertionAtConflictStartKeepsTracking",
          TestWorkspaceShellInsertionAtConflictStartKeepsTracking);
  AddTest(tests, "WorkspaceShell/MergeBothOrdersAndBaseToggle",
          TestWorkspaceShellMergeBothOrdersAndBaseToggle);
  AddTest(tests, "WorkspaceShell/MergeChoosingBaseResolvesAConflictThatShowsIt",
          TestWorkspaceShellMergeChoosingBaseResolvesAConflictThatShowsIt);
  AddTest(tests, "WorkspaceShell/MergeResetConflictFromTheKeyAndTheCommand",
          TestWorkspaceShellMergeResetConflictFromTheKeyAndTheCommand);
  AddTest(tests, "WorkspaceShell/MarkResolvedAsksAboutUnresolvedConflicts",
          TestWorkspaceShellMarkResolvedAsksAboutUnresolvedConflicts);
  AddTest(tests, "WorkspaceShell/MarkResolvedAsksAboutTheMarkersOfTheResultAsItIs",
          TestMarkResolvedAsksAboutTheMarkersOfTheResultAsItIs);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsATypedGitConflictResult",
          TestWorkspaceShellRestoreSessionKeepsATypedGitConflictResult);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsAConflictResultBesideTheFilesUnsavedBuffer",
          TestWorkspaceShellRestoreSessionKeepsAConflictResultBesideTheFilesUnsavedBuffer);
  AddTest(tests, "WorkspaceShell/SavingASettingKeepsACommitDraftNotShownYet",
          TestWorkspaceShellSavingASettingKeepsACommitDraftNotShownYet);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsATypedMergeResultWhoseFilesAreGone",
          TestWorkspaceShellRestoreSessionKeepsATypedMergeResultWhoseFilesAreGone);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsTheResultsOfTwoMergesOfOneConflict",
          TestWorkspaceShellRestoreSessionKeepsTheResultsOfTwoMergesOfOneConflict);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsATypedMergeResult",
          TestWorkspaceShellRestoreSessionKeepsATypedMergeResult);
  AddTest(tests, "WorkspaceShell/MergeChoicePreservesManualEditsAroundConflicts",
          TestWorkspaceShellMergeChoicePreservesManualEditsAroundConflicts);
  AddTest(tests, "WorkspaceShell/MergeConflictTrackingShiftsAfterInsertion",
          TestWorkspaceShellMergeConflictTrackingShiftsAfterInsertion);
  AddTest(tests, "WorkspaceShell/MergeEveryActionKeepsConflictTrackingHonest",
          TestWorkspaceShellMergeEveryActionKeepsConflictTrackingHonest);
  AddTest(tests, "WorkspaceShell/MergeHoverPreviewDoesNotCommitState",
          TestWorkspaceShellMergeHoverPreviewDoesNotCommitState);
  AddTest(tests, "WorkspaceShell/OnlyTheLeftButtonTakesAMergeSide",
          TestWorkspaceShellOnlyTheLeftButtonTakesAMergeSide);
  AddTest(tests, "WorkspaceShell/MergeHoverPrefersIncomingAcceptButton",
          TestWorkspaceShellMergeHoverPrefersIncomingAcceptButton);
  AddTest(tests, "WorkspaceShell/MergeHoverPrefersResultActionButton",
          TestWorkspaceShellMergeHoverPrefersResultActionButton);
  AddTest(tests, "WorkspaceShell/MergeResultDragSelectionTracksPointer",
          TestWorkspaceShellMergeResultDragSelectionTracksPointer);
  AddTest(tests, "WorkspaceShell/MergeResultDragSelectionSurvivesLeavingThePane",
          TestWorkspaceShellMergeResultDragSelectionSurvivesLeavingThePane);
  AddTest(tests, "WorkspaceShell/MergeDividerDragUpdatesPaneFractions",
          TestWorkspaceShellMergeDividerDragUpdatesPaneFractions);
  AddTest(tests, "WorkspaceShell/MergeWheelScrollsRows",
          TestWorkspaceShellMergeWheelScrollsRows);
  AddTest(tests, "WorkspaceShell/MergeToolbarButtonsNavigateConflicts",
          TestWorkspaceShellMergeToolbarButtonsNavigateConflicts);
  AddTest(tests, "WorkspaceShell/MergeBlameInvalidationRepaintsTheResultPane",
          TestWorkspaceShellMergeBlameInvalidationRepaintsTheResultPane);
  AddTest(tests, "WorkspaceShell/MergeHorizontalNavigationInvalidatesResultPane",
          TestWorkspaceShellMergeHorizontalNavigationInvalidatesResultPane);
  AddTest(tests, "WorkspaceShell/MergeNextSkipsResolvedConflicts",
          TestWorkspaceShellMergeNextSkipsResolvedConflicts);
  AddTest(tests, "WorkspaceShell/MoveMergeSelectionInvalidatesConflictBand",
          TestWorkspaceShellMoveMergeSelectionInvalidatesConflictBand);
  AddTest(tests, "WorkspaceShell/SessionSaveOmitsOverBudgetDirtySnapshot",
          TestWorkspaceShellSessionSaveOmitsOverBudgetDirtySnapshot);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsEveryTabItCouldOpen",
          TestWorkspaceShellRestoreSessionKeepsEveryTabItCouldOpen);
  AddTest(tests, "WorkspaceShell/RestoreSessionPreservesMergeNavigationState",
          TestWorkspaceShellRestoreSessionPreservesMergeNavigationState);
  AddTest(tests, "WorkspaceShell/RestoreSessionKeepsASavedMergeResult",
          TestWorkspaceShellRestoreSessionKeepsASavedMergeResult);
  AddTest(tests, "WorkspaceShell/RestoreSessionRoundTripsMultiHunkMergeChoices",
          TestWorkspaceShellRestoreSessionRoundTripsMultiHunkMergeChoices);
  AddTest(tests, "WorkspaceShell/RestoreSessionDefersInactiveCleanEditorTabs",
          TestWorkspaceShellRestoreSessionDefersInactiveCleanEditorTabs);
  AddTest(tests, "WorkspaceShell/DeferredTabHydrationPreservesCursorAndScroll",
          TestWorkspaceShellDeferredTabHydrationPreservesCursorAndScroll);
  AddTest(tests, "WorkspaceShell/RenameRetargetsDeferredEditorTab",
          TestWorkspaceShellRenameRetargetsDeferredEditorTab);
  AddTest(tests, "WorkspaceShell/RestoreSessionTabSwitchSelectsTreePath",
          TestWorkspaceShellRestoreSessionTabSwitchSelectsTreePath);
  AddTest(tests, "WorkspaceShell/RestoreSessionPreservesOutgoingBaseChoice",
          TestWorkspaceShellRestoreSessionPreservesOutgoingBaseChoice);
  AddTest(tests, "WorkspaceShell/TheDebugPaneKeepsItsCollapsedSectionsPerProjectAcrossARestart",
          TestWorkspaceShellTheDebugPaneKeepsItsCollapsedSectionsPerProjectAcrossARestart);
  AddTest(tests, "WorkspaceShell/RestoreWorkspaceSessionAcrossProjects",
          TestWorkspaceShellRestoreWorkspaceSessionAcrossProjects);
  AddTest(tests, "WorkspaceShell/RestoreRemapsActiveIndexAfterMissingProjectCulled",
          TestWorkspaceShellRestoreRemapsActiveIndexAfterMissingProjectCulled);
  AddTest(tests, "WorkspaceShell/RestoreKeepsAMissingProjectWithUnsavedWork",
          TestWorkspaceShellRestoreKeepsAMissingProjectWithUnsavedWork);
  AddTest(tests, "WorkspaceShell/CrashSafetyKeepsASecondProjectAndItsActiveIndex",
          TestWorkspaceShellCrashSafetyKeepsASecondProjectAndItsActiveIndex);
  AddTest(tests, "WorkspaceShell/ARestoredUnsavedBufferIsNotAutosaved",
          TestWorkspaceShellARestoredUnsavedBufferIsNotAutosaved);
  AddTest(tests, "WorkspaceShell/RestoredProjectTabBadgeColorsHydrateOnStartup",
          TestWorkspaceShellRestoredProjectTabBadgeColorsHydrateOnStartup);
  AddTest(tests, "WorkspaceShell/Theme/NoSavedSchemeGivesSoftDark", TestNoSavedSchemeGivesSoftDark);
  AddTest(tests, "WorkspaceShell/Theme/ASchemeSavedInAProjectIsNotRead", TestASchemeSavedInAProjectIsNotRead);
  AddTest(tests, "WorkspaceShell/Theme/ALiteralDarkStaysDark", TestALiteralDarkStaysDark);
  AddTest(tests, "WorkspaceShell/Theme/AThemeFailingTheContrastCheckLoadsAndWarnsOnceWhenChosen",
          TestAThemeFailingTheContrastCheckLoadsAndWarnsOnceWhenChosen);
  AddTest(tests, "WorkspaceShell/Theme/AChosenThemeWithContrastWarningsStartsSilently",
          TestAChosenThemeWithContrastWarningsStartsSilently);
  AddTest(tests, "WorkspaceShell/Theme/AReloadWarnsPerFileUpToThreeThenOnce", TestAReloadWarnsPerFileUpToThreeThenOnce);
  AddTest(tests, "WorkspaceShell/Theme/TheSettingsQueryNamesEachThemeAsTheRowShowsIt",
          TestTheSettingsQueryNamesEachThemeAsTheRowShowsIt);
  AddTest(tests, "WorkspaceShell/Theme/TheColorschemeDefaultIsSoftDark", TestTheColorschemeDefaultIsSoftDark);
  AddTest(tests, "WorkspaceShell/Theme/ToggleFromLightWithNoDarkUsedGoesToSoftDark",
          TestToggleFromLightWithNoDarkUsedGoesToSoftDark);
  AddTest(tests, "WorkspaceShell/Theme/ThemeReloadAppliesAnEditedUserThemeAndTellsARefusedOneOnce",
          TestThemeReloadAppliesAnEditedUserThemeAndTellsARefusedOneOnce);
  AddTest(tests, "WorkspaceShell/Theme/ToggleThemeFlipsToTheLastUsedThemeOfTheOtherPolarity",
          TestToggleThemeFlipsToTheLastUsedThemeOfTheOtherPolarity);
  AddTest(tests, "WorkspaceShell/Theme/ReloadWithTheChosenThemeBrokenKeepsItsLastGoodColours",
          TestReloadWithTheChosenThemeBrokenKeepsItsLastGoodColours);
  AddTest(tests, "WorkspaceShell/Theme/ReloadAppliesTheSavedThemeOnceItsFileIsBack",
          TestReloadAppliesTheSavedThemeOnceItsFileIsBack);
  AddTest(tests, "WorkspaceShell/Theme/ASavedThemeWithNoFileSaysSoOnceAtStartup",
          TestASavedThemeWithNoFileSaysSoOnceAtStartup);
  AddTest(tests, "WorkspaceShell/Theme/CancellingThePickKeepsTheSavedTheme", TestCancellingThePickKeepsTheSavedTheme);
  AddTest(tests, "WorkspaceShell/Theme/CancellingAPreviewKeepsTheToggleTarget",
          TestCancellingAPreviewKeepsTheToggleTarget);
  AddTest(tests, "WorkspaceShell/Theme/AThemeKeptAfterARefusedReloadStaysInNameOrder",
          TestAThemeKeptAfterARefusedReloadStaysInNameOrder);
  AddTest(tests, "WorkspaceShell/Theme/AUserLevelSchemeWinsOverTheProjectRecord",
          TestAUserLevelSchemeWinsOverTheProjectRecord);
  AddTest(tests, "WorkspaceShell/TerminalLayoutRevivesAcrossSessions",
          TestWorkspaceShellTerminalLayoutRevivesAcrossSessions);
  AddTest(tests, "WorkspaceShell/ProjectSwitchKeepsAMaximizedPanel",
          TestWorkspaceShellProjectSwitchKeepsAMaximizedPanel);
  AddTest(tests, "WorkspaceShell/EveryProjectSwitchKeepsAMaximizedPanel",
          TestWorkspaceShellEveryProjectSwitchKeepsAMaximizedPanel);
  AddTest(tests, "WorkspaceShell/ProjectsQueryCountsEveryProjectsTerminalPanes",
          TestWorkspaceShellProjectsQueryCountsEveryProjectsTerminalPanes);
  AddTest(tests, "WorkspaceShell/ShutdownPreservesDistinctWorkspaceProjectRoots",
          TestWorkspaceShellShutdownPreservesDistinctWorkspaceProjectRoots);
}

}
