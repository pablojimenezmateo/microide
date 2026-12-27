#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "workspace/services/ThemeService.h"
#include "workspace/persistence/PersistenceService.h"
#include "workspace/persistence/SessionTextBudget.h"
#include "workspace/persistence/SettingsStore.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"

namespace microide::workspace {

class PersistenceCoordinator {
 public:
  struct Operations {
    std::function<std::filesystem::path()> config_state_path;
    std::function<std::filesystem::path()> user_config_path;
    std::function<std::filesystem::path()> project_state_directory;
    const PersistenceService* persistence_service = nullptr;
    std::function<void()> apply_editor_preferences_to_all_tabs;
    std::function<void()> activate_current_tab_after_state_load;
    std::function<void(editor::TextViewport&)> apply_editor_preferences;
    std::function<void(editor::TextViewport&)> apply_detected_indent_on_open;
    std::function<std::optional<TabEntry>(const std::filesystem::path&,
                                          const std::filesystem::path&,
                                          const std::filesystem::path&,
                                          const std::filesystem::path&)>
        build_merge_tab_entry;
    std::function<void(MergeTabState&)> refresh_merge_tab_derived_state;
    std::function<std::vector<MergeTrackedConflict>(compare::MergeModel&, const std::vector<std::string>&)>
        merge_conflicts_for_result;
    std::function<std::filesystem::path(const TabEntry::EditorTabState&)> editor_view_path;
    std::function<void()> sync_active_editor_tab;
    std::function<std::filesystem::path(const std::filesystem::path&)> resolve_project_root_input;
    std::function<void()> reset_project_catalog_to_welcome_state;
    std::function<bool(std::size_t, bool)> restore_project_catalog_after_removal;
    std::function<void()> ensure_active_project_visible;
    std::function<bool()> debugger_enabled;
    std::function<TerminalLayoutRecord()> capture_terminal_layout;
    std::function<void(const PersistedProjectSessionState&)> session_saved;
    std::function<bool()> workspace_session_unread;
    std::function<void(std::string)> notify_setting_not_saved;
    std::function<void(std::string)> tell_unsaved_text_left_out;
    std::function<std::vector<std::string>()> host_view_collapsed;
    std::function<void(const std::vector<std::string>&)> restore_host_view_collapsed;
  };

  PersistenceCoordinator(WorkspaceContext& context,
                         ThemeService& theme_service,
                         float& ui_scale,
                         SettingsStore& settings_store,
                         Operations operations);

  bool ApplyColorscheme(std::string_view name, bool persist);
  void ReapplyColorscheme();
  void PreviewColorscheme(std::string_view id);
  void EndColorschemePreview();
  void LoadThemes();
  void ReloadThemes();
  bool ApplyUiScale(float scale, bool persist, bool log_feedback);
  enum class UserConfigRead { Nothing, Doubtful, Whole };
  UserConfigRead RestoreUserConfig();
  enum class SaveReason { Upkeep, SettingChanged };
  void SaveUserConfig(SaveReason reason = SaveReason::Upkeep) const;
  bool RestoreConfigState();
  void SaveConfigState(SaveReason reason = SaveReason::Upkeep) const;
  void MaterializeCanonicalPreferences();
  enum class StoredSession { Always, WhenItHoldsUnsavedWork };
  bool RestoreSessionState(StoredSession restore = StoredSession::Always);
  bool RestoreSessionOfNoProject(StoredSession restore = StoredSession::Always);
  void SaveSessionState();
  bool SessionKeepsUnsavedText(const ProjectWorkspaceState& state) const;
  bool SaveUnsavedTextNow();
  bool SaveTerminalLayout(const std::filesystem::path& root, TerminalLayoutRecord layout);
  enum class StoredWorkspace { EveryProject, ProjectsHoldingUnsavedWork };
  bool RestoreWorkspaceSession(StoredWorkspace restore = StoredWorkspace::EveryProject);
  void SaveWorkspaceSession() const;


 private:
  std::filesystem::path SessionStatePath() const;
  std::filesystem::path WorkspaceSessionStatePath() const;
  std::filesystem::path SessionOfNoProjectPath() const;
  static bool HoldsUnsavedWork(const PersistedProjectSessionState& session);
  bool StoredSessionMayHoldUnsavedWork(const std::filesystem::path& session_path,
                                       const std::filesystem::path& project_root) const;
  std::filesystem::path DebugStatePath() const;
  void SaveDebugState();
  void RestoreDebugState();

  using RestoredDirtyViews = std::unordered_map<std::string, editor::TextViewport>;
  void RestoreEditorGroups(const PersistedProjectSessionState& persisted_session);
  std::optional<TabEntry> RebuildTab(const PersistedEditorTabState& persisted_tab,
                                     bool should_eager_hydrate, bool file_has_other_unsaved_text,
                                     RestoredDirtyViews& dirty_views);
  editor::TextViewport RestoreDirtyView(const PersistedEditorTabState& persisted_tab,
                                        const std::filesystem::path& view_path,
                                        RestoredDirtyViews& dirty_views);
  void RestoreSessionLayout(PersistedProjectSessionState& persisted_session);

  std::optional<TabEntry> RestoreCompareTab(const PersistedEditorTabState& persisted_tab,
                                            const std::filesystem::path& root,
                                            const editor::TextViewport* unsaved_right);
  std::optional<TabEntry> RestoreMergeTab(const PersistedEditorTabState& persisted_tab,
                                          const std::filesystem::path& root);
  void RestoreTypedMergeResult(const PersistedEditorTabState& persisted_tab,
                               const std::filesystem::path& output_path, MergeTabState& merge);
  std::optional<PersistedEditorTabState> BuildPersistedCompareTabState(const TabEntry& tab,
                                                                       const SessionTextBudget& budget) const;
  std::optional<PersistedEditorTabState> BuildPersistedMergeTabState(const TabEntry& tab,
                                                                     const SessionTextBudget& budget) const;
  std::optional<PersistedEditorTabState> BuildPersistedEditorTabState(TabEntry& tab, const SessionTextBudget& budget);

  ProjectWorkspaceState& CurrentProjectState();
  const ProjectWorkspaceState& CurrentProjectState() const;

  void AdoptLegacyColorschemeOnce(std::string_view legacy_name);
  void TellSettingNotSaved(SaveReason reason, const std::filesystem::path& config_path) const;
  void StripTransientSettings(
      std::vector<std::pair<std::string, std::string>>& settings) const;

  WorkspaceContext& context_;
  ThemeService& theme_service_;
  float& ui_scale_;
  SettingsStore& settings_store_;
  Operations operations_;
  std::string text_left_out_notice_;
};

}
