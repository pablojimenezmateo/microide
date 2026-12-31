#include "workspace/services/ProjectCatalogService.h"

#include <string>
#include <utility>

#include "util/InvokeIfSet.h"
#include "util/PerformanceTrace.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/services/PromptSurfaceService.h"

namespace microide::workspace {

ProjectCatalogService::ProjectCatalogService(WorkspaceContext& context, Services services, Operations operations)
    : context_(context),
      services_(services),
      operations_(std::move(operations)),
      coordinator_(context_, BuildCoordinatorOperations()) {}

ProjectCatalogCoordinator::Operations ProjectCatalogService::BuildCoordinatorOperations() {
  return ProjectCatalogCoordinator::Operations{
      .initialize_current_project =
          [this](const project::ProjectId& id,
                 const std::filesystem::path& project_root,
                 bool restore_persistence,
                 bool log_feedback,
                 const project::ProjectLocality& locality) {
            return operations_.initialize_current_project(id,
                                                          project_root,
                                                          restore_persistence,
                                                          log_feedback,
                                                          true,
                                                          false,
                                                          locality);
          },
      .activate_project_state =
          [this](ProjectWorkspaceState& state, bool activate_restored_tab) {
            return ActivateProjectState(state, activate_restored_tab);
          },
      .store_current_project_state =
          [this](ProjectWorkspaceState& state) { StoreCurrentProjectState(state); },
      .save_config_state = [this]() { operations_.save_config_state(); },
      .save_session_state = [this]() { operations_.save_session_state(); },
      .save_workspace_session = [this]() { operations_.save_workspace_session(); },
      .leave_plugin_project = [this]() { operations_.leave_plugin_project(); },
      .reset_project_catalog_to_welcome_state =
          [this]() { operations_.reset_project_catalog_to_welcome_state(); },
      .ensure_active_project_visible = [this]() { operations_.ensure_active_project_visible(); },
      .request_frame = [this]() { operations_.request_frame(); },
  };
}

bool ProjectCatalogService::Open(const project::ProjectId& id,
                                 const std::filesystem::path& normalized_root,
                                 bool restore_persistence,
                                 bool log_feedback,
                                 const project::ProjectLocality& locality) {
  return coordinator_.Open(id, normalized_root, restore_persistence, log_feedback, locality);
}

bool ProjectCatalogService::Switch(std::size_t index, bool activate_restored_tab) {
  return coordinator_.Switch(index, activate_restored_tab);
}

void ProjectCatalogService::Close(std::size_t index, bool activate_restored_tab) {
  coordinator_.Close(index, activate_restored_tab);
}

bool ProjectCatalogService::RestoreAfterRemoval(std::size_t preferred_index,
                                                bool activate_restored_tab) {
  return coordinator_.RestoreAfterRemoval(preferred_index, activate_restored_tab);
}

void ProjectCatalogService::PersistActiveEntry() {
  coordinator_.PersistActiveEntry();
}

bool ProjectCatalogService::ActivateProjectState(ProjectWorkspaceState& state,
                                                 bool activate_restored_tab) {
  util::PerformanceTrace::ScopeLabel perf_label("ProjectCatalogService::ActivateProjectState");
  if (!state.root.empty()) {
    perf_label.Field("root", state.root);
  }
  util::PerformanceTrace::Scope trace_scope(perf_label.View());
  if (!state.initialized) {
    if (std::error_code error; state.root_missing && std::filesystem::is_directory(state.root, error)) {
      state.root_missing = false;
    }
    bool initialized = false;
    {
      util::PerformanceTrace::Scope scope(
          "ProjectCatalogService::ActivateProjectState::InitializeCurrentProject");
      initialized = operations_.initialize_current_project(
          state.id, state.root, state.restore_persistence_on_activate, false, activate_restored_tab,
          state.root_missing, state.locality);
    }
    if (!initialized) {
      return false;
    }
    state.initialized = true;
    state.restore_persistence_on_activate = false;
    return true;
  }

  {
    util::PerformanceTrace::Scope scope("ProjectCatalogService::ActivateProjectState::LoadProjectState");
    LoadProjectState(state);
  }
  util::InvokeIfSet(operations_.wake_answers_queued_in_background);
  if (activate_restored_tab) {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::ActivateProjectState::ActivateCurrentTabAfterStateLoad");
    operations_.activate_current_tab_after_state_load();
  }
  if (std::exchange(context_.current_project_state.catch_up_on_activate, false) &&
      operations_.catch_up_background_changes) {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::ActivateProjectState::CatchUpBackgroundChanges");
    operations_.catch_up_background_changes();
  } else if (operations_.reload_clean_open_buffers) {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::ActivateProjectState::ReloadCleanOpenBuffers");
    operations_.reload_clean_open_buffers();
  }
  {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::ActivateProjectState::RefreshPluginSurfacesForReactivation");
    operations_.refresh_plugin_surfaces_for_reactivation();
  }
  return true;
}

void ProjectCatalogService::StoreCurrentProjectState(ProjectWorkspaceState& state) {
  util::PerformanceTrace::ScopeLabel perf_label("ProjectCatalogService::StoreCurrentProjectState");
  if (!context_.current_project_state.root.empty()) {
    perf_label.Field("root", context_.current_project_state.root);
  }
  util::PerformanceTrace::Scope trace_scope(perf_label.View());
  services_.prompts.CancelOpenPrompts();
  {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::StoreCurrentProjectState::SyncActiveEditorTab");
    operations_.sync_active_editor_tab();
  }
  {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::StoreCurrentProjectState::StopProjectSearch");
    operations_.stop_project_search();
  }
  {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::StoreCurrentProjectState::StopFileIndexWatcher");
    operations_.stop_file_index_watcher();
  }
  {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::StoreCurrentProjectState::CloseTreeContextMenu");
    services_.menus.CloseTreeContextMenu();
  }
  context_.current_project_state.initialized = true;
  context_.current_project_state.restore_persistence_on_activate = false;
  context_.current_project_state.overlay.workflow.project_search.running = false;
  {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::StoreCurrentProjectState::MoveProjectState");
    state = std::move(context_.current_project_state);
    operations_.rebind_project_state(state);
    operations_.reset_current_project_state_storage();
  }
}

void ProjectCatalogService::LoadProjectState(ProjectWorkspaceState& state) {
  util::PerformanceTrace::ScopeLabel perf_label("ProjectCatalogService::LoadProjectState");
  if (!state.root.empty()) {
    perf_label.Field("root", state.root);
  }
  util::PerformanceTrace::Scope trace_scope(perf_label.View());
  {
    util::PerformanceTrace::Scope scope("ProjectCatalogService::LoadProjectState::StopProjectSearch");
    operations_.stop_project_search();
  }
  {
    util::PerformanceTrace::Scope scope("ProjectCatalogService::LoadProjectState::CloseTreeContextMenu");
    services_.menus.CloseTreeContextMenu();
  }
  {
    util::PerformanceTrace::Scope scope("ProjectCatalogService::LoadProjectState::ClearEditorBlame");
    operations_.clear_editor_blame();
  }
  {
    util::PerformanceTrace::Scope scope("ProjectCatalogService::LoadProjectState::MoveProjectState");
    context_.current_project_state = std::move(state);
    context_.current_project_state.overlay.workflow.project_search.running = false;
    context_.current_project_state.panel.feedback.text.clear();
    operations_.rebind_project_state(context_.current_project_state);
    operations_.reset_transient_interaction_state();
  }
  {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::LoadProjectState::StartFileIndexWatcherForCurrentProject");
    operations_.start_file_index_watcher_for_current_project();
  }
  {
    util::PerformanceTrace::Scope scope("ProjectCatalogService::LoadProjectState::FollowCurrentProjectGit");
    util::InvokeIfSet(operations_.follow_current_project_git);
  }
  {
    util::PerformanceTrace::Scope scope("ProjectCatalogService::LoadProjectState::ResetStoredState");
    state = ProjectWorkspaceState{};
    state.root = context_.current_project_state.root;
    state.id = context_.current_project_state.id;
    state.initialized = true;
    state.restore_persistence_on_activate = false;
  }
  {
    util::PerformanceTrace::Scope scope("ProjectCatalogService::LoadProjectState::ApplyColorscheme");
    operations_.apply_colorscheme();
  }
  {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::LoadProjectState::ApplyEditorPreferencesToAllTabs");
    operations_.apply_editor_preferences_to_all_tabs();
  }
  {
    util::PerformanceTrace::Scope scope(
        "ProjectCatalogService::LoadProjectState::ApplyWelcomeEditorPreferences");
    operations_.apply_welcome_editor_preferences_if_placeholder();
  }
  {
    util::PerformanceTrace::Scope scope("ProjectCatalogService::LoadProjectState::EnsureTerminalTabOpen");
    operations_.ensure_terminal_tab_open();
  }
}

}
