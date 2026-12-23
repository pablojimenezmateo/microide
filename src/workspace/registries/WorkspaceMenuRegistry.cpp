#include "workspace/registries/WorkspaceMenuRegistry.h"

#include <algorithm>
#include <array>

#include "plugin/PluginHost.h"

namespace microide::workspace {

namespace {

MenuItemSpec MenuItem(ActionId action,
                      std::string_view label = {},
                      std::string_view accelerator = {},
                      std::array<std::string_view, 2> args = {},
                      std::size_t arg_count = 0,
                      bool checkable = false,
                      MenuId submenu = MenuId::None) {
  return MenuItemSpec{action, label, accelerator, args, arg_count, false, checkable, submenu, {}};
}

MenuItemSpec MenuSeparator() {
  return MenuItemSpec{
      ActionId::Colorscheme, {}, {}, {}, 0, true, false, MenuId::None, {}};
}

}

bool MenuItemInContext(const MenuItemSpec& item, const MenuContext& context) {
  if (item.separator) {
    return true;
  }
  switch (item.action) {
    case ActionId::DebugToggleEnabled:
    case ActionId::RemoteOpenFolder:
    case ActionId::RemoteRemoveMirror:
      return true;
    case ActionId::StopDebugging:
    case ActionId::DebugStopAllSessions:
    case ActionId::DebugStartOrContinue:
    case ActionId::DebugStepOver:
    case ActionId::DebugStepIn:
    case ActionId::DebugStepOut:
    case ActionId::DebugPause:
    case ActionId::DebugReverseContinue:
    case ActionId::DebugStepBack:
    case ActionId::DebugRestart:
    case ActionId::DebugConsoleRepl:
    case ActionId::DebugAddToWatch:
    case ActionId::DebugCopyValue:
    case ActionId::DebugPaneShowCallStack:
    case ActionId::DebugPaneShowVariables:
    case ActionId::DebugPaneShowWatch:
    case ActionId::DebugPaneShowBreakpoints:
    case ActionId::DebugShowOutput:
      return context.debugger_enabled && context.debug_session;
    case ActionId::StartDebugging:
    case ActionId::PickLaunchConfig:
    case ActionId::BreakpointToggle:
    case ActionId::BreakpointFunctionAdd:
    case ActionId::DebugPaneToggle:
    case ActionId::DebugBreakpointToggleEnabled:
    case ActionId::DebugBreakpointRemove:
    case ActionId::DebugBreakpointEditCondition:
    case ActionId::DebugBreakpointEditHitCondition:
    case ActionId::DebugBreakpointEditLogMessage:
    case ActionId::DebugBreakpointClearCondition:
      return context.debugger_enabled;
    case ActionId::RevealInFileManager:
      return !context.remote_project;
    case ActionId::CompareWithSelected:
      return context.compare_selection;
    case ActionId::CloseTabsToLeft:
      return context.tabs_to_the_left;
    case ActionId::CloseTabsToRight:
      return context.tabs_to_the_right;
    case ActionId::RemoteReconnect:
      return context.remote_project && !context.host_connected;
    case ActionId::RemoteDisconnect:
    case ActionId::RemoteStopServer:
    case ActionId::RemoteRestartServer:
    case ActionId::RemoteForwardPort:
    case ActionId::RemoteUnforwardPort:
      return context.remote_project && context.host_connected;
    case ActionId::RemoteShowStatus:
    case ActionId::RemoteShowHostChanges:
    case ActionId::RemoteFileHistory:
    case ActionId::RemoteShowConflicts:
    case ActionId::RemoteShowLog:
    case ActionId::RemoteOpenLocalTerminal:
      return context.remote_project;
    case ActionId::GitRefresh:
    case ActionId::GitSwitchBranch:
    case ActionId::GitWorktrees:
    case ActionId::GitCommits:
    case ActionId::GitSync:
    case ActionId::GitFetch:
    case ActionId::GitPull:
    case ActionId::GitPush:
    case ActionId::GitPublishBranch:
    case ActionId::GitAddRemote:
    case ActionId::GitStash:
    case ActionId::GitStashPop:
    case ActionId::CompareHead:
    case ActionId::GitStageSelectedRanges:
    case ActionId::GitUnstageSelectedRanges:
    case ActionId::GitRevertSelectedRanges:
    case ActionId::CopyBranchReviewNotes:
    case ActionId::TerminalInsertBranchReviewNotes:
      return context.git != project::GitAvailability::NotARepository;
    case ActionId::GitInit:
      return context.git == project::GitAvailability::NotARepository;
    default:
      return true;
  }
}

void AppendMenuItemsInContext(std::span<const MenuItemSpec> items, const MenuContext& context,
                              std::vector<MenuItemSpec>& out) {
  const std::size_t first = out.size();
  for (const MenuItemSpec& item : items) {
    if (!MenuItemInContext(item, context)) {
      continue;
    }
    if (item.separator && (out.size() == first || out.back().separator)) {
      continue;
    }
    out.push_back(item);
  }
  if (out.size() > first && out.back().separator) {
    out.pop_back();
  }
}

bool IsLspDrivenMenuAction(ActionId id) {
  return id == ActionId::GoToDefinition || id == ActionId::GoToTypeDefinition ||
         id == ActionId::GoToImplementation || id == ActionId::GoToDeclaration ||
         id == ActionId::FindReferences || id == ActionId::CallHierarchy ||
         id == ActionId::RenameSymbol || id == ActionId::FormatDocument;
}

std::string_view LspMenuActionFeatureId(ActionId id) {
  switch (id) {
    case ActionId::GoToDefinition:
      return "lsp.goto_definition.enabled";
    case ActionId::GoToTypeDefinition:
    case ActionId::GoToImplementation:
    case ActionId::GoToDeclaration:
      return "lsp.navigation.enabled";
    case ActionId::FindReferences:
      return "lsp.find_references.enabled";
    case ActionId::CallHierarchy:
      return "lsp.call_hierarchy.enabled";
    case ActionId::RenameSymbol:
      return "lsp.rename.enabled";
    case ActionId::FormatDocument:
      return "lsp.formatting.enabled";
    case ActionId::CodeActions:
      return "lsp.code_actions.enabled";
    case ActionId::Completion:
      return "lsp.completion.enabled";
    default:
      return {};
  }
}

std::string_view LspMenuActionDisabledReason(ActionId id,
                                             bool served_by_plugin,
                                             const LspClient::ReadinessSnapshot& snapshot) {
  if (!IsLspDrivenMenuAction(id) || served_by_plugin) {
    return {};
  }
  switch (snapshot.state) {
    case LspClient::ReadinessSnapshot::State::Idle:
      return "the language server has not started";
    case LspClient::ReadinessSnapshot::State::Starting:
      return "the language server is starting";
    case LspClient::ReadinessSnapshot::State::Indexing:
      return "the language server is indexing";
    case LspClient::ReadinessSnapshot::State::Failed:
      return "the language server failed to start";
    case LspClient::ReadinessSnapshot::State::Ready:
      return {};
  }
  return {};
}

std::span<const MenuSpec> WorkspaceMenuSpecs() {
  static const auto kFileItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::Tab, {}, "Ctrl+N"),
      MenuItem(ActionId::Open, {}, "Ctrl+O"),
      MenuItem(ActionId::ProjectOpen, {}, "Ctrl+K Ctrl+O"),
      MenuItem(ActionId::QuickNote, {}, "Ctrl+Shift+B"),
      MenuSeparator(),
      MenuItem(ActionId::Save),
      MenuItem(ActionId::SaveAs, {}, "Ctrl+Shift+S"),
      MenuItem(ActionId::SaveAll, {}, "Ctrl+K S"),
      MenuItem(ActionId::CloseActiveTab),
      MenuItem(ActionId::CloseAllTabs),
      MenuItem(ActionId::ReopenClosedEditor, {}, "Ctrl+Shift+T"),
      MenuItem(ActionId::Reopen),
      MenuItem(ActionId::RevertFile),
      MenuSeparator(),
      MenuItem(ActionId::ProjectClose),
      MenuSeparator(),
      MenuItem(ActionId::Quit, {}, "Ctrl+Q"),
  });
  static const auto kEditItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::Undo),
      MenuItem(ActionId::Redo),
      MenuSeparator(),
      MenuItem(ActionId::CutSelection),
      MenuItem(ActionId::CopySelection),
      MenuItem(ActionId::CopySelectionWithContext),
      MenuItem(ActionId::PasteClipboard),
      MenuItem(ActionId::SelectAll),
      MenuItem(ActionId::ExpandSelection, {}, "Shift+Alt+Right"),
      MenuItem(ActionId::ShrinkSelection, {}, "Shift+Alt+Left"),
      MenuSeparator(),
      MenuItem(ActionId::AddCursorAtNextMatch, {}, "Ctrl+D"),
      MenuItem(ActionId::AddCursorAtAllMatches, {}, "Ctrl+Shift+L"),
      MenuSeparator(),
      MenuItem(ActionId::ToggleLineComment, {}, "Ctrl+/"),
      MenuItem(ActionId::ToggleBlockComment, {}, "Shift+Alt+A"),
      MenuItem(ActionId::ToggleTask, {}, "Alt+X"),
      MenuItem(ActionId::JumpToMatchingBracket, {}, "Ctrl+Shift+\\"),
      MenuSeparator(),
      MenuItem(ActionId::MoveLineUp, {}, "Alt+Up"),
      MenuItem(ActionId::MoveLineDown, {}, "Alt+Down"),
      MenuItem(ActionId::DuplicateLine, {}, "Shift+Alt+Down"),
      MenuItem(ActionId::CopyLineUp, {}, "Shift+Alt+Up"),
      MenuItem(ActionId::InsertLineBelow, {}, "Ctrl+Enter"),
      MenuItem(ActionId::InsertLineAbove, {}, "Ctrl+Shift+Enter"),
      MenuItem(ActionId::DeleteLine, {}, "Ctrl+Shift+K"),
      MenuItem(ActionId::IndentLines, {}, "Tab"),
      MenuItem(ActionId::OutdentLines, {}, "Shift+Tab"),
      MenuSeparator(),
      MenuItem(ActionId::SortLinesAscending),
      MenuItem(ActionId::SortLinesDescending),
      MenuSeparator(),
      MenuItem(ActionId::Fold, {}, "Ctrl+Shift+["),
      MenuItem(ActionId::Unfold, {}, "Ctrl+Shift+]"),
      MenuItem(ActionId::ToggleFoldAtCursor),
      MenuItem(ActionId::FoldAll, {}, "Ctrl+K Ctrl+0"),
      MenuItem(ActionId::UnfoldAll, {}, "Ctrl+K Ctrl+J"),
      MenuSeparator(),
      MenuItem(ActionId::Completion),
      MenuItem(ActionId::InsertSnippet),
      MenuItem(ActionId::CodeActions),
  });
  static const auto kEditorContextItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::GoToDefinition),
      MenuItem(ActionId::FindReferences),
      MenuItem(ActionId::RenameSymbol),
      MenuItem(ActionId::CodeActions),
      MenuSeparator(),
      MenuItem(ActionId::CutSelection),
      MenuItem(ActionId::CopySelection),
      MenuItem(ActionId::PasteClipboard),
      MenuSeparator(),
      MenuItem(ActionId::CopyReference),
      MenuItem(ActionId::TerminalInsertReference, "Send Reference to Terminal"),
      MenuItem(ActionId::CopySelectionWithContext),
      MenuSeparator(),
      MenuItem(ActionId::FormatDocument),
  });
  static const auto kDiffContextItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::AddReviewComment, "Add Review Comment", "Ctrl+K C"),
      MenuSeparator(),
      MenuItem(ActionId::CutSelection),
      MenuItem(ActionId::CopySelection),
      MenuItem(ActionId::PasteClipboard),
  });
  static const auto kViewItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::SidebarToggle, "Sidebar", {}, {}, 0, true),
      MenuItem(ActionId::PanelToggle, "Panel", "Ctrl+J", {}, 0, true),
      MenuItem(ActionId::PanelToggleMaximized, {}, "Ctrl+Shift+J"),
      MenuSeparator(),
      MenuItem(ActionId::SidebarShow, "Files", "Ctrl+Shift+E", std::array<std::string_view, 2>{"tree", {}}, 1, true),
      MenuItem(ActionId::SidebarShow, "Search", {}, std::array<std::string_view, 2>{"search", {}}, 1, true),
      MenuItem(ActionId::SidebarShow, "Changes", "Ctrl+Shift+G", std::array<std::string_view, 2>{"git", {}}, 1, true),
      MenuItem(ActionId::SidebarShow, "Outline", "Ctrl+Alt+O", std::array<std::string_view, 2>{"outline", {}}, 1,
               true),
      MenuItem(ActionId::SidebarShow, "Problems", "Ctrl+Shift+M", std::array<std::string_view, 2>{"problems", {}}, 1,
               true),
      MenuItem(ActionId::SidebarShow, "Tests", {}, std::array<std::string_view, 2>{"tests", {}}, 1, true),
      MenuItem(ActionId::SidebarShow, "Notes", "Ctrl+Alt+N", std::array<std::string_view, 2>{"notes", {}}, 1, true),
      MenuSeparator(),
      MenuItem(ActionId::Wrap, {}, "Alt+Z", {}, 0, true),
      MenuItem(ActionId::ToggleMarkdownView, "Reading View", "Ctrl+K V", {}, 0, true),
      MenuSeparator(),
      MenuItem(ActionId::UiScale, "Zoom In", "Ctrl+=", std::array<std::string_view, 2>{"up", {}},
               1),
      MenuItem(ActionId::UiScale, "Zoom Out", "Ctrl+-",
               std::array<std::string_view, 2>{"down", {}}, 1),
      MenuItem(ActionId::UiScale, "Reset Zoom", "Ctrl+0",
               std::array<std::string_view, 2>{"reset", {}}, 1),
      MenuSeparator(),
      MenuItem(ActionId::Colorscheme),
      MenuItem(ActionId::ToggleColorTheme),
      MenuItem(ActionId::ToggleFullscreen, "Full Screen", {}, {}, 0, true),
  });
  static const auto kGoItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::NavigateBack, {}, "Alt+Left"),
      MenuItem(ActionId::NavigateForward, {}, "Alt+Right"),
      MenuSeparator(),
      MenuItem(ActionId::OpenCommandPalette, {}, "Ctrl+Shift+P"),
      MenuSeparator(),
      MenuItem(ActionId::Search, {}, "Ctrl+F"),
      MenuItem(ActionId::ReplaceInBuffer, {}, "Ctrl+H"),
      MenuSeparator(),
      MenuItem(ActionId::Files),
      MenuItem(ActionId::ProjectSearch),
      MenuSeparator(),
      MenuItem(ActionId::Goto),
      MenuItem(ActionId::Jump),
      MenuItem(ActionId::GoToSymbolInEditor),
      MenuSeparator(),
      MenuItem(ActionId::GoToDefinition),
      MenuItem(ActionId::GoToTypeDefinition),
      MenuItem(ActionId::GoToImplementation),
      MenuItem(ActionId::GoToDeclaration),
      MenuItem(ActionId::FindReferences),
      MenuItem(ActionId::CallHierarchy),
      MenuSeparator(),
      MenuItem(ActionId::GoToNextProblemInFiles, {}, "F8"),
      MenuItem(ActionId::GoToPreviousProblemInFiles, {}, "Shift+F8"),
      MenuItem(ActionId::GoToNextDiagnostic, {}, "Alt+F8"),
      MenuItem(ActionId::GoToPreviousDiagnostic, {}, "Shift+Alt+F8"),
  });
  static const auto kGitItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::GitInit, "Initialize Repository"),
      MenuItem(ActionId::GitRefresh, "Refresh"),
      MenuSeparator(),
      MenuItem(ActionId::GitSwitchBranch, "Switch Branch…"),
      MenuItem(ActionId::GitWorktrees, "Switch Worktree…"),
      MenuSeparator(),
      MenuItem(ActionId::ReviewBranch, "Review Branch"),
      MenuItem(ActionId::GitCommits, "Review Commit…"),
      MenuItem(ActionId::ReviewCheckpoint, "Review Changes Since Checkpoint"),
      MenuItem(ActionId::ReviewCheckpointMark, "Mark Review Checkpoint"),
      MenuItem(ActionId::CopyBranchReviewNotes, "Copy Review Comments"),
      MenuItem(ActionId::TerminalInsertBranchReviewNotes, "Send Review Comments to Terminal"),
      MenuSeparator(),
      MenuItem(ActionId::GitSync, "Sync"),
      MenuItem(ActionId::GitFetch, "Fetch"),
      MenuItem(ActionId::GitPull, "Pull"),
      MenuItem(ActionId::GitPush, "Push"),
      MenuItem(ActionId::GitPublishBranch, "Publish Branch"),
      MenuItem(ActionId::GitAddRemote, "Add Remote…"),
      MenuSeparator(),
      MenuItem(ActionId::GitStash, "Stash Changes"),
      MenuItem(ActionId::GitStashPop, "Pop Stash"),
      MenuSeparator(),
      MenuItem(ActionId::CompareHead),
      MenuItem(ActionId::GitStageSelectedRanges, "Stage Selected Ranges", "Ctrl+K Ctrl+Alt+S"),
      MenuItem(ActionId::GitUnstageSelectedRanges, "Unstage Selected Ranges", "Ctrl+K Ctrl+N"),
      MenuItem(ActionId::GitRevertSelectedRanges, "Revert Selected Ranges", "Ctrl+K Ctrl+R"),
      MenuSeparator(),
      MenuItem(ActionId::CompareNextReviewFile, "Next File in Review", "Shift+Alt+]"),
      MenuItem(ActionId::ComparePreviousReviewFile, "Previous File in Review", "Shift+Alt+["),
      MenuItem(ActionId::CompareNextChange, "Next Change", "Alt+]"),
      MenuItem(ActionId::ComparePreviousChange, "Previous Change", "Alt+["),
      MenuItem(ActionId::CompareToggleIgnoreWhitespace, "Diff: Ignore Whitespace"),
      MenuItem(ActionId::CompareToggleShowWhitespace, "Diff: Show Whitespace"),
      MenuItem(ActionId::CompareCopyHunkPatch, "Copy Change as Patch"),
      MenuItem(ActionId::CompareCopyFilePatch, "Copy File as Patch"),
      MenuItem(ActionId::MergeCopyIncoming, "Copy Remote Side"),
      MenuItem(ActionId::MergeCopyCurrent, "Copy Local Side"),
      MenuItem(ActionId::MergeResetConflict, "Reset Conflict"),
  });
  static const auto kRemoteItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::RemoteOpenFolder, "Open Folder on Host…"),
      MenuSeparator(),
      MenuItem(ActionId::RemoteShowStatus, "Show Status"),
      MenuItem(ActionId::RemoteShowHostChanges, "Show Changed on Host"),
      MenuItem(ActionId::RemoteFileHistory, "File History…"),
      MenuItem(ActionId::RemoteShowConflicts, "Show Conflicts"),
      MenuItem(ActionId::RemoteShowLog, "Show Host Server Log"),
      MenuSeparator(),
      MenuItem(ActionId::RemoteForwardPort, "Forward a Port…"),
      MenuItem(ActionId::RemoteUnforwardPort, "Stop Forwarding a Port…"),
      MenuSeparator(),
      MenuItem(ActionId::RemoteReconnect, "Reconnect"),
      MenuItem(ActionId::RemoteDisconnect, "Disconnect"),
      MenuItem(ActionId::RemoteStopServer, "Stop Host Server"),
      MenuSeparator(),
      MenuItem(ActionId::RemoteRemoveMirror, "Remove Mirror…"),
  });
  static const auto kTerminalItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::Term, {}, "Ctrl+Shift+`"),
      MenuItem(ActionId::RemoteOpenLocalTerminal, "New Local Terminal"),
      MenuItem(ActionId::TerminalSplit, {}, "Ctrl+Shift+\\"),
      MenuItem(ActionId::TerminalRelaunch),
      MenuSeparator(),
      MenuItem(ActionId::TerminalFocusPaneLeft, {}, "Ctrl+Shift+Left"),
      MenuItem(ActionId::TerminalFocusPaneRight, {}, "Ctrl+Shift+Right"),
      MenuItem(ActionId::TerminalPrev, {}, "Ctrl+PageUp"),
      MenuItem(ActionId::TerminalNext, {}, "Ctrl+PageDown"),
      MenuItem(ActionId::TerminalNextAlert, {}, "Ctrl+Shift+N"),
      MenuSeparator(),
      MenuItem(ActionId::TerminalToggle, {}, "Ctrl+`"),
      MenuItem(ActionId::PanelToggleMaximized, {}, "Ctrl+Shift+J"),
      MenuSeparator(),
      MenuItem(ActionId::CopyLastTerminalCommand),
      MenuItem(ActionId::TermClose),
  });
  static const auto kDebugItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::DebugToggleEnabled),
      MenuSeparator(),
      MenuItem(ActionId::StartDebugging),
      MenuItem(ActionId::PickLaunchConfig),
      MenuSeparator(),
      MenuItem(ActionId::DebugStartOrContinue, "Continue", "F5"),
      MenuItem(ActionId::DebugPause),
      MenuItem(ActionId::DebugStepOver, {}, "F10"),
      MenuItem(ActionId::DebugStepIn, {}, "F11"),
      MenuItem(ActionId::DebugStepOut, {}, "Shift+F11"),
      MenuItem(ActionId::DebugReverseContinue),
      MenuItem(ActionId::DebugStepBack),
      MenuItem(ActionId::DebugRestart, "Restart", "Ctrl+Shift+F5"),
      MenuItem(ActionId::StopDebugging),
      MenuItem(ActionId::DebugStopAllSessions, "Stop All Sessions"),
      MenuItem(ActionId::DebugConsoleRepl),
      MenuSeparator(),
      MenuItem(ActionId::BreakpointToggle),
      MenuItem(ActionId::BreakpointFunctionAdd),
      MenuSeparator(),
      MenuItem(ActionId::DebugPaneToggle, "Debug Pane", "Ctrl+Shift+D", {}, 0, true),
      MenuItem(ActionId::DebugPaneShowCallStack, "Call Stack", "Ctrl+Shift+1"),
      MenuItem(ActionId::DebugPaneShowVariables, "Variables", "Ctrl+Shift+2"),
      MenuItem(ActionId::DebugPaneShowWatch, "Watch", "Ctrl+Shift+3"),
      MenuItem(ActionId::DebugPaneShowBreakpoints, "Breakpoints", "Ctrl+Shift+4"),
      MenuItem(ActionId::DebugShowOutput, "Show Output", "Ctrl+Shift+5"),
  });
  static const auto kHelpItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::OpenSettings, {}, "Ctrl+,"),
      MenuItem(ActionId::PluginsReload),
      MenuSeparator(),
      MenuItem(ActionId::OpenKeyboardShortcuts),
      MenuItem(ActionId::OpenHelpAbout),
  });
  static const auto kTerminalContextItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::CopySelection),
      MenuItem(ActionId::PasteClipboard),
      MenuItem(ActionId::TerminalSelectAll, "Select All", "Ctrl+Shift+A"),
      MenuSeparator(),
      MenuItem(ActionId::TerminalSplit, {}, "Ctrl+Shift+\\"),
      MenuItem(ActionId::TerminalRelaunch),
      MenuItem(ActionId::PanelToggleMaximized, {}, "Ctrl+Shift+J"),
  });
  static const auto kEditorTabContextItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::CloseActiveTab, "Close"),
      MenuItem(ActionId::CloseOtherTabs),
      MenuItem(ActionId::CloseTabsToRight),
      MenuItem(ActionId::CloseTabsToLeft),
      MenuItem(ActionId::CloseAllTabs),
      MenuSeparator(),
      MenuItem(ActionId::CopyRelativePath),
      MenuItem(ActionId::CopyAbsolutePath),
      MenuItem(ActionId::RevealInFileTree),
      MenuSeparator(),
      MenuItem(ActionId::SelectForCompare),
      MenuItem(ActionId::CompareWithSelected),
      MenuItem(ActionId::CompareWithClipboard),
      MenuSeparator(),
      MenuItem(ActionId::SplitEditorRight, "Split Right", "Ctrl+\\"),
      MenuItem(ActionId::SplitEditorDown, "Split Down"),
  });
  static const auto kTerminalTabContextItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::TerminalSplit, {}, "Ctrl+Shift+\\"),
      MenuItem(ActionId::TerminalRelaunch),
      MenuItem(ActionId::CopyLastTerminalCommand),
      MenuSeparator(),
      MenuItem(ActionId::TermClose),
  });
  static const auto kProjectTabContextItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::ProjectCopyAbsolutePath),
      MenuSeparator(),
      MenuItem(ActionId::ProjectClose),
  });
  static const auto kMenus = std::to_array<MenuSpec>({
      MenuSpec{MenuId::File, "File", kFileItems},
      MenuSpec{MenuId::Edit, "Edit", kEditItems},
      MenuSpec{MenuId::View, "View", kViewItems},
      MenuSpec{MenuId::Go, "Go", kGoItems},
      MenuSpec{MenuId::Git, "Git", kGitItems},
      MenuSpec{MenuId::Remote, "Remote", kRemoteItems},
      MenuSpec{MenuId::SidebarMode, "Sidebar Mode", {}},
      MenuSpec{MenuId::PanelHeaderOverflow, "More Actions", {}},
      MenuSpec{MenuId::TabHeaderOverflow, "More Actions", {}},
      MenuSpec{MenuId::GitOutgoingBase, "Outgoing Base", {}},
      MenuSpec{MenuId::SettingChoice, "Values", {}},
      MenuSpec{MenuId::Terminal, "Terminal", kTerminalItems},
      MenuSpec{MenuId::Debug, "Debug", kDebugItems},
      MenuSpec{MenuId::Help, "Help", kHelpItems},
      MenuSpec{MenuId::EditorContext, "Editor", kEditorContextItems},
      MenuSpec{MenuId::DiffContext, "Diff", kDiffContextItems},
      MenuSpec{MenuId::EditorTabContext, "Tabs", kEditorTabContextItems},
      MenuSpec{MenuId::TerminalContext, "Terminal", kTerminalContextItems},
      MenuSpec{MenuId::TerminalTabContext, "Terminal", kTerminalTabContextItems},
      MenuSpec{MenuId::ProjectTabContext, "Project", kProjectTabContextItems},
      MenuSpec{MenuId::ProjectTabOverflow, "Hidden Projects", {}},
      MenuSpec{MenuId::EditorTabOverflow, "Hidden Tabs", {}},
      MenuSpec{MenuId::PanelTabOverflow, "Hidden Tabs", {}},
  });
  static_assert(std::tuple_size_v<decltype(kMenus)> <= kMaxMenuBarItems,
                "raise kMaxMenuBarItems: the menu-bar layout's inline storage is sized from it");
  return kMenus;
}

std::span<const MenuItemSpec> WorkspacePlaceMenuItems() {
  const std::span<const MenuItemSpec> view = FindWorkspaceMenuSpec(MenuId::View)->items;
  const auto is_place = [](const MenuItemSpec& item) {
    return !item.separator && item.action == ActionId::SidebarShow && item.arg_count == 1;
  };
  const auto first = std::ranges::find_if(view, is_place);
  const auto last = std::find_if_not(first, view.end(), is_place);
  return {first, last};
}

std::string_view WorkspacePlaceName(std::string_view view_id) {
  for (const MenuItemSpec& place : WorkspacePlaceMenuItems()) {
    if (place.args[0] == view_id) {
      return place.label;
    }
  }
  return {};
}

const MenuSpec* FindWorkspaceMenuSpec(MenuId id) {
  const auto menus = WorkspaceMenuSpecs();
  const auto it =
      std::find_if(menus.begin(), menus.end(), [id](const MenuSpec& spec) { return spec.id == id; });
  return it == menus.end() ? nullptr : &(*it);
}

MenuItemSpec OverflowMenuItem(const ToolbarItem& item) {
  return MenuItem(item.action, item.label, {}, {item.arg, {}}, item.arg.empty() ? 0 : 1);
}

namespace {

std::span<const MenuItemSpec> NotesContextMenuItems(TreeContextTargetKind target) {
  static const auto kNoteRowItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::RemindAboutNote, "Remind in 15 Minutes", {}, std::array<std::string_view, 2>{"15m", {}}, 1),
      MenuItem(ActionId::RemindAboutNote, "Remind in 1 Hour", {}, std::array<std::string_view, 2>{"1h", {}}, 1),
      MenuItem(ActionId::RemindAboutNote, "Remind Tomorrow at 9:00", {},
               std::array<std::string_view, 2>{"tomorrow 9:00", {}}, 1),
      MenuItem(ActionId::RemindAboutNote, "Remind Me…"),
      MenuItem(ActionId::RemoveNoteReminder, "Remove Reminder"),
      MenuSeparator(),
      MenuItem(ActionId::RenameNote, "Rename…", "F2"),
      MenuItem(ActionId::MoveNote, "Move to Folder…"),
      MenuItem(ActionId::DeleteNote, "Delete", "Delete"),
      MenuSeparator(),
      MenuItem(ActionId::NewNote),
      MenuItem(ActionId::NewNoteFolder, "New Folder…"),
  });

  static const auto kNotesBackgroundItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::NewNote),
      MenuItem(ActionId::NewNoteFolder, "New Folder…"),
  });

  static const auto kNotesFolderItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::NewNote),
      MenuItem(ActionId::NewNoteFolder, "New Folder…"),
      MenuSeparator(),
      MenuItem(ActionId::RenameNote, "Rename…", "F2"),
      MenuItem(ActionId::MoveNote, "Move to Folder…"),
      MenuItem(ActionId::DeleteNote, "Delete", "Delete"),
  });

  static const auto kSyncLineItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::SyncNotes, "Sync Now"),
      MenuItem(ActionId::ShowWaitingNotes),
  });

  static const auto kSyncHeldItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::ApproveHeldNotes, "Delete Them"),
      MenuItem(ActionId::KeepHeldNotes, "Keep Them"),
  });

  static const auto kSyncSaveItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::SettleNoteSave, "Retry", {}, std::array<std::string_view, 2>{"retry", {}}, 1),
      MenuItem(ActionId::SettleNoteSave, "Replace on Host", {}, std::array<std::string_view, 2>{"replace", {}}, 1),
      MenuSeparator(),
      MenuItem(ActionId::SettleNoteSave, "Retry All", {}, std::array<std::string_view, 2>{"retry", "all"}, 2),
      MenuItem(ActionId::SettleNoteSave, "Replace All on Host", {}, std::array<std::string_view, 2>{"replace", "all"}, 2),
  });

  static const auto kSyncCopyItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::OpenNote, "Open Copy"),
  });

  static const auto kSyncNewsItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::DismissNotesSyncNews, "Dismiss"),
  });

  switch (target) {
    case TreeContextTargetKind::NotesSyncLine:
      return kSyncLineItems;
    case TreeContextTargetKind::NotesSyncHeld:
      return kSyncHeldItems;
    case TreeContextTargetKind::NotesSyncSave:
      return kSyncSaveItems;
    case TreeContextTargetKind::NotesSyncCopy:
      return kSyncCopyItems;
    case TreeContextTargetKind::NotesSyncNews:
      return kSyncNewsItems;
    case TreeContextTargetKind::NoteRow:
      return kNoteRowItems;
    case TreeContextTargetKind::NotesFolder:
      return kNotesFolderItems;
    default:
      return kNotesBackgroundItems;
  }
}

}

std::span<const MenuItemSpec> WorkspaceTreeContextMenuItems(TreeContextTargetKind target) {
  static const auto kFileItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::OpenSelectedTreeItem),
      MenuItem(ActionId::OpenSelectedTreeItemInNewTab),
      MenuItem(ActionId::SplitEditorRight, "Split Right", "Ctrl+\\"),
      MenuItem(ActionId::SplitEditorDown, "Split Down"),
      MenuSeparator(),
      MenuItem(ActionId::CompareHead),
      MenuItem(ActionId::Compare),
      MenuItem(ActionId::SelectForCompare),
      MenuItem(ActionId::CompareWithSelected),
      MenuItem(ActionId::CompareWithClipboard),
      MenuSeparator(),
      MenuItem(ActionId::TreeCut, {}, "Ctrl+X"),
      MenuItem(ActionId::TreeCopy, {}, "Ctrl+C"),
      MenuItem(ActionId::TreePaste, {}, "Ctrl+V"),
      MenuSeparator(),
      MenuItem(ActionId::RenamePath, {}, "F2"),
      MenuItem(ActionId::DeletePath, {}, "Delete"),
      MenuSeparator(),
      MenuItem(ActionId::RevealInFileManager),
      MenuItem(ActionId::CopyRelativePath),
      MenuItem(ActionId::CopyAbsolutePath),
  });
  static const auto kDirectoryItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::CreateFile),
      MenuItem(ActionId::CreateDirectory),
      MenuItem(ActionId::FindInFolder),
      MenuItem(ActionId::OpenTerminalHere),
      MenuSeparator(),
      MenuItem(ActionId::RenamePath, {}, "F2"),
      MenuItem(ActionId::DeletePath, {}, "Delete"),
      MenuSeparator(),
      MenuItem(ActionId::TreeCut, {}, "Ctrl+X"),
      MenuItem(ActionId::TreeCopy, {}, "Ctrl+C"),
      MenuItem(ActionId::TreePaste, {}, "Ctrl+V"),
      MenuSeparator(),
      MenuItem(ActionId::CopyAbsolutePath, "Copy Path"),
      MenuItem(ActionId::CopyRelativePath),
      MenuItem(ActionId::RevealInFileManager),
      MenuSeparator(),
      MenuItem(ActionId::TreeRefresh, "Refresh"),
  });
  static const auto kRootItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::CreateFile),
      MenuItem(ActionId::CreateDirectory),
      MenuSeparator(),
      MenuItem(ActionId::TreePaste, {}, "Ctrl+V"),
      MenuSeparator(),
      MenuItem(ActionId::TreeRefresh, "Refresh"),
      MenuSeparator(),
      MenuItem(ActionId::CopyAbsolutePath),
  });
  static const auto kBackgroundItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::CreateFile),
      MenuItem(ActionId::CreateDirectory),
      MenuSeparator(),
      MenuItem(ActionId::TreePaste),
      MenuSeparator(),
      MenuItem(ActionId::TreeRefresh, "Refresh"),
  });
  static const auto kBreakpointItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::DebugBreakpointToggleEnabled, "Disable Breakpoint"),
      MenuItem(ActionId::DebugBreakpointEditCondition, "Set Condition…"),
      MenuItem(ActionId::DebugBreakpointEditHitCondition, "Set Hit Count…"),
      MenuItem(ActionId::DebugBreakpointEditLogMessage, "Set Log Message…"),
      MenuItem(ActionId::DebugBreakpointClearCondition, "Clear Condition"),
      MenuSeparator(),
      MenuItem(ActionId::DebugBreakpointRemove, "Remove Breakpoint"),
  });
  static const auto kGitEntryItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::GitOpenChanges, "Open Changes"),
      MenuItem(ActionId::GitOpenFileEntry, "Open File"),
      MenuSeparator(),
      MenuItem(ActionId::GitStageToggleEntry, "Stage"),
      MenuItem(ActionId::GitDiscardEntry, "Discard…"),
      MenuSeparator(),
      MenuItem(ActionId::GitAcceptCurrent, "Accept Local"),
      MenuItem(ActionId::GitAcceptIncoming, "Accept Remote"),
      MenuSeparator(),
      MenuItem(ActionId::CopyRelativePath),
      MenuItem(ActionId::CopyAbsolutePath),
      MenuSeparator(),
      MenuItem(ActionId::CopyBranchReviewNotes, "Copy Review Comments"),
      MenuItem(ActionId::TerminalInsertBranchReviewNotes, "Send Review Comments to Terminal"),
  });
  static const auto kGitReviewScopeItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::CopyBranchReviewNotes, "Copy Review Comments"),
      MenuItem(ActionId::TerminalInsertBranchReviewNotes, "Send Review Comments to Terminal"),
  });

  static const auto kResultRowItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::RevealInFileTree),
      MenuSeparator(),
      MenuItem(ActionId::RevealInFileManager),
      MenuItem(ActionId::CopyRelativePath),
      MenuItem(ActionId::CopyAbsolutePath),
  });

  static const auto kDebugValueRowItems = std::to_array<MenuItemSpec>({
      MenuItem(ActionId::DebugCopyValue, "Copy Value"),
      MenuItem(ActionId::DebugAddToWatch, "Add to Watch"),
  });

  switch (target) {
    case TreeContextTargetKind::NoteRow:
    case TreeContextTargetKind::NotesFolder:
    case TreeContextTargetKind::NotesBackground:
    case TreeContextTargetKind::NotesSyncLine:
    case TreeContextTargetKind::NotesSyncHeld:
    case TreeContextTargetKind::NotesSyncSave:
    case TreeContextTargetKind::NotesSyncCopy:
    case TreeContextTargetKind::NotesSyncNews:
      return NotesContextMenuItems(target);
    case TreeContextTargetKind::File:
      return kFileItems;
    case TreeContextTargetKind::ResultRow:
      return kResultRowItems;
    case TreeContextTargetKind::DebugValueRow:
      return kDebugValueRowItems;
    case TreeContextTargetKind::Directory:
      return kDirectoryItems;
    case TreeContextTargetKind::Root:
      return kRootItems;
    case TreeContextTargetKind::Background:
      return kBackgroundItems;
    case TreeContextTargetKind::BreakpointLine:
      return kBreakpointItems;
    case TreeContextTargetKind::GitEntry:
      return kGitEntryItems;
    case TreeContextTargetKind::GitReviewScope:
      return kGitReviewScopeItems;
    case TreeContextTargetKind::None:
    default:
      return {};
  }
}

MenuId ParseMenuId(std::string_view name) {
  for (const MenuSpec& spec : WorkspaceMenuSpecs()) {
    if (IsMenuBarTopLevelMenu(spec.id) && spec.label.size() == name.size() &&
        std::equal(spec.label.begin(), spec.label.end(), name.begin(), [](char a, char b) {
          return (a >= 'A' && a <= 'Z' ? static_cast<char>(a + ('a' - 'A')) : a) == b;
        })) {
      return spec.id;
    }
  }
  return MenuId::None;
}

std::vector<ContributedMenuItemView> ContributedMenuItems(
    MenuId menu_id,
    const plugin::PluginHost& plugin_host) {
  std::vector<ContributedMenuItemView> result;
  for (const auto& entry : plugin_host.ContributedMenuEntries()) {
    if (ParseMenuId(entry.menu) != menu_id) {
      continue;
    }
    result.push_back(ContributedMenuItemView{
        .id = entry.id,
        .action = entry.action,
        .label = entry.label,
        .accelerator = entry.accelerator,
        .separator_before = entry.separator_before,
        .plugin_id = entry.plugin_id,
    });
  }
  return result;
}

}
