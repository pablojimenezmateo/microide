#include <memory>

#include "workspace/persistence/WorkspacePersistenceCoordinator.h"

#include "project/NotesLibrary.h"
#include "workspace/services/RemoteHostService.h"

#include <utility>

#include "workspace/services/ProjectCatalogService.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/SettingFlags.h"
#include "workspace/coordinators/WorkspaceProjectCatalogCoordinator.h"
#include "workspace/shell/WorkspaceShell.h"

namespace microide::workspace {

PersistenceCoordinator::PersistenceCoordinator(WorkspaceContext& context,
                                               ThemeService& theme_service,
                                               float& ui_scale,
                                               SettingsStore& settings_store,
                                               Operations operations)
    : context_(context),
      theme_service_(theme_service),
      ui_scale_(ui_scale),
      settings_store_(settings_store),
      operations_(std::move(operations)) {}

ProjectWorkspaceState& PersistenceCoordinator::CurrentProjectState() {
  return context_.current_project_state;
}

const ProjectWorkspaceState& PersistenceCoordinator::CurrentProjectState() const {
  return context_.current_project_state;
}

PersistenceCoordinator& WorkspaceShell::MakePersistenceCoordinator() {
  if (glue_->persistence_coordinator != nullptr) {
    return *glue_->persistence_coordinator;
  }
  glue_->persistence_coordinator = std::make_unique<PersistenceCoordinator>(
      context_,
      theme_service_,
      ui_scale_,
      settings_store_,
      PersistenceCoordinator::Operations{
          .config_state_path = [this]() { return ConfigStatePath(); },
          .user_config_path = [this]() { return UserConfigPath(); },
          .project_state_directory = [this]() { return ProjectStateDirectory(); },
          .persistence_service = &persistence_service_,
          .apply_editor_preferences_to_all_tabs = [this]() { ApplyEditorPreferencesToAllTabs(); },
          .activate_current_tab_after_state_load = [this]() { ActivateCurrentTabAfterStateLoad(); },
          .apply_editor_preferences =
              [this](editor::TextViewport& viewport) { ApplyEditorPreferences(viewport); },
          .apply_detected_indent_on_open =
              [this](editor::TextViewport& viewport) { ApplyDetectedIndentOnOpen(viewport); },
          .build_merge_tab_entry =
              [this](const std::filesystem::path& base_path,
                     const std::filesystem::path& incoming_path,
                     const std::filesystem::path& current_path,
                     const std::filesystem::path& output_path) {
                return BuildMergeTabEntry(base_path, incoming_path, current_path, output_path);
              },
          .refresh_merge_tab_derived_state =
              [this](MergeTabState& merge_state) { RefreshMergeTabDerivedState(merge_state); },
          .merge_conflicts_for_result =
              [](compare::MergeModel& model, const std::vector<std::string>& lines) {
                return BuildMergeTrackedConflictsForResult(model, lines);
              },
          .editor_view_path =
              [](const TabEntry::EditorTabState& editor_state) {
                return EditorViewPath(editor_state);
              },
          .sync_active_editor_tab = [this]() { SyncActiveEditorTab(); },
          .resolve_project_root_input =
              [this](const std::filesystem::path& project_root) {
                return ResolveProjectRootInput(project_root);
              },
          .reset_project_catalog_to_welcome_state =
              [this]() { ResetProjectCatalogToWelcomeState(); },
          .restore_project_catalog_after_removal =
              [this](std::size_t preferred_index, bool activate_restored_tab) {
                return MakeProjectCatalogService().RestoreAfterRemoval(preferred_index,
                                                                       activate_restored_tab);
              },
          .ensure_active_project_visible = [this]() { tab_strip_chrome_.EnsureActiveProjectVisible(); },
          .debugger_enabled =
              [this]() { return SettingFlagEnabled(GetSettingValue("debug.enabled")); },
          .capture_terminal_layout = [this]() { return MakeTerminalPanelService().CaptureLayout(); },
          .session_saved =
              [this](const PersistedProjectSessionState& session) {
                if (context_.current_project_state.id.IsRemote() && glue_->remote_host_service != nullptr) {
                  glue_->remote_host_service->SessionSaved(context_.current_project_state.root, session);
                }
              },
          .workspace_session_unread = [this]() { return startup_options_.safe_mode; },
          .notify_setting_not_saved =
              [this](std::string message) {
                Notify(NotificationService::Request{.tone = NotificationService::Tone::Warning,
                                                    .key = std::string(kSettingNotSavedNotificationKey),
                                                    .message = std::move(message)});
              },
          .tell_unsaved_text_left_out =
              [this](std::string notice) {
                if (notice.empty()) {
                  if (notification_service_.DismissKey(kUnsavedTextLeftOutNotificationKey)) {
                    RequestPreparedFrame();
                  }
                  return;
                }
                Notify(NotificationService::Request{.tone = NotificationService::Tone::Warning,
                                                    .key = std::string(kUnsavedTextLeftOutNotificationKey),
                                                    .message = std::move(notice),
                                                    .sticky = true});
              },
          .host_view_collapsed =
              [this]() {
                return glue_->remote_host_service != nullptr
                           ? glue_->remote_host_service->CollapsedHostGroups()
                           : std::vector<std::string>{};
              },
          .restore_host_view_collapsed =
              [this](const std::vector<std::string>& ids) {
                if (!ids.empty() || glue_->remote_host_service != nullptr) {
                  MakeRemoteHostService().RestoreCollapsedHostGroups(ids);
                }
              },
      });
  return *glue_->persistence_coordinator;
}

}
