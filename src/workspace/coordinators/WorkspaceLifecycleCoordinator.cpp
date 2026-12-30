#include <memory>

#include "workspace/coordinators/WorkspaceLifecycleCoordinator.h"
#include "workspace/services/TerminalPanelService.h"

#include <optional>
#include <system_error>

#include <chrono>
#include <filesystem>
#include <thread>
#include <utility>

#include "app/SdlWaker.h"
#include "util/BackgroundTaskCounter.h"
#include "editor/RuntimeSyntaxRegistry.h"
#include "project/NoteHistory.h"
#include "project/NotesLibrary.h"
#include "util/Waker.h"
#include "util/StartupTrace.h"
#include "workspace/SettingFlags.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/coordinators/WorkspaceProjectCatalogCoordinator.h"
#include "workspace/services/ProjectCatalogService.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/shell/ProjectInFront.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/shell/ShellGlueCache.h"
#include "workspace/services/EditorTabService.h"
#include "util/InvokeIfSet.h"
#include "workspace/WorkspacePluginRuntime.h"
#include "workspace/persistence/RecentsService.h"
#include "workspace/persistence/SettingsStore.h"
#include "workspace/registries/WorkspaceSettingsRegistry.h"
#include "workspace/persistence/PersistenceService.h"
#include "workspace/control/ControlChannelService.h"

namespace microide::workspace {

LifecycleCoordinator::LifecycleCoordinator(WorkspaceContext& context,
                                           bool& quit_requested,
                                           Services services,
                                           Operations operations)
    : context_(context),
      quit_requested_(quit_requested),
      services_(services),
      operations_(std::move(operations)) {}

bool LifecycleCoordinator::Initialize(const std::filesystem::path& project_root) {
  util::StartupTrace::Scope trace_scope("WorkspaceShell::Initialize");
  operations_.reset_startup_state();

  {
    util::StartupTrace::Scope project_search_scope(
        "WorkspaceShell::InitializeProjectSearchRuntime");
    operations_.initialize_project_search_runtime();
  }
  {
    util::StartupTrace::Scope register_wake_scope("WorkspaceShell::RegisterWakeEvents");
    operations_.register_wake_events();
  }
  {
    util::StartupTrace::Scope syntax_scope("RuntimeSyntaxRegistry::EnsureInitialized");
    editor::runtime_syntax::EnsureInitialized();
  }

  {
    util::StartupTrace::Scope restore_config_scope("WorkspaceShell::RestoreUserConfig");
    if (services_.persistence.RestoreUserConfig() == PersistenceCoordinator::UserConfigRead::Whole) {
      util::InvokeIfSet(operations_.user_settings_read);
    }
  }
  util::InvokeIfSet(operations_.apply_startup_setting_overrides);
  {
    util::StartupTrace::Scope load_themes_scope("WorkspaceShell::LoadThemes");
    services_.persistence.LoadThemes();
  }
  {
    util::StartupTrace::Scope reset_state_scope("WorkspaceShell::ResetProjectScopedState");
    operations_.reset_project_scoped_state(true);
  }

  const bool restores_layout = operations_.restore_session_on_launch();
  if (!operations_.skip_workspace_session_restore()) {
    util::StartupTrace::Scope restore_workspace_scope("WorkspaceShell::RestoreWorkspaceSession");
    if (services_.persistence.RestoreWorkspaceSession(
            restores_layout ? PersistenceCoordinator::StoredWorkspace::EveryProject
                            : PersistenceCoordinator::StoredWorkspace::ProjectsHoldingUnsavedWork)) {
      return true;
    }
  }

  if (project_root.empty()) {
    if (!operations_.skip_workspace_session_restore()) {
      (void)services_.persistence.RestoreSessionOfNoProject(
          restores_layout ? PersistenceCoordinator::StoredSession::Always
                          : PersistenceCoordinator::StoredSession::WhenItHoldsUnsavedWork);
    }
    operations_.reload_plugins_for_current_project();
    return true;
  }

  std::filesystem::path root = project_root;
  std::optional<std::filesystem::path> file_to_open;
  {
    std::error_code error;
    if (std::filesystem::is_regular_file(project_root, error) && !error) {
      std::filesystem::path absolute = std::filesystem::absolute(project_root, error);
      if (!error) {
        absolute = absolute.lexically_normal();
        root = absolute.parent_path();
        file_to_open = std::move(absolute);
      }
    }
  }

  util::StartupTrace::Scope open_project_scope("WorkspaceShell::OpenProjectTab");
  const bool restore_persistence = operations_.restore_project_persistence
                                       ? operations_.restore_project_persistence()
                                       : !operations_.skip_workspace_session_restore();
  if (!operations_.open_project_tab(root, restore_persistence, true)) {
    return false;
  }
  if (file_to_open.has_value() && operations_.open_file) {
    operations_.open_file(*file_to_open);
  }
  return true;
}

void LifecycleCoordinator::Shutdown() {
  services_.plugins.Shutdown();
  services_.persistence.SaveUserConfig();
  operations_.stop_git_blame_service();
  util::InvokeIfSet(operations_.await_host_terminal_opens);
  operations_.release_host_terminals();
  operations_.persist_active_project();
  operations_.record_inactive_host_terminals();
  services_.persistence.SaveWorkspaceSession();
  services_.recents.FlushPendingSave();
  services_.persistence_store.FlushPendingWrites();
  services_.remote_hosts.SettleForQuit();
  operations_.shutdown_project_search_runtime();
  services_.control_channel.Stop();
  operations_.stop_debug_sessions();
}

void LifecycleCoordinator::RequestQuit() {
  if (context_.prompts.dirty_visible) {
    context_.current_project_state.surface.focus = FocusTarget::Overlay;
    return;
  }
  quit_requested_ = true;
}

bool LifecycleCoordinator::ConsumeQuitRequested() {
  const bool requested = quit_requested_;
  quit_requested_ = false;
  return requested;
}

void WorkspaceShell::ResetLifecycleStartupState() {
  caret_blink_epoch_ms_ = caret_clock_();
  cursor_kind_ = CursorKind::Default;
  last_mouse_position_valid_ = false;
  quit_requested_ = false;
  context_.prompts.dirty_visible = false;
  context_.project_catalog.entries.clear();
  context_.project_catalog.active_index = 0;
  context_.project_catalog.tab_scroll_index = 0;
}

void WorkspaceShell::RegisterLifecycleWakeEvents() {
  bool any_registration_failed = false;
  const auto register_wake = [&](const char* name) -> util::WakeChannel {
    const util::WakeChannel channel = app::RegisterSdlWakeChannel(name);
    if (channel == 0) {
      any_registration_failed = true;
    }
    return channel;
  };

  util::SetBackgroundTaskWakeChannel(register_wake("background-task"));

  plugin_runtime_.SetWakeChannel(register_wake("plugin-runtime"));

  git_blame_event_type_ = register_wake("git-blame");
  git_blame_service_.SetWakeChannel(git_blame_event_type_);

  git_sidebar_event_type_ = register_wake("git-sidebar");
  commit_workflow_service_.SetCompletionWakeEvent(git_sidebar_event_type_);
  git_operation_service_.SetCompletionWakeEvent(git_sidebar_event_type_);
  compare_picker_mailbox_.SetWakeChannel(git_sidebar_event_type_);
  InitializeCommitWorkflowService();
  patch_apply_service_.SetCompletionWakeEvent(git_sidebar_event_type_);
  editor_blame_overlay_service_.SetProjectLauncherSource(
      [this]() { return context_.current_project_state.shared_launcher(); });
  patch_apply_service_.SetCallbacks(PatchApplyService::Callbacks{
      .current_repository_state = [this]() {
        return git_repository_service_.CurrentState();
      },
      .project_launcher = [this]() { return context_.current_project_state.shared_launcher(); },
      .request_git_refresh = [this]() { RequestAutomaticGitSidebarRefresh(); },
      .refresh_compare_tab_for_path =
          [this](const std::filesystem::path& path) { RefreshOpenCompareTabsForPath(path); },
      .invalidate_editor_blame_path =
          [this](const std::filesystem::path& path) { InvalidateEditorBlamePath(path); },
      .reload_clean_editor_tabs_for_path =
          [this](const std::filesystem::path& path) { ReloadCleanEditorTabsForPath(path); },
      .set_command_feedback =
          [this](std::string_view feedback) {
            context_.current_project_state.panel.feedback.text = std::string(feedback);
          },
      .front_project_root = [this]() { return context_.current_project_state.root; },
      .is_in_front = ProjectInFront{context_},
      .project_label = ProjectLabelOf{context_},
      .defer_to_project = CatchUpOnActivate{context_},
      .open_discard_preview_prompt =
          [this](project::PatchApplyPreview preview) {
            OpenPromptSurface(PromptSurfaceState::Action::DiscardPatchPreview,
                              PromptSurfaceState::Kind::Confirm, ActiveCompareTab() != nullptr
                                  ? ActiveCompareTab()->path
                                  : std::filesystem::path{},
                              {});
            context_.prompts.surface.detail = std::move(preview.summary);
            if (!preview.patch_text.empty()) {
              context_.prompts.surface.detail += "\n\n";
              context_.prompts.surface.detail += preview.patch_text;
            }
          },
  });

  git_repository_service_.SetWakeCallbacks(GitRepositoryService::WakeCallbacks{
      .push_refresh_ready_event =
          [this]() { return util::PushWake(git_sidebar_event_type_); },
  });

  terminal_event_type_ = register_wake("terminal");

  project_file_event_type_ = register_wake("project-files");
  save_formatter_service_.SetWakeChannel(project_file_event_type_);
  file_io_.reads.SetWakeChannel(project_file_event_type_);
  file_io_.compare_builds.SetWakeChannel(project_file_event_type_);
  file_io_.gathers.SetWakeChannel(project_file_event_type_);
  file_io_.writes.SetWakeChannel(project_file_event_type_);
  file_index_refresh_mailbox_.SetWakeChannel(project_file_event_type_);
  MakeRemoteHostService().SetWakeChannel(project_file_event_type_);
  project_open_dialog_event_type_ = register_wake("open-dialog");

  lsp_event_type_ = register_wake("lsp");
  lsp_service_.SetWakeChannel(lsp_event_type_);
  assist_service_.background_results().SetWakeChannel(lsp_event_type_);
  context_.ForEachProject([this](ProjectWorkspaceState& project) {
    lsp_service_.EnsureProjectLspManager(project).SetWakeChannel(lsp_event_type_);
  });

  dap_event_type_ = register_wake("dap");
  debug_service_.SetWakeChannel(dap_event_type_);
  context_.ForEachProject([this](ProjectWorkspaceState& project) {
    EnsureProjectDapManager(project).SetWakeChannel(dap_event_type_);
  });

  plugin_thread_event_type_ = register_wake("plugin-thread");
  plugin_runtime_.SetPluginThreadEventType(plugin_thread_event_type_);
  plugin_runtime_.Host().SetWorker(&plugin_runtime_.Thread());

  surface_texture_cache_.SetWakeChannel(register_wake("surface-textures"));

  highlight_prefetch_event_type_ = register_wake("highlight-prefetch");
  highlight_prefetch_service_.SetWakeCallback([event_type = highlight_prefetch_event_type_]() {
    util::PushWake(event_type);
  });

  control_event_type_ = register_wake("control");
  control_channel_service_.SetWakeChannel(control_event_type_);
  MaybeStartControlChannel();

  util::SetWakeRegistrationDegraded(any_registration_failed);
}

LifecycleCoordinator& WorkspaceShell::MakeLifecycleCoordinator() {
  if (glue_->lifecycle_coordinator != nullptr) {
    return *glue_->lifecycle_coordinator;
  }
  glue_->lifecycle_coordinator = std::make_unique<LifecycleCoordinator>(
      context_,
      quit_requested_,
      LifecycleCoordinator::Services{
          .persistence_store = persistence_service_,
          .remote_hosts = MakeRemoteHostService(),
          .control_channel = control_channel_service_,
          .persistence = MakePersistenceCoordinator(),
          .plugins = plugin_runtime_,
          .recents = recents_service_,
      },
      LifecycleCoordinator::Operations{
          .reset_startup_state = [this]() { ResetLifecycleStartupState(); },
          .initialize_project_search_runtime = [this]() { project_search_runtime_.Initialize(); },
          .register_wake_events = [this]() { RegisterLifecycleWakeEvents(); },
          .user_settings_read =
              [this]() {
                const std::optional<int> days =
                    ReadIntSetting(kNoteHistoryDaysSetting, settings_store_.FindInUserLayer(kNoteHistoryDaysSetting));
                if (!days.has_value() || startup_options_.safe_mode) {
                  return;
                }
                project_background_executor_.Post([root = project::notes::NotesRoot(), age = std::chrono::days{*days}] {
                  (void)project::notes::DropVersionsOlderThan(root, std::chrono::system_clock::now() - age);
                });
              },
          .apply_startup_setting_overrides = [this]() { ApplyStartupSettingOverrides(); },
          .reset_project_scoped_state = [this](bool show_welcome) {
            ResetProjectScopedState(show_welcome);
          },
          .skip_workspace_session_restore =
              [this]() { return startup_options_.skip_workspace_session_restore(); },
          .restore_session_on_launch =
              [this]() {
                return SettingFlagEnabled(GetSettingValue("session.restore_on_launch"), true);
              },
          .restore_project_persistence =
              [this]() {
                return !startup_options_.safe_mode &&
                       SettingFlagEnabled(GetSettingValue("session.restore_on_launch"), true);
              },
          .reload_plugins_for_current_project = [this]() { ReloadPluginsForCurrentProject(); },
          .open_project_tab =
              [this](const std::filesystem::path& project_root,
                     bool restore_persistence,
                     bool log_feedback) {
                return OpenProjectTab(project_root, restore_persistence, log_feedback);
              },
          .open_file = [this](const std::filesystem::path& path) { OpenFile(path); },
          .stop_git_blame_service =
              [this]() {
                git_blame_service_.Stop();
                highlight_prefetch_service_.Shutdown();
              },
          .await_host_terminal_opens =
              [this]() {
                const auto in_flight = [this]() {
                  if (TerminalPanelService::HasHostOpenInFlight(context_.current_project_state)) {
                    return true;
                  }
                  for (std::size_t i = 0; i < context_.project_catalog.entries.size(); ++i) {
                    const ProjectWorkspaceState* state = context_.project_catalog.entries[i].get();
                    if (i != context_.project_catalog.active_index && state != nullptr &&
                        TerminalPanelService::HasHostOpenInFlight(*state)) {
                      return true;
                    }
                  }
                  return false;
                };
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                while (in_flight() && std::chrono::steady_clock::now() < deadline) {
                  std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
              },
          .release_host_terminals =
              [this]() {
                TerminalPanelService& panel = MakeTerminalPanelService();
                panel.ReleaseHostTerminals(context_.current_project_state);
                for (std::size_t i = 0; i < context_.project_catalog.entries.size(); ++i) {
                  if (i != context_.project_catalog.active_index &&
                      context_.project_catalog.entries[i] != nullptr) {
                    panel.ReleaseHostTerminals(*context_.project_catalog.entries[i]);
                  }
                }
              },
          .record_inactive_host_terminals =
              [this]() {
                for (std::size_t i = 0; i < context_.project_catalog.entries.size(); ++i) {
                  ProjectWorkspaceState* state = context_.project_catalog.entries[i].get();
                  if (i == context_.project_catalog.active_index || state == nullptr ||
                      !state->host_terminals_unrecorded || state->stored_records_unread) {
                    continue;
                  }
                  if (MakePersistenceCoordinator().SaveTerminalLayout(
                          state->root, TerminalPanelService::CaptureLayout(*state))) {
                    state->host_terminals_unrecorded = false;
                  }
                }
              },
          .persist_active_project = [this]() { MakeProjectCatalogService().PersistActiveEntry(); },
          .shutdown_project_search_runtime = [this]() { project_search_runtime_.Shutdown(); },
          .stop_debug_sessions =
              [this]() {
                debug_service_.StopAllDebugging();
                for (const auto& entry : context_.project_catalog.entries) {
                  if (entry != nullptr && entry->dap_manager != nullptr) {
                    entry->dap_manager->ShutdownAll();
                  }
                }
                debug_service_.WaitForRetiredSessions();
              },
      });
  return *glue_->lifecycle_coordinator;
}

bool WorkspaceShell::Initialize(const std::filesystem::path& project_root) {
  return MakeLifecycleCoordinator().Initialize(project_root);
}

void WorkspaceShell::Shutdown(const std::chrono::milliseconds background_work_budget) {
  file_io_.gathers.CancelAll();
  file_io_.reads.CancelAllAndFlush();
  file_io_.compare_builds.CancelAllAndFlush();
  file_io_.writes.Flush();
  (void)project_background_executor_.FinishPosted(std::chrono::steady_clock::now() + background_work_budget);
  if (glue_->notes_sync != nullptr) {
    glue_->notes_sync->Quit();
  }
  MakeLifecycleCoordinator().Shutdown();
}

void WorkspaceShell::RequestQuit(bool forced) {
  MakeEditorTabService().WriteModifiedNotes();
  SettleTabIoBeforeLeavingAProject(save_formatter_service_, file_io_, context_.current_project_state.root);
  if (forced && context_.prompts.dirty_visible) {
    DismissDirtyPrompt(false);
  }
  const auto loses_text = [this](std::size_t index) {
    const ProjectWorkspaceState* state = ProjectCatalogEntry(index);
    return state != nullptr && !MakePersistenceCoordinator().SessionKeepsUnsavedText(*state) &&
           !DirtyEditorGroupTabsForProject(index).empty();
  };
  bool quit_loses_text = !DirtyEditorGroupTabs().empty() && !MakePersistenceCoordinator().SaveUnsavedTextNow();
  for (std::size_t i = 0; i < context_.project_catalog.entries.size(); ++i) {
    quit_loses_text = quit_loses_text || (i != context_.project_catalog.active_index && loses_text(i));
  }
  if (quit_loses_text && !forced && !context_.prompts.dirty_visible) {
    ShowDirtyPromptForQuit();
    return;
  }
  MakeLifecycleCoordinator().RequestQuit();
}

bool WorkspaceShell::ConsumeQuitRequested() {
  return MakeLifecycleCoordinator().ConsumeQuitRequested();
}

}
