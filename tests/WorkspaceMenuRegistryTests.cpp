#include "TestSupport.h"

#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"

#include <algorithm>
#include <cctype>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::ActionId;
using microide::workspace::FindWorkspaceActionSpec;
using microide::workspace::FindWorkspaceMenuSpec;
using microide::workspace::MenuId;
using microide::workspace::MenuItemSpec;
using microide::workspace::TreeContextTargetKind;
using microide::workspace::WorkspaceMenuSpecs;
using microide::workspace::WorkspaceTreeContextMenuItems;

std::vector<std::string_view> TopLevelLabels() {
  std::vector<std::string_view> labels;
  for (const auto& spec : WorkspaceMenuSpecs()) {
    switch (spec.id) {
      case MenuId::File:
      case MenuId::Edit:
      case MenuId::View:
      case MenuId::Go:
      case MenuId::Git:
      case MenuId::Remote:
      case MenuId::Terminal:
      case MenuId::Help:
        labels.push_back(spec.label);
        break;
      default:
        break;
    }
  }
  return labels;
}

std::string_view ResolvedMenuItemLabel(const MenuItemSpec& item) {
  if (!item.label.empty()) {
    return item.label;
  }
  const auto* action = FindWorkspaceActionSpec(item.action);
  return action != nullptr ? action->label : std::string_view{};
}

bool MenuContainsLabel(MenuId id, std::string_view label) {
  const auto* spec = FindWorkspaceMenuSpec(id);
  if (spec == nullptr) {
    return false;
  }
  return std::any_of(spec->items.begin(), spec->items.end(), [label](const MenuItemSpec& item) {
    return ResolvedMenuItemLabel(item) == label;
  });
}

bool MenuContainsAction(MenuId id, ActionId action) {
  const auto* spec = FindWorkspaceMenuSpec(id);
  if (spec == nullptr) {
    return false;
  }
  return std::any_of(spec->items.begin(), spec->items.end(),
                     [action](const MenuItemSpec& item) { return item.action == action; });
}

bool TreeMenuContainsAction(TreeContextTargetKind target, ActionId action) {
  const auto items = WorkspaceTreeContextMenuItems(target);
  return std::any_of(items.begin(), items.end(),
                     [action](const MenuItemSpec& item) { return item.action == action; });
}

void TestMenuRegistryTopLevelSnapshot() {
  const std::vector<std::string_view> labels = TopLevelLabels();
  const std::array<std::string_view, 8> expected = {
      "File", "Edit", "View", "Go", "Git", "Remote", "Terminal", "Help",
  };
  Expect(labels.size() == expected.size(),
         "top-level menu snapshot should contain the expected number of menus");
  for (std::size_t i = 0; i < expected.size(); ++i) {
    Expect(i < labels.size() && labels[i] == expected[i],
           "top-level menu snapshot should preserve declared order");
  }
}

void TestMenuRegistryExpandedMenusExposeExpectedEntries() {
  Expect(MenuContainsLabel(MenuId::File, "Open File…"),
         "File menu should expose Open File");
  Expect(MenuContainsLabel(MenuId::File, "Open Folder…"),
         "File menu should expose Open Folder");
  Expect(!MenuContainsAction(MenuId::File, ActionId::RemoteOpenFolder),
         "File menu should not also list Open Folder on Host");
  {
    const auto* terminal = FindWorkspaceMenuSpec(MenuId::Terminal);
    Expect(terminal != nullptr && terminal->items.size() > 1 && terminal->items[0].action == ActionId::Term &&
               terminal->items[1].action == ActionId::RemoteOpenLocalTerminal &&
               ResolvedMenuItemLabel(terminal->items[1]) == "New Local Terminal",
           "Terminal menu should expose New Local Terminal directly under New Terminal");
    Expect(!MenuContainsLabel(MenuId::Terminal, "Remote: Open Terminal on Host…"),
           "the removed host-terminal command is not in the Terminal menu");
  }
  Expect(MenuContainsLabel(MenuId::Go, "Go to File…"),
         "Go menu should expose file navigation");
  Expect(MenuContainsLabel(MenuId::Go, "Find in Buffer"),
         "Go menu should absorb the buffer search command");
  Expect(MenuContainsLabel(MenuId::Go, "Replace in Buffer"),
         "Go menu should absorb the buffer replace command");
  Expect(MenuContainsLabel(MenuId::Edit, "Add Cursor at Next Match"),
         "Edit menu should expose the multicursor command folded in from Selection");
  Expect(MenuContainsLabel(MenuId::Git, "Compare with HEAD"),
         "Git menu should expose compare with HEAD");
  Expect(MenuContainsLabel(MenuId::Terminal, "New Terminal"),
         "Terminal menu should expose terminal creation");
  Expect(MenuContainsLabel(MenuId::Help, "Reload Plugins"),
         "Help menu should expose plugin reload");
  Expect(MenuContainsLabel(MenuId::Help, "Settings…"),
         "Help menu should expose the settings overlay");
  Expect(MenuContainsLabel(MenuId::Help, "Keyboard Shortcuts"),
         "Help menu should expose Keyboard Shortcuts as its own item");
  Expect(MenuContainsLabel(MenuId::Help, "About microide"),
         "Help menu should expose About microide as its own item");
  Expect(!MenuContainsLabel(MenuId::Help, "Help"),
         "Help menu should no longer expose a combined Help item");
}

void TestMenuRegistryDebugMenuLeadsWithEnableToggle() {
  using microide::workspace::ActionId;
  const auto* spec = FindWorkspaceMenuSpec(MenuId::Debug);
  Expect(spec != nullptr, "Debug menu should exist in the registry");
  if (spec == nullptr || spec->items.empty()) {
    return;
  }
  const MenuItemSpec& first = spec->items.front();
  Expect(first.action == ActionId::DebugToggleEnabled,
         "Debug menu's first item should be the enable/disable toggle");
  Expect(ResolvedMenuItemLabel(first) == "Enable Debugger",
         "Debug toggle should be labelled 'Enable Debugger'");
  Expect(!first.checkable, "Enable Debugger is a verb, so it carries no check: its label flips instead");
  Expect(spec->items.size() > 1 && spec->items[1].separator,
         "a separator should follow the Debug enable toggle");
  Expect(FindWorkspaceActionSpec(ActionId::DebugToggleEnabled) != nullptr,
         "the Debug enable toggle should resolve to a registered command spec");
}

void TestMenuRegistryEveryItemIsWired() {
  const auto check_item = [](const MenuItemSpec& item) {
    if (item.separator || item.submenu != MenuId::None) {
      return;
    }
    if (!item.command_name.empty()) {
      return;
    }
    Expect(FindWorkspaceActionSpec(item.action) != nullptr,
           "every menu item action should resolve to a registered command spec");
  };

  for (const auto& spec : WorkspaceMenuSpecs()) {
    for (const auto& item : spec.items) {
      check_item(item);
    }
  }

  const std::array<TreeContextTargetKind, 4> tree_targets = {
      TreeContextTargetKind::File,
      TreeContextTargetKind::Directory,
      TreeContextTargetKind::Root,
      TreeContextTargetKind::Background,
  };
  for (const auto target : tree_targets) {
    for (const auto& item : WorkspaceTreeContextMenuItems(target)) {
      check_item(item);
    }
  }
}

void TestMenuRegistrySplitItemsPresentInTabAndTreeMenus() {
  Expect(MenuContainsAction(MenuId::EditorTabContext, ActionId::SplitEditorRight),
         "editor tab context menu should expose Split Right");
  Expect(MenuContainsAction(MenuId::EditorTabContext, ActionId::SplitEditorDown),
         "editor tab context menu should expose Split Down");
  Expect(TreeMenuContainsAction(TreeContextTargetKind::File, ActionId::SplitEditorRight),
         "project-tree file context menu should expose Split Right");
  Expect(TreeMenuContainsAction(TreeContextTargetKind::File, ActionId::SplitEditorDown),
         "project-tree file context menu should expose Split Down");
}

void TestMenuRegistryEditorTabContextExposesRevealInFileTree() {
  Expect(MenuContainsAction(MenuId::EditorTabContext, ActionId::RevealInFileTree),
         "editor tab context menu should expose Reveal in File Tree");
}

void TestMenuRegistryProjectTabContextExposesCopyAbsolutePathNotTreeRoot() {
  Expect(MenuContainsAction(MenuId::ProjectTabContext, ActionId::ProjectClose),
         "project tab context menu should keep Close Project");
  Expect(MenuContainsAction(MenuId::ProjectTabContext, ActionId::ProjectCopyAbsolutePath),
         "project tab context menu should expose Copy Absolute Path");
  Expect(!TreeMenuContainsAction(TreeContextTargetKind::Root, ActionId::ProjectClose),
         "project-tree root context menu should no longer expose Close Project");
}

const MenuItemSpec* FirstActionableItem(MenuId id) {
  const auto* spec = FindWorkspaceMenuSpec(id);
  if (spec == nullptr) {
    return nullptr;
  }
  for (const auto& item : spec->items) {
    if (!item.separator) {
      return &item;
    }
  }
  return nullptr;
}

const MenuItemSpec* LastActionableItem(MenuId id) {
  const auto* spec = FindWorkspaceMenuSpec(id);
  if (spec == nullptr) {
    return nullptr;
  }
  for (auto it = spec->items.rbegin(); it != spec->items.rend(); ++it) {
    if (!it->separator) {
      return &*it;
    }
  }
  return nullptr;
}

void TestMenuRegistryTabContextMenusLeadWithWhatTheTabCanDo() {
  const MenuItemSpec* editor_first = FirstActionableItem(MenuId::EditorTabContext);
  Expect(editor_first != nullptr && editor_first->action == ActionId::CloseActiveTab &&
             ResolvedMenuItemLabel(*editor_first) == "Close",
         "an editor tab's menu leads with Close");

  const MenuItemSpec* project_first = FirstActionableItem(MenuId::ProjectTabContext);
  const MenuItemSpec* project_last = LastActionableItem(MenuId::ProjectTabContext);
  Expect(project_first != nullptr && project_first->action == ActionId::ProjectCopyAbsolutePath,
         "project tab context menu should lead with Copy Absolute Path");
  Expect(project_last != nullptr && project_last->action == ActionId::ProjectClose,
         "project tab context menu should trail with Close Project");
}

void TestMenuRegistryEveryMenuIdHasASpec() {
  int checked = 0;
  for (int raw = static_cast<int>(MenuId::None) + 1; raw < static_cast<int>(microide::workspace::kMenuIdCount);
       ++raw) {
    const MenuId id = static_cast<MenuId>(raw);
    Expect(FindWorkspaceMenuSpec(id) != nullptr,
           "every MenuId enumerator must have a MenuSpec in the registry table");
    ++checked;
  }
  Expect(checked == static_cast<int>(WorkspaceMenuSpecs().size()),
         "the enum and the spec table must have the same number of menus -- a spec "
         "listed twice would otherwise hide a missing one");
}

void TestMenuRegistryRemoteMenuHoldsTheRemoteVerbs() {
  const auto* spec = FindWorkspaceMenuSpec(MenuId::Remote);
  Expect(spec != nullptr && spec->label == "Remote", "the Remote menu should exist");
  if (spec == nullptr) {
    return;
  }
  struct Row {
    bool separator;
    ActionId action;
    std::string_view label;
  };
  const Row expected[] = {
      {false, ActionId::RemoteOpenFolder, "Open Folder on Host…"},
      {true, {}, {}},
      {false, ActionId::RemoteShowStatus, "Show Status"},
      {false, ActionId::RemoteShowHostChanges, "Show Changed on Host"},
      {false, ActionId::RemoteFileHistory, "File History…"},
      {false, ActionId::RemoteShowConflicts, "Show Conflicts"},
      {false, ActionId::RemoteShowLog, "Show Host Server Log"},
      {true, {}, {}},
      {false, ActionId::RemoteForwardPort, "Forward a Port…"},
      {false, ActionId::RemoteUnforwardPort, "Stop Forwarding a Port…"},
      {true, {}, {}},
      {false, ActionId::RemoteReconnect, "Reconnect"},
      {false, ActionId::RemoteDisconnect, "Disconnect"},
      {false, ActionId::RemoteStopServer, "Stop Host Server"},
      {true, {}, {}},
      {false, ActionId::RemoteRemoveMirror, "Remove Mirror…"},
  };
  Expect(spec->items.size() == std::size(expected),
         "the Remote menu should hold " + std::to_string(std::size(expected)) + " rows, holds " +
             std::to_string(spec->items.size()));
  for (std::size_t i = 0; i < std::min(spec->items.size(), std::size(expected)); ++i) {
    const MenuItemSpec& item = spec->items[i];
    if (expected[i].separator) {
      Expect(item.separator, "Remote menu row " + std::to_string(i) + " should be a separator");
      continue;
    }
    Expect(!item.separator && item.action == expected[i].action &&
               ResolvedMenuItemLabel(item) == expected[i].label,
           "Remote menu row " + std::to_string(i) + " should be \"" + std::string(expected[i].label) +
               "\", is \"" + std::string(ResolvedMenuItemLabel(item)) + "\"");
    const auto* action = FindWorkspaceActionSpec(item.action);
    Expect(!ResolvedMenuItemLabel(item).starts_with("Remote"),
           "a Remote menu label should not repeat the menu's name");
    Expect(action != nullptr && action->label.starts_with("Remote: "),
           "the palette label keeps the Remote: prefix (typing \"remote\" finds it): " +
               std::string(action != nullptr ? action->label : std::string_view("?")));
  }
  const auto labels = TopLevelLabels();
  const auto git = std::find(labels.begin(), labels.end(), "Git");
  Expect(git != labels.end() && git + 1 != labels.end() && *(git + 1) == "Remote" && git + 2 != labels.end() &&
             *(git + 2) == "Terminal",
         "the Remote menu should sit between Git and Terminal");
}

std::vector<MenuItemSpec> InContext(MenuId id, const microide::workspace::MenuContext& context) {
  std::vector<MenuItemSpec> items;
  const auto* spec = FindWorkspaceMenuSpec(id);
  Expect(spec != nullptr, "the menu should have a spec");
  if (spec != nullptr) {
    microide::workspace::AppendMenuItemsInContext(spec->items, context, items);
  }
  return items;
}

bool Lists(const std::vector<MenuItemSpec>& items, ActionId action) {
  return std::ranges::any_of(items, [&](const MenuItemSpec& item) { return !item.separator && item.action == action; });
}

void ExpectSeparatorsOnlyBetweenRows(const std::vector<MenuItemSpec>& items, std::string_view what) {
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (!items[i].separator) {
      continue;
    }
    Expect(i > 0 && i + 1 < items.size() && !items[i - 1].separator,
           std::string(what) + ": a separator sits between two groups, never at an end or doubled");
  }
}

void TestMenuRegistryContextHidesWhatCannotApply() {
  using microide::project::GitAvailability;
  using microide::workspace::MenuContext;
  const MenuContext local{.debugger_enabled = true, .git = GitAvailability::Repository};
  const auto local_remote = InContext(MenuId::Remote, local);
  Expect(Lists(local_remote, ActionId::RemoteOpenFolder) && Lists(local_remote, ActionId::RemoteRemoveMirror),
         "a local project can open a folder on a host and remove a mirror");
  for (const ActionId hidden : {ActionId::RemoteShowStatus, ActionId::RemoteForwardPort, ActionId::RemoteReconnect,
                                ActionId::RemoteDisconnect, ActionId::RemoteShowLog}) {
    Expect(!Lists(local_remote, hidden), "a local project never lists a host's verbs");
  }
  ExpectSeparatorsOnlyBetweenRows(local_remote, "the Remote menu of a local project");
  Expect(!Lists(InContext(MenuId::Terminal, local), ActionId::RemoteOpenLocalTerminal),
         "a local project's terminal is already local");

  const MenuContext connected{.remote_project = true, .host_connected = true, .git = GitAvailability::Repository};
  const auto connected_remote = InContext(MenuId::Remote, connected);
  for (const ActionId shown : {ActionId::RemoteShowStatus, ActionId::RemoteForwardPort, ActionId::RemoteDisconnect,
                               ActionId::RemoteStopServer}) {
    Expect(Lists(connected_remote, shown), "a connected remote project lists its host's verbs");
  }
  Expect(!Lists(connected_remote, ActionId::RemoteReconnect), "a connected host has nothing to reconnect");
  ExpectSeparatorsOnlyBetweenRows(connected_remote, "the Remote menu of a connected project");
  MenuContext dropped = connected;
  dropped.host_connected = false;
  const auto dropped_remote = InContext(MenuId::Remote, dropped);
  Expect(Lists(dropped_remote, ActionId::RemoteReconnect) && !Lists(dropped_remote, ActionId::RemoteDisconnect),
         "a dropped host offers Reconnect, not Disconnect");

  const auto idle = InContext(MenuId::Debug, local);
  Expect(Lists(idle, ActionId::StartDebugging) && !Lists(idle, ActionId::DebugStepOver) &&
             !Lists(idle, ActionId::StopDebugging),
         "with no session the Debug menu starts one and lists no stepping");
  MenuContext paused = local;
  paused.debug_session = true;
  const auto stepping = InContext(MenuId::Debug, paused);
  Expect(Lists(stepping, ActionId::DebugStepOver) && Lists(stepping, ActionId::StopDebugging),
         "a paused session lists stepping and Stop");
  ExpectSeparatorsOnlyBetweenRows(idle, "the Debug menu with no session");
  MenuContext off = local;
  off.debugger_enabled = false;
  const auto disabled = InContext(MenuId::Debug, off);
  Expect(Lists(disabled, ActionId::DebugToggleEnabled) && !Lists(disabled, ActionId::StartDebugging),
         "with the debugger off the Debug menu offers only to turn it on");

  Expect(Lists(InContext(MenuId::Git, local), ActionId::GitPush), "a repository lists Push");
  MenuContext plain = local;
  plain.git = GitAvailability::NotARepository;
  const auto plain_git = InContext(MenuId::Git, plain);
  Expect(!Lists(plain_git, ActionId::GitPush) && !Lists(plain_git, ActionId::GitSwitchBranch),
         "a folder that is not a repository lists no repository verbs");
  ExpectSeparatorsOnlyBetweenRows(plain_git, "the Git menu outside a repository");
  MenuContext probing = local;
  probing.git = GitAvailability::Unknown;
  Expect(Lists(InContext(MenuId::Git, probing), ActionId::GitPush),
         "before the probe answers the menu does not guess that a repository is missing");
}

std::vector<ActionId> Rows(const std::vector<MenuItemSpec>& items) {
  std::vector<ActionId> rows;
  for (const MenuItemSpec& item : items) {
    if (!item.separator) {
      rows.push_back(item.action);
    }
  }
  return rows;
}

void TestMenuRegistryDebugMenuFollowsTheSwitchAndTheSession() {
  using microide::workspace::MenuContext;
  const auto off = InContext(MenuId::Debug, MenuContext{});
  Expect(Rows(off) == std::vector<ActionId>{ActionId::DebugToggleEnabled} && off.size() == 1,
         "with the debugger off the Debug menu is Enable Debugger alone");

  const auto idle = InContext(MenuId::Debug, MenuContext{.debugger_enabled = true});
  Expect(Rows(idle) == std::vector<ActionId>{ActionId::DebugToggleEnabled, ActionId::StartDebugging,
                                             ActionId::PickLaunchConfig, ActionId::BreakpointToggle,
                                             ActionId::BreakpointFunctionAdd, ActionId::DebugPaneToggle},
         "with no session the Debug menu starts one, sets breakpoints and shows the pane");
  ExpectSeparatorsOnlyBetweenRows(idle, "the Debug menu with no session");

  const auto session = Rows(InContext(MenuId::Debug, MenuContext{.debugger_enabled = true, .debug_session = true}));
  constexpr std::array kToolbarOrder = {ActionId::DebugStartOrContinue, ActionId::DebugPause, ActionId::DebugStepOver,
                                        ActionId::DebugStepIn,          ActionId::DebugStepOut, ActionId::DebugReverseContinue,
                                        ActionId::DebugStepBack,        ActionId::DebugRestart, ActionId::StopDebugging};
  const auto first = std::ranges::find(session, kToolbarOrder.front());
  Expect(first != session.end() && static_cast<std::size_t>(session.end() - first) >= kToolbarOrder.size() &&
             std::equal(kToolbarOrder.begin(), kToolbarOrder.end(), first),
         "a session lists the step commands in the order of the debug pane toolbar");
}

void TestMenuRegistryContextMenusShowWhatTheTargetCanDo() {
  using microide::workspace::MenuContext;
  const auto editor = Rows(InContext(MenuId::EditorContext, MenuContext{}));
  Expect(editor == std::vector<ActionId>{ActionId::GoToDefinition, ActionId::FindReferences, ActionId::RenameSymbol,
                                         ActionId::CodeActions, ActionId::CutSelection, ActionId::CopySelection,
                                         ActionId::PasteClipboard, ActionId::CopyReference,
                                         ActionId::TerminalInsertReference, ActionId::CopySelectionWithContext,
                                         ActionId::FormatDocument},
         "the editor menu leads with the language actions, then the clipboard, then references, then Format");

  std::vector<MenuItemSpec> local_folder;
  microide::workspace::AppendMenuItemsInContext(WorkspaceTreeContextMenuItems(TreeContextTargetKind::Directory),
                                                MenuContext{}, local_folder);
  std::vector<MenuItemSpec> remote_folder;
  microide::workspace::AppendMenuItemsInContext(WorkspaceTreeContextMenuItems(TreeContextTargetKind::Directory),
                                                MenuContext{.remote_project = true}, remote_folder);
  for (const ActionId offered : {ActionId::CreateFile, ActionId::CreateDirectory, ActionId::FindInFolder,
                                 ActionId::OpenTerminalHere, ActionId::RenamePath, ActionId::DeletePath,
                                 ActionId::CopyAbsolutePath, ActionId::CopyRelativePath}) {
    Expect(Lists(local_folder, offered) && Lists(remote_folder, offered), "a folder's menu offers its verbs anywhere");
  }
  Expect(Lists(local_folder, ActionId::RevealInFileManager) && !Lists(remote_folder, ActionId::RevealInFileManager),
         "Reveal in File Manager only where the files are on this machine");

  const auto lone_tab = Rows(InContext(MenuId::EditorTabContext, MenuContext{}));
  Expect(!lone_tab.empty() && lone_tab.front() == ActionId::CloseActiveTab, "a tab's menu leads with Close");
  Expect(std::ranges::find(lone_tab, ActionId::CompareWithSelected) == lone_tab.end() &&
             std::ranges::find(lone_tab, ActionId::CloseTabsToLeft) == lone_tab.end() &&
             std::ranges::find(lone_tab, ActionId::CloseTabsToRight) == lone_tab.end(),
         "with nothing selected for compare and no neighbours, those rows are not offered");
  const auto middle_tab = Rows(InContext(
      MenuId::EditorTabContext,
      MenuContext{.compare_selection = true, .tabs_to_the_left = true, .tabs_to_the_right = true}));
  Expect(std::ranges::find(middle_tab, ActionId::CompareWithSelected) != middle_tab.end() &&
             std::ranges::find(middle_tab, ActionId::CloseTabsToLeft) != middle_tab.end() &&
             std::ranges::find(middle_tab, ActionId::CloseTabsToRight) != middle_tab.end(),
         "once a file is selected and neighbours exist, they are");
}

void TestMenuRegistryParseMenuIdNamesEveryBarMenu() {
  using microide::workspace::IsMenuBarTopLevelMenu;
  using microide::workspace::ParseMenuId;
  for (const auto& spec : WorkspaceMenuSpecs()) {
    std::string lower(spec.label);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const MenuId parsed = ParseMenuId(lower);
    if (IsMenuBarTopLevelMenu(spec.id)) {
      Expect(parsed == spec.id, "\"" + lower + "\" should name the " + std::string(spec.label) + " menu");
    } else {
      Expect(parsed == MenuId::None || IsMenuBarTopLevelMenu(parsed),
             "\"" + lower + "\" should not name a context menu");
    }
  }
  Expect(ParseMenuId("remote") == MenuId::Remote, "\"remote\" should name the Remote menu");
  Expect(ParseMenuId("tools") == MenuId::None, "an unknown name should name nothing");
  Expect(ParseMenuId("") == MenuId::None, "an empty name should name nothing");
}

}

void RegisterWorkspaceMenuRegistryTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceMenuRegistry/EveryMenuIdHasASpec",
          TestMenuRegistryEveryMenuIdHasASpec);
  AddTest(tests, "WorkspaceMenuRegistry/TopLevelSnapshot",
          TestMenuRegistryTopLevelSnapshot);
  AddTest(tests, "WorkspaceMenuRegistry/ExpandedMenusExposeExpectedEntries",
          TestMenuRegistryExpandedMenusExposeExpectedEntries);
  AddTest(tests, "WorkspaceMenuRegistry/DebugMenuLeadsWithEnableToggle",
          TestMenuRegistryDebugMenuLeadsWithEnableToggle);
  AddTest(tests, "WorkspaceMenuRegistry/EveryItemIsWired",
          TestMenuRegistryEveryItemIsWired);
  AddTest(tests, "WorkspaceMenuRegistry/SplitItemsPresentInTabAndTreeMenus",
          TestMenuRegistrySplitItemsPresentInTabAndTreeMenus);
  AddTest(tests, "WorkspaceMenuRegistry/EditorTabContextExposesRevealInFileTree",
          TestMenuRegistryEditorTabContextExposesRevealInFileTree);
  AddTest(tests, "WorkspaceMenuRegistry/ProjectTabContextExposesCopyAbsolutePathNotTreeRoot",
          TestMenuRegistryProjectTabContextExposesCopyAbsolutePathNotTreeRoot);
  AddTest(tests, "WorkspaceMenuRegistry/TabContextMenusLeadWithWhatTheTabCanDo",
          TestMenuRegistryTabContextMenusLeadWithWhatTheTabCanDo);
  AddTest(tests, "WorkspaceMenuRegistry/RemoteMenuHoldsTheRemoteVerbs", TestMenuRegistryRemoteMenuHoldsTheRemoteVerbs);
  AddTest(tests, "WorkspaceMenuRegistry/ParseMenuIdNamesEveryBarMenu", TestMenuRegistryParseMenuIdNamesEveryBarMenu);
  AddTest(tests, "WorkspaceMenuRegistry/ContextHidesWhatCannotApply", TestMenuRegistryContextHidesWhatCannotApply);
  AddTest(tests, "WorkspaceMenuRegistry/ContextMenusShowWhatTheTargetCanDo",
          TestMenuRegistryContextMenusShowWhatTheTargetCanDo);
  AddTest(tests, "WorkspaceMenuRegistry/DebugMenuFollowsTheSwitchAndTheSession",
          TestMenuRegistryDebugMenuFollowsTheSwitchAndTheSession);
}

}
