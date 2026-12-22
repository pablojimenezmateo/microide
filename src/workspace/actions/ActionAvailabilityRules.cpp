#include "workspace/actions/ActionAvailabilityRules.h"

#include <array>
#include <cstddef>
#include <initializer_list>
#include <optional>

#include "editor/ShapingActions.h"
#include "util/StringUtil.h"
#include "workspace/actions/ActionAvailabilityFacts.h"
#include "workspace/actions/ActionDisabledReasons.h"
#include "workspace/coordinators/WorkspaceTabCoordinator.h"
#include "workspace/debug/DebugService.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/services/AgentStatusService.h"
#include "workspace/services/LiveDockService.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/state/WorkspaceAgentState.h"

namespace microide::workspace {

namespace {

using Facts = ActionAvailabilityFacts;
using Id = ActionId;

std::string_view Always(const Facts&) { return reason::kRuns; }
std::string_view Project(const Facts& f) { return f.NeedsProject(); }
std::string_view Viewing(const Facts& f) { return f.NeedsFile(); }
std::string_view Editing(const Facts& f) { return f.NeedsEditor(); }
std::string_view Debugger(const Facts& f) { return f.NeedsDebugger(); }
std::string_view Session(const Facts& f) { return f.NeedsSession(); }
std::string_view Paused(const Facts& f) { return f.NeedsPausedProgram(); }
std::string_view CompareTab(const Facts& f) { return f.NeedsCompareTab(); }
std::string_view MergeTab(const Facts& f) { return f.NeedsMergeTab(); }

std::string_view CodeActions(const Facts& f) {
  return f.NeedsServerAnswer(f.operations.active_code_actions_available, "lsp.code_actions.enabled");
}
std::string_view Completion(const Facts& f) {
  return f.NeedsServerAnswer(f.operations.active_completion_available, "lsp.completion.enabled");
}
std::string_view References(const Facts& f) {
  return f.NeedsServerAnswer(f.operations.active_references_available, "lsp.find_references.enabled");
}
std::string_view Definition(const Facts& f) {
  return f.NeedsServerAnswer(f.operations.active_definition_available, "lsp.goto_definition.enabled");
}
std::string_view Formatting(const Facts& f) {
  return FirstReason({f.NeedsSavedFile(), f.NeedsLspFeature("lsp.formatting.enabled")});
}
std::string_view Rename(const Facts& f) {
  return FirstReason({f.NeedsSavedFile(), f.NeedsLspFeature("lsp.rename.enabled")});
}
std::string_view Navigation(const Facts& f) {
  return FirstReason({f.NeedsSavedFile(), f.NeedsLspFeature("lsp.navigation.enabled")});
}
std::string_view WorkspaceSymbol(const Facts& f) {
  return FirstReason({f.NeedsSavedFile(), f.NeedsLspFeature("lsp.workspace_symbol.enabled")});
}
std::string_view CallHierarchy(const Facts& f) {
  return FirstReason({f.NeedsSavedFile(), f.NeedsLspFeature("lsp.call_hierarchy.enabled")});
}
std::string_view SignatureHelp(const Facts& f) {
  return FirstReason({f.NeedsFile(), f.NeedsLspFeature("lsp.signature_help.enabled")});
}
std::string_view Snippets(const Facts& f) {
  return FirstReason({f.NeedsSavedFile(), f.NeedsSetting("editor.snippets.enabled")});
}

std::string_view StartOrContinue(const Facts& f) {
  const bool running = f.debug.IsSessionActive() && f.debug.SessionState() != DebugSession::State::Stopped;
  return FirstReason({f.NeedsDebugger(), Unless(!running, reason::kProgramRunning)});
}
std::string_view StepBack(const Facts& f) {
  return FirstReason({f.NeedsPausedProgram(), Unless(f.debug.SupportsStepBack(), reason::kNoStepBack)});
}
std::string_view Pause(const Facts& f) {
  const std::string_view why = f.NeedsSession();
  return !why.empty() ? why
                      : Unless(f.debug.SessionState() != DebugSession::State::Stopped, reason::kProgramPaused);
}
std::string_view SwitchSession(const Facts& f) {
  return FirstReason({f.NeedsDebugger(), Unless(f.debug.SessionCount() > 1, reason::kOneSession)});
}
std::string_view ToggleBreakpoint(const Facts& f) { return FirstReason({f.NeedsDebugger(), f.NeedsSavedFile()}); }

template <typename Model>
bool SelectedValueHas(const Model& model, std::string DebugVariableRowView::* text) {
  const auto& rows = model.Rows();
  const std::size_t index = model.SelectedRow();
  return index < rows.size() && !rows[index].is_placeholder && !rows[index].is_show_more &&
         !(rows[index].*text).empty();
}
std::string_view SelectedDebugValue(const Facts& f, std::string DebugVariableRowView::* text) {
  const ProjectWorkspaceState& state = f.state();
  const DebugPaneMode mode = state.debug_pane.mode;
  const bool ready = (mode == DebugPaneMode::Variables && SelectedValueHas(state.debug_variables, text)) ||
                     (mode == DebugPaneMode::Watch && SelectedValueHas(state.debug_watch, text));
  return FirstReason({f.NeedsDebugger(), Unless(ready, reason::kNoValueSelected)});
}
std::string_view CopyValue(const Facts& f) { return SelectedDebugValue(f, &DebugVariableRowView::display_value); }
std::string_view AddToWatch(const Facts& f) { return SelectedDebugValue(f, &DebugVariableRowView::display_name); }

std::string_view AcceptConflictSide(const Facts& f) {
  const auto& git = f.state().sidebar.git;
  const EditorGroup& group = f.focused_group();
  return Unless((group.has_active_tab() && group.active_tab().merge.has_value()) ||
                    (git.selected_index < git.entries.size() && git.entries[git.selected_index].conflicted),
                reason::kNoConflictSelected);
}
std::string_view SelectedChange(const Facts& f, bool (*runs)(const GitSidebarActionAvailability&)) {
  const auto& git = f.state().sidebar.git;
  if (git.selected_index >= git.entries.size()) {
    return reason::kSelectAChange;
  }
  return Unless(runs(GitSidebarActionAvailabilityForEntry(git.entries[git.selected_index], git.repo_available,
                                                          git.supports_mutations)),
                reason::kNotForThisChange);
}
std::string_view OpenChanges(const Facts& f) {
  return SelectedChange(f, [](const GitSidebarActionAvailability& entry) { return entry.default_view; });
}
std::string_view OpenChangedFile(const Facts& f) {
  return SelectedChange(f, [](const GitSidebarActionAvailability& entry) { return entry.open_file; });
}
std::string_view StageOrUnstage(const Facts& f) {
  return SelectedChange(f, [](const GitSidebarActionAvailability& entry) { return entry.stage || entry.unstage; });
}
std::string_view DiscardChange(const Facts& f) {
  return SelectedChange(f, [](const GitSidebarActionAvailability& entry) { return entry.discard; });
}
std::string_view StageAll(const Facts& f) {
  return Unless(CanStageAllGitEntries(f.state().sidebar.git), reason::kNothingToStage);
}
std::string_view DiscardAll(const Facts& f) {
  return Unless(CanDiscardAllGitEntries(f.state().sidebar.git), reason::kNothingToDiscard);
}
std::string_view InitRepository(const Facts& f) {
  const bool repository =
      f.operations.git_availability && f.operations.git_availability() == project::GitAvailability::Repository;
  return FirstReason({f.NeedsProject(), Unless(!repository, reason::kAlreadyARepository)});
}

std::string_view AnyTab(const Facts& f) { return Unless(!f.focused_group().open_tabs.empty(), reason::kNoTabs); }
std::string_view AnyTabOfAProject(const Facts& f) { return FirstReason({f.NeedsProject(), AnyTab(f)}); }
std::string_view OtherTab(const Facts& f) {
  return Unless(f.focused_group().open_tabs.size() > 1, reason::kNoOtherTab);
}
std::string_view TabToTheRight(const Facts& f) {
  const EditorGroup& group = f.focused_group();
  return FirstReason(
      {AnyTab(f), Unless(group.active_tab_index + 1 < group.open_tabs.size(), reason::kNoTabToTheRight)});
}
std::string_view TabToTheLeft(const Facts& f) {
  return FirstReason({AnyTab(f), Unless(f.focused_group().active_tab_index > 0, reason::kNoTabToTheLeft)});
}
std::string_view TabToGroup(const Facts& f) {
  return FirstReason({Unless(f.state().editor_groups.size() > 1, reason::kOneGroup), AnyTab(f)});
}
std::string_view Revert(const Facts& f) {
  const editor::TextViewport* viewport = f.editable_viewport();
  return FirstReason(
      {f.NeedsProject(), f.NeedsSavedFile(), Unless(viewport == nullptr || viewport->dirty(), reason::kNothingUnsaved)});
}
std::string_view SaveAll(const Facts& f) {
  const bool unsaved = std::ranges::any_of(f.state().editor_groups, [](const EditorGroup& group) {
    return std::ranges::any_of(group.open_tabs, [](const TabEntry& tab) { return TabCountsAsUnsaved(tab); });
  });
  return Unless(unsaved, reason::kNothingUnsaved);
}
std::string_view Save(const Facts& f) {
  const CompareTabState* diff = f.operations.active_tab_is_compare() ? f.compare_tab() : nullptr;
  return Unless(f.operations.active_tab_is_editor() || f.operations.active_tab_is_merge() ||
                    (diff != nullptr && diff->right_editable),
                reason::kNothingToSave);
}
std::string_view SaveAs(const Facts& f) { return FirstReason({f.NeedsProject(), f.NeedsEditor()}); }
std::string_view ReopenClosed(const Facts& f) {
  return FirstReason({f.NeedsProject(), Unless(!f.state().recently_closed_editors.empty(), reason::kNoClosedEditor)});
}
std::string_view EditorTab(const Facts& f) {
  return Unless(f.operations.active_tab_is_editor(), reason::kNotAnEditor);
}
std::string_view EditorTabOrGroups(const Facts& f) {
  return Unless(f.operations.active_tab_is_editor() || f.operations.editor_group_count() > 1, reason::kNotAnEditor);
}
std::string_view OtherGroup(const Facts& f) {
  return Unless(f.operations.editor_group_count() > 1, reason::kOneGroup);
}
std::string_view Split(const Facts& f, bool EditorSplitRoom::* side) {
  if (!f.operations.active_tab_is_editor()) {
    return reason::kNotAnEditor;
  }
  if (f.operations.editor_group_count() >= kMaxEditorGroups) {
    return reason::kMostGroupsOpen;
  }
  return Unless(!f.operations.editor_split_room || f.operations.editor_split_room().*side, reason::kNoRoomToSplit);
}
std::string_view SplitRight(const Facts& f) { return Split(f, &EditorSplitRoom::beside); }
std::string_view SplitDown(const Facts& f) { return Split(f, &EditorSplitRoom::stacked); }
std::string_view MarkdownView(const Facts& f) {
  const editor::TextViewport* viewport = f.operations.active_tab_is_editor() ? f.viewport() : nullptr;
  return Unless(viewport != nullptr && viewport->language_id() == "markdown", reason::kNotMarkdown);
}
std::string_view Back(const Facts& f) {
  return FirstReason({f.NeedsProject(), Unless(f.state().navigation_history.CanGoBack(), reason::kNothingToGoBackTo)});
}
std::string_view Forward(const Facts& f) {
  return FirstReason(
      {f.NeedsProject(), Unless(f.state().navigation_history.CanGoForward(), reason::kNothingToGoForwardTo)});
}

std::string_view TreeFile(const Facts& f) {
  return f.NeedsTreeTarget({TreeContextTargetKind::File}, reason::kSelectAFile);
}
std::string_view TreeFolder(const Facts& f) {
  return f.NeedsTreeTarget(
      {TreeContextTargetKind::Directory, TreeContextTargetKind::Root, TreeContextTargetKind::Background},
      reason::kSelectAFolder);
}
std::string_view TreeEntry(const Facts& f) {
  return f.NeedsTreeTarget({TreeContextTargetKind::File, TreeContextTargetKind::Directory},
                           reason::kSelectAFileOrFolder);
}
std::string_view TreePaste(const Facts& f) {
  return FirstReason(
      {f.NeedsProject(), Unless(f.state().sidebar.tree_clipboard.has_value(), reason::kNothingCutOrCopied)});
}
std::string_view TreeCollapse(const Facts& f) {
  return FirstReason({f.NeedsProject(), Unless(f.state().directory_tree.CanCollapseAll(), reason::kTreeCollapsed)});
}
std::string_view TextToCompare(const Facts& f) {
  const editor::TextViewport* viewport = f.viewport();
  return Unless((viewport != nullptr && !viewport->is_placeholder()) || f.tree_target() == TreeContextTargetKind::File,
                reason::kOpenAFile);
}
std::string_view CompareWithSelected(const Facts& f) {
  return FirstReason({Unless(f.state().compare_selection.has_value(), reason::kNothingSelectedForCompare),
                      Unless(f.viewport() != nullptr || f.tree_target() == TreeContextTargetKind::File,
                             reason::kOpenAFile)});
}
std::string_view AnyPath(const Facts& f) {
  return Unless(!f.operations.resolve_tree_action_path(ActionSource::ContextMenu).empty() ||
                    !f.active_tab_path().empty(),
                reason::kNoPath);
}
std::string_view FileManager(const Facts& f) {
  return FirstReason({Unless(!f.state().id.IsRemote(), reason::kFilesAreOnTheHost), AnyPath(f)});
}
std::string_view RevealInTree(const Facts& f) {
  const TreeContextMenuState& menu = f.context.menu_state.tree_context_menu;
  return FirstReason({f.NeedsProject(), Unless((menu.open && !menu.path.empty()) || !f.active_tab_path().empty(),
                                               reason::kNoPath)});
}
std::string_view RelativePath(const Facts& f) {
  if (!f.has_root()) {
    return reason::kOpenAFolder;
  }
  const std::filesystem::path tree_path = f.operations.resolve_tree_action_path(ActionSource::ContextMenu);
  const std::filesystem::path path = !tree_path.empty() ? tree_path : f.active_tab_path();
  return path.empty() ? reason::kNoPath : Unless(path != f.state().root, reason::kProjectRootItself);
}
std::string_view OtherProject(const Facts& f) {
  return FirstReason({f.NeedsProject(), Unless(f.context.project_catalog.entries.size() > 1, reason::kOneProject)});
}
std::string_view AnyTest(const Facts& f) {
  return Unless(!f.state().sidebar.tests.entries.empty(), reason::kNoTests);
}
std::string_view Dock(const Facts& f) { return Unless(LiveDockService::Present(f.context), reason::kNoDock); }
std::string_view SidebarDetail(const Facts& f) {
  return Unless(SidebarShowsDetail(f.state().sidebar), reason::kNothingToGoBackTo);
}

std::string_view NoteVersion(const Facts& f) {
  const CompareTabState* tab = f.compare_tab();
  return Unless(tab != nullptr && tab->note_version, reason::kOpenANoteVersion);
}
std::optional<std::filesystem::path> CommandNote(const Facts& f) {
  return NoteCommandTarget(f.state(), f.context.menu_state.tree_context_menu, f.active_tab_path());
}
std::string_view Note(const Facts& f) { return Unless(CommandNote(f).has_value(), reason::kSelectANote); }
std::string_view NoteReminder(const Facts& f) {
  const std::optional<std::filesystem::path> note = CommandNote(f);
  if (!note.has_value()) {
    return reason::kSelectANote;
  }
  const NoteReminderService* reminders = f.operations.note_reminders ? f.operations.note_reminders() : nullptr;
  const NoteReminderService::Reminder* reminder = reminders != nullptr ? reminders->Find(*note) : nullptr;
  return Unless(reminder != nullptr && reminder->due != 0, reason::kNoReminder);
}
std::string_view NoteOrFolder(const Facts& f) {
  return FirstReason(
      {f.NeedsProject(),
       Unless(NoteOrFolderCommandTarget(f.state(), f.context.menu_state.tree_context_menu, f.active_tab_path())
                  .has_value(),
              reason::kSelectANoteOrFolder)});
}
std::string_view NotesHub(const Facts& f) {
  const std::optional<std::string> hub =
      f.operations.get_setting_value ? f.operations.get_setting_value("notes.sync_host") : std::nullopt;
  return Unless(hub.has_value() && !util::TrimAsciiWhitespaceView(*hub).empty(), reason::kNotesSyncOff);
}

std::string_view RemoteProject(const Facts& f) {
  return Unless(f.state().id.IsRemote(), reason::kNotARemoteProject);
}
std::string_view ConnectedHost(const Facts& f) {
  return Unless(f.hosts() != nullptr && f.hosts()->HasOpenProject(), reason::kConnectToAHost);
}
std::string_view HostSignIn(const Facts& f) {
  return Unless(f.hosts() != nullptr && f.hosts()->AwaitsSignIn(), reason::kNoHostAwaitsSignIn);
}
std::string_view ForwardedPort(const Facts& f) {
  return Unless(f.hosts() != nullptr && f.hosts()->HasForwardedPort(), reason::kNoPortForwarded);
}
std::string_view RemoteFile(const Facts& f) {
  return FirstReason({RemoteProject(f), Unless(!f.active_tab_path().empty(), reason::kOpenAFile)});
}
std::string_view RemovableMirror(const Facts& f) {
  return Unless(f.hosts() != nullptr ? f.hosts()->HasRemovableMirror()
                                     : f.operations.has_remote_recent && f.operations.has_remote_recent(),
                reason::kNoClosedRemoteProject);
}

std::string_view Terminal(const Facts& f) { return Unless(f.terminal() != nullptr, reason::kNoTerminal); }
std::string_view OtherTerminal(const Facts& f) {
  return Unless(f.state().terminal_tabs.size() > 1, reason::kOneTerminal);
}
std::string_view WaitingAgent(const Facts& f) {
  return Unless(AgentStatusService::MostUrgent(AgentProjects{.catalog = f.context.project_catalog, .current = f.state()})
                    .has_value(),
                reason::kNoAgentWaiting);
}
std::string_view TerminalAlert(const Facts& f) {
  const auto rang = [](const ProjectWorkspaceState& project) {
    return std::ranges::any_of(project.terminal_tabs,
                               [](const auto& tab) { return tab != nullptr && TerminalTabWantsAttention(*tab); });
  };
  const auto& catalog = f.context.project_catalog;
  for (std::size_t i = 0; i < catalog.entries.size(); ++i) {
    if (i != catalog.active_index && catalog.entries[i] != nullptr && rang(*catalog.entries[i])) {
      return reason::kRuns;
    }
  }
  return Unless(rang(f.state()), reason::kNoTerminalAlert);
}
std::string_view Relaunch(const Facts& f) {
  const TerminalPaneState* terminal = f.terminal();
  if (terminal == nullptr) {
    return reason::kNoTerminal;
  }
  if (terminal->session.host_status().shell_returns_with_link) {
    return reason::kHostUnreachable;
  }
  return Unless(TerminalPanelService::CanRelaunch(*terminal), reason::kTerminalRunning);
}
std::string_view FinishedCommand(const Facts& f) {
  return Unless(TerminalPanelService::HasLastCommand(f.state()), reason::kNoFinishedCommand);
}
std::string_view Reference(const Facts& f) {
  const editor::TextViewport* viewport = f.viewport();
  return viewport == nullptr ? reason::kOpenAFile : Unless(!viewport->path().empty(), reason::kSaveTheFileFirst);
}
std::string_view ReferenceToTerminal(const Facts& f) { return FirstReason({Reference(f), Terminal(f)}); }

std::string_view AnySelection(const Facts& f) {
  return Unless(f.viewport() != nullptr || f.operations.active_single_line_text_has_selection() ||
                    (f.state().surface.focus == FocusTarget::Panel && TerminalPanelService::HasSelection(f.state())),
                reason::kNothingSelected);
}
std::string_view Cut(const Facts& f) {
  return f.operations.active_single_line_text_has_selection() ? reason::kRuns : f.NeedsEditor();
}
std::string_view SelectAll(const Facts& f) { return f.typing_in_an_input() ? reason::kRuns : f.NeedsFile(); }
std::string_view TypeText(const Facts& f) {
  const bool in_terminal = f.state().surface.focus == FocusTarget::Panel && f.terminal() != nullptr;
  return f.typing_in_an_input() || in_terminal ? reason::kRuns : f.NeedsEditor();
}
std::string_view ShapeLines(const Facts& f) {
  return FirstReason({f.NeedsEditor(), f.NeedsSetting(ShapingActionGateSettingKey(f.id))});
}
std::string_view TaskItem(const Facts& f) {
  const editor::TextViewport* viewport = f.editable_viewport();
  return FirstReason({f.NeedsEditor(), Unless(viewport != nullptr && editor::AnyCaretLineIsATask(*viewport),
                                              reason::kNoTaskOnTheLine)});
}
std::string_view CursorAtMatch(const Facts& f) {
  return FirstReason({f.NeedsEditor(), f.NeedsSetting("editor.multicursor.add_at_match.enabled")});
}
std::string_view Folding(const Facts& f) {
  return FirstReason({f.NeedsFile(), f.NeedsSetting("editor.fold.enabled")});
}

std::string_view AnyConflict(const Facts& f) {
  const MergeTabState* tab = f.merge_tab();
  return FirstReason({f.NeedsMergeTab(), Unless(tab == nullptr || !tab->conflicts.empty(), reason::kNoConflicts)});
}
std::string_view StaleResult(const Facts& f) {
  const MergeTabState* tab = f.merge_tab();
  return FirstReason({f.NeedsMergeTab(), Unless(tab == nullptr || tab->external_result_stale, reason::kResultIsCurrent)});
}
std::string_view StaleResultOrIndex(const Facts& f) {
  const MergeTabState* tab = f.merge_tab();
  return FirstReason({f.NeedsMergeTab(), Unless(tab == nullptr || tab->external_result_stale || tab->index_stale,
                                                reason::kResultIsCurrent)});
}
std::string_view OtherReviewFile(const Facts& f) {
  const CompareTabState* tab = f.compare_tab();
  return FirstReason(
      {f.NeedsCompareTab(), Unless(tab == nullptr || tab->review_files.size() > 1, reason::kOneReviewFile)});
}
std::string_view AnyChange(const Facts& f) {
  const CompareTabState* tab = f.compare_tab();
  return FirstReason(
      {f.NeedsCompareTab(),
       Unless(tab == nullptr || !tab->model.hunks.empty() || tab->review_files.size() > 1, reason::kNoChanges)});
}
std::string_view ReviewMarks(const Facts& f) {
  const CompareTabState* tab = f.compare_tab();
  return FirstReason(
      {f.NeedsCompareTab(), Unless(tab == nullptr || CompareTabTakesReviewMarks(*tab), reason::kNotAReview)});
}
std::string_view ReviewComments(const Facts& f) {
  const bool any = f.operations.review_comment_count &&
                   f.operations.review_comment_count(
                       ReviewCommentMenuScope(f.context.menu_state.tree_context_menu)) > 0;
  return Unless(any, reason::kNoReviewComments);
}
std::string_view ReviewCommentsToTerminal(const Facts& f) { return FirstReason({Terminal(f), ReviewComments(f)}); }
std::string_view DiffInFront(const Facts& f) {
  return Unless(f.operations.active_tab_is_compare(), reason::kOpenADiff);
}

class RuleTable {
 public:
  consteval void Assign(ActionAvailabilityRule rule, std::initializer_list<ActionId> ids) {
    for (const ActionId id : ids) {
      ActionAvailabilityRule& slot = rules_.at(static_cast<std::size_t>(id));
      if (slot != nullptr) {
        throw "an action has two availability rules";
      }
      slot = rule;
    }
  }
  consteval void RequireEveryAction() const {
    for (const ActionAvailabilityRule rule : rules_) {
      if (rule == nullptr) {
        throw "an action has no availability rule";
      }
    }
  }
  constexpr ActionAvailabilityRule operator[](ActionId id) const { return rules_[static_cast<std::size_t>(id)]; }

 private:
  std::array<ActionAvailabilityRule, kActionIdCount> rules_{};
};

consteval void AddLanguageRules(RuleTable& table) {
  table.Assign(CodeActions, {Id::CodeActions});
  table.Assign(Completion, {Id::Completion});
  table.Assign(References, {Id::FindReferences});
  table.Assign(Definition, {Id::GoToDefinition});
  table.Assign(Formatting, {Id::FormatDocument});
  table.Assign(Rename, {Id::RenameSymbol});
  table.Assign(Navigation, {Id::GoToTypeDefinition, Id::GoToImplementation, Id::GoToDeclaration});
  table.Assign(WorkspaceSymbol, {Id::WorkspaceSymbol});
  table.Assign(CallHierarchy, {Id::CallHierarchy});
  table.Assign(SignatureHelp, {Id::SignatureHelp});
  table.Assign(Snippets, {Id::InsertSnippet});
}

consteval void AddEditRules(RuleTable& table) {
  table.Assign(Editing, {Id::FormatJson, Id::Redo, Id::Undo, Id::ShowHover, Id::LineEnding, Id::Indentation,
                         Id::ColumnSelectUp, Id::ColumnSelectDown, Id::ColumnSelectLeft, Id::ColumnSelectRight,
                         Id::AddCursorAbove, Id::AddCursorBelow, Id::AddCursorsToLineEnds});
  table.Assign(Viewing, {Id::FindNext, Id::FindPrevious, Id::GoToSymbolInEditor, Id::LanguageMode,
                         Id::GoToNextDiagnostic, Id::GoToPreviousDiagnostic, Id::CopySelectionWithContext,
                         Id::ExpandSelection, Id::ShrinkSelection, Id::JumpToMatchingBracket});
  table.Assign(Reference, {Id::CopyReference});
  table.Assign(AnySelection, {Id::CopySelection});
  table.Assign(Cut, {Id::CutSelection});
  table.Assign(SelectAll, {Id::SelectAll});
  table.Assign(Always, {Id::PressKey, Id::Pointer, Id::Compose, Id::IndentWidth, Id::SoftTabs, Id::Wrap, Id::TabSize,
                        Id::ToggleEditorFolding, Id::ToggleEditorStickyScroll, Id::ToggleEditorIndentGuides,
                        Id::ToggleEditorRenderWhitespace, Id::ToggleEditorBracketMatchHighlight,
                        Id::ToggleEditorAutoClosePairs, Id::ToggleEditorSurround, Id::ToggleEditorSmartIndent,
                        Id::ToggleEditorToggleComment, Id::ToggleEditorLineOps, Id::ToggleEditorSortLines,
                        Id::ToggleEditorAddCursorAtMatch, Id::ToggleEditorOccurrencesHighlight,
                        Id::ToggleEditorSearchCaseSensitive, Id::ToggleEditorSnippets, Id::ToggleEditorSaveTrim,
                        Id::ToggleEditorSaveEnsureNewline, Id::ToggleEditorAutoDetectIndent});
  table.Assign(TypeText, {Id::InsertText, Id::PasteClipboard});
  table.Assign(ShapeLines, {Id::ToggleLineComment, Id::ToggleBlockComment, Id::MoveLineUp, Id::MoveLineDown,
                            Id::DuplicateLine, Id::CopyLineUp, Id::InsertLineBelow, Id::InsertLineAbove, Id::DeleteLine,
                            Id::IndentLines, Id::OutdentLines, Id::JoinLines, Id::SortLinesAscending,
                            Id::SortLinesDescending});
  table.Assign(TaskItem, {Id::ToggleTask});
  table.Assign(CursorAtMatch, {Id::AddCursorAtNextMatch, Id::AddCursorAtAllMatches});
  table.Assign(Folding, {Id::Fold, Id::Unfold, Id::ToggleFoldAtCursor, Id::FoldAll, Id::UnfoldAll});
}

consteval void AddTabRules(RuleTable& table) {
  table.Assign(AnyTab, {Id::CloseActiveTab, Id::CloseAllTabs});
  table.Assign(Revert, {Id::RevertFile});
  table.Assign(SaveAll, {Id::SaveAll});
  table.Assign(OtherTab, {Id::CloseOtherTabs});
  table.Assign(TabToTheRight, {Id::CloseTabsToRight});
  table.Assign(TabToTheLeft, {Id::CloseTabsToLeft});
  table.Assign(TabToGroup, {Id::TabToGroup});
  table.Assign(EditorTabOrGroups, {Id::Goto, Id::FocusEditorGroup});
  table.Assign(Back, {Id::NavigateBack});
  table.Assign(Forward, {Id::NavigateForward});
  table.Assign(SaveAs, {Id::SaveAs});
  table.Assign(ReopenClosed, {Id::ReopenClosedEditor});
  table.Assign(EditorTab, {Id::Jump, Id::ReplaceInBuffer, Id::Reopen, Id::Search});
  table.Assign(MarkdownView, {Id::ToggleMarkdownView});
  table.Assign(SplitRight, {Id::SplitEditorRight});
  table.Assign(SplitDown, {Id::SplitEditorDown});
  table.Assign(OtherGroup, {Id::FocusOtherGroup, Id::FocusEditorGroupLeft, Id::FocusEditorGroupRight,
                            Id::FocusEditorGroupUp, Id::FocusEditorGroupDown, Id::MoveEditorGroupLeft,
                            Id::MoveEditorGroupRight, Id::MoveEditorGroupUp, Id::MoveEditorGroupDown, Id::CloseGroup});
  table.Assign(Save, {Id::Save});
  table.Assign(AnyTabOfAProject, {Id::TabMove, Id::TabSwitch});
}

consteval void AddTreeRules(RuleTable& table) {
  table.Assign(TreeFile, {Id::CompareHead, Id::OpenSelectedTreeItem, Id::OpenSelectedTreeItemInNewTab});
  table.Assign(TextToCompare, {Id::SelectForCompare, Id::CompareWithClipboard});
  table.Assign(CompareWithSelected, {Id::CompareWithSelected});
  table.Assign(TreeFolder, {Id::CreateDirectory, Id::CreateFile, Id::FindInFolder, Id::OpenTerminalHere});
  table.Assign(TreeEntry, {Id::DeletePath, Id::TreeCut, Id::TreeCopy, Id::RenamePath});
  table.Assign(TreePaste, {Id::TreePaste});
  table.Assign(Project, {Id::BrowseFolder, Id::Tree, Id::TreeRefresh, Id::Reveal});
  table.Assign(TreeCollapse, {Id::TreeCollapseAll});
  table.Assign(FileManager, {Id::RevealInFileManager});
  table.Assign(AnyPath, {Id::CopyAbsolutePath});
  table.Assign(RevealInTree, {Id::RevealInFileTree});
  table.Assign(RelativePath, {Id::CopyRelativePath});
}

consteval void AddProjectRules(RuleTable& table) {
  table.Assign(Project, {Id::GoToNextProblemInFiles, Id::GoToPreviousProblemInFiles, Id::Open, Id::ProjectClose,
                         Id::ProjectCopyAbsolutePath, Id::ProjectSearch, Id::ProjectReplace, Id::ProjectSearchRefresh,
                         Id::ProjectSearchToggleCountAll, Id::ProjectSearchToggleDetails, Id::Tab, Id::PanelToggle,
                         Id::PanelToggleMaximized, Id::PanelTabSelect});
  table.Assign(Always, {Id::Colorscheme, Id::ToggleFullscreen, Id::ToggleColorTheme, Id::ThemeReload, Id::Files,
                        Id::OpenCommandPalette, Id::FocusNotifications, Id::NotificationAction, Id::BannerAction,
                        Id::ShowOutput, Id::OpenUrl, Id::CancelSaveWait, Id::OpenHelpAbout, Id::OpenKeyboardShortcuts,
                        Id::OpenSettings, Id::SetSetting, Id::PluginsReload, Id::ProjectOpen, Id::Quit,
                        Id::SidebarClose, Id::SidebarHide, Id::SidebarShow, Id::SidebarToggle, Id::Focus,
                        Id::FocusNextPart, Id::FocusPreviousPart, Id::SidebarWidth, Id::TestsDiscover, Id::UiScale,
                        Id::ToggleLayoutMode, Id::ToggleStatusBar});
  table.Assign(Dock, {Id::DockToggle});
  table.Assign(SidebarDetail, {Id::SidebarBack});
  table.Assign(OtherProject, {Id::ProjectNext, Id::ProjectPrev, Id::ProjectSwitch});
  table.Assign(AnyTest, {Id::TestsRun});
}

consteval void AddGitRules(RuleTable& table) {
  table.Assign(AcceptConflictSide, {Id::GitAcceptCurrent, Id::GitAcceptIncoming});
  table.Assign(OpenChanges, {Id::GitOpenChanges});
  table.Assign(OpenChangedFile, {Id::GitOpenFileEntry});
  table.Assign(StageOrUnstage, {Id::GitStageToggleEntry});
  table.Assign(DiscardChange, {Id::GitDiscardEntry});
  table.Assign(Project, {Id::GitRefresh, Id::GitSwitchBranch, Id::GitWorktrees, Id::GitCommits, Id::GitCreateBranch,
                         Id::GitFetch, Id::GitPull, Id::GitPush, Id::GitPublishBranch, Id::GitAddRemote, Id::GitSync,
                         Id::GitStash, Id::GitStashPop, Id::GitCommit});
  table.Assign(StageAll, {Id::GitStageAll});
  table.Assign(DiscardAll, {Id::GitDiscardAll});
  table.Assign(InitRepository, {Id::GitInit});
}

consteval void AddCompareRules(RuleTable& table) {
  table.Assign(Always, {Id::CompareFiles});
  table.Assign(Project, {Id::Compare, Id::Merge, Id::ReviewConflicts, Id::ReviewBranch, Id::ReviewCommit,
                         Id::ReviewCheckpoint, Id::ReviewCheckpointMark});
  table.Assign(CompareTab, {Id::CompareToggleIgnoreWhitespace, Id::CompareToggleShowWhitespace,
                            Id::CompareCopyHunkPatch, Id::CompareCopyFilePatch, Id::CompareCopyPath});
  table.Assign(AnyConflict, {Id::MergeCopyIncoming, Id::MergeCopyCurrent, Id::MergeResetConflict,
                             Id::MergePreviousConflict, Id::MergeNextConflict, Id::MergeNextUnresolved});
  table.Assign(MergeTab, {Id::MergeToggleBase, Id::MergeMarkResolved, Id::MergeOpenResult});
  table.Assign(StaleResultOrIndex, {Id::MergeReload});
  table.Assign(StaleResult, {Id::MergeKeepMyEdits});
  table.Assign(OtherReviewFile, {Id::CompareNextReviewFile, Id::ComparePreviousReviewFile});
  table.Assign(AnyChange, {Id::CompareNextChange, Id::ComparePreviousChange});
  table.Assign(ReviewMarks, {Id::MarkBranchFileReviewed, Id::UnmarkBranchFileReviewed, Id::MarkBranchHunkReviewed,
                             Id::UnmarkBranchHunkReviewed, Id::EditBranchReviewNote, Id::AddReviewComment});
  table.Assign(ReviewComments, {Id::CopyBranchReviewNotes});
  table.Assign(ReviewCommentsToTerminal, {Id::TerminalInsertBranchReviewNotes});
  table.Assign(DiffInFront, {Id::ClearBranchReviewState, Id::GitStageSelectedRanges, Id::GitUnstageSelectedRanges,
                             Id::GitRevertSelectedRanges});
}

consteval void AddDebugRules(RuleTable& table) {
  table.Assign(Always, {Id::DebugToggleEnabled});
  table.Assign(Debugger, {Id::StartDebugging, Id::PickLaunchConfig, Id::DebugBreakpointEditCondition,
                          Id::DebugBreakpointEditHitCondition, Id::DebugBreakpointEditLogMessage,
                          Id::DebugBreakpointClearCondition, Id::DebugBreakpointToggleEnabled,
                          Id::DebugBreakpointRemove, Id::BreakpointSet, Id::BreakpointRemove, Id::BreakpointEnable,
                          Id::BreakpointDisable, Id::BreakpointCondition, Id::BreakpointHitCondition,
                          Id::BreakpointLogMessage, Id::BreakpointClear, Id::BreakpointFunctionAdd,
                          Id::BreakpointFunctionRemove, Id::BreakpointFunctionToggle, Id::BreakpointFunctionCondition,
                          Id::BreakpointExceptionCondition, Id::DebugLaunch, Id::DebugRun, Id::DebugPaneToggle,
                          Id::DebugPaneShowCallStack, Id::DebugPaneShowVariables, Id::DebugPaneShowWatch,
                          Id::DebugPaneShowBreakpoints, Id::DebugShowOutput});
  table.Assign(Session, {Id::StopDebugging, Id::DebugRestart, Id::DebugStopAllSessions, Id::DebugConsoleRepl});
  table.Assign(StartOrContinue, {Id::DebugStartOrContinue});
  table.Assign(Paused, {Id::DebugContinue, Id::DebugStepOver, Id::DebugStepIn, Id::DebugStepOut});
  table.Assign(StepBack, {Id::DebugReverseContinue, Id::DebugStepBack});
  table.Assign(Pause, {Id::DebugPause});
  table.Assign(SwitchSession, {Id::DebugSwitchSession});
  table.Assign(ToggleBreakpoint, {Id::BreakpointToggle});
  table.Assign(CopyValue, {Id::DebugCopyValue});
  table.Assign(AddToWatch, {Id::DebugAddToWatch});
}

consteval void AddTerminalRules(RuleTable& table) {
  table.Assign(Project, {Id::Term, Id::TerminalFind, Id::TerminalRename, Id::TerminalToggle});
  table.Assign(Terminal, {Id::TermClose, Id::TerminalSelectAll, Id::TerminalSplit, Id::TerminalFocusPaneLeft,
                          Id::TerminalFocusPaneRight});
  table.Assign(OtherTerminal, {Id::TerminalNext, Id::TerminalPrev});
  table.Assign(WaitingAgent, {Id::AgentsFocus});
  table.Assign(TerminalAlert, {Id::TerminalNextAlert});
  table.Assign(Relaunch, {Id::TerminalRelaunch});
  table.Assign(FinishedCommand, {Id::CopyLastTerminalCommand});
  table.Assign(ReferenceToTerminal, {Id::TerminalInsertReference});
}

consteval void AddNotesRules(RuleTable& table) {
  table.Assign(Project, {Id::QuickNote, Id::NewNote, Id::NewNoteFolder, Id::GoToNote, Id::OpenNote});
  table.Assign(NoteVersion, {Id::RestoreNoteVersion, Id::ReplaceNoteWithVersion});
  table.Assign(Note, {Id::RemindAboutNote, Id::NoteHistory});
  table.Assign(NoteReminder, {Id::RemoveNoteReminder});
  table.Assign(Always, {Id::SnoozeNoteReminder, Id::AcknowledgeNoteReminder, Id::ApproveHeldNotes, Id::KeepHeldNotes});
  table.Assign(NotesHub, {Id::SyncNotes, Id::ShowWaitingNotes});
  table.Assign(NoteOrFolder, {Id::RenameNote, Id::DeleteNote, Id::MoveNote});
}

consteval void AddRemoteRules(RuleTable& table) {
  table.Assign(Always, {Id::RemoteOpenFolder, Id::RemoteResolveConflict, Id::RemoteResolveAllConflicts,
                        Id::RemoteBlockedSave, Id::RemoteAttachHostTerminals, Id::RemoteCloseHostTerminals,
                        Id::RemoteCopyCommand, Id::RemoteClearHostChanges, Id::RemoteOpenOfferedSession,
                        Id::RemoteApplyHeldDeletes});
  table.Assign(RemoteProject, {Id::RemoteOpenLocalTerminal, Id::RemoteShowHostChanges, Id::RemoteShowConflicts});
  table.Assign(ConnectedHost, {Id::RemoteShowStatus, Id::RemoteEndHostProcess, Id::RemoteShowLog, Id::RemoteStopServer,
                               Id::RemoteRestartServer, Id::RemoteDisconnect, Id::RemoteReconnect,
                               Id::RemoteForwardPort});
  table.Assign(HostSignIn, {Id::RemoteSignIn});
  table.Assign(ForwardedPort, {Id::RemoteUnforwardPort});
  table.Assign(RemoteFile, {Id::RemoteFileHistory});
  table.Assign(RemovableMirror, {Id::RemoteRemoveMirror});
}

constexpr RuleTable kRules = [] {
  RuleTable table;
  AddLanguageRules(table);
  AddEditRules(table);
  AddTabRules(table);
  AddTreeRules(table);
  AddProjectRules(table);
  AddGitRules(table);
  AddCompareRules(table);
  AddDebugRules(table);
  AddTerminalRules(table);
  AddNotesRules(table);
  AddRemoteRules(table);
  table.RequireEveryAction();
  return table;
}();

}

ActionAvailabilityRule ActionAvailabilityRuleFor(ActionId id) { return kRules[id]; }

}
