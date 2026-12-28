#include <memory>

#include "platform/HostPlatform.h"
#include "platform/Trash.h"
#include "platform/AppDirectories.h"
#include "platform/HostIntegration.h"
#include "platform/WallClockAlarm.h"
#include "project/NoteReminderFiles.h"
#include "project/NoteReminders.h"
#include "project/NotesLibrary.h"
#include "util/Log.h"
#include "util/TraceFlags.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "util/TextFileIO.h"
#include "workspace/NativeDialogTestMode.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NoteReminderSyncService.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/CompareReviewService.h"
#include "workspace/ProjectRootPresence.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/shell/WorkspaceShellBootstrapper.h"


#include <optional>
#include <utility>

#include "workspace/services/TerminalPanelService.h"
#include "workspace/state/LaunchConfigChoice.h"
#include "workspace/actions/WorkspaceActionCoordinator.h"
#include "workspace/coordinators/WorkspaceCommandLineCoordinator.h"
#include "workspace/coordinators/WorkspaceKeyInputCoordinator.h"
#include "workspace/coordinators/WorkspaceSidebarMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceTabMouseCoordinator.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/PluginRasterSize.h"
#include "workspace/WorkspaceFileDrop.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"
#include "workspace/control/ControlUiQuery.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/shell/ShellGlueCache.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <limits>
#include <set>
#include <string>
#include <system_error>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include "editor/EditBatchOrder.h"
#include "project/CompileCommandsLocator.h"
#include "util/JsonValue.h"
#include "util/PathMatch.h"
#include "util/StartupTrace.h"
#include "workspace/services/EditorTabService.h"
#include "workspace/FileUri.h"
#include "workspace/lsp/LspPositionEncoding.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/coordinators/WorkspacePathMutationCoordinator.h"
#include "workspace/lsp/LspViewportPositions.h"
#include "workspace/SettingFlags.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/coordinators/WorkspaceChromeMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceEditorMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/coordinators/WorkspacePanelMouseCoordinator.h"
#include "workspace/services/SidebarService.h"
#include "workspace/services/CompareMergeService.h"
#include "workspace/services/ProjectCatalogService.h"
#include "workspace/debug/DebugPaneService.h"
#include "workspace/coordinators/WorkspaceMergeMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceCompareMouseCoordinator.h"
#include "workspace/debug/DebugPaneMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceLifecycleCoordinator.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"

namespace microide::workspace {

namespace {

bool InputTraceEnabled() { return util::trace_flags::kInput; }

void TraceTypedEvent(const SDL_Event& event, FocusTarget before, FocusTarget after, bool handled) {
  if (!InputTraceEnabled()) {
    return;
  }
  const std::string_view from = ControlUiFocusName(before);
  const std::string_view to = ControlUiFocusName(after);
  switch (event.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
      SDL_Log("microide input: button=%d down=%d clicks=%d x=%.0f y=%.0f focus=%.*s->%.*s "
              "handled=%d",
              event.button.button, event.button.down ? 1 : 0, event.button.clicks,
              event.button.x, event.button.y, static_cast<int>(from.size()), from.data(),
              static_cast<int>(to.size()), to.data(), handled ? 1 : 0);
      return;
    case SDL_EVENT_MOUSE_WHEEL:
      SDL_Log("microide input: wheel=%.0f x=%.0f y=%.0f focus=%.*s->%.*s handled=%d",
              event.wheel.y, event.wheel.mouse_x, event.wheel.mouse_y,
              static_cast<int>(from.size()), from.data(), static_cast<int>(to.size()), to.data(),
              handled ? 1 : 0);
      return;
    case SDL_EVENT_MOUSE_MOTION:
      SDL_Log("microide input: motion x=%.0f y=%.0f", event.motion.x, event.motion.y);
      return;
    default:
      break;
  }
  if (event.type == SDL_EVENT_TEXT_INPUT) {
    SDL_Log("microide input: text=\"%s\" focus=%.*s->%.*s handled=%d", event.text.text,
            static_cast<int>(from.size()), from.data(), static_cast<int>(to.size()), to.data(),
            handled ? 1 : 0);
    return;
  }
  SDL_Log("microide input: key=%s mod=0x%x repeat=%d focus=%.*s->%.*s handled=%d",
          SDL_GetKeyName(event.key.key), static_cast<unsigned>(event.key.mod),
          event.key.repeat ? 1 : 0, static_cast<int>(from.size()), from.data(),
          static_cast<int>(to.size()), to.data(), handled ? 1 : 0);
}

}

WorkspaceShell::EventResult WorkspaceShell::HandleEvent(const SDL_Event& event) {
  if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_TEXT_INPUT ||
      event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_WHEEL) {
    frame_state_.focus_autosave_armed = true;
  }
  if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE &&
      context_.interaction_state.caret_hover.active) {
    context_.interaction_state.caret_hover.active = false;
    if (active_editor_hover_target_.has_value()) {
      active_editor_hover_target_.reset();
      ++editor_hover_target_generation_;
    }
    RequestPreparedFrame();
    const FocusTarget focus = context_.current_project_state.surface.focus;
    TraceTypedEvent(event, focus, focus, true);
    return EventResult{.handled = true, .redraw = ConsumePendingRenderInvalidation()};
  }
  const FocusTarget focus_before = context_.current_project_state.surface.focus;
  const DragTarget drag_before = context_.interaction_state.drag_target;
  const bool typing = event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_TEXT_INPUT;
  const editor::TextViewport* typed_into = typing ? ActiveEditorViewport() : nullptr;
  const std::uint64_t refused_before = typed_into != nullptr ? typed_into->refused_edits() : 0;
  EventResult result = Bootstrapper(*this).BuildEventDispatcher().Handle(event);
  if (typed_into != nullptr && ActiveEditorViewport() == typed_into &&
      typed_into->refused_edits() > refused_before) {
    Notify(NotificationService::Request{.tone = NotificationService::Tone::Info,
                                        .key = "editor.read-only",
                                        .message = "Cannot edit in read-only editor"});
  }
  MakeTerminalPanelService().SyncPanelMaximizedWithFocus();
  const FocusTarget focus_after = context_.current_project_state.surface.focus;
  if (typing || event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
      event.type == SDL_EVENT_MOUSE_BUTTON_UP || event.type == SDL_EVENT_MOUSE_WHEEL ||
      event.type == SDL_EVENT_MOUSE_MOTION) {
    TraceTypedEvent(event, focus_before, focus_after, result.handled);
  }
  if (context_.interaction_state.drag_target != drag_before) {
    result.redraw.frame = true;
  }
  EndModalOverlayThatLostFocus(context_.current_project_state, [this] { DismissOverlay(); });
  InvalidateGhostTextIfStale();
  SamplePluginEditorEvents();
  MaybeArmAutosaveTimer();
  MaybeArmSessionFlushTimer();
  if (glue_->remote_host_service != nullptr) {
    glue_->remote_host_service->SetHostViewVisible(HostViewShown(context_.current_project_state.sidebar),
                                                   context_.current_project_state.root);
  }
  return result;
}

CommandLineCoordinator& WorkspaceShell::MakeCommandLineCoordinator() {
  if (glue_->command_line_coordinator != nullptr) {
    return *glue_->command_line_coordinator;
  }
  glue_->command_line_coordinator = std::make_unique<CommandLineCoordinator>(
      context_.current_project_state,
      theme_service_.Ids(),
      CommandLineCoordinator::Operations{
          .execute_action =
              [this](ActionId id, const std::vector<std::string>& args, ActionSource source) {
                return ActionCoordinator(MakeActionContext()).Execute(id, args, source);
              },
          .plugin_command_names =
              [this]() -> const std::vector<std::string>& {
                return plugin_runtime_.Host().CommandNames();
              },
          .sidebar_view_ids = [this]() { return OrderedSidebarViewIds(); },
          .remote_hosts = [this]() { return MakeRemoteHostService().KnownHosts(); },
          .execute_plugin_command =
              [this](const std::string& command, const std::vector<std::string>& args) {
                CommandLineCoordinator::PluginCommandResult result;
                result.handled = plugin_runtime_.Host().HasCommand(command);
                if (!result.handled) {
                  return result;
                }
                result.feedback = "ran " + command;
                plugin_runtime_.Host().ExecuteCommandAsync(
                    command, args,
                    [this, command](bool ran, std::string error, std::string feedback) {
                      NotifyPluginCommandOutcome(command, ran, error, feedback);
                    });
                return result;
              },
      });
  return *glue_->command_line_coordinator;
}

WorkspaceShell::Bootstrapper::Bootstrapper(WorkspaceShell& shell) : shell_(shell) {}

ActionAvailability WorkspaceShell::Bootstrapper::BuildActionAvailability() const {
  auto* shell = &shell_;
  return ActionAvailability(
      shell->context_,
      shell->debug_service_,
      ActionAvailability::Operations{
          .selected_tree_target_kind = [shell]() { return shell->SelectedTreeTargetKind(); },
          .resolve_tree_action_path =
              [shell](WorkspaceShell::ActionSource source) {
                return shell->ResolveTreeActionPath(source);
              },
          .active_tab_path = [shell]() { return shell->ActiveTabPath(); },
          .active_navigable_viewport = [shell]() { return shell->ActiveNavigableViewport(); },
          .active_editable_viewport = [shell]() { return shell->ActiveEditableViewport(); },
          .current_text_input_surface = [shell]() { return shell->CurrentTextInputSurface(); },
          .active_single_line_text_has_selection =
              [shell]() {
                return shell->MakeTextInputCoordinator().HasSelectionAtActiveSingleLineSurface();
              },
          .active_tab_is_editor = [shell]() { return shell->ActiveTabIsEditor(); },
          .editor_group_count = [shell]() { return shell->EditorGroupCount(); },
          .editor_split_room =
              [shell]() {
                const ProjectWorkspaceState& state = shell->context_.current_project_state;
                const std::optional<WorkspaceLayout> layout = shell->CurrentWorkspaceLayout();
                return EditorSplitRoomAt(state.editor_split, state.clamped_focused_group_index(),
                                         layout.has_value() ? layout->editor_area : SDL_FRect{});
              },
          .active_tab_is_compare = [shell]() { return shell->ActiveTabIsCompare(); },
          .active_tab_is_merge = [shell]() { return shell->ActiveTabIsMerge(); },
          .active_compare_tab = [shell]() { return shell->ActiveCompareTab(); },
          .active_merge_tab = [shell]() { return shell->ActiveMergeTab(); },
          .active_completion_available = [shell]() {
            return shell->lsp_service_.HasActiveCompletionProvider();
          },
          .active_code_actions_available = [shell]() {
            return shell->lsp_service_.HasActiveCodeActionProvider();
          },
          .active_definition_available = [shell]() {
            return shell->lsp_service_.HasActiveDefinitionProvider();
          },
          .active_references_available = [shell]() {
            return shell->lsp_service_.HasActiveReferencesProvider();
          },
          .get_setting_value =
              [shell](std::string_view id) { return shell->GetSettingValue(id); },
          .remote_hosts = [shell]() -> const RemoteHostService* { return shell->glue_->remote_host_service.get(); },
          .has_remote_recent =
              [shell, cached = std::make_shared<std::optional<std::pair<std::uint64_t, bool>>>()]() {
                const RecentsService& recents = shell->recents_service_;
                if (!cached->has_value() || (*cached)->first != recents.revision()) {
                  const auto& ids = recents.RecentProjects();
                  *cached = std::pair{recents.revision(),
                                      std::any_of(ids.begin(), ids.end(), [](const project::ProjectId& id) {
                                        return RemoteHostService::HasMirrorOnDisk(id);
                                      })};
                }
                return (*cached)->second;
              },
          .review_comment_count =
              [shell](const std::filesystem::path& scope) {
                return shell->MakeCompareReviewService().CommentCount(scope);
              },
          .git_availability = [shell] { return shell->status_bar_model_service_.GitAvailability(); },
          .note_reminders = [shell]() -> const NoteReminderService* { return shell->glue_->note_reminders.get(); },
      });
}

WorkspaceEventDispatcher WorkspaceShell::Bootstrapper::BuildEventDispatcher() const {
  auto* shell = &shell_;
  return WorkspaceEventDispatcher(
      WorkspaceEventDispatcher::Runtime{
          .project_open_dialog_event_type = shell->project_open_dialog_event_type_,
          .git_blame_event_type = shell->git_blame_event_type_,
          .git_sidebar_event_type = shell->git_sidebar_event_type_,
          .terminal_event_type = shell->terminal_event_type_,
          .project_file_event_type = shell->project_file_event_type_,
          .lsp_event_type = shell->lsp_event_type_,
          .dap_event_type = shell->dap_event_type_,
          .control_event_type = shell->control_event_type_,
          .plugin_thread_event_type = shell->plugin_thread_event_type_,
          .highlight_prefetch_event_type = shell->highlight_prefetch_event_type_,
          .raster_decode_event_type = shell->surface_texture_cache_.wake_channel(),
      },
      WorkspaceEventDispatcher::State{
          .window_has_input_focus = shell->context_.interaction_state.window_has_input_focus,
          .key_modifiers = shell->context_.interaction_state.key_modifiers,
      },
      WorkspaceEventDispatcher::Operations{
          .sync_terminal_focus = [shell]() { shell->SyncTerminalFocusState(); },
          .consume_pending_render_invalidation =
              [shell]() { return shell->ConsumePendingRenderInvalidation(); },
          .consume_pending_dialog_results =
              [shell]() {
                shell->ConsumePendingProjectOpenDialogResult();
                shell->ConsumePendingOpenFileDialogResult();
                shell->ConsumePendingFontFileDialogResult();
              },
          .reload_plugins_if_assets_changed =
              [shell](bool force_check) {
                return shell->ReloadPluginsIfPluginAssetsChanged(force_check);
              },
          .plugin_runtime_consume_wake_event =
              [shell](Uint32 type) { return shell->plugin_runtime_.ConsumeWakeEvent(type); },
          .reload_project_if_files_changed =
              [shell]() { return shell->ReloadProjectIfFilesChanged(); },
          .project_search_handles_event =
              [shell](Uint32 type) { return shell->project_search_runtime_.HandlesEvent(type); },
          .consume_project_search_updates =
              [shell]() { shell->ConsumeProjectSearchUpdates(); },
          .request_frame = [shell]() { shell->RequestPreparedFrame(); },
          .consume_git_sidebar_refresh =
              [shell]() { shell->ConsumeGitSidebarRefresh(); },
          .apply_git_blame_results =
              [shell]() { return shell->git_blame_service_.ApplyReadyResults(); },
          .consume_highlight_prefetch_results =
              [shell]() { shell->ConsumeHighlightPrefetchResults(); },
          .apply_decoded_raster_sizes =
              [shell]() {
                if (ApplyDecodedRasterSizes(shell->surface_texture_cache_, shell->context_)) {
                  shell->RequestPreparedFrame();
                }
              },
          .consume_lsp_callbacks =
              [shell]() { shell->ConsumeLspCallbacks(); },
          .consume_dap_callbacks =
              [shell]() { shell->ConsumeDapCallbacks(); },
          .consume_control_callbacks =
              [shell]() { shell->ConsumeControlCallbacks(); },
          .consume_plugin_thread_actions =
              [shell]() { shell->plugin_runtime_.DrainPluginThreadActions(); },
          .consume_terminal_session_updates =
              [shell]() { shell->ConsumeTerminalSessionUpdates(); },
          .sync_text_input_surface =
              [shell](SDL_Window* window) {
                shell->MakeTextInputCoordinator().SyncTextInputSurface(window);
              },
          .handle_mouse_button_down =
              [shell](const SDL_Event& event) { return shell->HandleMouseButtonDown(event); },
          .handle_mouse_button_up =
              [shell](const SDL_Event& event) { return shell->HandleMouseButtonUp(event); },
          .handle_mouse_motion =
              [shell](const SDL_Event& event) { return shell->HandleMouseMotion(event); },
          .handle_mouse_wheel =
              [shell](const SDL_Event& event) { return shell->HandleMouseWheel(event); },
          .handle_text_editing =
              [shell](const SDL_TextEditingEvent& event) {
                return shell->MakeTextInputCoordinator().HandleTextEditing(event);
              },
          .handle_text_input =
              [shell](const SDL_TextInputEvent& event) {
                return shell->MakeTextInputCoordinator().HandleTextInput(event);
              },
          .handle_window_mouse_leave = [shell]() { shell->ClearMouseHoverState(); },
          .force_cursor_reassert = [shell]() { shell->ForceCursorReassert(); },
          .window_focus_gained =
              [shell]() {
                if (shell->glue_->notes_service != nullptr) {
                  shell->glue_->notes_service->Listings().WindowFocusGained();
                }
                NotificationService& notes = shell->notification_service_;
                if (!notes.FindRow(kProjectRootMissingNotificationKey).has_value() ||
                    !PublishProjectRootPresence(notes, shell->context_.current_project_state.root, SDL_GetTicks()) ||
                    notes.FindRow(kProjectRootMissingNotificationKey).has_value()) {
                  return;
                }
                (void)shell->StartFileIndexWatcherForCurrentProject();
                shell->RequestFullRedraw();
              },
          .pointer_modifiers_changed =
              [shell]() {
                if (shell->last_mouse_position_valid_) {
                  shell->InvalidateCursorKindFingerprint();
                  shell->UpdateMouseCursor(shell->last_mouse_x_, shell->last_mouse_y_);
                }
              },
          .autosave_on_focus_lost =
              [shell]() {
                shell->MaybeAutosaveDirtyTabs(true);
                shell->glue_->notes_sync->PushWaiting();
                if (shell->context_.current_project_state.id.IsRemote()) {
                  shell->MakePersistenceCoordinator().SaveSessionState();
                }
                if (shell->glue_->remote_host_service != nullptr) {
                  shell->glue_->remote_host_service->LeaveSessions();
                }
              },
          .end_selection_gesture = [shell]() { shell->AbandonPointerGestures(); },
          .handle_key_down =
              [shell](const SDL_KeyboardEvent& event) {
                if (event.key == SDLK_ESCAPE &&
                    shell->context_.interaction_state.tab_drag.kind != TabDragKind::None &&
                    shell->MakeTabMouseCoordinator().CancelDrag()) {
                  shell->RequestPreparedFrame();
                  return true;
                }
                if (event.key == SDLK_ESCAPE && shell->context_.interaction_state.path_drag.armed &&
                    shell->MakeSidebarMouseCoordinator().CancelPathDrag()) {
                  shell->RequestPreparedFrame();
                  return true;
                }
                return shell->MakeKeyInputCoordinator().HandleKeyDown(event);
              },
          .handle_key_up =
              [shell](const SDL_KeyboardEvent& event) {
                const ProjectWorkspaceState& state = shell->context_.current_project_state;
                if ((event.key != SDLK_LCTRL && event.key != SDLK_RCTRL) || !state.overlay.visible ||
                    state.overlay.mode != OverlayMode::QuickPick ||
                    state.overlay.workflow.quick_pick.kind != QuickPickKind::RecentEditor) {
                  return false;
                }
                return shell->ActivateOverlaySelection();
              },
          .handle_file_drop =
              [shell](const char* dropped_path, float x, float y) {
                if (dropped_path == nullptr) {
                  return false;
                }
                if (const auto layout = shell->CurrentWorkspaceLayout();
                    layout.has_value() && shell->BottomPanelVisible() &&
                    Contains(BottomPanelContentRect(*layout), x, y)) {
                  TerminalPanelService& terminals = shell->MakeTerminalPanelService();
                  if (TerminalPaneState* pane = terminals.PaneAt(*layout, x, y);
                      pane != nullptr && pane->session.running()) {
                    (void)terminals.ActivatePaneAt(*layout, x, y);
                    shell->context_.current_project_state.surface.focus = FocusTarget::Panel;
                    return shell->MakeTextInputCoordinator().TypeFileIntoTerminal(
                        *pane, std::filesystem::path(dropped_path));
                  }
                }
                std::filesystem::path note_under_drop;
                if (const auto layout = shell->CurrentWorkspaceLayout(); layout.has_value()) {
                  for (const EditorPaneLayout& pane : shell->ComputeEditorPaneLayouts(*layout)) {
                    const auto& groups = shell->context_.current_project_state.editor_groups;
                    if (Contains(pane.rect, x, y) && pane.group_index < groups.size() &&
                        groups[pane.group_index].has_active_tab() &&
                        TabIsNote(groups[pane.group_index].active_tab())) {
                      note_under_drop = groups[pane.group_index].active_tab().path;
                    }
                  }
                }
                const FileDropRequest request = ResolveFileDrop(
                    std::filesystem::path(dropped_path),
                    !shell->context_.current_project_state.root.empty(), note_under_drop);
                return ApplyFileDrop(
                    request,
                    FileDropOperations{
                        .open_project =
                            [shell](const std::filesystem::path& root) {
                              return shell->OpenProjectTab(root, true, true);
                            },
                        .open_file =
                            [shell](const std::filesystem::path& path) {
                              shell->OpenFile(path);
                            },
                        .attach_to_note =
                            [shell](const std::filesystem::path& source, const std::filesystem::path& note) {
                              return shell->MakeNotesService().Attach(note, {source});
                            },
                    });
              },
      });
}

WorkspaceWakeController WorkspaceShell::Bootstrapper::BuildWakeController() const {
  auto* shell = &shell_;
  return WorkspaceWakeController(
      WorkspaceWakeController::Operations{
          .reload_plugins_if_assets_changed =
              [shell](bool force_check) {
                return shell->ReloadPluginsIfPluginAssetsChanged(force_check);
              },
          .caret_phase_due = [shell]() { return shell->CaretPhaseDue(); },
      });
}

void WorkspaceShell::Bootstrapper::WireQuickPick() const {
  WorkspaceShell* const shell = &shell_;
  shell->quick_pick_service_.Configure(
      shell->context_.current_project_state.overlay.workflow.quick_pick,
      QuickPickService::Operations{
          .show_overlay = [shell]() { shell->ShowOverlay(OverlayMode::QuickPick); },
          .showing =
              [shell]() {
                return shell->context_.current_project_state.overlay.visible &&
                       shell->context_.current_project_state.overlay.mode == OverlayMode::QuickPick;
              },
          .list_changed =
              [shell]() {
                shell->ResetOverlayScroll();
                shell->RequestPreparedFrame();
              },
          .start_launch_config =
              [shell](std::size_t index) {
                ProjectWorkspaceState& state = shell->context_.current_project_state;
                if (index >= state.launch_configs.size()) {
                  return;
                }
                ChooseLaunchConfig(state, index);
                shell->StartDebugging(state.launch_configs[index], state.root.generic_string());
              },
          .preview_theme =
              [shell](std::string_view id) {
                shell->MakePersistenceCoordinator().PreviewColorscheme(id);
                shell->RequestPreparedFrame();
              },
          .end_theme_preview =
              [shell]() {
                shell->MakePersistenceCoordinator().EndColorschemePreview();
                shell->RequestPreparedFrame();
              },
          .choose_theme =
              [shell](std::string_view id) {
                (void)shell->MakePersistenceCoordinator().ApplyColorscheme(id, true);
                shell->RequestPreparedFrame();
              },
          .reveal =
              [shell](const std::filesystem::path& path, std::size_t line, std::size_t column) {
                editor::TextViewport* viewport = shell->ActiveEditorViewport();
                if (viewport == nullptr || viewport->path() != path || line >= viewport->lines().size()) {
                  return;
                }
                viewport->JumpCursorTo(line, std::min(column, viewport->lines().LineLength(line)));
                viewport->CenterLine(line);
                shell->RequestPreparedFrame();
              },
          .restore_view =
              [shell](const QuickPickState::View& view) {
                editor::TextViewport* viewport = shell->ActiveEditorViewport();
                if (viewport == nullptr || viewport->path() != view.path) {
                  return;
                }
                viewport->ApplyRestoredViewState(view.line, view.column, view.scroll, viewport->horizontal_scroll());
                shell->RequestPreparedFrame();
              },
          .requery =
              [shell](QuickPickKind kind, const std::string& query) {
                if (kind == QuickPickKind::Note) {
                  shell->MakeNotesService().Search().Find(query, [shell](std::vector<NoteMatch> found) {
                    std::vector<QuickPickItem> items;
                    items.reserve(found.size());
                    for (NoteMatch& match : found) {
                      std::string detail = std::move(match.place);
                      if (!match.line.empty()) {
                        detail.append(kFactSeparator).append(match.line);
                      }
                      items.push_back(QuickPickItem{
                          .index = items.size(),
                          .value = match.path.string(),
                          .primary_label = std::move(match.name),
                          .secondary_label = std::move(detail),
                          .search_text = {},
                      });
                    }
                    (void)shell->quick_pick_service_.DeliverItems(QuickPickKind::Note, std::move(items));
                  });
                  return;
                }
                if (kind != QuickPickKind::WorkspaceSymbol) {
                  return;
                }
                const std::filesystem::path root = shell->context_.current_project_state.root;
                std::string error;
                const bool asked = shell->assist_service_.navigation().QueryWorkspaceSymbols(
                    query,
                    [shell, root](std::vector<NavigationAssist::WorkspaceSymbolHit> hits) {
                      std::vector<QuickPickItem> items;
                      items.reserve(hits.size());
                      for (NavigationAssist::WorkspaceSymbolHit& hit : hits) {
                        const std::filesystem::path relative = hit.path.lexically_relative(root);
                        std::string where = relative.empty() || util::RelativePathClimbsOut(relative)
                                                ? hit.path.generic_string()
                                                : relative.generic_string();
                        items.push_back(QuickPickItem{
                            .index = items.size(),
                            .value = hit.path.string(),
                            .line = hit.line,
                            .column = static_cast<std::size_t>(std::max(hit.character, 0)),
                            .primary_label = std::move(hit.name),
                            .secondary_label = hit.container.empty() ? where : hit.container + " · " + where,
                            .search_text = {},
                        });
                      }
                      (void)shell->quick_pick_service_.DeliverItems(QuickPickKind::WorkspaceSymbol, std::move(items));
                    },
                    &error);
                if (!asked) {
                  shell->quick_pick_service_.Fail(QuickPickKind::WorkspaceSymbol,
                                           error.empty() ? "No language server to ask" : error);
                }
              },
          .open_workspace_symbol =
              [shell](const std::filesystem::path& path, std::size_t line, std::size_t character) {
                shell->assist_service_.navigation().OpenWorkspaceSymbol(path, line, static_cast<int>(character));
              },
          .set_language = [shell](const std::string& language) { shell->ApplyLanguageModeToActiveEditor(language); },
          .activate_tab =
              [shell](std::uint64_t stable_id) {
                const EditorGroup& group = shell->context_.current_project_state.focused_group();
                for (std::size_t i = 0; i < group.open_tabs.size(); ++i) {
                  if (group.open_tabs[i].stable_id == stable_id) {
                    shell->MakeEditorTabService().Activate(i);
                    shell->RequestPreparedFrame();
                    return;
                  }
                }
              },
          .run_command_line =
              [shell](const std::string& command_line) {
                const ParsedCommandLine parsed = ParseCommandLine(command_line);
                if (parsed.tokens.empty()) {
                  return;
                }
                std::vector<std::string> args;
                for (std::size_t i = 1; i < parsed.tokens.size(); ++i) {
                  args.push_back(parsed.tokens[i].text);
                }
                (void)shell->ExecuteCommandName(parsed.tokens.front().text, args, ActionSource::Command);
              },
          .open_note =
              [shell](const std::filesystem::path& note) {
                shell->MakeNotesService().OpenNote(note, KeyboardAfterOpen::MovesToTheEditor);
              },
      });
}

void WorkspaceShell::Bootstrapper::WireNoteReminders() const {
  WorkspaceShell* const shell = &shell_;
  const std::filesystem::path notes_root = project::notes::NotesRoot();
  const auto fire_on_the_shell_thread = [shell, writes = &shell->file_io_.writes]() {
    writes->Begin([shell]() -> project::FileWriteService::Continuation {
      return [shell]() {
        if (shell->glue_->note_reminders != nullptr) {
          shell->glue_->note_reminders->FireDue();
        }
      };
    });
  };
  shell->glue_->note_reminders = std::make_unique<NoteReminderService>(
      project::notes::NotesRoot(),
      NoteReminderService::Operations{
          .now = [shell]() { return shell->glue_->note_clock.Now(); },
          .arm =
              [shell, fire_on_the_shell_thread](std::optional<std::int64_t> due) {
                std::unique_ptr<platform::WallClockAlarm>& alarm = shell->glue_->note_reminder_alarm;
                if (alarm == nullptr && !due.has_value()) {
                  return;
                }
                if (alarm == nullptr) {
                  alarm = std::make_unique<platform::WallClockAlarm>(fire_on_the_shell_thread);
                }
                if (!alarm->Arm(shell->glue_->note_clock.WallTimeOf(due))) {
                  util::Log("note reminders: the wall-clock alarm could not be armed");
                  shell->Notify(NotificationService::Request{
                      .tone = NotificationService::Tone::Error,
                      .key = std::string(kNoteReminderAlarmFailedKey),
                      .message = "Note reminders cannot ring: the system timer could not be set."});
                }
              },
          .notify = [shell](NotificationService::Request request) { shell->Notify(std::move(request)); },
          .dismiss = [shell](std::string_view key) { shell->DismissNotification(key); },
          .notify_desktop =
              [shell](NoteReminderService::DesktopNotice notice) {
                if (NativeDialogsDisabledForTesting()) {
                  return;
                }
                shell->project_background_executor_.Post([notice = std::move(notice)]() {
                  const std::optional<std::string> text = util::ReadTextFile(notice.note);
                  (void)platform::ShowDesktopNotification(
                      notice.summary, text.has_value() ? project::notes::FirstNoteLine(*text) : std::string_view{});
                });
              },
          .store =
              [shell, notes_root](std::string note, std::optional<project::notes::ReminderRecord> record) {
                project::FileWriteGate* gate = &shell->MakeRemoteHostService().LocalProjectWriteGate();
                shell->file_io_.writes.Begin([gate, notes_root, note = std::move(note), record = std::move(record)]()
                                                 -> project::FileWriteService::Continuation {
                  if (!project::notes::StoreReminderFile(*gate, notes_root, note, record)) {
                    util::Log("note reminders: the reminder of " + note + " could not be stored");
                  }
                  return {};
                });
              },
          .claim_rings =
              [shell, notes_root](std::vector<project::notes::ReminderRingClaim> claims) {
                project::FileWriteGate* gate = &shell->MakeRemoteHostService().LocalProjectWriteGate();
                shell->file_io_.writes.Begin(
                    [shell, gate, notes_root, claims = std::move(claims)]() -> project::FileWriteService::Continuation {
                      return [shell, outcomes = project::notes::ClaimReminderRings(*gate, notes_root, claims)]() {
                        if (shell->glue_->note_reminders != nullptr) {
                          shell->glue_->note_reminders->RingsClaimed(outcomes);
                        }
                      };
                    });
              },
          .changed = [shell]() { RefreshNotesPlace(shell); },
      });
  shell->glue_->note_reminder_sync = std::make_unique<NoteReminderSyncService>(
      notes_root, *shell->glue_->note_reminders,
      NoteReminderSyncService::Operations{
          .begin_write = [writes = &shell->file_io_.writes](
                             project::FileWriteService::Write write) { writes->Begin(std::move(write)); },
          .write_gate = [shell]() -> project::FileWriteGate& {
            return shell->MakeRemoteHostService().LocalProjectWriteGate();
          },
          .hub_lists = [shell](std::string_view note) { return shell->glue_->notes_sync->HubLists(note); },
          .sync_wanted =
              [shell]() {
                return NotesSyncService::Wanted(shell->GetSettingValue(kNotesSyncHostSetting).value_or(std::string()));
              },
          .first_outcome_pending =
              [shell]() {
                return shell->glue_->notes_sync->FirstOutcomePending(
                    shell->GetSettingValue(kNotesSyncHostSetting).value_or(std::string()));
              },
          .synced = [shell]() { return shell->glue_->notes_sync->Synced(); },
      });
  shell->glue_->note_reminder_sync->RestoreAtLaunch();
}

void WorkspaceShell::Bootstrapper::WireNotesSync() const {
  WorkspaceShell* const shell = &shell_;
  using Link = NotesSyncService::Link;
  shell->glue_->notes_sync = std::make_unique<NotesSyncService>(NotesSyncService::Operations{
      .link_config = [shell](const project::remote::RemoteHostTarget& hub) -> std::optional<Link::Config> {
        std::filesystem::path notes = project::notes::NotesRoot();
        if (notes.empty()) {
          return std::nullopt;
        }
        RemoteHostService& hosts = shell->MakeRemoteHostService();
        return Link::Config{
            .host = hub.Display(),
            .connect_hub = project::remote::NotesHubOverHostSession(hosts.SessionConfig(hub)),
            .notes = std::move(notes),
            .trash = platform::SystemTrashFolder(),
            .machine_name = hosts.MachineName(),
            .machine_id = [] { return platform::MachineId(); }};
      },
      .route_writes = [shell](const std::filesystem::path& notes,
                              project::FileWriteGate& gate) { shell->MakeRemoteHostService().RouteWrites(notes, gate); },
      .stop_routing =
          [shell](const std::filesystem::path& notes) {
            if (shell->glue_->remote_host_service != nullptr) {
              shell->glue_->remote_host_service->StopRouting(notes);
            }
          },
      .post =
          [writes = &shell->file_io_.writes](std::function<void()> on_shell_thread) {
            writes->Begin([on_shell_thread = std::move(on_shell_thread)]() -> project::FileWriteService::Continuation {
              return on_shell_thread;
            });
          },
      .retire = [shell](std::shared_ptr<Link> link) {
        shell->project_background_executor_.Post([link = std::move(link)]() mutable { link.reset(); });
      },
      .after_pending_writes =
          [writes = &shell->file_io_.writes](std::function<void()> job) {
            writes->Begin([job = std::move(job)]() -> project::FileWriteService::Continuation {
              job();
              return {};
            });
          },
      .notify = [shell](NotificationService::Request request) { shell->Notify(std::move(request)); },
      .dismiss = [shell](std::string_view key) { shell->DismissNotification(key); },
      .notice_shown = [shell](std::string_view key) { return shell->notification_service_.FindRow(key).has_value(); },
      .problem_rows_shown =
          [shell]() {
            return shell->context_.current_project_state.sidebar.visible && shell->ActiveSidebarMode() == SidebarMode::Notes &&
                   shell->context_.current_project_state.sidebar.notes.sync_problems_open;
          },
      .pulled =
          [shell](std::vector<std::filesystem::path> changed, std::vector<std::filesystem::path> removed) {
            ApplyPulledNotes(shell, std::move(changed), std::move(removed));
          },
      .changed =
          [shell]() {
            shell->glue_->note_reminder_sync->SyncChanged();
            RefreshNotesPlace(shell);
          },
  });
}

void WorkspaceShell::Bootstrapper::ApplyPulledNotes(WorkspaceShell* shell, std::vector<std::filesystem::path> changed,
                                                    std::vector<std::filesystem::path> removed) {
  shell->glue_->note_reminder_sync->TakePulled(&changed, &removed);
  project::ProjectChangeBatch batch;
  for (std::filesystem::path& path : changed) {
    batch.file_changes.push_back(
        project::ProjectFileChange{.kind = project::ProjectFileChangeKind::Modified, .absolute_path = std::move(path)});
  }
  if (!batch.file_changes.empty()) {
    shell->ApplyProjectChangeBatch(batch);
  }
  for (const std::filesystem::path& path : removed) {
    const editor::TextViewport* open =
        OpenEditorViewOfPath(shell->context_.current_project_state.editor_groups, path.lexically_normal());
    if (open != nullptr && open->dirty()) {
      continue;
    }
    (void)shell->glue_->note_reminders->Forget(path);
    EditorTabService& editor_tabs = shell->MakeEditorTabService();
    PromptSurfaceService& prompt_surfaces = shell->MakePromptSurfaceService();
    shell->MakePathMutationCoordinator(editor_tabs, prompt_surfaces).ReconcileAfterExternalDelete(path);
  }
  if (shell->glue_->notes_service != nullptr) {
    shell->glue_->notes_service->Listings().MarkStale();
  }
  RefreshNotesPlace(shell);
}

void WorkspaceShell::Bootstrapper::RefreshNotesPlace(WorkspaceShell* shell) {
  if (shell->ActiveSidebarMode() == SidebarMode::Notes) {
    shell->MakeSidebarService().RefreshHostView({});
  }
  shell->RequestPreparedFrame();
}

void WorkspaceShell::Bootstrapper::WireTabStrip() const {
  WorkspaceShell* const shell = &shell_;
  shell->tab_strip_chrome_.Configure(
      shell->context_, shell->theme_, shell->tab_strip_service_, shell->layout_mode_service_, shell->output_channels_,
      WorkspaceTabStripChrome::Operations{
          .project_tab_display_title =
              [shell](std::size_t index) { return shell->ProjectTabDisplayTitle(index); },
          .project_tab_tooltip_label =
              [shell](std::size_t index) { return shell->ProjectTabTooltipLabel(index); },
          .project_catalog_entry =
              [shell](std::size_t index) -> const ProjectWorkspaceState* {
                return shell->ProjectCatalogEntry(index);
              },
          .project_catalog_root =
              [shell](std::size_t index) -> const std::filesystem::path& {
                return shell->ProjectCatalogRoot(index);
              },
          .editor_tab_display_title =
              [shell](std::size_t group_index, std::size_t index) {
                return shell->TabDisplayTitle(group_index, index);
              },
          .editor_tab_tooltip_label =
              [shell](std::size_t group_index, std::size_t index) {
                return shell->TabTooltipLabel(group_index, index);
              },
          .current_window_rect = [shell]() { return shell->CurrentWindowRect(); },
          .editor_group_tab_strip_width =
              [shell](std::size_t group_index) { return shell->EditorGroupTabStripWidth(group_index); },
          .measure_width =
              [shell](std::string_view text) { return shell->text_renderer_.MeasureWidth(text); },
          .show_output_channel = [shell](std::string_view id) { shell->ShowOutputChannel(id); },
          .close_output_channel_tab =
              [shell](std::string_view id) { shell->CloseOutputChannelTab(id); },
          .close_terminal_tab =
              [shell](std::size_t index) { shell->MakeTerminalPanelService().CloseTerminalTab(index); },
          .request_bottom_panel_frame = [shell]() { shell->RequestPreparedFrame(); },
          .request_frame = [shell]() { shell->RequestPreparedFrame(); },
      });
}

void WorkspaceShell::Bootstrapper::WireLsp() const {
  WorkspaceShell* const shell = &shell_;
  shell->lsp_service_.Configure(
      shell->context_, shell->completion_registry_, shell->code_action_registry_,
      LspService::Operations{
          .active_editable_viewport = [shell]() { return shell->ActiveEditableViewport(); },
          .refresh_problems_sidebar = [shell]() { shell->RefreshProblemsSidebar(); },
          .request_frame = [shell]() { shell->RequestPreparedFrame(); },
          .notify_info = [shell](std::string message) { shell->Notify(NotificationService::Tone::Info, message); },
          .apply_server_workspace_edit =
              [shell](const LspClient& client, LspClient::WorkspaceEdit edit) {
                return shell->workspace_edit_service_.ApplyServerEdit(client, std::move(edit));
              },
          .get_setting_value = [shell](std::string_view id) { return shell->GetSettingValue(id); },
          .plugin_has_definition_provider =
              [shell](std::string_view language_id) {
                return shell->plugin_runtime_.Host().HasLanguageProvider(
                    plugin::PluginHost::ContributedLanguageProvider::Kind::Definition,
                    language_id);
              },
          .plugin_has_references_provider =
              [shell](std::string_view language_id) {
                return shell->plugin_runtime_.Host().HasLanguageProvider(
                    plugin::PluginHost::ContributedLanguageProvider::Kind::References,
                    language_id);
              },
      });
  shell->lsp_service_.SetTheme(&shell->theme_);
}

void WorkspaceShell::Bootstrapper::WireDebug() const {
  WorkspaceShell* const shell = &shell_;
  shell->debug_service_.Configure(
      shell->context_,
      DebugService::Operations{
          .append_console_output =
              [shell](int session_id, const std::string& label,
                     const dap_protocol::DapOutputEvent& output) {
                shell->AppendDebugConsoleOutput(session_id, label, output);
                shell->control_channel_service_.OnDebugOutput(output.category, output.output);
              },
          .show_debug_console =
              [shell](int session_id, const std::string& label) {
                shell->ShowDebugConsole(session_id, label);
              },
          .remove_debug_console = [shell](int session_id) { shell->RemoveDebugConsole(session_id); },
          .notify_session_state_changed =
              [shell](DebugSession::State ) { shell->RequestPreparedFrame(); },
          .notify_session_terminated =
              [shell](int session_id, bool failed, const std::string& reason) {
                shell->control_channel_service_.OnDebugTerminated(session_id, reason);
                if (failed) {
                  shell->Notify(NotificationService::Tone::Error,
                         reason.empty() ? std::string("Debug adapter exited unexpectedly")
                                        : reason);
                }
              },
          .notify_stop_began =
              [shell](const std::string& reason, int thread_id) {
                shell->control_channel_service_.OnDebugStopBegan(reason, thread_id);
              },
          .notify_stop_resolved =
              [shell]() { shell->control_channel_service_.OnDebugStopped(); },
          .request_frame = [shell]() { shell->RequestPreparedFrame(); },
          .queue_editor_hover_refresh = [shell]() { shell->QueueEditorHoverRefresh(); },
          .focus_source_location =
              [shell](const std::filesystem::path& path, std::size_t line) {
                (void)shell->OpenFileAt(path, {.line = line});
                shell->context_.current_project_state.surface.focus = FocusTarget::Editor;
                shell->RequestPreparedFrame();
              },
          .show_call_stack_panel =
              [shell]() {
                shell->MakeDebugPaneService().OpenOnStop();
              },
          .notify_error =
              [shell](const std::string& message) { shell->Notify(NotificationService::Tone::Error, message); },
      });
}

void WorkspaceShell::Bootstrapper::WireControlChannel() const {
  WorkspaceShell* const shell = &shell_;
  shell->control_channel_service_.Configure(
      shell->context_,
      ControlChannelService::Operations{
          .execute_command_line =
              [shell](const std::string& line) {
                shell->frame_state_.focus_autosave_armed = true;
                return shell->ExecuteControlCommand(line);
              },
          .emit_jsonl = [](const std::string& line) { std::cout << line << '\n' << std::flush; },
          .adapters =
              [shell]() {
                std::vector<ControlAdapterInfo> adapters;
                for (const auto& detail : shell->CurrentDapManager().AdapterDetails()) {
                  adapters.push_back(ControlAdapterInfo{detail.type, detail.command});
                }
                return adapters;
              },
          .ensure_debugger_enabled = [shell]() { shell->EnsureDebuggerEnabledTransiently(); },
          .notifications = &shell->notification_service_,
          .remote_project =
              [shell](const std::filesystem::path& root) -> std::optional<ControlRemoteProjectInfo> {
                const auto snapshot = shell->MakeRemoteHostService().SnapshotOf(root);
                if (!snapshot.has_value()) {
                  return std::nullopt;
                }
                using State = project::remote::RemoteHostSession::State;
                const auto& sync = snapshot->sync;
                std::string state;
                switch (snapshot->state) {
                  case State::Disconnected: state = "disconnected"; break;
                  case State::Connecting: state = "connecting"; break;
                  case State::NeedsAuth: state = "needs-auth"; break;
                  case State::StartingServer: state = "starting"; break;
                  case State::Installing: state = "installing"; break;
                  case State::Reconnecting: state = "reconnecting"; break;
                  case State::Offline: state = "offline"; break;
                  case State::Ready:
                    state = sync.Busy()            ? "syncing"
                            : !sync.error.empty()  ? "sync-failed"
                            : !sync.synced_once()  ? "syncing"
                                                   : "ready";
                    break;
                }
                const auto count = [](std::size_t n) { return static_cast<std::int64_t>(n); };
                return ControlRemoteProjectInfo{
                    .host = snapshot->host,
                    .host_root = snapshot->host_root,
                    .state = std::move(state),
                    .message = snapshot->message,
                    .error = snapshot->error.empty() && snapshot->state == State::Ready ? sync.error : snapshot->error,
                    .files = count(sync.files),
                    .files_pending = count(std::min(sync.absent + sync.stale, sync.files)),
                    .unsent_pushes = count(sync.dirty),
                    .unsent_until_host_reads = count(sync.dirty_until_host_reads),
                    .conflicts = count(sync.conflicts),
                    .blocked = count(sync.blocked),
                    .held_deletes = count(sync.held_deletes),
                    .review_read = snapshot->review_read,
                };
              },
          .keybindings = [shell]() -> const std::vector<ResolvedKeybinding>& {
            return shell->ResolvedKeybindings();
          },
          .action_enabled = [shell](ActionId id) { return shell->MakeActionAvailability().IsEnabled(id); },
          .ui = shell->MakeControlUiOperations(),
          .window_hit_region = [shell](float x, float y) -> std::string_view {
            const auto window = shell->CurrentWindowRect();
            if (!window.has_value() || x < 0.0f || y < 0.0f || x >= window->w || y >= window->h) {
              return "outside";
            }
            switch (shell->WindowHitTest(x, y)) {
              case SDL_HITTEST_NORMAL:
                return "normal";
              case SDL_HITTEST_DRAGGABLE:
                return "draggable";
              default:
                return "resize";
            }
          },
          .active_buffer = [shell]() -> ControlActiveBuffer {
            const editor::TextViewport* viewport = shell->ActiveNavigableViewport();
            if (viewport == nullptr || viewport->is_placeholder()) {
              return {};
            }
            const ProjectWorkspaceState& project = shell->context_.current_project_state;
            const EditorGroup& group = project.focused_group();
            const auto* ghost = project.ghost_text_if_present();
            return ControlActiveBuffer{
                .viewport = viewport,
                .kind = shell->ActiveMergeTab() != nullptr     ? "merge"
                        : shell->ActiveCompareTab() != nullptr ? "compare"
                                                        : "editor",
                .save_pending = group.has_active_tab() && TabSavePending(group.active_tab()),
                .ghost_lines = ghost != nullptr ? std::span(ghost->lines) : std::span<const std::string>{},
            };
          },
          .output_channels = &shell->output_channels_,
          .plugin_command_names = [shell]() { return shell->plugin_runtime_.Host().CommandNames(); },
          .sidebar_view_ids = [shell]() { return shell->OrderedSidebarViewIds(); },
          .settings =
              [shell]() { return AllSettingInfos(shell->plugin_runtime_.Host(), {shell->theme_service_.Ids(), shell->theme_service_.DisplayNames(), shell->theme_service_.ActiveId()}); },
          .setting_value = [shell](std::string_view id) { return shell->GetSettingValue(id); },
          .persistence =
              [shell]() {
                return ControlPersistenceState{
                    .crash_flush_armed = shell->session_flush_.armed(),
                    .writes_settled = shell->persistence_service_.WritesSettled(),
                    .write_failing = shell->persistence_service_.WriteFailing(),
                    .file_writes_in_flight = shell->file_io_.writes.PendingCount(),
                    .file_reads_in_flight = shell->file_io_.reads.PendingCount(),
                };
              },
          .note_clock =
              [shell](std::int64_t advance_seconds) {
                NoteClock& clock = shell->glue_->note_clock;
                NoteReminderService* const reminders = shell->glue_->note_reminders.get();
                clock.ahead_seconds += advance_seconds;
                if (advance_seconds > 0 && reminders != nullptr) {
                  reminders->FireDue();
                }
                ControlNoteClock answer{.now = clock.Now(), .ahead_seconds = clock.ahead_seconds, .reminders = {}};
                if (reminders != nullptr) {
                  for (const NoteReminderService::Reminder& reminder : reminders->Reminders()) {
                    answer.reminders.push_back({reminder.note, reminder.due, reminder.unseen});
                  }
                }
                return answer;
              },
          .lsp_readiness = [shell]() { return shell->lsp_service_.ActiveLspReadinessWord(); },
          .request_frame = [shell]() { shell->RequestPreparedFrame(); },
      });
}

void WorkspaceShell::Bootstrapper::WireWorkspaceEdits() const {
  WorkspaceShell* const shell = &shell_;
  shell->workspace_edit_service_.Configure(
      shell->context_, shell->lsp_service_,
      WorkspaceEditService::Operations{
          .active_editable_viewport = [shell]() { return shell->ActiveEditableViewport(); },
          .reset_caret_blink = [shell]() { shell->ResetCaretBlink(); },
          .note_active_editable_edit =
              [shell]() { shell->NoteActiveEditableEdit(); },
          .request_frame = [shell]() { shell->RequestPreparedFrame(); },
          .confirm_rename_save =
              [shell](std::string detail) {
                shell->OpenPromptSurface(PromptSurfaceState::Action::ConfirmRenameSave,
                                  PromptSurfaceState::Kind::Confirm, std::filesystem::path{},
                                  std::string{});
                shell->context_.prompts.surface.detail = std::move(detail);
                shell->RequestPreparedFrame();
              },
          .notify_error =
              [shell](std::string message) {
                shell->Notify(NotificationService::Tone::Error, std::move(message));
              },
          .notify_buffer_saved =
              [shell](const std::filesystem::path& path) { shell->NotifyPluginBufferSave(path); },
          .run_closed_file_edits_async =
              [shell](std::vector<ClosedFileEditBucket> buckets) {
                project::FileWriteGate* gate = &shell->context_.current_project_state.write_gate();
                shell->file_io_.writes.Begin(
                    [shell, gate, buckets = std::move(buckets)]() -> project::FileWriteService::Continuation {
                      if (!WorkspaceEditService::RunClosedFileEdits(buckets, *gate).any_failed) {
                        return {};
                      }
                      return [shell] {
                        shell->Notify(NotificationService::Tone::Error,
                                      "The language server's changes to some closed files could not be written.");
                      };
                    });
              },
          .reconcile_tabs_after_resource_rename =
              [shell](const std::filesystem::path& old_path, const std::filesystem::path& new_path) {
                EditorTabService& editor_tabs = shell->MakeEditorTabService();
                PromptSurfaceService& prompt_surfaces = shell->MakePromptSurfaceService();
                shell->MakePathMutationCoordinator(editor_tabs, prompt_surfaces)
                    .ReconcileAfterExternalRename(old_path, new_path);
              },
          .follow_applied_edit =
              [shell](const editor::TextViewport& viewport) {
                if (shell->debug_service_.ShiftBreakpointsForViewportEdit(viewport)) {
                  shell->RequestPreparedFrame();
                }
              },
          .reconcile_tabs_after_resource_delete =
              [shell](const std::filesystem::path& path) {
                EditorTabService& editor_tabs = shell->MakeEditorTabService();
                PromptSurfaceService& prompt_surfaces = shell->MakePromptSurfaceService();
                shell->MakePathMutationCoordinator(editor_tabs, prompt_surfaces)
                    .ReconcileAfterExternalDelete(path);
              },
          .refresh_views_after_resource_ops =
              [shell](const std::filesystem::path& preferred_tree_path) {
                EditorTabService& editor_tabs = shell->MakeEditorTabService();
                PromptSurfaceService& prompt_surfaces = shell->MakePromptSurfaceService();
                shell->MakePathMutationCoordinator(editor_tabs, prompt_surfaces)
                    .RefreshViewsAfterExternalMutation(preferred_tree_path);
              },
          .dispose_staged_paths_async =
              [shell](std::vector<std::filesystem::path> staged) {
                project::FileWriteGate* gate = &shell->context_.current_project_state.write_gate();
                shell->file_io_.writes.Begin(
                    [gate, staged = std::move(staged)]() -> project::FileWriteService::Continuation {
                      gate->DisposeStaged(staged);
                      return {};
                    });
              },
      });
}

void WorkspaceShell::Bootstrapper::WireAssist() const {
  WorkspaceShell* const shell = &shell_;
  shell->assist_service_.Configure(
      shell->context_, shell->plugin_runtime_, shell->output_channels_, shell->language_contract_, shell->workspace_edit_service_,
      AssistService::Operations{
          .get_setting_value =
              [shell](std::string_view id) { return shell->GetSettingValue(id); },
          .active_editable_viewport = [shell]() { return shell->ActiveEditableViewport(); },
          .active_editor_viewport = [shell]() { return shell->ActiveEditorViewport(); },
          .active_editor_tab = [shell]() { return shell->ActiveEditorTab(); },
          .active_compare_tab = [shell]() { return shell->ActiveCompareTab(); },
          .active_merge_tab = [shell]() { return shell->ActiveMergeTab(); },
          .lsp_client_for_viewport =
              [shell](const editor::TextViewport& viewport, std::string* language_id) {
                return shell->LspClientForViewport(viewport, language_id);
              },
          .current_lsp_manager = [shell]() -> LspManager& { return shell->CurrentLspManager(); },
          .ensure_lsp_document_open =
              [shell](const editor::TextViewport& viewport,
                     LspClient& client,
                     std::string_view language_id) {
                shell->EnsureLspDocumentOpen(viewport, client, language_id);
              },
          .begin_tracked_lsp_request = [shell]() { return shell->BeginTrackedLspRequest(); },
          .show_overlay = [shell](OverlayMode mode) { shell->ShowOverlay(mode); },
          .dismiss_overlay = [shell](bool focus_editor) { shell->DismissOverlay(focus_editor); },
          .read_clipboard_text = [shell]() { return shell->clipboard_.Read(); },
          .reset_caret_blink = [shell]() { shell->ResetCaretBlink(); },
          .request_frame = [shell]() { shell->RequestPreparedFrame(); },
          .note_active_editable_edit =
              [shell]() { shell->NoteActiveEditableEdit(); },
          .refresh_compare_tab_derived_state =
              [shell](CompareTabState& tab) { shell->RefreshCompareTabDerivedState(tab); },
          .sync_compare_selection_from_viewport =
              [shell](CompareTabState& tab, bool keep_top_line) {
                shell->SyncCompareSelectionFromViewport(tab, keep_top_line);
              },
          .update_merge_tracking_after_viewport_edit =
              [shell](MergeTabState& tab) {
                shell->UpdateMergeTrackingAfterViewportEdit(tab);
              },
          .notify_info = [shell](std::string message) { shell->Notify(NotificationService::Tone::Info, message); },
          .post_status_message =
              [shell](std::string_view text) {
                shell->status_bar_model_service_.PostMessage(text, StatusTone::Default, SDL_GetTicks());
                shell->RequestPreparedFrame();
              },
          .notify_warning =
              [shell](std::string key, std::string message) {
                shell->Notify(NotificationService::Request{
                    .tone = NotificationService::Tone::Warning, .key = std::move(key), .message = std::move(message)});
              },
      },
      AssistService::Ports{
          .completion =
              {
                  .has_completion_provider =
                      [shell](std::string_view language_id) {
                        return !language_id.empty() &&
                               (FindProvider(shell->completion_registry_, std::string(language_id)) != nullptr ||
                                shell->lsp_service_.ServesLanguage(std::string(language_id)));
                      },
                  .plugin_completion_trigger_characters =
                      [shell](std::string_view language_id) {
                        const CompletionProviderSpec* provider =
                            language_id.empty() ? nullptr
                                                : FindProvider(shell->completion_registry_, language_id);
                        return provider != nullptr ? provider->trigger_characters : std::string{};
                      },
              },
          .code_actions =
              {
                  .execute_command_name =
                      [shell](std::string_view command_name,
                             const std::vector<std::string>& args,
                             std::string* error_message) {
                        return shell->ExecuteCommandName(command_name, args, ActionSource::Menu,
                                                  error_message);
                      },
                  .collect_lsp_context_diagnostics =
                      [shell](const editor::TextViewport& viewport,
                             const editor::SelectionRange& range,
                             lsp_encoding::PositionEncoding encoding) {
                        return shell->CollectLspContextDiagnostics(viewport, range, encoding);
                      },
              },
          .navigation =
              {
                  .open_file_at = [shell](const std::filesystem::path& path,
                                          const CaretReveal& reveal) { return shell->OpenFileAt(path, reveal); },
                  .show_listing = [shell](std::string_view channel_id) { shell->ShowOutputChannel(channel_id); },
                  .render_listing =
                      [shell](reference_listing::Request request,
                              std::function<void(std::vector<std::string>)> deliver) {
                        shell->interactive_background_executor_.Post(
                            [shell, request = std::move(request), deliver = std::move(deliver)]() mutable {
                              shell->assist_service_.background_results().Post(
                                  [lines = reference_listing::Render(request),
                                   deliver = std::move(deliver)]() mutable { deliver(std::move(lines)); });
                            });
                      },
              },
          .signature_help =
              {
                  .show_signature_help =
                      [shell](SignatureHelpView view) { shell->ShowSignatureHelpPopup(std::move(view)); },
                  .signature_help_showing = [shell]() { return shell->active_signature_help_.has_value(); },
                  .anchor_signature_help_at_caret =
                      [shell]() {
                        const editor::TextViewport* viewport = shell->ActiveEditableViewport();
                        if (shell->active_signature_help_.has_value() && viewport != nullptr) {
                          shell->active_signature_help_->cursor_line = viewport->cursor_line();
                          shell->active_signature_help_->cursor_column = viewport->cursor_column();
                          shell->RequestPreparedFrame();
                        }
                      },
              },
      });
}

namespace {

std::optional<plugin::PluginHost::ActiveBuffer> PluginActiveBuffer(const editor::TextViewport* viewport) {
  if (viewport == nullptr || viewport->path().empty()) {
    return std::nullopt;
  }
  return plugin::PluginHost::ActiveBuffer{
      .path = util::NormalizedPath(viewport->path()),
      .line = viewport->cursor_line() + 1,
      .column = viewport->cursor_column() + 1,
      .content_revision = viewport->content_revision(),
  };
}

std::vector<plugin::OpenBufferRevision> PluginOpenBuffers(const std::vector<EditorGroup>& groups) {
  std::vector<plugin::OpenBufferRevision> open;
  for (const EditorGroup& group : groups) {
    for (const TabEntry& tab : group.open_tabs) {
      if (const editor::TextViewport* view = LoadedBufferViewOf(tab); view != nullptr && !view->path().empty()) {
        open.push_back({.path = util::NormalizedPath(view->path()), .content_revision = view->content_revision()});
      }
    }
  }
  return open;
}

}

void WorkspaceShell::Bootstrapper::WirePluginRuntime() const {
  WorkspaceShell* const shell = &shell_;
  const auto report_plugin_error = [shell](const std::string& text) {
    shell->output_channels_.AppendLine("plugins.error", "Plugin Errors", text);
  };
  const auto show_diagnostics_change = [shell](bool changed) {
    if (changed) {
      shell->RefreshProblemsSidebar();
      shell->RequestPreparedFrame();
    }
  };
  shell->plugin_runtime_.SetCallbacks(plugin::PluginHost::Callbacks{
      .is_command_name_available =
          [](std::string_view name) { return FindWorkspaceActionByCommand(name) == nullptr; },
      .open_file =
          [shell, report_plugin_error](const plugin::PluginHost::OpenFileRequest& request) {
            const std::filesystem::path normalized_path = util::NormalizedPath(request.path);
            const std::string requested = request.path.string();
            const bool opened = request.virtual_document
                                    ? shell->OpenVirtualDocumentInNewTab(requested)
                                    : shell->OpenFileInNewTab(normalized_path);
            if (!opened) {
              const std::string reason =
                  request.virtual_document
                      ? "open_file: no virtual document is registered for '" + requested + "'"
                      : "open_file: could not open '" + normalized_path.generic_string() + "'";
              report_plugin_error(reason);
              return false;
            }
            if (request.line > 0) {
              (void)shell->MakeEditorTabService().RevealInActiveEditor(
                  {.line = static_cast<std::size_t>(request.line - 1),
                   .column = request.column > 0 ? static_cast<std::size_t>(request.column - 1) : 0});
            }
            return true;
          },
      .active_buffer =
          [shell]() -> std::optional<plugin::PluginHost::ActiveBuffer> {
            return PluginActiveBuffer(shell->ActiveEditableViewport());
          },
      .live_buffer_text =
          [shell](const std::filesystem::path& path) -> std::shared_ptr<const plugin::LiveBufferText> {
            const editor::TextViewport* viewport = shell->ActiveEditableViewport();
            if (viewport == nullptr || !util::SameAsNormalizedPath(viewport->path(), path)) {
              viewport = LiveBufferViewOfPath(shell->context_.current_project_state.editor_groups,
                                              path.lexically_normal());
            }
            return viewport != nullptr && !viewport->is_placeholder()
                       ? shell->plugin_runtime_.LiveBufferText(*viewport)
                       : nullptr;
          },
      .open_buffers =
          [shell] { return PluginOpenBuffers(shell->context_.current_project_state.editor_groups); },
      .show_sidebar =
          [shell](std::string_view id) {
            return ActionCoordinator(shell->MakeActionContext()).Execute(ActionId::SidebarShow, {std::string(id)},
                                                    ActionSource::Shortcut);
          },
      .publish_diagnostics =
          [shell, show_diagnostics_change](std::string_view owner,
                 const std::filesystem::path& path,
                 std::vector<editor::Diagnostic> diagnostics) {
            auto& store = shell->context_.current_project_state.diagnostics_store;
            show_diagnostics_change(store.ReplaceForOwnerFile(owner, path, std::move(diagnostics)));
          },
      .clear_file_diagnostics =
          [shell, show_diagnostics_change](std::string_view owner, const std::filesystem::path& path) {
            auto& store = shell->context_.current_project_state.diagnostics_store;
            show_diagnostics_change(store.ClearOwnerFile(owner, path));
          },
      .clear_owner_diagnostics =
          [shell, show_diagnostics_change](std::string_view owner) {
            auto& store = shell->context_.current_project_state.diagnostics_store;
            show_diagnostics_change(store.ClearOwner(owner));
          },
      .publish_decorations =
          [shell](std::string_view owner,
                 const std::filesystem::path& path,
                 editor::PluginDecorationData data) {
            if (shell->context_.current_project_state.EnsurePluginPresentation()
                    .decorations.ReplaceForOwnerFile(owner, path, std::move(data))) {
              shell->RequestPreparedFrame();
            }
          },
      .clear_file_decorations =
          [shell](std::string_view owner, const std::filesystem::path& path) {
            auto& state = shell->context_.current_project_state;
            auto* pres = state.plugin_presentation.get();
            if (pres != nullptr && pres->decorations.ClearOwnerFile(owner, path)) {
              shell->RequestPreparedFrame();
              state.MaybeReleasePluginPresentation();
            }
          },
      .clear_owner_decorations =
          [shell](std::string_view owner) {
            auto& state = shell->context_.current_project_state;
            auto* pres = state.plugin_presentation.get();
            if (pres != nullptr && pres->decorations.ClearOwner(owner)) {
              shell->RequestPreparedFrame();
              state.MaybeReleasePluginPresentation();
            }
          },
      .publish_surface =
          [shell](std::string_view owner, std::string_view surface_id,
                 editor::SurfaceContent content) {
            const editor::SurfacePreviewSlot slot = content.preview;
            ApplyKnownRasterSize(content, shell->surface_texture_cache_);
            if (shell->context_.current_project_state.EnsurePluginPresentation()
                    .surfaces.ReplaceForOwnerSurface(owner, surface_id, std::move(content))) {
              if (slot != editor::SurfacePreviewSlot::None) {
                shell->ActivatePluginSurfacePreview(owner, surface_id, slot);
              }
              shell->RequestPreparedFrame();
            }
          },
      .clear_surface =
          [shell](std::string_view owner, std::string_view surface_id) {
            auto& state = shell->context_.current_project_state;
            auto* pres = state.plugin_presentation.get();
            if (pres != nullptr && pres->surfaces.ClearOwnerSurface(owner, surface_id)) {
              shell->SyncPluginSurfacePreviewClosed();
              shell->RequestPreparedFrame();
              state.MaybeReleasePluginPresentation();
            }
          },
      .clear_owner_surfaces =
          [shell](std::string_view owner) {
            auto& state = shell->context_.current_project_state;
            auto* pres = state.plugin_presentation.get();
            if (pres != nullptr && pres->surfaces.ClearOwner(owner)) {
              shell->SyncPluginSurfacePreviewClosed();
              shell->RequestPreparedFrame();
              state.MaybeReleasePluginPresentation();
            }
          },
      .decode_raster =
          [shell](std::uint64_t hash, int format, std::vector<std::byte> bytes, int width,
                 int height) {
            shell->surface_texture_cache_.Request(
                hash,
                format == 0 ? render::SurfaceTextureCache::RasterFormat::Png
                            : render::SurfaceTextureCache::RasterFormat::Rgba8,
                std::move(bytes), width, height, render::SurfaceTextureCache::Source::Kept);
          },
      .apply_workspace_edit =
          [shell](std::string_view ,
                 const plugin::PluginHost::WorkspaceEditRequest& request) {
            return shell->workspace_edit_service_.ApplyPluginEdit(request);
          },
      .publish_ghost_text =
          [shell](std::string_view owner,
                 const plugin::PluginHost::GhostTextRequest& request) {
            shell->PublishPluginGhostText(owner, request);
          },
      .clear_ghost_text =
          [shell](std::string_view owner) { shell->ClearPluginGhostText(owner); },
      .error_sink = report_plugin_error,
      .log_sink =
          [shell](const std::string& text) {
            shell->output_channels_.AppendLine("plugins.log", "Plugin Log", text);
          },
      .get_setting =
          [shell](std::string_view id) {
            return shell->GetSettingValue(id);
          },
      .stored_settings = [shell]() { return shell->settings_store_.ResolvedValues(); },
      .settings_revision =
          [shell]() {
            return shell->settings_store_.Revision();
          },
      .request_status_redraw =
          [shell]() {
            shell->RequestPreparedFrame();
          },
      .show_notification =
          [shell](const std::string& level, const std::string& message) {
            shell->Notify(NotificationService::ToneFromLevel(level), message);
          },
  });
}

}
