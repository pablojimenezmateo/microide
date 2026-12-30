#pragma once

#include "plugin/PluginHost.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

#include "platform/AppDirectories.h"
#include "platform/Filesystem.h"
#include "platform/Subprocess.h"
#include "plugin/PluginContributionInterop.h"
#include "plugin/PluginContributionLimits.h"
#include "plugin/PluginDataDirectoryInterop.h"
#include "plugin/PluginBufferLifecycleInterop.h"
#include "plugin/PluginHoverQueryInterop.h"
#include "plugin/PluginLuaBufferProjectInterop.h"
#include "plugin/PluginLuaInterop.h"
#include "plugin/PluginLuaContextInterop.h"
#include "plugin/PluginDiscoveryInterop.h"
#include "plugin/PluginLifecycleCallbackInterop.h"
#include "plugin/PluginLifecycleLoadInterop.h"
#include "plugin/PluginLifecycleResetInterop.h"
#include "plugin/PluginLanguageProviderQueryInterop.h"
#include "plugin/PluginPathInterop.h"
#include "plugin/PluginPresentationRegistrationParsers.h"
#include "plugin/PluginProcessInterop.h"
#include "plugin/PluginProviderQueryInterop.h"
#include "plugin/PluginRegistrationParsers.h"
#include "plugin/PluginRegistryInterop.h"
#include "plugin/PluginRuntimeApiInterop.h"
#include "plugin/PluginSidebarHoverInterop.h"
#include "plugin/PluginStateTeardownInterop.h"
#include "plugin/PluginWorkspaceInterop.h"
#include "plugin/PluginHostRuntimeTypes.h"
#include "plugin/PluginThread.h"
#include "plugin/PluginThreadTypes.h"
#include "plugin/LuaError.h"
#include "plugin/LuaRuntime.h"
#include "util/TextFileIO.h"

#if MICROIDE_HAS_LUA_PLUGINS
#include <lua.hpp>
#endif

namespace microide::plugin {

constexpr std::chrono::milliseconds kSaveParticipantDeadline{2000};
constexpr std::chrono::milliseconds kLeaveHookToolBudget{2000};

using OwnEditRevisions = std::map<std::pair<std::string, std::filesystem::path>, std::uint64_t>;

struct PluginExecContext {
  const PluginHostSnapshot* snapshot = nullptr;
  bool direct = true;
  bool executing = false;
  bool allow_registration = true;
  bool in_reload = false;
  std::shared_ptr<OwnEditRevisions> own_edits{};
};

extern thread_local PluginExecContext g_exec;

struct PluginHost::Impl {
  using PluginInstance = runtime_types::PluginInstance;
  using PluginCommand = runtime_types::PluginCommand;
  using SidebarProvider = runtime_types::SidebarProvider;
  using HoverProvider = runtime_types::HoverProvider;
  using SaveParticipantRuntime = runtime_types::SaveParticipantRuntime;
  using CompletionRuntime = runtime_types::CompletionRuntime;
  using CodeActionRuntime = runtime_types::CodeActionRuntime;
  using LanguageQueryRuntime = runtime_types::LanguageQueryRuntime;
  using TestProviderRuntime = runtime_types::TestProviderRuntime;

  Callbacks raw_callbacks{};
  Callbacks callbacks{};
  std::filesystem::path current_project_root;
  const platform::ProcessLauncher* current_project_launcher = &platform::LocalProcessLauncher();
  project::FileWriteGate* current_project_write_gate = &project::LocalFileWriteGate();
  PluginUserEnvironment user_environment;

  PluginThread* worker_ = nullptr;

  std::chrono::milliseconds save_participant_deadline_ = kSaveParticipantDeadline;
  std::chrono::milliseconds leave_hook_tool_budget_ = kLeaveHookToolBudget;

  struct ContextGuard {
    PluginExecContext prev;
    ~ContextGuard() { g_exec = prev; }
  };

  template <typename F>
  void ExecuteWithContext(const PluginHostSnapshot* snapshot, bool direct,
                          bool allow_registration, F&& fn) {
    ContextGuard guard{g_exec};
    g_exec.snapshot = snapshot;
    g_exec.direct = direct;
    g_exec.executing = true;
    g_exec.allow_registration = allow_registration;
    g_exec.own_edits.reset();
    fn();
  }

  void ApplyHostMutation(std::function<void()> fn) {
    if (g_exec.direct || worker_ == nullptr) {
      fn();
    } else {
      worker_->PostToMain(std::move(fn));
    }
  }

  std::optional<PluginHost::ActiveBuffer> ResolveActiveBuffer() const {
    if (g_exec.snapshot != nullptr) {
      if (!g_exec.snapshot->active_buffer.present) {
        return std::nullopt;
      }
      return PluginHost::ActiveBuffer{
          .path = g_exec.snapshot->active_buffer.path,
          .line = g_exec.snapshot->active_buffer.line,
          .column = g_exec.snapshot->active_buffer.column,
      };
    }
    return raw_callbacks.active_buffer ? raw_callbacks.active_buffer() : std::nullopt;
  }

  std::optional<std::string> ResolveSetting(std::string_view id) const {
    if (g_exec.snapshot != nullptr) {
      const auto declared = std::ranges::find(settings, id, &PluginHost::ContributedSettingSpec::id);
      if (declared == settings.end()) {
        return std::nullopt;
      }
      if (g_exec.snapshot->settings != nullptr) {
        for (const auto& [key, value] : *g_exec.snapshot->settings) {
          if (key == id) {
            return value;
          }
        }
      }
      return declared->default_value;
    }
    return raw_callbacks.get_setting ? raw_callbacks.get_setting(id) : std::nullopt;
  }

  Callbacks BuildRoutedCallbacks();

  void ApplyEditAfterItsCall(const std::string& owner, PluginHost::WorkspaceEditRequest request,
                             OwnEditRevisions& own_edits);
  std::vector<OpenBufferRevision> OpenBuffers(const std::optional<PluginHost::ActiveBuffer>& active) const;
  PluginHostSnapshot CaptureSnapshot() const;
  PluginHostSnapshot CaptureReloadSnapshot(const std::filesystem::path& project_root,
                                           const PluginHost::ProjectLocality& locality) const;

  std::shared_ptr<const ResolvedPluginSettings> ResolveSettingsSnapshot() const;

  void RunOnWorkerDetached(PluginHostSnapshot snapshot, std::function<void()> fn,
                           std::string coalesce_key = {});

  struct SaveParticipantResult {
    std::string text;
    std::string error;
    bool ok = true;
    bool timed_out = false;
  };

  SaveParticipantResult RunSaveParticipantsBounded(const std::filesystem::path& path,
                                                   std::string input);
  SaveParticipantResult WaitForSaveParticipantsOnWorker(
      PluginHostSnapshot snapshot, const std::filesystem::path& path,
      std::shared_ptr<SaveParticipantResult> shared);
  std::function<SaveParticipantOutcome()> PrepareSaveParticipantsJob(
      const std::filesystem::path& path, std::string text);
  template <typename F>
  void RunOnWorkerBlocking(const PluginHostSnapshot& snapshot, F&& fn,
                           const bool allow_registration = false) {
    if (g_exec.executing || worker_ == nullptr) {
      ExecuteWithContext(&snapshot, true, allow_registration,
                         std::forward<F>(fn));
      return;
    }
    worker_->EnsureStarted();
    std::promise<void> done;
    std::future<void> finished = done.get_future();
    worker_->Post([this, &snapshot, &fn, &done, allow_registration]() {
      struct ReleaseWaiter {
        std::promise<void>& promise;
        ~ReleaseWaiter() { promise.set_value(); }
      } release_waiter{done};
      ExecuteWithContext(&snapshot, true, allow_registration, fn);
    });
    finished.wait();
  }

  struct QueryBuffer {
    std::filesystem::path path;
    std::shared_ptr<const LiveBufferText> text;
  };
  QueryBuffer query_buffer_;
  class ScopedQueryBuffer {
   public:
    ScopedQueryBuffer(Impl& impl, QueryBuffer buffer) : impl_(impl) {
      impl_.query_buffer_ = std::move(buffer);
    }
    ~ScopedQueryBuffer() { impl_.query_buffer_ = {}; }
    ScopedQueryBuffer(const ScopedQueryBuffer&) = delete;
    ScopedQueryBuffer& operator=(const ScopedQueryBuffer&) = delete;

   private:
    Impl& impl_;
  };
  bool HasCompletionProvider(std::string_view language_id) const {
    return std::any_of(published_.completions.begin(), published_.completions.end(),
                       [&](const auto& provider) { return provider.language_id == language_id; });
  }
  bool HasCodeActionProvider(std::string_view language_id) const {
    return std::any_of(published_.code_actions.begin(), published_.code_actions.end(),
                       [&](const auto& provider) { return provider.language_id == language_id; });
  }
  QueryBuffer CaptureQueryBuffer(bool has_provider, const std::filesystem::path& path) const {
    if (!has_provider || !raw_callbacks.live_buffer_text) {
      return {};
    }
    std::shared_ptr<const LiveBufferText> text = raw_callbacks.live_buffer_text(path);
    if (text == nullptr) {
      return {};
    }
    return QueryBuffer{.path = path.lexically_normal(), .text = std::move(text)};
  }
  const std::shared_ptr<const std::string>* QueryBufferTextFor(
      const std::filesystem::path& normalized_path) const {
    return query_buffer_.text != nullptr && query_buffer_.path == normalized_path
               ? &query_buffer_.text->Text()
               : nullptr;
  }

  template <typename Result>
  void RunQueryAsync(std::string dedup_key,
                     std::function<Result()> produce,
                     std::function<void(Result)> deliver,
                     QueryBuffer buffer = {}) {
    PluginHostSnapshot snapshot = CaptureSnapshot();
    if (worker_ == nullptr || g_exec.executing) {
      Result result;
      ExecuteWithContext(&snapshot, true, false, [&]() {
        const ScopedQueryBuffer scope(*this, std::move(buffer));
        result = produce();
      });
      deliver(std::move(result));
      return;
    }
    worker_->EnsureStarted();
    auto task = [this, snapshot = std::move(snapshot), produce = std::move(produce),
                 deliver = std::move(deliver), buffer = std::move(buffer)]() mutable {
      auto result = std::make_shared<Result>();
      ExecuteWithContext(&snapshot, false, false, [&]() {
        const ScopedQueryBuffer scope(*this, std::move(buffer));
        *result = produce();
      });
      worker_->PostToMain([result, deliver = std::move(deliver)]() mutable {
        deliver(std::move(*result));
      });
    };
    if (dedup_key.empty()) {
      worker_->Post(std::move(task));
    } else {
      worker_->PostLatest(std::move(dedup_key), std::move(task));
    }
  }

  template <typename Result>
  void RunProviderQueryAsync(std::string dedup_key, std::function<Result()> produce,
                             std::function<void(Result)> deliver, QueryBuffer buffer) {
    RunQueryAsync<Result>(
        std::move(dedup_key),
        [this, produce = std::move(produce)]() {
          Result result = produce();
          if (!result.error.empty()) {
            RecordProviderFailure(result.error);
          }
          return result;
        },
        std::move(deliver), std::move(buffer));
  }

  void AdoptProject(const PluginHostSnapshot& snapshot) {
    current_project_root = snapshot.project_root;
    current_project_launcher = snapshot.project_launcher;
    current_project_write_gate = snapshot.project_write_gate;
  }

#if MICROIDE_HAS_LUA_PLUGINS
  void RunReloadLoad(const PluginHostSnapshot& snapshot,
                     const std::vector<std::filesystem::path>& plugin_roots) {
    user_environment = snapshot.user_environment;
    g_exec.in_reload = true;
    TearDownPlugins();
    disabled_plugin_meta.clear();
    AdoptProject(snapshot);
    for (const auto& plugin_root : plugin_roots) {
      std::string error_message;
      if (!LoadPluginRoot(plugin_root, user_environment.data_root, snapshot.disabled_plugins, &error_message) &&
          !error_message.empty()) {
        RecordError(std::move(error_message));
      }
    }
    setup_contributions = state_teardown_interop::MarkContributions(AllContributions());
    DispatchProjectCallbacks(&PluginInstance::on_project_open_ref, "on_project_open");
  }

  void RunProjectOpen(const PluginHostSnapshot& snapshot) {
    g_exec.in_reload = true;
    AdoptProject(snapshot);
    DispatchProjectCallbacks(&PluginInstance::on_project_open_ref, "on_project_open");
  }

  void DispatchProjectCallbacks(int PluginInstance::*callback_ref, const char* callback_name) {
    for (PluginInstance& plugin : plugins) {
      CallProjectCallback(&plugin, plugin.*callback_ref, callback_name);
    }
  }

  void RunOnWorkerThenPublish(PluginHostSnapshot snapshot, std::function<void(const PluginHostSnapshot&)> run,
                              std::function<void()> on_published) {
    worker_->EnsureStarted();
    worker_->Post([this, snapshot = std::move(snapshot), run = std::move(run),
                   on_published = std::move(on_published)]() mutable {
      ExecuteWithContext(&snapshot, false, true, [&]() { run(snapshot); });
      auto built = std::make_shared<ContributionSnapshot>(BuildContributionSnapshot());
      worker_->PostToMain([this, built, on_published = std::move(on_published)]() {
        PublishKeepingSummary(std::move(*built));
        on_published();
      });
    });
  }

  void ReloadDetached(PluginHostSnapshot snapshot,
                      std::vector<std::filesystem::path> plugin_roots,
                      std::function<void(bool)> on_complete) {
    auto hover_count = std::make_shared<std::size_t>(0);
    RunOnWorkerThenPublish(
        std::move(snapshot),
        [this, plugin_roots = std::move(plugin_roots), hover_count](const PluginHostSnapshot& reload) {
          RunReloadLoad(reload, plugin_roots);
          *hover_count = hover_provider_order.size();
        },
        [this, hover_count, on_complete = std::move(on_complete)]() {
          const auto plugin_count = std::ranges::count_if(published_.loaded_plugins, &PluginHost::LoadedPlugin::enabled);
          published_.reload_summary =
              FormatReloadSummary(static_cast<std::size_t>(plugin_count), published_.command_names.size(),
                                  published_.sidebar_providers.size(), *hover_count, errors.size());
          on_complete(errors.empty());
        });
  }
#endif

  struct ContributionSnapshot {
    std::vector<std::string> command_names;
    std::vector<SidebarProviderInfo> sidebar_providers;
    std::vector<PluginHost::ContributedMenuEntry> menu_entries;
    std::vector<PluginHost::ContributedKeybinding> keybindings;
    std::vector<PluginHost::ContributedSettingSpec> settings;
    std::vector<PluginHost::ContributedFormatter> formatters;
    std::vector<PluginHost::ContributedSaveParticipant> save_participants;
    std::vector<PluginHost::ContributedVirtualDocument> virtual_documents;
    std::vector<PluginHost::ContributedCompletion> completions;
    std::vector<PluginHost::ContributedCodeAction> code_actions;
    std::vector<PluginHost::ContributedLanguageProvider> language_providers;
    std::vector<PluginHost::ContributedLanguageServer> language_servers;
    std::vector<PluginHost::ContributedDebugAdapter> debug_adapters;
    std::vector<PluginHost::ContributedLaunchConfig> launch_configs;
    std::vector<PluginHost::ContributedTestProvider> test_providers;
    std::vector<PluginHost::ContributedBracketSet> bracket_sets;
    std::vector<PluginHost::ContributedCommentMarkers> comment_markers;
    std::vector<PluginHost::ContributedIndentRules> indent_rules;
    std::vector<PluginHost::ContributedSnippet> snippets;
    std::vector<PluginHost::ContributedFileIconTheme> file_icon_themes;
    std::vector<PluginHost::LoadedPlugin> loaded_plugins;
    std::vector<PluginHost::ContributedStatusItem> status_item_order;
    std::unordered_map<std::string, std::size_t> status_item_index;
    PluginHost::EditorEventInterest editor_event_interests;
    bool has_hover_providers = false;
    std::filesystem::path project_root;
    std::string reload_summary = "Lua plugin runtime unavailable";
  };
  ContributionSnapshot published_;
  std::uint64_t status_view_revision = 0;
  mutable std::shared_ptr<const ResolvedPluginSettings> cached_settings_;
  mutable std::uint64_t cached_settings_revision_ = 0;
  mutable std::uint64_t cached_settings_specs_revision_ = 0;

  std::vector<PluginInstance> plugins;
  std::vector<std::string> disabled_plugins;
  std::vector<PluginHost::LoadedPlugin> disabled_plugin_meta;
  std::unordered_map<std::string, PluginCommand> commands;
  std::vector<std::string> command_names;
  std::unordered_map<std::string, SidebarProvider> sidebars;
  std::vector<SidebarProviderInfo> sidebar_providers;
  bool command_names_dirty = false;
  bool sidebar_providers_dirty = false;
  std::unordered_map<std::string, HoverProvider> hovers;
  std::vector<std::string> hover_provider_order;
  std::vector<PluginHost::ContributedMenuEntry> menu_entries;
  std::vector<PluginHost::ContributedKeybinding> keybindings;
  std::vector<PluginHost::ContributedSettingSpec> settings;
  std::unordered_map<std::string, PluginHost::ContributedStatusItem> status_items;
  std::vector<PluginHost::ContributedStatusItem> status_item_order;
  std::unordered_map<std::string, std::size_t> status_item_index;
  std::vector<PluginHost::ContributedFormatter> formatters;
  std::vector<PluginHost::ContributedSaveParticipant> save_participants;
  std::vector<PluginHost::ContributedVirtualDocument> virtual_documents;
  std::vector<SaveParticipantRuntime> save_participant_runtimes;
  std::vector<PluginHost::ContributedCompletion> completions;
  std::vector<CompletionRuntime> completion_runtimes;
  std::vector<PluginHost::ContributedCodeAction> code_actions;
  std::vector<CodeActionRuntime> code_action_runtimes;
  std::vector<LanguageQueryRuntime> language_query_runtimes;
  std::vector<PluginHost::ContributedLanguageServer> language_servers;
  std::vector<PluginHost::ContributedDebugAdapter> debug_adapters;
  std::vector<PluginHost::ContributedLaunchConfig> launch_configs;
  std::unordered_set<std::string> language_server_ids;
  std::unordered_set<std::string> debug_adapter_ids;
  std::unordered_set<std::string> launch_config_ids;
  std::vector<PluginHost::ContributedTestProvider> test_providers;
  std::vector<TestProviderRuntime> test_provider_runtimes;
  std::vector<PluginHost::ContributedBracketSet> bracket_sets;
  std::vector<PluginHost::ContributedCommentMarkers> comment_markers;
  std::vector<PluginHost::ContributedIndentRules> indent_rules;
  std::vector<PluginHost::ContributedSnippet> snippets;
  std::vector<PluginHost::ContributedFileIconTheme> file_icon_themes;
  std::vector<std::string> messages;
  std::vector<std::string> errors;
  std::string reload_summary = "Lua plugin runtime unavailable";
  bool startup_plugins_enabled = true;
#if MICROIDE_HAS_LUA_PLUGINS
  PluginInstance* active_plugin = nullptr;
  state_teardown_interop::ContributionMarks setup_contributions;
#endif

  [[nodiscard]] bool enabled() const {
#if MICROIDE_HAS_LUA_PLUGINS
    return startup_plugins_enabled;
#else
    return false;
#endif
  }

  static std::string FormatReloadSummary(std::size_t plugin_count, std::size_t command_count,
                                         std::size_t sidebar_count, std::size_t hover_count,
                                         std::size_t error_count) {
    std::string summary = "Loaded " + std::to_string(plugin_count) + " plugin";
    if (plugin_count != 1) {
      summary += "s";
    }
    summary += " and " + std::to_string(command_count) + " command";
    if (command_count != 1) {
      summary += "s";
    }
    summary += " and " + std::to_string(sidebar_count) + " sidebar";
    if (sidebar_count != 1) {
      summary += "s";
    }
    summary += " and " + std::to_string(hover_count) + " hover provider";
    if (hover_count != 1) {
      summary += "s";
    }
    if (error_count != 0) {
      summary += " with " + std::to_string(error_count) + " error";
      if (error_count != 1) {
        summary += "s";
      }
    }
    return summary;
  }

  void SetReloadSummary() {
    if (!enabled()) {
      reload_summary = "Lua plugin runtime unavailable";
      return;
    }
    reload_summary = FormatReloadSummary(plugins.size(), commands.size(), sidebars.size(),
                                         hover_provider_order.size(), errors.size());
  }

  PluginHost::EditorEventInterest ComputeEditorEventInterests() const {
    PluginHost::EditorEventInterest interest;
#if MICROIDE_HAS_LUA_PLUGINS
    for (const auto& plugin : plugins) {
      interest.buffer_change |= plugin.on_buffer_change_ref != LUA_NOREF;
      interest.cursor_move |= plugin.on_cursor_move_ref != LUA_NOREF;
      interest.selection_change |= plugin.on_selection_change_ref != LUA_NOREF;
      interest.buffer_close |= plugin.on_buffer_close_ref != LUA_NOREF;
      interest.buffer_open |= plugin.on_buffer_open_ref != LUA_NOREF;
      interest.buffer_save |= plugin.on_buffer_save_ref != LUA_NOREF;
    }
#endif
    return interest;
  }

  std::vector<PluginHost::LoadedPlugin> ComputeLoadedPlugins() const {
    std::vector<PluginHost::LoadedPlugin> result;
    result.reserve(plugins.size() + disabled_plugin_meta.size());
    for (const auto& plugin : plugins) {
      result.push_back(PluginHost::LoadedPlugin{.id = plugin.id, .root = plugin.root, .enabled = true});
    }
    for (const auto& meta : disabled_plugin_meta) {
      result.push_back(meta);
    }
    std::sort(result.begin(), result.end(),
              [](const PluginHost::LoadedPlugin& a, const PluginHost::LoadedPlugin& b) {
                return a.id < b.id;
              });
    return result;
  }

  ContributionSnapshot BuildContributionSnapshot() {
#if MICROIDE_HAS_LUA_PLUGINS
    if (command_names_dirty) {
      registry_interop::RebuildCommandNames(commands, &command_names);
      command_names_dirty = false;
    }
    if (sidebar_providers_dirty) {
      registry_interop::RebuildSidebarProviders(sidebars, &sidebar_providers);
      sidebar_providers_dirty = false;
    }
#endif
    ContributionSnapshot snapshot;
    snapshot.command_names = command_names;
    snapshot.sidebar_providers = sidebar_providers;
    snapshot.menu_entries = menu_entries;
    snapshot.keybindings = keybindings;
    snapshot.settings = settings;
    snapshot.formatters = formatters;
    snapshot.save_participants = save_participants;
    snapshot.virtual_documents = virtual_documents;
    snapshot.completions = completions;
    snapshot.code_actions = code_actions;
    for (const LanguageQueryRuntime& runtime : language_query_runtimes) {
      snapshot.language_providers.push_back(PluginHost::ContributedLanguageProvider{
          .kind = runtime.kind,
          .id = runtime.id,
          .language_id = runtime.language_id,
          .plugin_id = runtime.plugin_id,
          .trigger_characters = runtime.trigger_characters,
      });
    }
    snapshot.language_servers = language_servers;
    snapshot.debug_adapters = debug_adapters;
    snapshot.launch_configs = launch_configs;
    snapshot.test_providers = test_providers;
    snapshot.bracket_sets = bracket_sets;
    snapshot.comment_markers = comment_markers;
    snapshot.indent_rules = indent_rules;
    snapshot.snippets = snippets;
    snapshot.file_icon_themes = file_icon_themes;
    snapshot.loaded_plugins = ComputeLoadedPlugins();
    snapshot.status_item_order = status_item_order;
    snapshot.editor_event_interests = ComputeEditorEventInterests();
    snapshot.has_hover_providers = !hover_provider_order.empty();
    snapshot.project_root = current_project_root;
    snapshot.reload_summary = reload_summary;
    return snapshot;
  }

  void PublishKeepingSummary(ContributionSnapshot built) {
    built.reload_summary = std::move(published_.reload_summary);
    published_ = std::move(built);
    ++status_view_revision;
  }

  void PublishContributionSnapshot() {
    published_ = BuildContributionSnapshot();
    ++status_view_revision;
  }

  static void TrimRecordedHistory(std::vector<std::string>& entries) {
    if (entries.size() <= PluginHost::kMaxRecordedLogEntries) {
      return;
    }
    const std::size_t keep = PluginHost::kMaxRecordedLogEntries * 3 / 4;
    entries.erase(entries.begin(), entries.begin() + (entries.size() - keep));
  }

  void RecordMessage(std::string message) {
    ApplyHostMutation([this, message = std::move(message)]() mutable {
      messages.push_back(std::move(message));
      if (raw_callbacks.log_sink) {
        raw_callbacks.log_sink(messages.back());
      }
      TrimRecordedHistory(messages);
    });
  }

  void RecordError(std::string error) {
    ApplyHostMutation([this, error = std::move(error)]() mutable {
      errors.push_back(std::move(error));
      if (raw_callbacks.error_sink) {
        raw_callbacks.error_sink(errors.back());
      }
      TrimRecordedHistory(errors);
    });
  }

  void RecordProviderFailure(std::string error) {
    ApplyHostMutation([this, error = std::move(error)]() mutable {
      if (errors.empty() || errors.back() != error) {
        RecordError(std::move(error));
      }
    });
  }

  std::optional<std::string> RelativePathString(const std::filesystem::path& path) const {
    if (current_project_root.empty() || path.empty()) {
      return std::nullopt;
    }
    const std::filesystem::path relative =
        path.lexically_normal().lexically_relative(current_project_root.lexically_normal());
    if (relative.empty()) {
      return std::nullopt;
    }
    return relative.generic_string();
  }

#if MICROIDE_HAS_LUA_PLUGINS
  void PushBufferContext(lua_State* state,
                         const std::filesystem::path& path,
                         std::optional<std::string_view> text = std::nullopt) const {
    lua_createtable(state, 0, 3);
    const std::filesystem::path normalized_path = path.lexically_normal();
    const std::string path_string = normalized_path.generic_string();
    lua_pushlstring(state, path_string.c_str(), path_string.size());
    lua_setfield(state, -2, "path");

    const std::string relative_path = RelativePathString(normalized_path).value_or(
        normalized_path.filename().empty() ? normalized_path.generic_string()
                                           : normalized_path.filename().string());
    lua_pushlstring(state, relative_path.c_str(), relative_path.size());
    lua_setfield(state, -2, "relative_path");

    if (text.has_value()) {
      lua_pushlstring(state, text->data(), text->size());
      lua_setfield(state, -2, "text");
    } else if (const auto* live = QueryBufferTextFor(normalized_path)) {
      lua_buffer_project_interop::PushBufferTextMethods(state, *live);
    }
  }

#endif

  std::vector<std::filesystem::path> DiscoverPluginRoots() const {
    return discovery_interop::DiscoverPluginRoots();
  }

#include "plugin/PluginHostLuaApi.inc"

  void ClearMessages() { messages.clear(); }

};

}
