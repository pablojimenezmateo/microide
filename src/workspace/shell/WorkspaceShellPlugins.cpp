#include "workspace/lsp/LspFeatureFlags.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/shell/ShellGlueCache.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <limits>
#include <set>
#include <string>
#include <system_error>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "editor/EditBatchOrder.h"
#include "project/CompileCommandsLocator.h"
#include "util/JsonValue.h"
#include "util/PathMatch.h"
#include "util/PerformanceTrace.h"
#include "util/StartupTrace.h"
#include "workspace/services/EditorTabService.h"
#include "workspace/FileUri.h"
#include "workspace/lsp/LspPositionEncoding.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/coordinators/WorkspacePathMutationCoordinator.h"
#include "workspace/lsp/LspViewportPositions.h"
#include "workspace/PluginRasterSize.h"
#include "workspace/SettingFlags.h"
#include "workspace/state/LaunchConfigChoice.h"
#include "workspace/actions/WorkspaceActionCoordinator.h"
#include "workspace/coordinators/WorkspaceKeyInputCoordinator.h"
#include "workspace/coordinators/WorkspaceChromeMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceEditorMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/coordinators/WorkspacePanelMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceSidebarMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceTabMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"
#include "workspace/services/SidebarService.h"
#include "workspace/services/CompareMergeService.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/services/ProjectCatalogService.h"
#include "workspace/debug/DebugPaneService.h"
#include "workspace/coordinators/WorkspaceMergeMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceCompareMouseCoordinator.h"
#include "workspace/debug/DebugPaneMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceCommandLineCoordinator.h"
#include "workspace/coordinators/WorkspaceLifecycleCoordinator.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/shell/WorkspaceShellBootstrapper.h"

namespace microide::workspace {

namespace {

bool GhostTextStale(
    const editor::TextViewport* viewport,
    const ProjectWorkspaceState::PluginEditorPresentation::GhostText& ghost) {
  if (viewport == nullptr) {
    return true;
  }
  if (viewport->cursor_line() != ghost.anchor_line ||
      viewport->cursor_column() != ghost.anchor_column ||
      viewport->content_revision() != ghost.content_revision) {
    return true;
  }
  return !util::SamePathNormalized(viewport->path(), ghost.path);
}

void ResetGhostText(ProjectWorkspaceState& state) {
  state.plugin_presentation->ghost_text.reset();
  state.MaybeReleasePluginPresentation();
}

template <typename Callback>
void ForEachLoadedEditableBuffer(const ProjectWorkspaceState& state, Callback&& callback) {
  for (const auto& group : state.editor_groups) {
    for (const auto& tab : group.open_tabs) {
      if (tab.kind == TabEntry::Kind::Editor && tab.editor_state.has_value()) {
        const auto& view = *tab.editor_state;
        if (!view.content_pending() && !view.viewport.path().empty()) {
          callback(view.viewport.path().lexically_normal(), view.viewport);
        }
        continue;
      }
      if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
          tab.compare->right_editable && !tab.compare->right_viewport.path().empty()) {
        callback(util::NormalizedPath(tab.compare->right_viewport.path()),
                 tab.compare->right_viewport);
        continue;
      }
      if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value() &&
          !tab.merge->result_viewport.path().empty()) {
        callback(util::NormalizedPath(tab.merge->result_viewport.path()),
                 tab.merge->result_viewport);
      }
    }
  }
}

}

WorkspaceShell::WorkspaceShell() {
  settings_store_.BindUserLayer(&context_.user_settings);
  settings_store_.BindActiveProject(&context_.current_project_state.settings);
  recents_service_.Configure(persistence_service_);
  InitializeGitOperationService();
  virtual_document_registry_.SetOnChange(
      [this](const std::string& uri) { ReloadVirtualDocumentTabs(uri); });
  const Bootstrapper wiring(*this);
  wiring.WireQuickPick();
  wiring.WireTabStrip();
  wiring.WireLsp();
  wiring.WireDebug();
  wiring.WireControlChannel();
  wiring.WireWorkspaceEdits();
  wiring.WireAssist();
  wiring.WirePluginRuntime();
  wiring.WireNoteReminders();
  wiring.WireNotesSync();
}

void WorkspaceShell::RebuildPhase3Registries(bool reconcile_language_servers) {
  formatter_registry_ = FormatterRegistry{};
  save_participant_registry_ = SaveParticipantRegistry{};
  completion_registry_ = CompletionRegistry{};
  code_action_registry_ = CodeActionRegistry{};
  test_controller_.Clear();
  std::unordered_set<std::string> active_language_servers;

  const auto& host = plugin_runtime_.Host();
  language_contract_.Refresh(host, [this](std::string_view id) {
    return GetSettingValue(id);
  });

  for (const auto& formatter : host.ContributedFormatters()) {
    formatter_registry_.Register(FormatterSpec{
        .id = formatter.id,
        .language_id = formatter.language_id,
        .label = formatter.label,
        .command = formatter.command,
        .plugin_id = formatter.plugin_id,
    });
  }
  for (const auto& participant : host.ContributedSaveParticipants()) {
    save_participant_registry_.Register(
        SaveParticipantSpec{.id = participant.id, .plugin_id = participant.plugin_id});
  }
  virtual_document_registry_.Clear();
  for (const auto& document : host.ContributedVirtualDocuments()) {
    virtual_document_registry_.Register(VirtualDocumentSpec{
        .uri = document.uri,
        .language_id = document.language_id,
        .content = document.content,
        .editable = document.editable,
        .plugin_id = document.plugin_id,
    });
  }
  for (const auto& completion : host.ContributedCompletions()) {
    completion_registry_.Register(CompletionProviderSpec{
        .id = completion.id,
        .plugin_id = completion.plugin_id,
        .language_id = completion.language_id,
        .trigger_characters = completion.trigger_characters,
    });
  }
  for (const auto& code_action : host.ContributedCodeActions()) {
    code_action_registry_.Register(CodeActionProviderSpec{
        .id = code_action.id,
        .plugin_id = code_action.plugin_id,
        .language_id = code_action.language_id,
    });
  }
  if (reconcile_language_servers) {
    context_.current_project_state.plugin_load_of_servers = plugin_runtime_.LoadGeneration();
    const std::filesystem::path& root = context_.current_project_state.root;
    const bool servers_enabled = LspMasterEnabled([this](std::string_view id) { return GetSettingValue(id); });
    for (const auto& language_server : host.ContributedLanguageServers()) {
      if (language_server.command.empty() || language_server.language_ids.empty()) {
        continue;
      }
      for (const auto& language_id : language_server.language_ids) {
        active_language_servers.insert(language_id);
      }
      const platform::ProcessLauncher& launcher = context_.current_project_state.launcher();
      project::ClangdCommandPlan plan = project::PlanClangdCommand(
          platform::ExpandWorkspaceFolder(language_server.command, root, launcher), root, launcher);
      if (!plan.note.empty()) {
        SDL_Log("%s", plan.note.c_str());
      }
      std::vector<std::string> command = std::move(plan.command);
      CurrentLspManager().RegisterServer(language_server.language_ids,
                                         context_.current_project_state.shared_launcher(), command,
                                         FileUriForPath(root), root.generic_string(),
                                         language_server.eager_start && servers_enabled,
                                         language_server.initialization_options,
                                         language_server.settings,
                                         platform::WithWritableRoot(language_server.sandbox, root));
    }
    CurrentLspManager().BeginShutdownServersNotIn(active_language_servers);

    std::unordered_set<std::string> active_debug_adapter_types;
    for (const auto& adapter : host.ContributedDebugAdapters()) {
      if (adapter.command.empty() || adapter.type.empty()) {
        continue;
      }
      active_debug_adapter_types.insert(adapter.type);
      CurrentDapManager().RegisterAdapter(
          adapter.type, context_.current_project_state.shared_launcher(),
          platform::ExpandWorkspaceFolder(adapter.command, root, context_.current_project_state.launcher()),
          platform::WithWritableRoot(adapter.sandbox, root));
    }
    CurrentDapManager().RetainAdaptersIn(active_debug_adapter_types);

    std::vector<LaunchConfig> launch_configs;
    for (const auto& config : host.ContributedLaunchConfigs()) {
      if (config.type.empty()) {
        continue;
      }
      LaunchConfig launch_config;
      launch_config.name = config.name;
      launch_config.type = config.type;
      launch_config.request = config.request.empty() ? std::string("launch") : config.request;
      if (!config.arguments_json.empty()) {
        if (auto parsed = util::ParseJson(config.arguments_json); parsed.has_value()) {
          launch_config.arguments = std::move(*parsed);
        }
      }
      launch_configs.push_back(std::move(launch_config));
    }
    OfferLaunchConfigs(context_.current_project_state, std::move(launch_configs));
  }

  ApplyEditorPreferencesToAllTabs();
}

void WorkspaceShell::RebuildPresentationRegistries() {
  const auto& host = plugin_runtime_.Host();
  file_icon_registry_.Rebuild(host);
}

bool WorkspaceShell::ReloadPluginsForCurrentProject(PluginReloadRequest request) {
  util::StartupTrace::Scope trace_scope("WorkspaceShell::ReloadPluginsForCurrentProject");
  util::PerformanceTrace::Scope perf_scope("WorkspaceShell::ReloadPluginsForCurrentProject");
  ++reload_plugins_invocation_count_;
  const std::filesystem::path project_root = context_.current_project_state.root;
  request = owed_plugin_reload_.Join(project_root, request);
  if (startup_options_.plugins_disabled()) {
    request.syntax_definitions = false;
  }
  plugin_runtime_.Host().SetDisabledPlugins(context_.disabled_plugin_ids);
  const std::uint64_t generation = reload_plugins_invocation_count_;
  const auto plugin_error_count = [this]() {
    const std::vector<std::string>* entries = OutputChannelEntries("plugins.error");
    return entries != nullptr ? entries->size() : std::size_t{0};
  };
  const std::size_t errors_before = plugin_error_count();
  plugin_runtime_.ReloadAsync(
      project_root,
      context_.current_project_state.locality,
      request.syntax_definitions,
      [this, request, generation, project_root, errors_before, plugin_error_count](bool clean_reload) {
        if (generation != reload_plugins_invocation_count_ ||
            project_root != context_.current_project_state.root) {
          return;
        }
        owed_plugin_reload_.Settle();
        ConsumeReloadResult(request, clean_reload);
        if (const std::size_t errors_after = plugin_error_count();
            !request.announce && errors_after > errors_before) {
          const std::vector<std::string>* entries = OutputChannelEntries("plugins.error");
          std::string message = (*entries)[errors_before];
          if (errors_after - errors_before > 1) {
            message += " (and " + std::to_string(errors_after - errors_before - 1) + " more)";
          }
          Notify(NotificationService::Request{
              .tone = NotificationService::Tone::Warning,
              .key = "plugins.load-errors",
              .message = std::move(message),
              .actions = {NotificationAction{.label = "Show Errors",
                                             .id = ActionId::ShowOutput,
                                             .args = {"plugins.error"}}},
          });
        }
      });
  return true;
}

namespace {

using LoadedPlugins = std::vector<plugin::PluginHost::LoadedPlugin>;

template <typename Store>
bool ClearOwnersThatAreGone(Store& store, const LoadedPlugins& loaded) {
  bool cleared = false;
  for (const std::string& owner : store.Owners()) {
    const bool lives = LspService::OwnsPublication(owner) || std::ranges::any_of(loaded, [&owner](const auto& plugin) {
      return plugin.enabled && plugin.id == owner;
    });
    cleared = (!lives && store.ClearOwner(owner)) || cleared;
  }
  return cleared;
}

bool ClearPublicationsOfGonePlugins(ProjectWorkspaceState& project, const LoadedPlugins& loaded) {
  bool cleared = ClearOwnersThatAreGone(project.diagnostics_store, loaded);
  if (project.plugin_presentation != nullptr) {
    cleared = ClearOwnersThatAreGone(project.plugin_presentation->decorations, loaded) || cleared;
    cleared = ClearOwnersThatAreGone(project.plugin_presentation->surfaces, loaded) || cleared;
    project.MaybeReleasePluginPresentation();
  }
  return cleared;
}

}

void WorkspaceShell::ConsumeReloadResult(PluginReloadRequest request, bool clean_reload) {
  (void)clean_reload;
  context_.current_project_state.plugin_load_applied = plugin_runtime_.LoadGeneration();
  if (ClearPublicationsOfGonePlugins(context_.current_project_state, plugin_runtime_.Host().LoadedPlugins())) {
    SyncPluginSurfacePreviewClosed();
  }
  if (request.announce) {
    CurrentLspManager().LetServersStartAgain();
  }
  {
    util::StartupTrace::Scope registry_scope("RebuildRegistries");
    util::PerformanceTrace::Scope perf_registry_scope(
        "WorkspaceShell::ReloadPluginsForCurrentProject::RebuildRegistries");
    RebuildPhase3Registries();
    RebuildPresentationRegistries();
    RefreshPluginEditorEventInterest();
  }
  if (const auto& contributed = plugin_runtime_.Host().ContributedKeybindings(); !contributed.empty()) {
    for (const RefusedKeybinding& refused : RefusedContributedKeybindings(
             contributed, context_.disabled_keybinding_ids,
             ParseSkipShellList(GetSettingValue("terminal.commands_to_skip_shell")))) {
      output_channels_.AppendLine("plugins.log", "Plugin Log",
                                  "keybinding " + refused.id + " (" + refused.chord + ") not registered: " + refused.why);
    }
  }
  {
    util::StartupTrace::Scope syntax_scope("InvalidateSyntaxCaches");
    util::PerformanceTrace::Scope perf_syntax_scope(
        "WorkspaceShell::ReloadPluginsForCurrentProject::InvalidateSyntaxCaches");
    const std::span<const std::string_view> changed_languages =
        request.syntax_definitions ? plugin_runtime_.ChangedSyntaxLanguages()
                                   : std::span<const std::string_view>{};
    if (!changed_languages.empty()) {
      InvalidateRuntimeSyntaxStateCaches(changed_languages);
    }
  }
  {
    util::StartupTrace::Scope sidebar_selection_scope("NormalizeSidebarViewSelection");
    util::PerformanceTrace::Scope perf_sidebar_selection_scope(
        "WorkspaceShell::ReloadPluginsForCurrentProject::NormalizeSidebarViewSelection");
    NormalizeSidebarViewSelection();
  }
  {
    util::StartupTrace::Scope plugin_sidebar_scope("RefreshPluginSidebar");
    util::PerformanceTrace::Scope perf_plugin_sidebar_scope(
        "WorkspaceShell::ReloadPluginsForCurrentProject::RefreshPluginSidebar");
    MakeSidebarService().RefreshPlugin();
  }
  if (ActiveSidebarMode() == SidebarMode::Git) {
    util::StartupTrace::Scope git_sidebar_scope("RefreshGitSidebar");
    util::PerformanceTrace::Scope perf_git_sidebar_scope(
        "WorkspaceShell::ReloadPluginsForCurrentProject::RefreshGitSidebar");
    RefreshGitSidebar();
  }
  {
    util::StartupTrace::Scope problems_sidebar_scope("RefreshProblemsSidebar");
    util::PerformanceTrace::Scope perf_problems_sidebar_scope(
        "WorkspaceShell::ReloadPluginsForCurrentProject::RefreshProblemsSidebar");
    RefreshProblemsSidebar();
  }
  {
    util::StartupTrace::Scope open_buffers_scope("NotifyPluginsAboutOpenBuffers");
    util::PerformanceTrace::Scope perf_open_buffers_scope(
        "WorkspaceShell::ReloadPluginsForCurrentProject::NotifyPluginsAboutOpenBuffers");
    NotifyPluginsAboutOpenBuffers(request.open_lsp_documents);
    if (const editor::TextViewport* active = ActiveEditableViewport();
        active != nullptr && !active->path().empty()) {
      NotifyLspBufferOpen(active->path());
    }
  }
  RequestPreparedFrame();
  {
    util::StartupTrace::Scope editor_redraw_scope("RequestEditorSurfaceRedraw");
    util::PerformanceTrace::Scope perf_editor_redraw_scope(
        "WorkspaceShell::ReloadPluginsForCurrentProject::RequestEditorSurfaceRedraw");
    RequestPreparedFrame();
  }
  if (request.announce) {
    std::string summary = PluginRuntimeReloadSummary();
    context_.current_project_state.panel.feedback.text = summary;
    if (!summary.empty()) {
      const bool looks_problematic =
          summary.find("error") != std::string::npos || summary.find("fail") != std::string::npos ||
          summary.find("warn") != std::string::npos;
      Notify(looks_problematic ? NotificationService::Tone::Warning : NotificationService::Tone::Info,
             std::move(summary));
    }
  }
}

void WorkspaceShell::RefreshPluginSurfacesForReactivation() {
  util::PerformanceTrace::Scope perf_scope(
      "WorkspaceShell::RefreshPluginSurfacesForReactivation");
  ProjectWorkspaceState& project = context_.current_project_state;
  const auto refresh_plugin_surfaces = [this, entered = project.root]() {
    if (entered != context_.current_project_state.root) {
      return;
    }
    RebuildPhase3Registries(context_.current_project_state.plugin_load_of_servers !=
                            plugin_runtime_.LoadGeneration());
    RebuildPresentationRegistries();
    RefreshPluginEditorEventInterest();
    NormalizeSidebarViewSelection();
    MakeSidebarService().RefreshPlugin();
    RequestPreparedFrame();
  };
  if (project.plugin_load_applied == 0 ||
      !plugin_runtime_.EnterProject(project.root, project.locality, refresh_plugin_surfaces)) {
    ReloadPluginsForCurrentProject(PluginReloadRequest{.open_lsp_documents = true});
  } else if (std::exchange(project.plugin_load_applied, plugin_runtime_.LoadGeneration()) !=
             plugin_runtime_.LoadGeneration()) {
    if (ClearPublicationsOfGonePlugins(project, plugin_runtime_.Host().LoadedPlugins())) {
      SyncPluginSurfacePreviewClosed();
      RefreshProblemsSidebar();
    }
    NotifyPluginsAboutOpenBuffers(false);
  }
  lsp_service_.ReconcileFeatureSettings();
  MakeSidebarService().RefreshHostSections();
  if (ActiveSidebarMode() == SidebarMode::Git) {
    RefreshGitSidebar();
  }
  RequestPreparedFrame();
}

bool WorkspaceShell::ReloadPluginsIfPluginAssetsChanged(bool force_check) {
  const bool changed = plugin_runtime_.ConsumeAssetChanges(force_check);
  if (!changed) {
    return false;
  }

  ReloadPluginsForCurrentProject();
  output_channels_.AppendLine("plugins.log", "Plugin Log",
                              "Detected plugin asset changes: " + PluginRuntimeReloadSummary());
  return true;
}

void WorkspaceShell::InvalidateRuntimeSyntaxStateCaches(
    std::span<const std::string_view> changed_languages) {
  if (changed_languages.empty()) {
    return;
  }

  std::unordered_set<std::string_view> changed_language_set(changed_languages.begin(),
                                                             changed_languages.end());
  const auto uses_changed_language = [&changed_language_set](const editor::TextViewport& viewport) {
    const std::string_view language = viewport.language_id();
    return !language.empty() && changed_language_set.contains(language);
  };

  for (EditorGroup& group : context_.current_project_state.editor_groups) {
    for (TabEntry& tab : group.open_tabs) {
      if (tab.kind == TabEntry::Kind::Editor && tab.editor_state.has_value()) {
        EditorTabState& editor_state = *tab.editor_state;
        if (!editor_state.content_pending() && uses_changed_language(editor_state.viewport)) {
          editor_state.viewport.InvalidateSyntaxHighlighting();
        }
      } else if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
        if (!tab.compare->right_viewport.path().empty() && uses_changed_language(tab.compare->right_viewport)) {
          tab.compare->token_windows_stale = true;
          RefreshCompareTabDerivedState(*tab.compare);
        }
      } else if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
        MergeTabState& merge_tab = *tab.merge;
        if (!uses_changed_language(merge_tab.result_viewport)) {
          continue;
        }
        merge_tab.incoming_token_window.Reset(
            merge_tab.model.incoming_lines.size(),
            editor::SyntaxHighlighter::InitialState(merge_tab.output_path, merge_tab.model.incoming_lines));
        merge_tab.current_token_window.Reset(
            merge_tab.model.current_lines.size(),
            editor::SyntaxHighlighter::InitialState(merge_tab.output_path, merge_tab.model.current_lines));
        merge_tab.result_viewport.InvalidateSyntaxHighlighting();
      }
    }
  }
}

std::string WorkspaceShell::PluginRuntimeReloadSummary() const {
  return plugin_runtime_.ReloadSummary();
}

void WorkspaceShell::NotifyPluginsAboutOpenBuffers(bool open_lsp_documents) {
  if (!plugin_runtime_.enabled()) {
    return;
  }
  std::set<std::filesystem::path> opened_paths;
  ForEachLoadedEditableBuffer(context_.current_project_state,
                              [&](const std::filesystem::path& path, const editor::TextViewport& viewport) {
                                if (!opened_paths.insert(path).second) {
                                  return;
                                }
                                plugin_runtime_.Host().OnBufferOpen(path);
                                if (!open_lsp_documents) {
                                  return;
                                }
                                std::string language_id;
                                LspClient* client = LspClientForViewport(viewport, &language_id);
                                if (client != nullptr) {
                                  EnsureLspDocumentOpen(viewport, *client, language_id);
                                }
                              });
}

void WorkspaceShell::AnnounceBufferToPlugins(const std::filesystem::path& path) {
  const std::filesystem::path normalized_path = util::NormalizedPath(path);
  if (plugin_runtime_.enabled() && !normalized_path.empty() &&
      context_.current_project_state.plugin_load_applied == plugin_runtime_.LoadGeneration()) {
    plugin_runtime_.Host().OnBufferOpen(normalized_path);
  }
}

void WorkspaceShell::NotifyPluginBufferOpen(const std::filesystem::path& path) {
  AnnounceBufferToPlugins(path);
  NotifyLspBufferOpen(path);
}

void WorkspaceShell::NotifyLspBufferOpen(const std::filesystem::path& path) {
  const std::filesystem::path normalized_path = util::NormalizedPath(path);
  if (normalized_path.empty()) {
    return;
  }
  editor::TextViewport* viewport = ActiveEditableViewport();
  if (viewport == nullptr || !util::SameAsNormalizedPath(viewport->path(), normalized_path)) {
    return;
  }
  std::string language_id;
  LspClient* client = LspClientForViewport(*viewport, &language_id);
  if (client == nullptr) {
    return;
  }
  EnsureLspDocumentOpen(*viewport, *client, language_id);
}

void WorkspaceShell::NotifyPluginBufferSave(const std::filesystem::path& path) {
  const std::filesystem::path normalized_path = util::NormalizedPath(path);
  if (plugin_runtime_.enabled() && !normalized_path.empty()) {
    plugin_runtime_.Host().OnBufferSave(normalized_path);
  }
  if (normalized_path.empty()) {
    return;
  }
  editor::TextViewport* viewport = ActiveEditableViewport();
  if (viewport == nullptr || !util::SameAsNormalizedPath(viewport->path(), normalized_path)) {
    return;
  }
  const std::string language_id = viewport->language_id();
  if (language_id.empty()) {
    return;
  }
  LspClient* client = CurrentLspManager().FindStartedServer(language_id);
  if (client == nullptr) {
    return;
  }
  client->SetDiagnosticsCallback(
      [this, project_root = util::NormalizedPath(context_.current_project_state.root), client](
          std::string uri, std::vector<LspClient::Diagnostic> diagnostics) {
        ProjectWorkspaceState& current = context_.current_project_state;
        if (!util::SameAsNormalizedPath(current.root, project_root)) {
          return;
        }
        PublishLspDiagnostics(current, std::move(uri), LspEncodingForClient(*client),
                              std::move(diagnostics));
      });
  EnsureLspDocumentOpen(*viewport, *client, language_id);
  client->DidSave(FileUriForPath(normalized_path), [viewport] { return viewport->SerializeText(); });
  lsp_service_.RequestOverlays(*viewport, *client);
}

void WorkspaceShell::NotifyLspBufferClose(const std::filesystem::path& path) {
  const std::filesystem::path normalized_path = util::NormalizedPath(path);
  if (normalized_path.empty()) {
    return;
  }
  if (plugin_runtime_.enabled()) {
    plugin_runtime_.Host().OnBufferClose(normalized_path);
  }
  auto& state = context_.current_project_state;
  if (auto* pres = state.plugin_presentation.get(); pres != nullptr) {
    if (pres->decorations.ClearOwnerFile("lsp:semantic", normalized_path)) {
      state.MaybeReleasePluginPresentation();
      RequestPreparedFrame();
    }
  }
  const std::string uri = FileUriForPath(normalized_path);
  lsp_service_.ForgetDocument(uri);
  if (CurrentLspManager().CloseDocumentEverywhere(uri) == 0) {
    return;
  }
  state.diagnostics_store.ClearOwnerFile("lsp", normalized_path);
  RefreshProblemsSidebar();
  RequestPreparedFrame();
}

void WorkspaceShell::ActivatePluginSurfacePreview(std::string_view owner,
                                                  std::string_view surface_id,
                                                  editor::SurfacePreviewSlot slot) {
  if (slot == editor::SurfacePreviewSlot::None) {
    return;
  }
  auto& panel = context_.current_project_state.panel;
  panel.content = PanelContentKind::PluginSurface;
  panel.surface_owner = std::string(owner);
  panel.surface_id = std::string(surface_id);
  panel.surface_scroll_y = 0;
  context_.current_project_state.surface.focus = FocusTarget::Panel;
  RequestFullRedraw();
}

std::vector<LspClient::Diagnostic> WorkspaceShell::CollectLspContextDiagnostics(
    const editor::TextViewport& viewport, const editor::SelectionRange& range,
    lsp_encoding::PositionEncoding encoding) const {
  std::vector<LspClient::Diagnostic> result;
  const std::vector<editor::PublishedDiagnostic>* diagnostics =
      context_.current_project_state.diagnostics_store.FindByPathKey(viewport.path_key());
  if (diagnostics == nullptr) {
    return result;
  }

  const auto severity_code = [](editor::DiagnosticSeverity severity) {
    switch (severity) {
      case editor::DiagnosticSeverity::Error:
        return 1;
      case editor::DiagnosticSeverity::Warning:
        return 2;
      case editor::DiagnosticSeverity::Info:
        return 3;
      case editor::DiagnosticSeverity::Hint:
        return 4;
    }
    return 1;
  };

  constexpr std::size_t kMaxContextDiagnostics = 32;
  const editor::SelectionRange want = editor::TextViewport::NormalizeRange(range);
  const std::vector<editor::PublishedDiagnostic> selected =
      editor::SelectContextDiagnostics(*diagnostics, want, kMaxContextDiagnostics);
  result.reserve(selected.size());
  for (const editor::PublishedDiagnostic& diagnostic : selected) {
    result.push_back(LspClient::Diagnostic{
        .range = LspClient::Range{
            .start = ByteColumnToLspPosition(viewport, diagnostic.range.start.line,
                                             diagnostic.range.start.column, encoding),
            .end = ByteColumnToLspPosition(viewport, diagnostic.range.end.line,
                                           diagnostic.range.end.column, encoding),
        },
        .message = diagnostic.message,
        .severity = severity_code(diagnostic.severity),
        .server_fields = diagnostic.server_fields,
    });
  }
  return result;
}

void WorkspaceShell::PublishPluginGhostText(
    std::string_view owner, const plugin::PluginHost::GhostTextRequest& request) {
  if (!SettingFlagEnabled(GetSettingValue("plugins.ghost_text"), false)) {
    return;
  }
  editor::TextViewport* viewport = ActiveEditableViewport();
  if (viewport == nullptr) {
    return;
  }
  const std::filesystem::path path = util::NormalizedPath(viewport->path());
  if (!request.path.empty() && !util::SameAsNormalizedPath(request.path, path)) {
    return;
  }
  const std::size_t anchor_line =
      request.anchor_line >= 1 ? request.anchor_line - 1 : viewport->cursor_line();
  const std::size_t anchor_column =
      request.anchor_column >= 1 ? request.anchor_column - 1 : viewport->cursor_column();
  if (anchor_line != viewport->cursor_line() || anchor_column != viewport->cursor_column()) {
    return;
  }

  auto& ghost = context_.current_project_state.EnsurePluginPresentation().ghost_text.emplace();
  ghost.owner = std::string(owner);
  ghost.path = path;
  ghost.anchor_line = anchor_line;
  ghost.anchor_column = anchor_column;
  ghost.content_revision = viewport->content_revision();
  std::size_t start = 0;
  while (true) {
    const std::size_t nl = request.text.find('\n', start);
    if (nl == std::string::npos) {
      ghost.lines.emplace_back(request.text.substr(start));
      break;
    }
    ghost.lines.emplace_back(request.text.substr(start, nl - start));
    start = nl + 1;
  }
  RequestPreparedFrame();
}

void WorkspaceShell::ClearPluginGhostText(std::string_view owner) {
  auto& state = context_.current_project_state;
  const auto* ghost = state.ghost_text_if_present();
  if (ghost == nullptr || ghost->owner != owner) {
    return;
  }
  ResetGhostText(state);
  RequestPreparedFrame();
}

bool WorkspaceShell::AcceptGhostText() {
  auto& state = context_.current_project_state;
  const auto* ghost = state.ghost_text_if_present();
  if (ghost == nullptr) {
    return false;
  }
  editor::TextViewport* viewport = ActiveEditableViewport();
  if (GhostTextStale(viewport, *ghost)) {
    ResetGhostText(state);
    return false;
  }
  std::string text;
  for (std::size_t i = 0; i < ghost->lines.size(); ++i) {
    if (i != 0) {
      text.push_back('\n');
    }
    text += ghost->lines[i];
  }
  ResetGhostText(state);
  viewport->BeginUndoGroup();
  viewport->InsertLiteralText(text);
  viewport->EndUndoGroup();
  ResetCaretBlink();
  NoteActiveEditableEdit();
  return true;
}

void WorkspaceShell::DismissGhostText() {
  auto& state = context_.current_project_state;
  if (state.ghost_text_if_present() == nullptr) {
    return;
  }
  ResetGhostText(state);
  RequestPreparedFrame();
}

void WorkspaceShell::InvalidateGhostTextIfStale() {
  auto& state = context_.current_project_state;
  const auto* ghost = state.ghost_text_if_present();
  if (ghost == nullptr) {
    return;
  }
  if (GhostTextStale(ActiveEditableViewport(), *ghost)) {
    ResetGhostText(state);
    RequestPreparedFrame();
  }
}

namespace {
constexpr std::uint32_t kPluginEditorEventDebounceMs = 150;
}

void WorkspaceShell::RefreshPluginEditorEventInterest() {
  if (!plugin_runtime_.enabled()) {
    plugin_editor_event_tracker_.SetInterest({});
    plugin_editor_event_tracker_.Reset();
    return;
  }
  plugin_editor_event_tracker_.SetInterest(plugin_runtime_.Host().EditorEventInterests());
  plugin_editor_event_tracker_.Reset();
}

void WorkspaceShell::SamplePluginEditorEvents() {
  if (!plugin_editor_event_tracker_.interest().any()) {
    return;
  }
  const editor::TextViewport* viewport = ActiveEditableViewport();
  if (viewport == nullptr || viewport->path().empty()) {
    return;
  }
  bool selection_present = false;
  std::size_t sel_start_line = 0;
  std::size_t sel_start_column = 0;
  std::size_t sel_end_line = 0;
  std::size_t sel_end_column = 0;
  if (const auto range = viewport->selection_range(); range.has_value()) {
    const editor::SelectionRange normalized = editor::TextViewport::NormalizeRange(*range);
    selection_present = true;
    sel_start_line = normalized.start.line + 1;
    sel_start_column = normalized.start.column + 1;
    sel_end_line = normalized.end.line + 1;
    sel_end_column = normalized.end.column + 1;
  }
  plugin_editor_event_tracker_.Sample(
      util::NormalizedPath(viewport->path()), viewport->content_revision(),
      viewport->cursor_line() + 1, viewport->cursor_column() + 1, selection_present,
      sel_start_line, sel_start_column, sel_end_line, sel_end_column, SDL_GetTicks(),
      kPluginEditorEventDebounceMs);
}

bool WorkspaceShell::DispatchDuePluginEditorEvents() {
  if (!plugin_editor_event_tracker_.interest().any()) {
    return false;
  }
  const PluginEditorEventTracker::DueEvents due =
      plugin_editor_event_tracker_.TakeDue(SDL_GetTicks());
  if (!due.any() || due.path.empty()) {
    return false;
  }
  auto& host = plugin_runtime_.Host();
  if (due.change) {
    host.OnBufferChange(due.path, due.change_start_line, due.change_end_line);
  }
  if (due.cursor) {
    host.OnCursorMove(due.path, due.cursor_line, due.cursor_column);
  }
  if (due.selection) {
    host.OnSelectionChange(due.path, due.selection_present, due.selection_start_line,
                           due.selection_start_column, due.selection_end_line,
                           due.selection_end_column);
  }
  return true;
}

void WorkspaceShell::SyncPluginSurfacePreviewClosed() {
  auto& panel = context_.current_project_state.panel;
  if (panel.content != PanelContentKind::PluginSurface) {
    return;
  }
  const auto* pres = context_.current_project_state.plugin_presentation_if_present();
  const editor::SurfaceContent* content =
      pres != nullptr ? pres->surfaces.Find(panel.surface_owner, panel.surface_id) : nullptr;
  if (content == nullptr || content->preview == editor::SurfacePreviewSlot::None) {
    ClearBottomPanelContent(context_.current_project_state);
    panel.surface_owner.clear();
    panel.surface_id.clear();
  }
}

}
