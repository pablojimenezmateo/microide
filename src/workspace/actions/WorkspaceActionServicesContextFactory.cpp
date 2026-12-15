#include "workspace/services/ThemeService.h"
#include "workspace/services/LiveDockService.h"
#include "workspace/shell/WorkspaceShell.h"

#include "workspace/services/TerminalPanelService.h"

#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "util/StringUtil.h"
#include "workspace/git/MergeResolverContext.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/actions/WorkspaceActionServices.h"
#include "workspace/SettingFlags.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/coordinators/WorkspaceCommandLineCoordinator.h"
#include "workspace/coordinators/WorkspaceDirtyPromptCoordinator.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/coordinators/WorkspacePathMutationCoordinator.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/services/CompareReviewService.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/git/ReviewSessionCoordinator.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"
#include "workspace/debug/DebugPaneService.h"
#include "workspace/services/EditorTabService.h"
#include "workspace/services/SidebarService.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {

bool WorkspaceActionContext::PluginRuntimeEnabled() const {
  return services_.plugins.enabled();
}

void WorkspaceActionContext::ReloadPluginsWithFeedback() {
  state_.panel.feedback.text = "Reloading plugins\u2026";
  operations_.reload_plugins_for_current_project(true);
}

void WorkspaceActionContext::RequestQuit() {
  operations_.request_quit();
}

bool WorkspaceActionContext::DebuggerEnabled() const {
  if (!operations_.get_setting_value) {
    return false;
  }
  return SettingFlagEnabled(operations_.get_setting_value("debug.enabled"));
}

void WorkspaceActionContext::ToggleDebuggerEnabled() {
  const bool was_enabled = DebuggerEnabled();
  if (operations_.set_setting_value) {
    operations_.set_setting_value("debug.enabled", was_enabled ? "false" : "true");
  }
  if (operations_.notify) {
    operations_.notify(NotificationService::Tone::Info,
                       was_enabled ? "Debugger disabled" : "Debugger enabled");
  }
}

void WorkspaceActionContext::StartDebuggingWithFeedback() {
  if (!operations_.start_debugging) {
    return;
  }
  const std::string error = operations_.start_debugging();
  state_.panel.feedback.text =
      error.empty() ? std::string("Debugging started") : ("Debug: " + error);
  if (operations_.notify) {
    operations_.notify(error.empty() ? NotificationService::Tone::Info
                                     : NotificationService::Tone::Error,
                       error.empty() ? std::string("Debugging started") : ("Debug: " + error));
  }
}

void WorkspaceActionContext::StopDebuggingWithFeedback() {
  util::InvokeIfSet(operations_.stop_debugging);
  state_.panel.feedback.text = "Debugging stopped";
  util::InvokeIfSet(operations_.notify, NotificationService::Tone::Info, "Debugging stopped");
}

void WorkspaceActionContext::ToggleDebugPane() { services_.debug_pane.Toggle(); }

void WorkspaceActionContext::ShowDebugPaneSurface(DebugPaneMode mode) {
  services_.debug_pane.ShowMode(mode);
}

void WorkspaceActionContext::ShowDebugOutput() {
  util::InvokeIfSet(operations_.show_debug_output);
}

WorkspaceActionContext::DebugValueRowSelection WorkspaceActionContext::SelectedDebugValueRow()
    const {
  const auto row_from = [](const auto& model) {
    DebugValueRowSelection selection;
    const std::vector<DebugVariableRowView>& rows = model.Rows();
    const std::size_t index = model.SelectedRow();
    if (index >= rows.size()) {
      return selection;
    }
    const DebugVariableRowView& row = rows[index];
    if (row.is_placeholder || row.is_show_more) {
      return selection;
    }
    selection.valid = true;
    selection.name = row.display_name;
    selection.value = row.display_value;
    return selection;
  };

  switch (state_.debug_pane.mode) {
    case DebugPaneMode::Variables:
      return row_from(state_.debug_variables);
    case DebugPaneMode::Watch:
      return row_from(state_.debug_watch);
    case DebugPaneMode::CallStack:
    case DebugPaneMode::Breakpoints:
      break;
  }
  return {};
}

void WorkspaceActionContext::AddDebugWatchExpression(std::string expression) {
  services_.debug.AddWatch(std::move(expression));
  ShowDebugPaneSurface(DebugPaneMode::Watch);
}

void WorkspaceActionContext::StopAllDebugSessions() {
  services_.debug.StopAllDebugging();
  services_.debug_pane.Close();
  operations_.request_frame();
}

void WorkspaceActionContext::OpenDebugReplPrompt() {
  util::InvokeIfSet(operations_.open_debug_repl_prompt);
}

void WorkspaceActionContext::OpenLaunchConfigPicker() {
  services_.quick_pick.Open(QuickPickService::LaunchConfigs(state_.launch_configs));
}

void WorkspaceActionContext::CycleSurfaceFocus(bool backward) {
  if (state_.overlay.visible) {
    state_.surface.focus = FocusTarget::Overlay;
    return;
  }
  state_.surface.focus = NextSurfaceInFocusRing(state_.surface.focus, state_.sidebar.visible,
                                                state_.debug_pane.visible,
                                                state_.panel.content != PanelContentKind::None, backward);
  RequestLiveConfigRedraw();
}

void WorkspaceActionContext::OpenColorThemePicker() {
  services_.quick_pick.Open(QuickPickService::ColorThemes(services_.themes.Ids(), services_.themes.DisplayNames(),
                                                          services_.themes.ActiveId()));
}

void WorkspaceActionContext::OpenDocumentSymbolPicker(std::string query) {
  util::InvokeIfSet(operations_.open_document_symbol_picker, std::move(query));
}

void WorkspaceActionContext::OpenCommandPalette(std::string seed) {
  util::InvokeIfSet(operations_.open_command_palette, std::move(seed));
}

bool WorkspaceActionContext::OpenGoToLinePicker(std::string_view spec) {
  const editor::TextViewport* viewport = ActiveNavigableViewport();
  if (viewport == nullptr) {
    return false;
  }
  services_.quick_pick.Open(QuickPickService::GoToLine(
      QuickPickState::View{
          .path = viewport->path(),
          .line = viewport->cursor_line(),
          .column = viewport->cursor_column(),
          .scroll = viewport->scroll_line(),
      },
      viewport->lines().size(), spec));
  return true;
}

void WorkspaceActionContext::OpenCommandArgumentsPrompt(std::string_view command_name, std::string prefill) {
  util::InvokeIfSet(operations_.open_command_arguments_prompt, command_name, std::move(prefill));
}

void WorkspaceActionContext::OpenRemoteHostPrompt() {
  if (operations_.open_prompt_surface) {
    operations_.open_prompt_surface(PromptSurfaceState::Action::RemoteFolder, PromptSurfaceState::Kind::TextInput,
                                    std::filesystem::path{}, std::string{});
  }
}

void WorkspaceActionContext::OpenRenameSymbolPrompt() {
  if (!operations_.open_prompt_surface) {
    return;
  }
  CaretSymbol symbol = services_.assist.refactor().SymbolAtCursor();
  operations_.open_prompt_surface(PromptSurfaceState::Action::RenameSymbol,
                                  PromptSurfaceState::Kind::TextInput, std::filesystem::path{}, symbol.name);
  util::InvokeIfSet(operations_.refine_rename_prompt, std::move(symbol.name), symbol.range);
}

void WorkspaceActionContext::EditBreakpointModifierFromMenu(ActionId id) {
  util::InvokeIfSet(operations_.edit_breakpoint_modifier_from_menu, id);
}

void WorkspaceActionContext::BreakpointQuickActionFromMenu(ActionId id) {
  util::InvokeIfSet(operations_.breakpoint_quick_action_from_menu, id);
}

void WorkspaceActionContext::RemoveBreakpointFromMenu() {
  util::InvokeIfSet(operations_.remove_breakpoint_from_menu);
}

bool WorkspaceActionContext::DispatchSelectedGitSidebarAction(GitSidebarActionId action) {
  const auto& git = state_.sidebar.git;
  if (git.selected_index >= git.entries.size()) {
    return false;
  }
  return services_.sidebar.DispatchGitSidebarAction(action, git.selected_index);
}

std::string WorkspaceActionContext::SelectedConflictedGitEntryPath() const {
  const auto& git = state_.sidebar.git;
  if (git.selected_index >= git.entries.size() || !git.entries[git.selected_index].conflicted) {
    return {};
  }
  return git.entries[git.selected_index].path;
}

bool WorkspaceActionContext::HasSelectedGitEntry() const {
  return state_.sidebar.git.selected_index < state_.sidebar.git.entries.size();
}

bool WorkspaceActionContext::ToggleStageSelectedGitEntry() {
  const auto& git = state_.sidebar.git;
  if (!HasSelectedGitEntry()) {
    return false;
  }
  return DispatchSelectedGitSidebarAction(git.entries[git.selected_index].staged
                                              ? GitSidebarActionId::Unstage
                                              : GitSidebarActionId::Stage);
}

editor::BreakpointStore& WorkspaceActionContext::MutableBreakpointStore() {
  return state_.breakpoint_store;
}

void WorkspaceActionContext::ResendBreakpoints(const std::filesystem::path& path) {
  services_.debug.ResendBreakpointsForFile(path);
}

std::string WorkspaceActionContext::StartNamedDebugConfig(const std::string& name) {
  if (operations_.start_named_debug_config) {
    return operations_.start_named_debug_config(name);
  }
  return "debug launch unavailable";
}

std::string WorkspaceActionContext::StartAdHocDebug(const std::string& program,
                                                    const std::vector<std::string>& args,
                                                    const std::string& type) {
  if (operations_.start_ad_hoc_debug) {
    return operations_.start_ad_hoc_debug(program, args, type);
  }
  return "debug launch unavailable";
}

WorkspaceActionContext& WorkspaceShell::MakeActionContext() {
  if (glue_->action_context != nullptr) {
    return *glue_->action_context;
  }
  const auto dispatch_injected = [this](const SDL_Event& event) {
    pending_render_invalidation_.Merge(HandleEvent(event).redraw);
  };
  const auto show_results_channel = [this](const char* channel_id, const char* label) {
    output_channels_.EnsureChannel(channel_id, label);
    ShowOutputChannel(channel_id);
  };
  const auto run_off_shell_thread = [this](std::function<void()> gather, std::function<void()> apply) {
    const std::filesystem::path root = context_.current_project_state.root;
    (void)file_io_.reads.Begin({
        .path = root,
        .on_worker = [gather = std::move(gather)](std::string&) { gather(); },
        .on_complete =
            [this, root, apply = std::move(apply)](project::FileReadService::Completion completion) {
              if (completion.status != project::FileReadService::Status::Cancelled &&
                  context_.current_project_state.root == root) {
                apply();
                EndModalOverlayThatLostFocus(context_.current_project_state, [this] { DismissOverlay(); });
              }
            },
        .read_path = false,
    });
  };
  const auto make_review = [this, run_off_shell_thread]() {
    return ReviewSessionCoordinator(
        context_.current_project_state, MakeCompareMergeService(),
        ReviewSessionCoordinator::Operations{
            .show_git_sidebar = [this]() { ShowGitSidebar(); },
            .request_close_tabs =
                [this](std::vector<std::size_t> indices) {
                  RequestCloseTabs(std::move(indices));
                },
            .tab_is_dirty = [this](std::size_t index) { return TabIsDirty(index); },
            .activate_tab = [this](std::size_t index) { ActivateTab(index); },
            .run_off_shell_thread = run_off_shell_thread,
            .report_outcome =
                [this](ReviewOpenOutcome outcome) {
                  context_.current_project_state.panel.feedback.text = outcome.message;
                  if (!outcome.message.empty()) {
                    Notify(outcome.ok ? NotificationService::Tone::Info
                                      : NotificationService::Tone::Warning,
                           outcome.message);
                  }
                },
        });
  };
  glue_->action_context = std::make_unique<WorkspaceActionContext>(
      context_.project_catalog, context_.current_project_state, ui_scale_,
      WorkspaceActionContext::Services{
          .assist = assist_service_,
          .debug = debug_service_,
          .terminal_panel = MakeTerminalPanelService(),
          .editor_tabs = MakeEditorTabService(),
          .text_input = MakeTextInputCoordinator(),
          .quick_pick = quick_pick_service_,
          .notifications = notification_service_,
          .persistence = MakePersistenceCoordinator(),
          .themes = theme_service_,
          .output_channels = output_channels_,
          .sidebar = MakeSidebarService(),
          .compare_merge = MakeCompareMergeService(),
          .compare_review = MakeCompareReviewService(),
          .debug_pane = MakeDebugPaneService(),
          .menus = MakeMenuCoordinator(),
          .clipboard = clipboard_,
          .plugins = plugin_runtime_,
          .tab_strips = tab_strip_chrome_,
          .notes = MakeNotesService(),
          .prompt_surfaces = MakePromptSurfaceService(),
      },
      WorkspaceActionContext::Operations{
          .reject_action =
              [this](ActionSource source, std::string feedback) {
                const std::string feedback_copy = feedback;
                const bool accepted =
                    MakeCommandLineCoordinator().RejectAction(source, std::move(feedback));
                if (source != ActionSource::Command && !feedback_copy.empty()) {
                  output_channels_.AppendLine("actions.log", "Actions", feedback_copy);
                  Notify(NotificationService::Tone::Warning, feedback_copy);
                }
                return accepted;
              },
          .open_project = [this](const std::filesystem::path& root, bool restore,
                                 bool log_feedback) { return OpenProjectTab(root, restore, log_feedback); },
          .request_close_project = [this](std::size_t index) { RequestCloseProject(index); },
          .switch_project = [this](std::size_t index, bool log_feedback) { return SwitchProject(index, log_feedback); },
          .open_native_project_picker = [this]() { return OpenNativeProjectPicker(nullptr); },
          .open_native_file_picker = [this]() { return OpenNativeFilePicker(nullptr); },
          .begin_project_search_edit = [this](ProjectSearchEditField field) { BeginProjectSearchEdit(field); },
          .paste_tree_path =
              [this](const std::filesystem::path& source, bool cut, const std::filesystem::path& directory) {
                EditorTabService& editor_tabs = MakeEditorTabService();
                PromptSurfaceService& prompt_surfaces = MakePromptSurfaceService();
                return MakePathMutationCoordinator(editor_tabs, prompt_surfaces).PastePath(source, cut, directory);
              },
          .refresh_project_search = [this]() { RefreshProjectSearch(); },
          .can_open_git_commit =
              [this]() { return !context_.current_project_state.sidebar.git.commit_workflow.open && GitCommitButtonEnabled(); },
          .toggle_live_dock =
              [this]() {
                if (!LiveDockService(context_).Toggle()) {
                  return false;
                }
                RequestPreparedFrame();
                return true;
              },
          .focus_live_dock =
              [this](std::string row) {
                if (!LiveDockService(context_).Focus(std::move(row))) {
                  return false;
                }
                RequestPreparedFrame();
                return true;
              },
          .open_git_commit_workflow = [this]() { return OpenCommitWorkflow(); },
          .current_window_rect = [this]() { return CurrentWindowRect(); },
          .reload_clean_open_buffers_from_disk = [this]() { ReloadCleanOpenBuffersFromDisk(); },
          .request_git_refresh = [this]() { RequestGitSidebarRefresh(); },
          .dispatch_git_operation =
              [this](ActionId id, const std::vector<std::string>& args) {
                return DispatchGitOperationAction(id, args);
              },
          .tree_mutation_base_path = [this](ActionSource source) { return TreeMutationBasePath(source); },
          .resolve_tree_action_path = [this](ActionSource source) { return ResolveTreeActionPath(source); },
          .active_tab_path = [this]() { return ActiveTabPath(); },
          .open_prompt_surface = [this](PromptSurfaceState::Action action, PromptSurfaceState::Kind kind,
                                        const std::filesystem::path& path,
                                        std::string input) { OpenPromptSurface(action, kind, path, std::move(input)); },
          .open_command_arguments_prompt =
              [this](std::string_view command_name, std::string prefill) {
                OpenPromptSurface(PromptSurfaceState::Action::CommandArguments,
                                  PromptSurfaceState::Kind::TextInput, std::filesystem::path{},
                                  std::move(prefill));
                context_.prompts.surface.command_name.assign(command_name);
              },
          .open_external_url = [this](std::string_view url) { return OpenExternalUrl(url); },
          .write_primary_selection_text = [this](std::string_view text) { return WritePrimarySelectionText(text); },
          .reveal_path_in_file_manager =
              [this](const std::filesystem::path& dir) { return OpenWithDesktop(dir); },
          .reveal_path_in_tree =
              [this](const std::filesystem::path& path) {
                const bool found =
                    context_.current_project_state.directory_tree.SelectPath(path);
                if (found) {
                  MakeSidebarService().RevealSelectedTreeLine();
                }
                return found;
              },
          .open_terminal_find =
              [this](std::string query) {
                if (ActiveTerminalPane() == nullptr) {
                  return false;
                }
                if (!BottomPanelShowsTerminal() && !MakeTerminalPanelService().RevealTerminal()) {
                  return false;
                }
                if (query.empty() && TerminalPanelService::HasSelection(context_.current_project_state)) {
                  query = TerminalPanelService::SelectedText(context_.current_project_state);
                  if (const std::size_t newline = query.find('\n');
                      newline != std::string::npos) {
                    query.resize(newline);
                  }
                }
                context_.current_project_state.surface.focus = FocusTarget::Panel;
                terminal_find_service_.Open(ActiveTerminalPane(), query);
                RequestPreparedFrame();
                return true;
              },
          .show_overlay = [this](OverlayMode mode) { ShowOverlay(mode); },
          .dismiss_overlay = [this]() { DismissOverlay(); },
          .open_tool_tab = [this](TabEntry::Kind kind) { OpenToolTab(kind); },
          .open_about = [this]() { OpenAboutPrompt(); },
          .toggle_status_bar =
              [this]() {
                SetSettingValue("ui.show_status_bar",
                                layout_mode_service_.StatusBarVisible() ? "false" : "true");
              },
          .toggle_layout_mode =
              [this]() {
                const bool compact = layout_mode_service_.CurrentMode() != LayoutMode::Compact;
                SetSettingValue("ui.layout_mode", compact ? "compact" : "regular");
              },
          .open_buffer_search = [this]() { OpenBufferSearch(); },
          .refresh_buffer_search = [this]() { RefreshBufferSearch(); },
          .open_buffer_replace = [this]() { OpenBufferReplace(); },
          .find_lsp_references =
              [this](std::string* error_message) {
                return assist_service_.navigation().FindReferences(error_message);
              },
          .show_call_hierarchy =
              [this, show_results_channel](bool incoming, std::string* error_message) {
                const bool ok = assist_service_.navigation().ShowCallHierarchy(incoming, error_message);
                if (ok) {
                  show_results_channel("lsp.callHierarchy", incoming ? "Incoming Calls" : "Outgoing Calls");
                }
                return ok;
              },
          .change_language_mode =
              [this](const std::string& language, std::string* error) {
                editor::TextViewport* viewport = ActiveEditorViewport();
                if (viewport == nullptr) {
                  return false;
                }
                std::vector<std::string> languages = editor::runtime_syntax::FiletypeNames();
                if (language.empty()) {
                  quick_pick_service_.Open(QuickPickService::LanguageModes(
                      languages, viewport->language_override(),
                      editor::runtime_syntax::DetectFiletype(viewport->path())));
                  return true;
                }
                const std::string value = language == "auto" ? std::string() : language;
                if (!value.empty() && value != editor::runtime_syntax::kPlainTextFiletype &&
                    std::find(languages.begin(), languages.end(), value) == languages.end()) {
                  *error = "No such language: " + language;
                  return false;
                }
                ApplyLanguageModeToActiveEditor(value);
                return true;
              },
          .refine_rename_prompt =
              [this](std::string original_seed, editor::SelectionRange symbol) {
                context_.prompts.surface.in_place_anchor = symbol;
                context_.prompts.surface.input.SelectAll();
                const auto rename_prompt_open = [this] {
                  return context_.prompts.surface_visible &&
                         context_.prompts.surface.action == PromptSurfaceState::Action::RenameSymbol;
                };
                assist_service_.refactor().PrepareRenameForCursor(
                    [this, rename_prompt_open, original_seed = std::move(original_seed)](
                        bool can_rename, std::string placeholder) {
                      if (!rename_prompt_open()) {
                        return;
                      }
                      if (!can_rename) {
                        DismissPromptSurface(true);
                        context_.current_project_state.panel.feedback.text =
                            "You cannot rename this element";
                        RequestPreparedFrame();
                        return;
                      }
                      if (!placeholder.empty() && placeholder != original_seed &&
                          context_.prompts.surface.input.text() == original_seed) {
                        context_.prompts.surface.input.SetText(placeholder);
                        context_.prompts.surface.input.SelectAll();
                        RequestPreparedFrame();
                      }
                    },
                    [this, rename_prompt_open](RenameReach reach) {
                      if (!rename_prompt_open()) {
                        return;
                      }
                      context_.prompts.surface.detail = RenameReachText(reach);
                      RequestPreparedFrame();
                    });
              },
          .discover_tests_for_active_buffer =
              [this](std::string* error_message) { return DiscoverTestsForActiveBuffer(error_message); },
          .run_tests = [this](const std::vector<std::string>& test_ids,
                              std::string* error_message) { return RunTests(test_ids, error_message); },
          .run_all_discovered_tests =
              [this](std::string* error_message) { return RunAllDiscoveredTests(error_message); },
          .run_off_shell_thread = run_off_shell_thread,
          .open_conflict_review = [make_review]() { return make_review().OpenConflictReview(); },
          .open_branch_review = [make_review](const std::string& ref) { return make_review().OpenBranchReview(ref); },
          .open_commit_review = [make_review](const std::string& ref) { return make_review().OpenCommitReview(ref); },
          .open_checkpoint_review = [make_review]() { return make_review().OpenCheckpointReview(); },
          .mark_review_checkpoint = [make_review]() { return make_review().MarkCheckpoint(); },
          .ensure_active_folding_model_fresh = [this]() { return EnsureActiveFoldingModelFresh(); },
          .replace_active_editor_view =
              [this](const editor::TextViewport& viewport) { return ReplaceActiveEditorView(viewport); },
          .open_editor_view_for_path =
              [this](const std::filesystem::path& path, editor::TextViewport& view) {
                return MakeEditorTabService().OpenEditorViewForPath(path, view);
              },
          .open_file = [this](const std::filesystem::path& path) { OpenFile(path); },
          .open_file_in_new_tab = [this](const std::filesystem::path& path) { return OpenFileInNewTab(path); },
          .activate_tab = [this](std::size_t index) { ActivateTab(index); },
          .move_active_tab_to = [this](std::size_t index) { return MoveActiveTabTo(index); },
          .save_tab = [this](std::size_t index) { return SaveTab(index, SaveMode::Blocking); },
          .save_tab_deferred = [this](std::size_t index) { return SaveTab(index, SaveMode::Deferred); },
          .revert_active_file =
              [this]() {
                const editor::TextViewport* viewport = ActiveEditableViewport();
                if (viewport == nullptr || viewport->path().empty()) {
                  return false;
                }
                const std::filesystem::path path = viewport->path();
                if (!MakeEditorTabService().RevertEditorTabsForPath(path)) {
                  return false;
                }
                RefreshOpenCompareTabsForPath(path);
                DismissEditorBannerForPath(context_.current_project_state, path);
                RequestPreparedFrame();
                RequestPreparedFrame();
                return true;
              },
          .save_all_dirty_tabs = [this]() { return ActionContextSaveAllDirtyTabs(); },
          .save_tab_as =
              [this](std::size_t index, const std::filesystem::path& path, std::string* error) {
                std::lock_guard<std::mutex> lock(save_tab_mutex_);
                return MakeEditorTabService().SaveGroupTabAs(
                    context_.current_project_state.clamped_focused_group_index(), index, path,
                    error);
              },
          .reset_caret_blink = [this]() { ResetCaretBlink(); },
          .close_editor_group = [this]() { return CloseEditorGroup(); },
          .request_close_tab = [this](std::size_t index) { RequestCloseTab(index); },
          .request_close_tabs = [this](std::vector<std::size_t> indices) { RequestCloseTabs(std::move(indices)); },
          .close_all_tabs = [this]() { CloseAllTabs(); },
          .active_navigable_viewport = [this]() { return ActiveNavigableViewport(); },
          .move_tab_to_group =
              [this](std::size_t from_group, std::size_t from_index, std::size_t to_group, std::size_t to_slot) {
                tab_strip_service_.InvalidateTabStripGeometry();
                return MakeEditorTabService().MoveTabToGroup(from_group, from_index, to_group,
                                                             to_slot);
              },
          .request_frame = [this]() { RequestPreparedFrame(); },
          .active_editable_viewport = [this]() { return ActiveEditableViewport(); },
          .active_compare_tab = [this]() { return ActiveCompareTab(); },
          .run_compare_command = [this](ActionId id,
                                        std::string* error) { return ActionContextRunCompareCommand(id, error); },
          .apply_git_selected_ranges =
              [this](GitRangeVerb verb) {
                const CompareTabState* compare_tab = ActiveCompareTab();
                if (compare_tab == nullptr) {
                  return false;
                }
                const bool lines = compare_tab->right_view_active &&
                                   compare_tab->right_viewport.selection_range().has_value();
                switch (verb) {
                  case GitRangeVerb::Stage:
                    lines ? StageCompareSelectedLines() : StageCompareHunk();
                    break;
                  case GitRangeVerb::Unstage:
                    lines ? UnstageCompareSelectedLines() : UnstageCompareHunk();
                    break;
                  case GitRangeVerb::Revert:
                    lines ? OpenDiscardCompareSelectedLinesPrompt() : OpenDiscardCompareHunkPrompt();
                    break;
                }
                return true;
              },
          .refresh_compare_tab_derived_state =
              [this](CompareTabState& compare_tab) { RefreshCompareTabDerivedState(compare_tab); },
          .sync_compare_selection_from_viewport =
              [this](CompareTabState& compare_tab, bool reveal_selection) {
                SyncCompareSelectionFromViewport(compare_tab, reveal_selection);
              },
          .active_merge_tab = [this]() { return ActiveMergeTab(); },
          .update_merge_tracking_after_viewport_edit =
              [this](MergeTabState& merge_tab) { UpdateMergeTrackingAfterViewportEdit(merge_tab); },
          .note_active_editable_edit = [this]() { NoteActiveEditableEdit(); },
          .request_active_editable_change_redraw =
              [this](const std::vector<std::string>& before_lines, const std::vector<std::string>& after_lines) {
                RequestActiveEditableChangeRedraw(before_lines, after_lines);
              },
          .selection_text_with_context = [this]() { return SelectionTextWithContext(); },
          .press_key =
              [dispatch_injected](SDL_Keycode key, SDL_Keymod modifiers) {
                struct HeldModifier {
                  SDL_Keymod mask;
                  SDL_Keycode key;
                };
                static constexpr HeldModifier kHeldModifiers[] = {
                    {SDL_KMOD_CTRL, SDLK_LCTRL},
                    {SDL_KMOD_SHIFT, SDLK_LSHIFT},
                    {SDL_KMOD_ALT, SDLK_LALT},
                    {SDL_KMOD_GUI, SDLK_LGUI},
                };
                const auto modifier_event = [&](const HeldModifier& held, bool down, SDL_Keymod held_mods) {
                  SDL_Event modifier{};
                  modifier.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                  modifier.key.key = held.key;
                  modifier.key.mod = held_mods;
                  modifier.key.scancode = SDL_GetScancodeFromKey(held.key, nullptr);
                  modifier.key.down = down;
                  dispatch_injected(modifier);
                };
                SDL_Keymod held_mods = SDL_KMOD_NONE;
                for (const HeldModifier& held : kHeldModifiers) {
                  if ((modifiers & held.mask) != 0) {
                    held_mods = static_cast<SDL_Keymod>(held_mods | (modifiers & held.mask));
                    modifier_event(held, true, held_mods);
                  }
                }
                SDL_Event event{};
                event.type = SDL_EVENT_KEY_DOWN;
                event.key.key = key;
                event.key.mod = modifiers;
                event.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
                event.key.down = true;
                dispatch_injected(event);
                const bool chorded = (modifiers & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0;
                if (!chorded) {
                  const SDL_Keycode typed =
                      (modifiers & SDL_KMOD_SHIFT) != 0
                          ? SDL_GetKeyFromScancode(event.key.scancode, SDL_KMOD_SHIFT, false)
                          : key;
                  if (typed >= 0x20 && typed < 0x7F) {
                    const char text[2] = {static_cast<char>(typed), '\0'};
                    SDL_Event text_event{};
                    text_event.type = SDL_EVENT_TEXT_INPUT;
                    text_event.text.text = text;
                    dispatch_injected(text_event);
                  }
                }
                event.type = SDL_EVENT_KEY_UP;
                event.key.down = false;
                dispatch_injected(event);
                for (auto held = std::rbegin(kHeldModifiers); held != std::rend(kHeldModifiers); ++held) {
                  if ((modifiers & held->mask) != 0) {
                    held_mods = static_cast<SDL_Keymod>(held_mods & ~(modifiers & held->mask));
                    modifier_event(*held, false, held_mods);
                  }
                }
              },
          .inject_input_event =
              [this, dispatch_injected](const SDL_Event& event, SDL_Keymod modifiers) {
                SDL_Keymod& held = context_.interaction_state.key_modifiers;
                const SDL_Keymod previous = held;
                held = modifiers;
                dispatch_injected(event);
                held = previous;
              },
          .composition_in_flight = [this]() { return !context_.text_input.composition.text.empty(); },
          .show_hover_at_caret =
              [this]() {
                const editor::TextViewport* viewport = ActiveEditableViewport();
                if (viewport == nullptr) {
                  return false;
                }
                context_.interaction_state.caret_hover = InteractionState::CaretHover{
                    .active = true,
                    .viewport = viewport,
                    .line = viewport->cursor_line(),
                    .column = viewport->cursor_column(),
                    .pointer_x = last_mouse_x_,
                    .pointer_y = last_mouse_y_,
                    .pointer_valid = last_mouse_position_valid_,
                };
                if (plugin_hover_cache_.state == PluginHoverCache::State::Resolved ||
                    plugin_hover_cache_.state == PluginHoverCache::State::Failed) {
                  plugin_hover_cache_.state = PluginHoverCache::State::Empty;
                  ++plugin_hover_cache_.generation;
                }
                UpdateEditorHover(last_mouse_x_, last_mouse_y_);
                RequestPreparedFrame();
                return context_.interaction_state.caret_hover.active;
              },
          .apply_editor_preferences_to_all_tabs = [this]() { ApplyEditorPreferencesToAllTabs(); },
          .get_setting_value = [this](std::string_view id) { return GetSettingValue(id); },
          .set_setting_value = [this](std::string_view id,
                                      std::string value) { return SetSettingValue(id, std::move(value)); },
          .notify = [this](NotificationService::Tone tone, std::string message) { Notify(tone, std::move(message)); },
          .note_layout_inputs_changed = [this]() { NoteLayoutInputsChanged(); },
          .activate_editor_banner =
              [this](std::string_view label, std::string* error) {
                const ProjectWorkspaceState& state = context_.current_project_state;
                const std::optional<ActiveEditorBanner> tab_banner = ActiveEditorBannerForTab(state);
                const std::optional<EditorBannerState::Kind> host_banner = HostBannerKind(state.remote_status);
                if (!tab_banner.has_value() && !host_banner.has_value()) {
                  *error = "no banner is shown";
                  return false;
                }
                const auto bare = [](std::string_view text) {
                  for (const std::string_view ellipsis : {std::string_view("\u2026"),
                                                          std::string_view("...")}) {
                    if (text.ends_with(ellipsis)) {
                      text.remove_suffix(ellipsis.size());
                    }
                  }
                  return text;
                };
                const std::string wanted = util::ToLowerAscii(bare(label));
                const auto press = [&](EditorBannerState::Kind kind, const std::filesystem::path& path) {
                  for (const EditorBannerButton& button : EditorBannerButtonsFor(kind)) {
                    if (util::EqualsAsciiCaseInsensitive(bare(button.label), wanted)) {
                      ActivateEditorBannerAction(button.action, path);
                      RequestPreparedFrame();
                      return true;
                    }
                  }
                  return false;
                };
                if ((tab_banner.has_value() && press(tab_banner->kind, std::filesystem::path(*tab_banner->path))) ||
                    (host_banner.has_value() && press(*host_banner, state.root))) {
                  return true;
                }
                *error = "the banner has no \"" + std::string(label) + "\" button";
                return false;
              },
          .show_output_channel =
              [this](std::string_view channel_id) {
                const auto& channels = output_channels_.Channels();
                if (std::none_of(channels.begin(), channels.end(), [&](const auto& channel) {
                      return channel.id == channel_id;
                    })) {
                  return false;
                }
                ShowOutputChannel(channel_id);
                context_.current_project_state.panel.output.follow_tail = true;
                NoteLayoutInputsChanged();
                return true;
              },
          .remote_hosts = [this]() -> RemoteHostService& { return MakeRemoteHostService(); },
          .cancel_save_wait =
              [this](std::uint64_t id) {
                EditorTabService& editor_tabs = MakeEditorTabService();
                PromptSurfaceService& prompt_surfaces = MakePromptSurfaceService();
                return MakeDirtyPromptCoordinator(editor_tabs, prompt_surfaces)
                    .CancelSaveContinuation(id);
              },
          .request_toggle_fullscreen = [this]() { pending_window_action_ = WindowAction::ToggleFullscreen; },
          .reload_plugins_for_current_project =
              [this](bool announce) { ReloadPluginsForCurrentProject(PluginReloadRequest{.announce = announce}); },
          .request_quit = [this]() { RequestQuit(); },
          .start_debugging = [this]() { return StartDebuggingWithDefaultConfig(); },
          .stop_debugging = [this]() { StopDebugging(); },
          .open_debug_repl_prompt = [this]() { OpenDebugReplPrompt(); },
          .open_document_symbol_picker =
              [this](std::string query) {
                const editor::TextViewport* viewport = ActiveEditorViewport();
                if (viewport == nullptr || viewport->path().empty()) {
                  return;
                }
                quick_pick_service_.Open(QuickPickService::DocumentSymbolsLoading(
                    QuickPickState::View{
                        .path = viewport->path(),
                        .line = viewport->cursor_line(),
                        .column = viewport->cursor_column(),
                        .scroll = viewport->scroll_line(),
                    },
                    query));
                QueryDocumentSymbols(*viewport, "picker", [this](const std::filesystem::path& path, const std::string&,
                                                       std::vector<plugin::PluginHost::DocumentSymbolNode> symbols) {
                  const QuickPickState& pick = context_.current_project_state.overlay.workflow.quick_pick;
                  if (!pick.revert_view.has_value() || pick.revert_view->path != path) {
                    return;
                  }
                  (void)quick_pick_service_.DeliverItems(QuickPickKind::DocumentSymbol,
                                                         QuickPickService::DocumentSymbolItems(symbols));
                });
              },
          .open_command_palette = [this](std::string seed) { OpenCommandPalette(std::move(seed)); },
          .edit_breakpoint_modifier_from_menu = [this](ActionId id) { EditBreakpointModifierFromMenu(id); },
          .breakpoint_quick_action_from_menu = [this](ActionId id) { BreakpointQuickActionFromMenu(id); },
          .remove_breakpoint_from_menu = [this]() { RemoveBreakpointFromMenu(); },
          .show_debug_output = [this]() { ShowDebugOutput(); },
          .start_named_debug_config = [this](const std::string& name) { return StartNamedDebugConfig(name); },
          .start_ad_hoc_debug = [this](const std::string& program, const std::vector<std::string>& args,
                                       const std::string& type) { return StartAdHocDebug(program, args, type); },
          .move_buffer_search_selection = [this](int delta) { MoveBufferSearchSelection(delta); },
          .reveal_buffer_search_match =
              [this](const editor::SelectionRange& match) {
                RevealBufferSearchMatch(match);
                RequestPreparedFrame();
              },
      });
  return *glue_->action_context;
}

bool WorkspaceShell::ActionContextRunCompareCommand(ActionId id, std::string* error) {
  if (const std::optional<bool> ran = MakeCompareMergeService().interactions().RunMergeHeaderAction(id);
      ran.has_value()) {
    if (!*ran) {
      *error = "Not a merge: open one from the git view's conflicts";
    }
    return *ran;
  }
  if (id == ActionId::MergeReload || id == ActionId::MergeKeepMyEdits) {
    const MergeTabState* merge = ActiveMergeTab();
    if (merge == nullptr) {
      *error = "Not a merge: open one from the git view's conflicts";
      return false;
    }
    if (id == ActionId::MergeKeepMyEdits ? !merge->external_result_stale
                                         : !merge->index_stale && !merge->external_result_stale) {
      *error = id == ActionId::MergeKeepMyEdits ? "The merge result has not changed on disk"
                                                : "The merge is up to date";
      return false;
    }
    if (const std::optional<MergeIndexConflict> current =
            id == ActionId::MergeReload && merge->follows_index
                ? IndexConflictOf(git_repository_service_.CurrentState(), context_.current_project_state.root,
                                  merge->output_path)
                : std::nullopt;
        current.has_value() && !current->conflicted) {
      *error = merge->output_path.filename().string() + " is no longer in conflict; close this merge";
      return false;
    }
    DiffTabCoordinator& tabs = MakeCompareMergeService().diff_tabs();
    if (id == ActionId::MergeKeepMyEdits) {
      tabs.KeepActiveMergeEdits();
    } else if (!tabs.ReloadActiveMerge()) {
      *error = "Could not reload the merge";
      return false;
    }
    RequestPreparedFrame();
    return true;
  }
  if (id == ActionId::MergeCopyIncoming || id == ActionId::MergeCopyCurrent || id == ActionId::MergeResetConflict) {
    const MergeTabState* merge = ActiveMergeTab();
    if (merge == nullptr) {
      *error = "Not a merge: open one from the git view's conflicts";
      return false;
    }
    if (merge->conflicts.empty()) {
      *error = id == ActionId::MergeResetConflict ? "No conflict to reset" : "No conflict to copy";
      return false;
    }
    if (id == ActionId::MergeResetConflict) {
      MakeCompareMergeService().interactions().ResetMergeHunk();
    } else {
      MakeCompareMergeService().interactions().CopyMergeSideSnippet(id == ActionId::MergeCopyIncoming);
    }
    return true;
  }
  const CompareTabState* tab = ActiveCompareTab();
  if (tab == nullptr) {
    *error = "Not a diff: open one from the git view, a commit or Compare";
    return false;
  }
  CompareInteractionCoordinator& compare = MakeCompareMergeService().interactions();
  switch (id) {
    case ActionId::CompareToggleIgnoreWhitespace:
      compare.ToggleCompareIgnoreWhitespace();
      return true;
    case ActionId::CompareToggleShowWhitespace:
      compare.ToggleCompareShowWhitespace();
      return true;
    case ActionId::CompareCopyHunkPatch:
      if (CompareTabSelectedHunkIndex(*tab) < 0) {
        *error = "No change at the selection to copy";
        return false;
      }
      compare.CopyCompareHunkPatch();
      return true;
    case ActionId::CompareCopyFilePatch:
      if (tab->model.rows.empty()) {
        *error = "The diff is empty";
        return false;
      }
      compare.CopyCompareFilePatch();
      return true;
    case ActionId::CompareCopyPath:
      compare.CopyComparePath();
      return true;
    case ActionId::CompareNextReviewFile:
    case ActionId::ComparePreviousReviewFile:
      if (tab->review_files.size() < 2) {
        *error = "This diff is not part of a review of several files";
        return false;
      }
      compare.JumpCompareReviewFile(id == ActionId::CompareNextReviewFile ? 1 : -1);
      return true;
    case ActionId::CompareNextChange:
    case ActionId::ComparePreviousChange:
      JumpCompareHunk(id == ActionId::CompareNextChange ? 1 : -1);
      return true;
    default:
      *error = "Not a diff command";
      return false;
  }
}

SaveAllOutcome WorkspaceShell::ActionContextSaveAllDirtyTabs() {
  SaveAllOutcome outcome;
  std::lock_guard<std::mutex> lock(save_tab_mutex_);
  auto& tabs = MakeEditorTabService();
  std::vector<const editor::TextViewport*> saved_views;
  for (const GroupTabRef& ref : tabs.ModifiedGroupTabs()) {
    const TabEntry& tab = context_.current_project_state.editor_groups[ref.group_index].open_tabs[ref.tab_index];
    const editor::TextViewport* view =
        tab.kind == TabEntry::Kind::Editor && tab.editor_state.has_value() && !tab.editor_state->content_pending()
            ? &tab.editor_state->viewport
            : nullptr;
    if (view != nullptr && view->path().empty()) {
      ++outcome.untitled;
      continue;
    }
    if (view != nullptr &&
        std::any_of(saved_views.begin(), saved_views.end(),
                    [view](const editor::TextViewport* saved) { return saved->SharesDocumentWith(*view); })) {
      continue;
    }
    const std::string title = tab.title;
    if (tabs.SaveGroupTab(ref.group_index, ref.tab_index, SaveMode::Deferred)) {
      ++outcome.saved;
      if (view != nullptr) {
        saved_views.push_back(view);
      }
    } else {
      outcome.failed.push_back(title);
    }
  }
  return outcome;
}

}
