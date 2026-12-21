#include "workspace/services/LiveDockService.h"
#include "workspace/services/AgentStatusService.h"
#include "workspace/state/WorkspaceAgentState.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/actions/WorkspaceActionAvailability.h"

#include "util/StringUtil.h"

#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

#include "editor/ShapingActions.h"
#include "workspace/coordinators/WorkspaceTabCoordinator.h"
#include "workspace/debug/DebugService.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/lsp/LspFeatureFlags.h"
#include "workspace/SettingFlags.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/RemoteHostService.h"

namespace microide::workspace {

namespace {

bool SettingEnabled(const ActionAvailability::Operations& operations,
                    std::string_view id,
                    bool default_value) {
  if (!operations.get_setting_value) {
    return default_value;
  }
  return SettingFlagEnabled(operations.get_setting_value(id), default_value);
}

namespace reason {
constexpr std::string_view kRuns;
constexpr std::string_view kOpenAFolder = "open a folder first";
constexpr std::string_view kOpenAFile = "open a file first";
constexpr std::string_view kReadOnlyView = "this view cannot be edited";
constexpr std::string_view kSaveTheFileFirst = "save the file first";
constexpr std::string_view kTurnedOff = "turned off in Settings";
constexpr std::string_view kNoLanguageServer = "the language server does not offer it here";
constexpr std::string_view kDebuggerOff = "turn the debugger on first";
constexpr std::string_view kNoSession = "start a debug session first";
constexpr std::string_view kProgramRunning = "pause the program first";
constexpr std::string_view kProgramPaused = "the program is already paused";
constexpr std::string_view kNoStepBack = "the debugger cannot step back";
constexpr std::string_view kOneSession = "only one debug session";
constexpr std::string_view kNoValueSelected = "select a value first";
constexpr std::string_view kNoTabs = "no tab is open";
constexpr std::string_view kNoOtherTab = "no other tab";
constexpr std::string_view kNoTabToTheRight = "no tab to the right";
constexpr std::string_view kNoTabToTheLeft = "no tab to the left";
constexpr std::string_view kNothingUnsaved = "nothing unsaved";
constexpr std::string_view kSelectAFile = "select a file first";
constexpr std::string_view kSelectAFolder = "select a folder first";
constexpr std::string_view kSelectAFileOrFolder = "select a file or folder first";
constexpr std::string_view kSelectANote = "select a note first";
constexpr std::string_view kOpenANoteVersion = "open a version from Note History first";
constexpr std::string_view kSelectANoteOrFolder = "select a note or folder first";
constexpr std::string_view kNoReminder = "this note has no reminder";
constexpr std::string_view kNotesSyncOff = "notes sync is off: set notes.sync_host";
constexpr std::string_view kNothingCutOrCopied = "nothing cut or copied";
constexpr std::string_view kNothingSelectedForCompare = "select something for compare first";
constexpr std::string_view kNoDock = "no session to dock";
constexpr std::string_view kNothingToGoBackTo = "nothing to go back to";
constexpr std::string_view kNothingToGoForwardTo = "nothing to go forward to";
constexpr std::string_view kNothingToStage = "nothing to stage";
constexpr std::string_view kNothingToDiscard = "nothing to discard";
constexpr std::string_view kTreeCollapsed = "the tree is already collapsed";
constexpr std::string_view kConnectToAHost = "connect to a host first";
constexpr std::string_view kNoHostAwaitsSignIn = "no host is waiting for a sign-in";
constexpr std::string_view kNoPortForwarded = "no port is forwarded";
constexpr std::string_view kNotARemoteProject = "not a remote project";
constexpr std::string_view kNoClosedRemoteProject = "no closed remote project";
constexpr std::string_view kOneGroup = "only one editor group";
constexpr std::string_view kNoTerminal = "no terminal is open";
constexpr std::string_view kOneTerminal = "only one terminal";
constexpr std::string_view kNoAgentWaiting = "no agent is waiting";
constexpr std::string_view kNoTerminalAlert = "no terminal wants attention";
constexpr std::string_view kTerminalRunning = "the terminal is still running";
constexpr std::string_view kHostUnreachable = "the host is unreachable; the shell returns when it is back";
constexpr std::string_view kNoFinishedCommand = "no command has finished yet";
constexpr std::string_view kNothingSelected = "nothing selected";
constexpr std::string_view kNotAnEditor = "the active tab is not an editor";
constexpr std::string_view kNotMarkdown = "the reading view is for Markdown documents";
constexpr std::string_view kNoTaskOnTheLine = "no task item on the caret's line";
constexpr std::string_view kNoClosedEditor = "no closed editor";
constexpr std::string_view kMostGroupsOpen = "the most editor groups are open";
constexpr std::string_view kNoRoomToSplit = "no room for another group";
constexpr std::string_view kNothingToSave = "nothing to save here";
constexpr std::string_view kNoPath = "no file or folder here";
constexpr std::string_view kProjectRootItself = "this is the project root";
constexpr std::string_view kOneProject = "only one project is open";
constexpr std::string_view kNoTests = "no tests found";
constexpr std::string_view kOpenADiff = "open a diff first";
constexpr std::string_view kOpenAMerge = "open a merge first";
constexpr std::string_view kNoConflicts = "no conflicts";
constexpr std::string_view kResultIsCurrent = "the result is current";
constexpr std::string_view kOneReviewFile = "one file in this review";
constexpr std::string_view kNoChanges = "no changes";
constexpr std::string_view kNotAReview = "not a branch review";
constexpr std::string_view kNoReviewComments = "no unsent review comments";
constexpr std::string_view kNoConflictSelected = "no conflict selected";
constexpr std::string_view kSelectAChange = "select a change first";
constexpr std::string_view kFilesAreOnTheHost = "the files are on the host";
constexpr std::string_view kAlreadyARepository = "the folder is already a repository";
constexpr std::string_view kNotForThisChange = "not for this change";
}

std::string_view Unless(bool runs, std::string_view why) { return runs ? reason::kRuns : why; }

bool LspFeatureAvailable(const ActionAvailability::Operations& operations,
                         std::string_view feature_id) {
  if (!operations.get_setting_value) {
    return true;
  }
  return LspFeatureEnabled(operations.get_setting_value, feature_id);
}

}

ActionAvailability::ActionAvailability(const WorkspaceContext& context,
                                       const DebugService& debug, Operations operations)
    : context_(context), debug_(debug), operations_(std::move(operations)) {}

TreeContextTargetKind ActionAvailability::ActiveTreeTargetKind() const {
  return context_.menu_state.tree_context_menu.open ? context_.menu_state.tree_context_menu.target
                                                    : operations_.selected_tree_target_kind();
}

bool ActionAvailability::IsEnabled(ActionId id) const { return DisabledReason(id).empty(); }

std::string_view ActionAvailability::DisabledReason(ActionId id) const {
  const editor::TextViewport* active_viewport = operations_.active_navigable_viewport();
  const editor::TextViewport* active_editable_viewport = operations_.active_editable_viewport();
  const TerminalPaneState* active_terminal_pane =
      context_.current_project_state.active_terminal_pane();
  const TextInputSurface text_input_surface = operations_.current_text_input_surface();
  const bool active_single_line_selection = operations_.active_single_line_text_has_selection();
  const ProjectWorkspaceState& state = context_.current_project_state;
  const EditorGroup& focused = state.focused_group();
  const bool has_root = !state.root.empty();
  const bool debugger_on = SettingEnabled(operations_, "debug.enabled", false);
  const auto viewing = [&] { return Unless(active_viewport != nullptr, reason::kOpenAFile); };
  const auto editing = [&] {
    return active_editable_viewport != nullptr ? reason::kRuns
           : active_viewport != nullptr        ? reason::kReadOnlyView
                                               : reason::kOpenAFile;
  };
  const auto editing_a_saved_file = [&] {
    const std::string_view why = editing();
    return !why.empty() ? why : Unless(!active_editable_viewport->path().empty(), reason::kSaveTheFileFirst);
  };
  const auto feature = [&](std::string_view setting) {
    return Unless(LspFeatureAvailable(operations_, setting), reason::kTurnedOff);
  };
  const auto setting = [&](std::string_view key) {
    return Unless(SettingEnabled(operations_, key, true), reason::kTurnedOff);
  };
  const auto first = [](std::initializer_list<std::string_view> reasons) {
    for (const std::string_view why : reasons) {
      if (!why.empty()) {
        return why;
      }
    }
    return reason::kRuns;
  };
  const auto session = [&] {
    return !debugger_on ? reason::kDebuggerOff : Unless(debug_.IsSessionActive(), reason::kNoSession);
  };
  const auto paused = [&] {
    const std::string_view why = session();
    return !why.empty() ? why
                        : Unless(debug_.SessionState() == DebugSession::State::Stopped, reason::kProgramRunning);
  };
  const auto project = [&] { return Unless(has_root, reason::kOpenAFolder); };
  const auto tree_target = [&](std::initializer_list<TreeContextTargetKind> kinds, std::string_view why) {
    if (!has_root) {
      return reason::kOpenAFolder;
    }
    const TreeContextTargetKind target = ActiveTreeTargetKind();
    return Unless(std::ranges::find(kinds, target) != kinds.end(), why);
  };
  const auto compare_tab = [&]() -> const CompareTabState* {
    return operations_.active_compare_tab != nullptr ? operations_.active_compare_tab() : nullptr;
  };
  const auto merge_tab = [&]() -> const MergeTabState* {
    return operations_.active_merge_tab != nullptr ? operations_.active_merge_tab() : nullptr;
  };
  const auto remote_hosts = [&]() -> const RemoteHostService* {
    return operations_.remote_hosts ? operations_.remote_hosts() : nullptr;
  };
  switch (id) {
    case ActionId::CodeActions:
      return active_viewport == nullptr ? reason::kOpenAFile
                                        : first({Unless(operations_.active_code_actions_available(),
                                                        reason::kNoLanguageServer),
                                                 feature("lsp.code_actions.enabled")});
    case ActionId::FormatDocument:
      return first({editing_a_saved_file(), feature("lsp.formatting.enabled")});
    case ActionId::FormatJson:
      return editing();
    case ActionId::RenameSymbol:
      return first({editing_a_saved_file(), feature("lsp.rename.enabled")});
    case ActionId::GoToTypeDefinition:
    case ActionId::GoToImplementation:
    case ActionId::GoToDeclaration:
      return first({editing_a_saved_file(), feature("lsp.navigation.enabled")});
    case ActionId::WorkspaceSymbol:
      return first({editing_a_saved_file(), feature("lsp.workspace_symbol.enabled")});
    case ActionId::Completion:
      return active_viewport == nullptr ? reason::kOpenAFile
                                        : first({Unless(operations_.active_completion_available(),
                                                        reason::kNoLanguageServer),
                                                 feature("lsp.completion.enabled")});
    case ActionId::InsertSnippet:
      return first({editing_a_saved_file(), setting("editor.snippets.enabled")});
    case ActionId::FindReferences:
      return active_viewport == nullptr ? reason::kOpenAFile
                                        : first({Unless(operations_.active_references_available(),
                                                        reason::kNoLanguageServer),
                                                 feature("lsp.find_references.enabled")});
    case ActionId::CallHierarchy:
      return first({editing_a_saved_file(), feature("lsp.call_hierarchy.enabled")});
    case ActionId::FindNext:
    case ActionId::FindPrevious:
      return viewing();
    case ActionId::GoToNextProblemInFiles:
    case ActionId::GoToPreviousProblemInFiles:
      return project();
    case ActionId::GoToSymbolInEditor:
    case ActionId::LanguageMode:
    case ActionId::GoToNextDiagnostic:
    case ActionId::GoToPreviousDiagnostic:
      return viewing();
    case ActionId::GoToDefinition:
      return active_viewport == nullptr ? reason::kOpenAFile
                                        : first({Unless(operations_.active_definition_available(),
                                                        reason::kNoLanguageServer),
                                                 feature("lsp.goto_definition.enabled")});
    case ActionId::SignatureHelp:
      return first({viewing(), feature("lsp.signature_help.enabled")});
    case ActionId::Colorscheme:
    case ActionId::ToggleFullscreen:
    case ActionId::ToggleColorTheme:
    case ActionId::ThemeReload:
    case ActionId::Files:
    case ActionId::OpenCommandPalette:
    case ActionId::FocusNotifications:
    case ActionId::NotificationAction:
    case ActionId::BannerAction:
    case ActionId::ShowOutput:
    case ActionId::RemoteOpenFolder:
    case ActionId::RemoteResolveConflict:
    case ActionId::RemoteResolveAllConflicts:
    case ActionId::RemoteBlockedSave:
    case ActionId::RemoteAttachHostTerminals:
    case ActionId::RemoteCloseHostTerminals:
    case ActionId::RemoteCopyCommand:
    case ActionId::RemoteClearHostChanges:
    case ActionId::RemoteOpenOfferedSession:
    case ActionId::RemoteApplyHeldDeletes:
    case ActionId::OpenUrl:
    case ActionId::CancelSaveWait:
    case ActionId::OpenHelpAbout:
    case ActionId::OpenKeyboardShortcuts:
    case ActionId::OpenSettings:
    case ActionId::SetSetting:
    case ActionId::PluginsReload:
    case ActionId::ProjectOpen:
    case ActionId::Quit:
    case ActionId::SidebarClose:
    case ActionId::SidebarHide:
    case ActionId::SidebarShow:
    case ActionId::SidebarToggle:
    case ActionId::DebugToggleEnabled:
      return reason::kRuns;
    case ActionId::StartDebugging:
    case ActionId::PickLaunchConfig:
      return Unless(debugger_on, reason::kDebuggerOff);
    case ActionId::StopDebugging:
    case ActionId::DebugRestart:
    case ActionId::DebugStopAllSessions:
    case ActionId::DebugConsoleRepl:
      return session();
    case ActionId::DebugStartOrContinue:
      return !debugger_on ? reason::kDebuggerOff
             : debug_.IsSessionActive() && debug_.SessionState() != DebugSession::State::Stopped
                 ? reason::kProgramRunning
                 : reason::kRuns;
    case ActionId::DebugContinue:
    case ActionId::DebugStepOver:
    case ActionId::DebugStepIn:
    case ActionId::DebugStepOut:
      return paused();
    case ActionId::DebugReverseContinue:
    case ActionId::DebugStepBack:
      return first({paused(), Unless(debug_.SupportsStepBack(), reason::kNoStepBack)});
    case ActionId::DebugPause: {
      const std::string_view why = session();
      return !why.empty() ? why
                          : Unless(debug_.SessionState() != DebugSession::State::Stopped, reason::kProgramPaused);
    }
    case ActionId::DebugSwitchSession:
      return !debugger_on ? reason::kDebuggerOff : Unless(debug_.SessionCount() > 1, reason::kOneSession);
    case ActionId::DebugBreakpointEditCondition:
    case ActionId::DebugBreakpointEditHitCondition:
    case ActionId::DebugBreakpointEditLogMessage:
    case ActionId::DebugBreakpointClearCondition:
    case ActionId::DebugBreakpointToggleEnabled:
    case ActionId::DebugBreakpointRemove:
      return Unless(debugger_on, reason::kDebuggerOff);
    case ActionId::GitAcceptCurrent:
    case ActionId::GitAcceptIncoming: {
      const auto& git = state.sidebar.git;
      return Unless((focused.has_active_tab() && focused.active_tab().merge.has_value()) ||
                        (git.selected_index < git.entries.size() && git.entries[git.selected_index].conflicted),
                    reason::kNoConflictSelected);
    }
    case ActionId::GitOpenChanges:
    case ActionId::GitOpenFileEntry:
    case ActionId::GitStageToggleEntry:
    case ActionId::GitDiscardEntry: {
      const auto& git = state.sidebar.git;
      if (git.selected_index >= git.entries.size()) {
        return reason::kSelectAChange;
      }
      const GitSidebarActionAvailability availability = GitSidebarActionAvailabilityForEntry(
          git.entries[git.selected_index], git.repo_available, git.supports_mutations);
      const bool runs = id == ActionId::GitOpenChanges         ? availability.default_view
                        : id == ActionId::GitOpenFileEntry     ? availability.open_file
                        : id == ActionId::GitStageToggleEntry  ? availability.stage || availability.unstage
                                                               : availability.discard;
      return Unless(runs, reason::kNotForThisChange);
    }
    case ActionId::BreakpointToggle:
      return !debugger_on ? reason::kDebuggerOff : editing_a_saved_file();
    case ActionId::BreakpointSet:
    case ActionId::BreakpointRemove:
    case ActionId::BreakpointEnable:
    case ActionId::BreakpointDisable:
    case ActionId::BreakpointCondition:
    case ActionId::BreakpointHitCondition:
    case ActionId::BreakpointLogMessage:
    case ActionId::BreakpointClear:
    case ActionId::BreakpointFunctionAdd:
    case ActionId::BreakpointFunctionRemove:
    case ActionId::BreakpointFunctionToggle:
    case ActionId::BreakpointFunctionCondition:
    case ActionId::BreakpointExceptionCondition:
    case ActionId::DebugLaunch:
    case ActionId::DebugRun:
    case ActionId::DebugPaneToggle:
    case ActionId::DebugPaneShowCallStack:
    case ActionId::DebugPaneShowVariables:
    case ActionId::DebugPaneShowWatch:
    case ActionId::DebugPaneShowBreakpoints:
    case ActionId::DebugShowOutput:
      return Unless(debugger_on, reason::kDebuggerOff);
    case ActionId::DebugCopyValue:
    case ActionId::DebugAddToWatch: {
      if (!debugger_on) {
        return reason::kDebuggerOff;
      }
      const auto row_ready = [&](const auto& model) {
        const auto& rows = model.Rows();
        const std::size_t index = model.SelectedRow();
        if (index >= rows.size() || rows[index].is_placeholder || rows[index].is_show_more) {
          return false;
        }
        return id == ActionId::DebugCopyValue ? !rows[index].display_value.empty()
                                              : !rows[index].display_name.empty();
      };
      const bool ready = state.debug_pane.mode == DebugPaneMode::Variables ? row_ready(state.debug_variables)
                         : state.debug_pane.mode == DebugPaneMode::Watch   ? row_ready(state.debug_watch)
                                                                           : false;
      return Unless(ready, reason::kNoValueSelected);
    }
    case ActionId::CloseActiveTab:
    case ActionId::CloseAllTabs:
      return Unless(!focused.open_tabs.empty(), reason::kNoTabs);
    case ActionId::RevertFile:
      return first({project(), editing_a_saved_file(),
                    active_editable_viewport != nullptr && !active_editable_viewport->dirty() ? reason::kNothingUnsaved
                                                                                              : reason::kRuns});
    case ActionId::SaveAll:
      for (const EditorGroup& group : state.editor_groups) {
        for (const TabEntry& tab : group.open_tabs) {
          if (TabCountsAsUnsaved(tab)) {
            return reason::kRuns;
          }
        }
      }
      return reason::kNothingUnsaved;
    case ActionId::CloseOtherTabs:
      return Unless(focused.open_tabs.size() > 1, reason::kNoOtherTab);
    case ActionId::CloseTabsToRight:
      return focused.open_tabs.empty() ? reason::kNoTabs
                                       : Unless(focused.active_tab_index + 1 < focused.open_tabs.size(),
                                                reason::kNoTabToTheRight);
    case ActionId::CloseTabsToLeft:
      return focused.open_tabs.empty() ? reason::kNoTabs
                                       : Unless(focused.active_tab_index > 0, reason::kNoTabToTheLeft);
    case ActionId::CompareHead:
    case ActionId::OpenSelectedTreeItem:
    case ActionId::OpenSelectedTreeItemInNewTab:
      return tree_target({TreeContextTargetKind::File}, reason::kSelectAFile);
    case ActionId::CompareFiles:
      return reason::kRuns;
    case ActionId::SelectForCompare:
    case ActionId::CompareWithClipboard:
      return Unless((active_viewport != nullptr && !active_viewport->is_placeholder()) ||
                        ActiveTreeTargetKind() == TreeContextTargetKind::File,
                    reason::kOpenAFile);
    case ActionId::CompareWithSelected:
      return !state.compare_selection.has_value()
                 ? reason::kNothingSelectedForCompare
                 : Unless(active_viewport != nullptr || ActiveTreeTargetKind() == TreeContextTargetKind::File,
                          reason::kOpenAFile);
    case ActionId::CreateDirectory:
    case ActionId::CreateFile:
      return tree_target({TreeContextTargetKind::Directory, TreeContextTargetKind::Root,
                          TreeContextTargetKind::Background},
                         reason::kSelectAFolder);
    case ActionId::DeletePath:
    case ActionId::TreeCut:
    case ActionId::TreeCopy:
    case ActionId::RenamePath:
      return tree_target({TreeContextTargetKind::File, TreeContextTargetKind::Directory},
                         reason::kSelectAFileOrFolder);
    case ActionId::TreePaste:
      return first({project(), Unless(state.sidebar.tree_clipboard.has_value(), reason::kNothingCutOrCopied)});
    case ActionId::Compare:
    case ActionId::GitRefresh:
    case ActionId::GitSwitchBranch:
    case ActionId::GitWorktrees:
    case ActionId::GitCommits:
    case ActionId::GitCreateBranch:
    case ActionId::GitFetch:
    case ActionId::GitPull:
    case ActionId::GitPush:
    case ActionId::GitPublishBranch:
    case ActionId::GitAddRemote:
    case ActionId::GitSync:
    case ActionId::GitStash:
    case ActionId::GitStashPop:
    case ActionId::GitCommit:
    case ActionId::Merge:
    case ActionId::ReviewConflicts:
    case ActionId::ReviewBranch:
    case ActionId::ReviewCommit:
    case ActionId::ReviewCheckpoint:
    case ActionId::ReviewCheckpointMark:
    case ActionId::Open:
    case ActionId::ProjectClose:
    case ActionId::ProjectCopyAbsolutePath:
    case ActionId::ProjectSearch:
    case ActionId::ProjectReplace:
    case ActionId::ProjectSearchRefresh:
    case ActionId::ProjectSearchToggleCountAll:
    case ActionId::ProjectSearchToggleDetails:
    case ActionId::BrowseFolder:
    case ActionId::Tab:
    case ActionId::QuickNote:
    case ActionId::NewNote:
    case ActionId::NewNoteFolder:
    case ActionId::GoToNote:
    case ActionId::Term:
    case ActionId::TerminalFind:
    case ActionId::TerminalRename:
    case ActionId::Tree:
    case ActionId::TreeRefresh:
    case ActionId::Reveal:
    case ActionId::TerminalToggle:
    case ActionId::PanelToggle:
    case ActionId::PanelToggleMaximized:
    case ActionId::PanelTabSelect:
      return project();
    case ActionId::RestoreNoteVersion:
    case ActionId::ReplaceNoteWithVersion: {
      const CompareTabState* tab = compare_tab();
      return Unless(tab != nullptr && tab->note_version, reason::kOpenANoteVersion);
    }
    case ActionId::RemindAboutNote:
    case ActionId::NoteHistory:
    case ActionId::RemoveNoteReminder: {
      const NotesRowTarget target =
          NotesTargetOf(state.sidebar, context_.menu_state.tree_context_menu);
      const std::optional<std::filesystem::path> note = NoteReminderService::TargetNote(
          target.kind == TreeContextTargetKind::NoteRow ? target.path : std::filesystem::path{},
          operations_.active_tab_path ? operations_.active_tab_path() : std::filesystem::path{});
      if (!note.has_value()) {
        return reason::kSelectANote;
      }
      if (id == ActionId::RemindAboutNote || id == ActionId::NoteHistory) {
        return reason::kRuns;
      }
      const NoteReminderService* reminders = operations_.note_reminders ? operations_.note_reminders() : nullptr;
      const NoteReminderService::Reminder* reminder = reminders != nullptr ? reminders->Find(*note) : nullptr;
      return Unless(reminder != nullptr && reminder->due != 0, reason::kNoReminder);
    }
    case ActionId::OpenNote:
      return project();
    case ActionId::SnoozeNoteReminder:
    case ActionId::AcknowledgeNoteReminder:
    case ActionId::ApproveHeldNotes:
    case ActionId::KeepHeldNotes:
      return reason::kRuns;
    case ActionId::SyncNotes:
    case ActionId::ShowWaitingNotes: {
      const std::optional<std::string> hub =
          operations_.get_setting_value ? operations_.get_setting_value("notes.sync_host") : std::nullopt;
      return Unless(hub.has_value() && !util::TrimAsciiWhitespaceView(*hub).empty(), reason::kNotesSyncOff);
    }
    case ActionId::RenameNote:
    case ActionId::DeleteNote:
      return first({project(), Unless(IsMovableNotesTarget(NotesTargetOf(
                                          state.sidebar, context_.menu_state.tree_context_menu)),
                                      reason::kSelectANoteOrFolder)});
    case ActionId::MoveNote:
      return first(
          {project(),
           Unless(IsMovableNotesTarget(NotesTargetOf(state.sidebar, context_.menu_state.tree_context_menu)) ||
                      project::notes::IsNote(operations_.active_tab_path ? operations_.active_tab_path()
                                                                         : std::filesystem::path{}),
                  reason::kSelectANoteOrFolder)});
    case ActionId::DockToggle:
      return Unless(LiveDockService::Present(context_), reason::kNoDock);
    case ActionId::SidebarBack:
      return Unless(SidebarShowsDetail(state.sidebar), reason::kNothingToGoBackTo);
    case ActionId::GitStageAll:
      return Unless(CanStageAllGitEntries(state.sidebar.git), reason::kNothingToStage);
    case ActionId::GitDiscardAll:
      return Unless(CanDiscardAllGitEntries(state.sidebar.git), reason::kNothingToDiscard);
    case ActionId::TreeCollapseAll:
      return first({project(), Unless(state.directory_tree.CanCollapseAll(), reason::kTreeCollapsed)});
    case ActionId::RemoteOpenLocalTerminal:
    case ActionId::RemoteShowHostChanges:
    case ActionId::RemoteShowConflicts:
      return Unless(state.id.IsRemote(), reason::kNotARemoteProject);
    case ActionId::RemoteShowStatus:
    case ActionId::RemoteEndHostProcess:
    case ActionId::RemoteShowLog:
    case ActionId::RemoteStopServer:
    case ActionId::RemoteRestartServer:
    case ActionId::RemoteDisconnect:
    case ActionId::RemoteReconnect:
    case ActionId::RemoteForwardPort: {
      const RemoteHostService* hosts = remote_hosts();
      return Unless(hosts != nullptr && hosts->HasOpenProject(), reason::kConnectToAHost);
    }
    case ActionId::RemoteSignIn: {
      const RemoteHostService* hosts = remote_hosts();
      return Unless(hosts != nullptr && hosts->AwaitsSignIn(), reason::kNoHostAwaitsSignIn);
    }
    case ActionId::RemoteUnforwardPort: {
      const RemoteHostService* hosts = remote_hosts();
      return Unless(hosts != nullptr && hosts->HasForwardedPort(), reason::kNoPortForwarded);
    }
    case ActionId::RemoteFileHistory:
      return !state.id.IsRemote() ? reason::kNotARemoteProject
                                  : Unless(!operations_.active_tab_path().empty(), reason::kOpenAFile);
    case ActionId::RemoteRemoveMirror: {
      const RemoteHostService* hosts = remote_hosts();
      return Unless(hosts != nullptr ? hosts->HasRemovableMirror()
                                     : operations_.has_remote_recent && operations_.has_remote_recent(),
                    reason::kNoClosedRemoteProject);
    }
    case ActionId::TabToGroup:
      return state.editor_groups.size() <= 1 ? reason::kOneGroup : Unless(!focused.open_tabs.empty(), reason::kNoTabs);
    case ActionId::TermClose:
    case ActionId::TerminalSelectAll:
    case ActionId::TerminalSplit:
    case ActionId::TerminalFocusPaneLeft:
    case ActionId::TerminalFocusPaneRight:
      return Unless(active_terminal_pane != nullptr, reason::kNoTerminal);
    case ActionId::TerminalNext:
    case ActionId::TerminalPrev:
      return Unless(state.terminal_tabs.size() > 1, reason::kOneTerminal);
    case ActionId::AgentsFocus:
      return Unless(AgentStatusService::MostUrgent(AgentProjects{.catalog = context_.project_catalog, .current = state})
                        .has_value(),
                    reason::kNoAgentWaiting);
    case ActionId::TerminalNextAlert: {
      const auto rang = [](const ProjectWorkspaceState& project_state) {
        return std::ranges::any_of(project_state.terminal_tabs,
                                   [](const auto& tab) { return tab != nullptr && TerminalTabWantsAttention(*tab); });
      };
      const auto& catalog = context_.project_catalog;
      for (std::size_t i = 0; i < catalog.entries.size(); ++i) {
        if (i != catalog.active_index && catalog.entries[i] != nullptr && rang(*catalog.entries[i])) {
          return reason::kRuns;
        }
      }
      return Unless(rang(state), reason::kNoTerminalAlert);
    }
    case ActionId::TerminalRelaunch:
      if (active_terminal_pane == nullptr) {
        return reason::kNoTerminal;
      }
      if (active_terminal_pane->session.host_status().shell_returns_with_link) {
        return reason::kHostUnreachable;
      }
      return Unless(TerminalPanelService::CanRelaunch(*active_terminal_pane), reason::kTerminalRunning);
    case ActionId::CopyLastTerminalCommand:
      return Unless(TerminalPanelService::HasLastCommand(state), reason::kNoFinishedCommand);
    case ActionId::CopySelectionWithContext:
      return viewing();
    case ActionId::CopyReference:
      return active_viewport == nullptr ? reason::kOpenAFile
                                        : Unless(!active_viewport->path().empty(), reason::kSaveTheFileFirst);
    case ActionId::TerminalInsertReference:
      return active_viewport == nullptr      ? reason::kOpenAFile
             : active_viewport->path().empty() ? reason::kSaveTheFileFirst
                                               : Unless(active_terminal_pane != nullptr, reason::kNoTerminal);
    case ActionId::CopySelection:
      return Unless(active_viewport != nullptr || active_single_line_selection ||
                        (state.surface.focus == FocusTarget::Panel && TerminalPanelService::HasSelection(state)),
                    reason::kNothingSelected);
    case ActionId::CutSelection:
      return active_single_line_selection ? reason::kRuns : editing();
    case ActionId::Redo:
    case ActionId::Undo:
    case ActionId::ShowHover:
      return editing();
    case ActionId::SelectAll:
      return IsSingleLineTextInputSurface(text_input_surface) ? reason::kRuns : viewing();
    case ActionId::PressKey:
    case ActionId::Pointer:
    case ActionId::Compose:
      return reason::kRuns;
    case ActionId::InsertText:
    case ActionId::PasteClipboard:
      return IsSingleLineTextInputSurface(text_input_surface) ||
                     (state.surface.focus == FocusTarget::Panel && active_terminal_pane != nullptr)
                 ? reason::kRuns
                 : editing();
    case ActionId::Goto:
    case ActionId::FocusEditorGroup:
      return Unless(operations_.active_tab_is_editor() || operations_.editor_group_count() > 1, reason::kNotAnEditor);
    case ActionId::NavigateBack:
      return first({project(), Unless(state.navigation_history.CanGoBack(), reason::kNothingToGoBackTo)});
    case ActionId::NavigateForward:
      return first({project(), Unless(state.navigation_history.CanGoForward(), reason::kNothingToGoForwardTo)});
    case ActionId::SaveAs:
      return first({project(), editing()});
    case ActionId::ReopenClosedEditor:
      return first({project(), Unless(!state.recently_closed_editors.empty(), reason::kNoClosedEditor)});
    case ActionId::Jump:
    case ActionId::ReplaceInBuffer:
    case ActionId::Reopen:
    case ActionId::Search:
      return Unless(operations_.active_tab_is_editor(), reason::kNotAnEditor);
    case ActionId::ToggleMarkdownView: {
      const editor::TextViewport* viewport =
          operations_.active_tab_is_editor() ? operations_.active_navigable_viewport() : nullptr;
      return Unless(viewport != nullptr && viewport->language_id() == "markdown", reason::kNotMarkdown);
    }
    case ActionId::SplitEditorRight:
    case ActionId::SplitEditorDown: {
      if (!operations_.active_tab_is_editor()) {
        return reason::kNotAnEditor;
      }
      if (operations_.editor_group_count() >= kMaxEditorGroups) {
        return reason::kMostGroupsOpen;
      }
      if (!operations_.editor_split_room) {
        return reason::kRuns;
      }
      const EditorSplitRoom room = operations_.editor_split_room();
      return Unless(id == ActionId::SplitEditorRight ? room.beside : room.stacked, reason::kNoRoomToSplit);
    }
    case ActionId::FocusOtherGroup:
    case ActionId::FocusEditorGroupLeft:
    case ActionId::FocusEditorGroupRight:
    case ActionId::FocusEditorGroupUp:
    case ActionId::FocusEditorGroupDown:
    case ActionId::MoveEditorGroupLeft:
    case ActionId::MoveEditorGroupRight:
    case ActionId::MoveEditorGroupUp:
    case ActionId::MoveEditorGroupDown:
    case ActionId::CloseGroup:
      return Unless(operations_.editor_group_count() > 1, reason::kOneGroup);
    case ActionId::Save:
      return Unless(operations_.active_tab_is_editor() || operations_.active_tab_is_merge() ||
                        (operations_.active_tab_is_compare() && compare_tab() != nullptr &&
                         compare_tab()->right_editable),
                    reason::kNothingToSave);
    case ActionId::Focus:
    case ActionId::FocusNextPart:
    case ActionId::FocusPreviousPart:
    case ActionId::IndentWidth:
      return reason::kRuns;
    case ActionId::GitInit:
      return first({project(), Unless(!operations_.git_availability ||
                                          operations_.git_availability() != project::GitAvailability::Repository,
                                      reason::kAlreadyARepository)});
    case ActionId::FindInFolder:
    case ActionId::OpenTerminalHere:
      return tree_target({TreeContextTargetKind::Directory, TreeContextTargetKind::Root,
                          TreeContextTargetKind::Background},
                         reason::kSelectAFolder);
    case ActionId::RevealInFileManager:
      if (state.id.IsRemote()) {
        return reason::kFilesAreOnTheHost;
      }
      [[fallthrough]];
    case ActionId::CopyAbsolutePath:
      return Unless(!operations_.resolve_tree_action_path(ActionSource::ContextMenu).empty() ||
                        !operations_.active_tab_path().empty(),
                    reason::kNoPath);
    case ActionId::RevealInFileTree:
      return first({project(), Unless((context_.menu_state.tree_context_menu.open &&
                                       !context_.menu_state.tree_context_menu.path.empty()) ||
                                          !operations_.active_tab_path().empty(),
                                      reason::kNoPath)});
    case ActionId::CopyRelativePath: {
      if (!has_root) {
        return reason::kOpenAFolder;
      }
      const std::filesystem::path tree_path = operations_.resolve_tree_action_path(ActionSource::ContextMenu);
      const std::filesystem::path path = !tree_path.empty() ? tree_path : operations_.active_tab_path();
      return path.empty() ? reason::kNoPath : Unless(path != state.root, reason::kProjectRootItself);
    }
    case ActionId::SidebarWidth:
    case ActionId::SoftTabs:
    case ActionId::Wrap:
    case ActionId::TabSize:
    case ActionId::TestsDiscover:
    case ActionId::UiScale:
    case ActionId::ToggleLayoutMode:
    case ActionId::ToggleStatusBar:
      return reason::kRuns;
    case ActionId::ProjectNext:
    case ActionId::ProjectPrev:
    case ActionId::ProjectSwitch:
      return first({project(), Unless(context_.project_catalog.entries.size() > 1, reason::kOneProject)});
    case ActionId::TabMove:
    case ActionId::TabSwitch:
      return first({project(), Unless(!focused.open_tabs.empty(), reason::kNoTabs)});
    case ActionId::TestsRun:
      return Unless(!state.sidebar.tests.entries.empty(), reason::kNoTests);
    case ActionId::LineEnding:
    case ActionId::Indentation:
    case ActionId::ColumnSelectUp:
    case ActionId::ColumnSelectDown:
    case ActionId::ColumnSelectLeft:
    case ActionId::ColumnSelectRight:
    case ActionId::AddCursorAbove:
    case ActionId::AddCursorBelow:
    case ActionId::AddCursorsToLineEnds:
      return editing();
    case ActionId::ToggleLineComment:
    case ActionId::ToggleBlockComment:
    case ActionId::MoveLineUp:
    case ActionId::MoveLineDown:
    case ActionId::DuplicateLine:
    case ActionId::CopyLineUp:
    case ActionId::InsertLineBelow:
    case ActionId::InsertLineAbove:
    case ActionId::DeleteLine:
    case ActionId::IndentLines:
    case ActionId::OutdentLines:
    case ActionId::JoinLines:
    case ActionId::SortLinesAscending:
    case ActionId::SortLinesDescending:
      return first({editing(), setting(ShapingActionGateSettingKey(id))});
    case ActionId::ToggleTask:
      return first({editing(), Unless(active_editable_viewport != nullptr &&
                                          editor::AnyCaretLineIsATask(*active_editable_viewport),
                                      reason::kNoTaskOnTheLine)});
    case ActionId::ExpandSelection:
    case ActionId::ShrinkSelection:
    case ActionId::JumpToMatchingBracket:
      return viewing();
    case ActionId::AddCursorAtNextMatch:
    case ActionId::AddCursorAtAllMatches:
      return first({editing(), setting("editor.multicursor.add_at_match.enabled")});
    case ActionId::CompareToggleIgnoreWhitespace:
    case ActionId::CompareToggleShowWhitespace:
    case ActionId::CompareCopyHunkPatch:
    case ActionId::CompareCopyFilePatch:
    case ActionId::CompareCopyPath:
      return Unless(compare_tab() != nullptr, reason::kOpenADiff);
    case ActionId::MergeCopyIncoming:
    case ActionId::MergeCopyCurrent:
    case ActionId::MergeResetConflict:
    case ActionId::MergePreviousConflict:
    case ActionId::MergeNextConflict:
    case ActionId::MergeNextUnresolved: {
      const MergeTabState* tab = merge_tab();
      return tab == nullptr ? reason::kOpenAMerge : Unless(!tab->conflicts.empty(), reason::kNoConflicts);
    }
    case ActionId::MergeToggleBase:
    case ActionId::MergeMarkResolved:
    case ActionId::MergeOpenResult:
      return Unless(merge_tab() != nullptr, reason::kOpenAMerge);
    case ActionId::MergeReload:
    case ActionId::MergeKeepMyEdits: {
      const MergeTabState* tab = merge_tab();
      return tab == nullptr ? reason::kOpenAMerge
                            : Unless(tab->external_result_stale || (id == ActionId::MergeReload && tab->index_stale),
                                     reason::kResultIsCurrent);
    }
    case ActionId::CompareNextReviewFile:
    case ActionId::ComparePreviousReviewFile: {
      const CompareTabState* tab = compare_tab();
      return tab == nullptr ? reason::kOpenADiff : Unless(tab->review_files.size() > 1, reason::kOneReviewFile);
    }
    case ActionId::CompareNextChange:
    case ActionId::ComparePreviousChange: {
      const CompareTabState* tab = compare_tab();
      return tab == nullptr ? reason::kOpenADiff
                            : Unless(!tab->model.hunks.empty() || tab->review_files.size() > 1, reason::kNoChanges);
    }
    case ActionId::MarkBranchFileReviewed:
    case ActionId::UnmarkBranchFileReviewed:
    case ActionId::MarkBranchHunkReviewed:
    case ActionId::UnmarkBranchHunkReviewed:
    case ActionId::EditBranchReviewNote:
    case ActionId::AddReviewComment: {
      const CompareTabState* tab = compare_tab();
      return tab == nullptr ? reason::kOpenADiff : Unless(CompareTabTakesReviewMarks(*tab), reason::kNotAReview);
    }
    case ActionId::CopyBranchReviewNotes:
    case ActionId::TerminalInsertBranchReviewNotes:
      if (id == ActionId::TerminalInsertBranchReviewNotes && active_terminal_pane == nullptr) {
        return reason::kNoTerminal;
      }
      return Unless(operations_.review_comment_count != nullptr &&
                        operations_.review_comment_count(ReviewCommentMenuScope(context_.menu_state.tree_context_menu)) > 0,
                    reason::kNoReviewComments);
    case ActionId::ClearBranchReviewState:
    case ActionId::GitStageSelectedRanges:
    case ActionId::GitUnstageSelectedRanges:
    case ActionId::GitRevertSelectedRanges:
      return Unless(operations_.active_tab_is_compare(), reason::kOpenADiff);
    case ActionId::Fold:
    case ActionId::Unfold:
    case ActionId::ToggleFoldAtCursor:
    case ActionId::FoldAll:
    case ActionId::UnfoldAll:
      return first({viewing(), setting("editor.fold.enabled")});
    case ActionId::ToggleEditorFolding:
    case ActionId::ToggleEditorStickyScroll:
    case ActionId::ToggleEditorIndentGuides:
    case ActionId::ToggleEditorRenderWhitespace:
    case ActionId::ToggleEditorBracketMatchHighlight:
    case ActionId::ToggleEditorAutoClosePairs:
    case ActionId::ToggleEditorSurround:
    case ActionId::ToggleEditorSmartIndent:
    case ActionId::ToggleEditorToggleComment:
    case ActionId::ToggleEditorLineOps:
    case ActionId::ToggleEditorSortLines:
    case ActionId::ToggleEditorAddCursorAtMatch:
    case ActionId::ToggleEditorOccurrencesHighlight:
    case ActionId::ToggleEditorSearchCaseSensitive:
    case ActionId::ToggleEditorSnippets:
    case ActionId::ToggleEditorSaveTrim:
    case ActionId::ToggleEditorSaveEnsureNewline:
    case ActionId::ToggleEditorAutoDetectIndent:
      return reason::kRuns;
  }
  return reason::kRuns;
}

MenuContext ActionAvailability::CurrentMenuContext() const {
  MenuContext menu{
      .remote_project = context_.current_project_state.id.IsRemote(),
      .debugger_enabled = SettingEnabled(operations_, "debug.enabled", false),
      .debug_session = debug_.IsSessionActive(),
      .compare_selection = context_.current_project_state.compare_selection.has_value(),
      .tabs_to_the_left = context_.current_project_state.focused_group().active_tab_index > 0,
      .tabs_to_the_right = context_.current_project_state.focused_group().active_tab_index + 1 <
                           context_.current_project_state.focused_group().open_tabs.size(),
      .git = operations_.git_availability ? operations_.git_availability() : project::GitAvailability::Unknown,
  };
  if (const RemoteHostService* hosts = operations_.remote_hosts ? operations_.remote_hosts() : nullptr;
      menu.remote_project && hosts != nullptr) {
    const auto snapshot = hosts->SnapshotOf(context_.current_project_state.root);
    menu.host_connected =
        snapshot.has_value() && snapshot->state == project::remote::RemoteHostSession::State::Ready;
  }
  return menu;
}

}
