#include "workspace/git/BranchReviewStateBridge.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"

#include <algorithm>
#include <cmath>
#include <variant>

#include "util/InvokeIfSet.h"
#include "workspace/git/CommitWorkflowState.h"
#include "workspace/persistence/SettingsStore.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "render/BuiltinThemeText.h"
#include "render/ThemeCatalog.h"
#include "workspace/registries/WorkspaceSettingsRegistry.h"

namespace microide::workspace {

namespace {

constexpr std::string_view kColorschemeSetting = "editor.colorscheme";

void DropDefaultValuedCanonicalOverrides(
    std::vector<std::pair<std::string, std::string>>& settings) {
  for (std::string_view id : {"editor.tab_size", "editor.indent_width", "editor.font_size",
                              "editor.soft_tabs", "editor.wrap"}) {
    const SettingSpec* spec = FindBuiltinSettingSpec(id);
    const std::string* stored = settings_layer::Find(settings, id);
    if (spec == nullptr || stored == nullptr) {
      continue;
    }
    const auto parsed = ParseSettingValue(*spec, *stored);
    if (!parsed.has_value() ||
        SerializeSettingValue(*parsed) != SerializeSettingValue(DefaultSettingValue(*spec))) {
      continue;
    }
    settings_layer::Erase(settings, id);
  }
}

}

void PersistenceCoordinator::MaterializeCanonicalPreferences() {
  ProjectWorkspaceState& state = CurrentProjectState();
  const auto resolve = [&](std::string_view id) -> SettingValue {
    const SettingSpec* spec = FindBuiltinSettingSpec(id);
    if (const std::string* stored = settings_store_.Resolve(id); stored != nullptr && spec != nullptr) {
      if (auto parsed = ParseSettingValue(*spec, *stored); parsed.has_value()) {
        return *parsed;
      }
    }
    return spec != nullptr ? DefaultSettingValue(*spec) : SettingValue{std::string{}};
  };

  for (std::string_view id : {"editor.tab_size", "editor.indent_width", "editor.font_size",
                              "editor.soft_tabs", "editor.wrap"}) {
    ApplyCanonicalEditorPreference(state.editor_preferences, id, resolve(id));
  }
}

bool PersistenceCoordinator::ApplyColorscheme(std::string_view name, bool persist) {
  const ThemeService::Selection selection = theme_service_.Select(name);
  if (selection == ThemeService::Selection::Unknown) {
    return false;
  }
  theme_service_.Apply(CurrentProjectState().root);
  if (persist && selection == ThemeService::Selection::Selected) {
    settings_layer::Upsert(context_.user_settings, kColorschemeSetting, std::string(theme_service_.ActiveId()));
    settings_store_.Reindex();
    SaveUserConfig(SaveReason::SettingChanged);
  }
  return true;
}

void PersistenceCoordinator::ReapplyColorscheme() {
  theme_service_.Apply(CurrentProjectState().root);
}

void PersistenceCoordinator::PreviewColorscheme(std::string_view id) {
  theme_service_.Preview(id);
  ReapplyColorscheme();
}

void PersistenceCoordinator::EndColorschemePreview() {
  theme_service_.EndPreview();
  ReapplyColorscheme();
}

void PersistenceCoordinator::LoadThemes() {
  theme_service_.Load(render::UserThemeDirectory());
  if (const std::string* chosen = settings_layer::Find(context_.user_settings, kColorschemeSetting)) {
    theme_service_.SelectAtStartup(*chosen);
  }
  ReapplyColorscheme();
}

void PersistenceCoordinator::ReloadThemes() {
  theme_service_.Reload();
  ReapplyColorscheme();
}

void PersistenceCoordinator::AdoptLegacyColorschemeOnce(std::string_view legacy_name) {
  if (settings_layer::Find(context_.user_settings, kColorschemeSetting) != nullptr) {
    return;
  }
  const std::string adopted(theme_service_.CanonicalId(legacy_name.empty() ? render::kDefaultThemeId : legacy_name));
  settings_layer::Upsert(context_.user_settings, kColorschemeSetting, adopted);
  settings_store_.Reindex();
  SaveUserConfig();
  theme_service_.SelectAtStartup(adopted);
}

bool PersistenceCoordinator::ApplyUiScale(float scale,
                                          bool persist,
                                          bool log_feedback) {
  (void)log_feedback;
  if (!std::isfinite(scale)) {
    return false;
  }

  ui_scale_ = std::clamp(scale, kMinUiScale, kMaxUiScale);
  if (persist) {
    SaveUserConfig(SaveReason::SettingChanged);
  }
  return true;
}

bool PersistenceCoordinator::RestoreUserConfig() {
  const std::filesystem::path config_path = operations_.user_config_path();
  if (config_path.empty() || operations_.persistence_service == nullptr) {
    return false;
  }

  PersistedUserConfigState state{
      .ui_scale = ui_scale_,
      .settings = {},
      .disabled_keybinding_ids = {},
      .disabled_plugin_ids = {},
  };
  if (!operations_.persistence_service->LoadUserConfig(config_path, &state)) {
    return false;
  }

  context_.user_settings.clear();
  context_.disabled_keybinding_ids = state.disabled_keybinding_ids;
  context_.disabled_plugin_ids = state.disabled_plugin_ids;
  for (auto& [id, value] : state.settings) {
    CanonicalizeLoadedSettingValue(id, value);
    settings_layer::Upsert(context_.user_settings, id, std::move(value));
  }

  const bool applied_scale = ApplyUiScale(state.ui_scale, false, false);
  if (applied_scale) {
    settings_layer::Upsert(context_.user_settings, "ui.scale", SerializeSettingValue(ui_scale_));
  }
  settings_store_.Reindex();
  return applied_scale;
}

void PersistenceCoordinator::StripTransientSettings(
    std::vector<std::pair<std::string, std::string>>& settings) const {
  if (context_.transient_setting_keys.empty()) {
    return;
  }
  settings.erase(std::remove_if(settings.begin(), settings.end(),
                                [&](const auto& entry) {
                                  return context_.transient_setting_keys.count(entry.first) != 0;
                                }),
                 settings.end());
}

void PersistenceCoordinator::TellSettingNotSaved(SaveReason reason, const std::filesystem::path& config_path) const {
  if (reason == SaveReason::SettingChanged && operations_.persistence_service->KeepsUnreadRecord(config_path)) {
    util::InvokeIfSet(operations_.notify_setting_not_saved,
                      "This change lasts until you quit. It cannot be saved, because the stored settings could not be "
                      "read: " + config_path.string());
  }
}

void PersistenceCoordinator::SaveUserConfig(SaveReason reason) const {
  const std::filesystem::path config_path = operations_.user_config_path();
  if (config_path.empty() || operations_.persistence_service == nullptr) {
    return;
  }

  PersistedUserConfigState state{
      .ui_scale = ui_scale_,
      .settings = context_.user_settings,
      .disabled_keybinding_ids = context_.disabled_keybinding_ids,
      .disabled_plugin_ids = context_.disabled_plugin_ids,
  };
  StripTransientSettings(state.settings);
  if (!operations_.persistence_service->SaveUserConfig(config_path, state)) {
    TellSettingNotSaved(reason, config_path);
  }
}

bool PersistenceCoordinator::RestoreConfigState() {
  const std::filesystem::path config_path = operations_.config_state_path();
  if (config_path.empty() || operations_.persistence_service == nullptr) {
    return false;
  }

  PersistedProjectConfigState persisted_state;
  if (!operations_.persistence_service->LoadProjectConfig(config_path, &persisted_state)) {
    AdoptLegacyColorschemeOnce({});
    ReapplyColorscheme();
    settings_store_.Reindex();
    MaterializeCanonicalPreferences();
    operations_.apply_editor_preferences_to_all_tabs();
    return false;
  }

  if (const std::string* layered = settings_layer::Find(persisted_state.settings, kColorschemeSetting)) {
    if (persisted_state.legacy_colorscheme_name.empty()) {
      persisted_state.legacy_colorscheme_name = *layered;
    }
    settings_layer::Erase(persisted_state.settings, kColorschemeSetting);
  }
  AdoptLegacyColorschemeOnce(persisted_state.legacy_colorscheme_name);

  auto& mutable_current = CurrentProjectState();
  mutable_current.settings.clear();
  mutable_current.sidebar.git.commit_workflow.loaded_persisted_draft = persisted_state.commit_draft;
  LoadBranchReviewStateFromPersisted(persisted_state.branch_review,
                                     &mutable_current.branch_review);
  for (auto& [id, value] : persisted_state.settings) {
    CanonicalizeLoadedSettingValue(id, value);
    settings_layer::Upsert(mutable_current.settings, id, std::move(value));
  }
  DropDefaultValuedCanonicalOverrides(mutable_current.settings);
  settings_store_.Reindex();
  MaterializeCanonicalPreferences();
  operations_.apply_editor_preferences_to_all_tabs();
  ReapplyColorscheme();
  return true;
}

void PersistenceCoordinator::SaveConfigState(SaveReason reason) const {
  const auto& state = CurrentProjectState();
  if (state.root.empty() || state.stored_records_unread) {
    return;
  }

  const std::filesystem::path config_path = operations_.config_state_path();
  if (config_path.empty() || operations_.persistence_service == nullptr) {
    return;
  }
  PersistedProjectConfigState persisted{
      .legacy_colorscheme_name = {},
      .settings = state.settings,
      .commit_draft = {},
      .branch_review = ToPersistedBranchReviewState(state.branch_review),
  };
  if (!state.sidebar.git.commit_workflow.subject.text().empty() ||
      !state.sidebar.git.commit_workflow.BodyText().empty()) {
    persisted.commit_draft = MakePersistedCommitDraft(state.sidebar.git.commit_workflow);
  } else {
    persisted.commit_draft = state.sidebar.git.commit_workflow.loaded_persisted_draft;
  }
  StripTransientSettings(persisted.settings);
  if (!operations_.persistence_service->SaveProjectConfig(config_path, persisted)) {
    TellSettingNotSaved(reason, config_path);
  }
}

}
