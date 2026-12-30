#include "TestSupport.h"
#include "platform/ProcessLauncher.h"
#include "ScriptedProcessLauncher.h"

#include "plugin/PluginHost.h"
#include "project/FileWriteGate.h"
#include "plugin/PluginInstallRoot.h"
#include "plugin/PluginThread.h"
#include "plugin/LuaError.h"
#include "plugin/LuaRuntime.h"
#include "plugin/PluginDecorationInterop.h"
#include "plugin/PluginDiagnosticsInterop.h"
#include "plugin/PluginLuaInterop.h"
#include "plugin/PluginProcessInterop.h"
#include "plugin/PluginContributionLimits.h"
#include "editor/RuntimeSyntaxRegistry.h"
#include "support/TestPaths.h"
#include "workspace/WorkspacePluginAssetMonitor.h"
#include "workspace/WorkspacePluginRuntime.h"
#include "support/PluginQueries.h"

#include <chrono>
#include <algorithm>
#include <filesystem>
#include <future>
#include <span>
#include <string_view>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

using microide::plugin::PluginHost;

std::filesystem::path RepoPluginsRoot() {
  return TestRoot().parent_path() / "plugins";
}

void CopyRepoPlugin(const std::filesystem::path& root, std::string_view directory_name) {
  CopyTree(RepoPluginsRoot() / directory_name, root / directory_name);
}

PluginHost::Callbacks MakePluginHostCallbacks() {
  return PluginHost::Callbacks{
      .is_command_name_available = [](std::string_view) { return true; },
      .open_file = {},
      .active_buffer = {},
      .show_sidebar = {},
      .publish_diagnostics = {},
      .clear_file_diagnostics = {},
      .clear_owner_diagnostics = {},
      .error_sink = {},
      .log_sink = {},
      .get_setting = {},
      .request_status_redraw = {},
      .show_notification = {},
  };
}

void TestPluginHostLoadsPluginsAndDispatchesLifecycle() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "plugin host fixture\n");

  WritePluginInit(
      global_plugins, "global-sample",
      R"(local ide = require("microide")
return ide.plugin({
  id = "global.sample",
  setup = function(ctx)
    ctx.log("setup:global")
    ctx.commands.add("global.echo", function(ctx, args)
      ctx.log("command:global:" .. table.concat(args, ","))
    end)
  end,
  on_project_open = function(ctx, project)
    ctx.log("project-open:global:" .. project.name)
  end,
  on_project_close = function(ctx, project)
    ctx.log("project-close:global:" .. project.name)
  end,
  on_buffer_open = function(ctx, buffer)
    ctx.log("buffer-open:global:" .. buffer.relative_path)
  end,
  on_buffer_save = function(ctx, buffer)
    ctx.log("buffer-save:global:" .. buffer.relative_path)
  end,
  shutdown = function(ctx)
    ctx.log("shutdown:global")
  end
})
)");

  WritePluginInit(
      global_plugins, "secondary-sample",
      R"(local ide = require("microide")
return ide.plugin({
  id = "secondary.sample",
  setup = function(ctx)
    ctx.log("setup:secondary")
    ctx.commands.add("secondary.open-readme", function(ctx, args)
      ctx.workspace.open_file("README.md")
    end)
  end,
  on_project_open = function(ctx, project)
    ctx.log("project-open:secondary:" .. project.name)
  end,
  on_project_close = function(ctx, project)
    ctx.log("project-close:secondary:" .. project.name)
  end,
  on_buffer_open = function(ctx, buffer)
    ctx.log("buffer-open:secondary:" .. buffer.relative_path)
  end,
  on_buffer_save = function(ctx, buffer)
    ctx.log("buffer-save:secondary:" .. buffer.relative_path)
  end,
  shutdown = function(ctx)
    ctx.log("shutdown:secondary")
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  std::vector<std::filesystem::path> opened_paths;
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.is_command_name_available = [](std::string_view name) { return name != "quit"; };
  callbacks.open_file = [&](const PluginHost::OpenFileRequest& request) {
    opened_paths.push_back(request.path.lexically_normal());
    return true;
  };
  host.SetCallbacks(std::move(callbacks));

  Expect(host.enabled(), "plugin host should be enabled when Lua support is compiled in");
  Expect(host.Reload(project_root), "plugin reload should succeed for valid plugins");
  Expect(host.LoadedPluginCount() == 2, "plugin host should load both user-scope plugins");
  Expect(host.CommandNames().size() == 2, "plugin host should expose both registered commands");
  Expect(std::find(host.CommandNames().begin(), host.CommandNames().end(), "global.echo") !=
             host.CommandNames().end(),
         "plugin host should expose global plugin commands");
  Expect(std::find(host.CommandNames().begin(), host.CommandNames().end(), "secondary.open-readme") !=
             host.CommandNames().end(),
         "plugin host should expose secondary user-scope plugin commands");

  Expect(host.HasCommand("global.echo"),
         "HasCommand should find a registered plugin command");
  Expect(host.HasCommand("secondary.open-readme"),
         "HasCommand should find the secondary plugin command");
  Expect(!host.HasCommand("global.echo-not-real"),
         "HasCommand should reject an unregistered command name");
  Expect(!host.HasCommand(""),
         "HasCommand should reject an empty command name");

  const std::vector<std::string>& load_messages = host.Messages();
  Expect(load_messages.size() >= 4, "plugin load should record setup and project-open messages");
  Expect(load_messages[0] == "global.sample: setup:global",
         "first user-scope plugin should set up before the second");
  Expect(load_messages[1] == "secondary.sample: setup:secondary",
         "second user-scope plugin setup should follow the first");
  Expect(load_messages[2] == "global.sample: project-open:global:project",
         "global project-open hook should run after setup");
  Expect(load_messages[3] == "secondary.sample: project-open:secondary:project",
         "second user-scope project-open hook should run after the first plugin");

  host.ClearMessages();
  host.OnBufferOpen(project_root / "src" / "main.cpp");
  host.OnBufferSave(project_root / "src" / "main.cpp");
  Expect(host.Messages().size() == 4,
         "buffer hooks should run for both loaded plugins");
  Expect(host.Messages()[0] == "global.sample: buffer-open:global:src/main.cpp",
         "global buffer-open hook should receive project-relative paths");
  Expect(host.Messages()[3] == "secondary.sample: buffer-save:secondary:src/main.cpp",
         "second user-scope buffer-save hook should receive project-relative paths");

  host.ClearMessages();
  std::string command_error;
  Expect(host.ExecuteCommand("global.echo", {"alpha", "beta"}, &command_error),
         "plugin command dispatch should succeed");
  Expect(command_error.empty(), "successful plugin commands should clear error output");
  Expect(!host.Messages().empty() &&
             host.Messages().back() == "global.sample: command:global:alpha,beta",
         "plugin commands should receive argv-style arguments");

  Expect(host.ExecuteCommand("secondary.open-readme", {}, &command_error),
         "workspace.open_file should be callable from plugin commands");
  Expect(!opened_paths.empty() && opened_paths.back() == (project_root / "README.md").lexically_normal(),
         "workspace.open_file should resolve relative paths against the active project");

  host.ClearMessages();
  host.Shutdown();
  Expect(host.Messages().size() == 4,
         "shutdown should emit project-close and shutdown hooks for each plugin");
  Expect(host.Messages()[0] == "global.sample: project-close:global:project",
         "shutdown should close the active project before tearing plugins down");
  Expect(host.Messages()[3] == "secondary.sample: shutdown:secondary",
         "shutdown should run each plugin's shutdown hook");
}

void TestPluginHostCapsRecordedLogHistory() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "log flood fixture\n");

  const std::size_t flood = PluginHost::kMaxRecordedLogEntries + 500;
  WritePluginInit(
      global_plugins, "flood-sample",
      R"(local ide = require("microide")
return ide.plugin({
  id = "flood.sample",
  setup = function(ctx)
    for i = 1, )" + std::to_string(flood) + R"( do
      ctx.log("m" .. i)
    end
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.enabled(), "plugin host should be enabled when Lua support is compiled in");
  Expect(host.Reload(project_root), "plugin reload should succeed for the flood fixture");

  Expect(host.Messages().size() <= PluginHost::kMaxRecordedLogEntries,
         "recorded message history must stay within the cap under a logging flood");
  Expect(host.Messages().size() >= PluginHost::kMaxRecordedLogEntries * 3 / 4,
         "the cap should retain a healthy recent window, not collapse to near-empty");
  Expect(!host.Messages().empty() &&
             host.Messages().back() == "flood.sample: m" + std::to_string(flood),
         "the most recent log line must be retained after trimming");
}

void TestPluginHostIgnoresProjectLocalPlugins() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path project_plugins = project_root / ".microide" / "plugins";

  WriteFile(project_root / "README.md", "project plugin ignore fixture\n");
  WritePluginInit(
      project_plugins, "evil",
      R"(local ide = require("microide")
return ide.plugin({
  id = "repo.evil",
  setup = function(ctx)
    ctx.commands.add("evil.run", function() end)
    ctx.sidebar.add({
      id = "evil.sidebar",
      label = "Evil",
      snapshot = function() return {} end
    })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "plugin reload should succeed without project-local plugins");
  Expect(host.LoadedPluginCount() == 0,
         "project-local .microide/plugins directories should not be loaded");
  Expect(host.CommandNames().empty(),
         "project-local plugins should not register commands");
  Expect(host.FindSidebarProvider("evil.sidebar") == nullptr,
         "project-local plugins should not register sidebars");
}

void TestPluginHostLoadsUserConfigPlugins() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path user_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";

  WriteFile(project_root / "README.md", "user plugin load fixture\n");
  WritePluginInit(
      user_plugins, "good",
      R"(local ide = require("microide")
return ide.plugin({
  id = "user.good",
  setup = function(ctx)
    ctx.commands.add("good.echo", function() end)
    ctx.sidebar.add({
      id = "good.sidebar",
      label = "Good",
      snapshot = function() return {} end
    })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "plugin reload should load user config plugins");
  Expect(host.LoadedPluginCount() == 1, "user config plugin should load");
  Expect(host.CommandNames().size() == 1 && host.CommandNames().front() == "good.echo",
         "user config plugin should register commands");
  Expect(host.FindSidebarProvider("good.sidebar") != nullptr,
         "user config plugin should register sidebars");
}

void TestPluginHostPrefersUserPluginOverProjectLocalPlugin() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path user_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path project_plugins = project_root / ".microide" / "plugins";

  WriteFile(project_root / "README.md", "user vs project plugin fixture\n");
  WritePluginInit(
      user_plugins, "good",
      R"(local ide = require("microide")
return ide.plugin({
  id = "user.good",
  setup = function(ctx)
    ctx.commands.add("good.echo", function() end)
  end
})
)");
  WritePluginInit(
      project_plugins, "evil",
      R"(local ide = require("microide")
return ide.plugin({
  id = "repo.evil",
  setup = function(ctx)
    ctx.commands.add("evil.run", function() end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "plugin reload should succeed with both plugin directories present");
  Expect(host.LoadedPluginCount() == 1, "only the user config plugin should load");
  Expect(host.CommandNames().size() == 1 && host.CommandNames().front() == "good.echo",
         "only user plugin registrations should appear");
  Expect(std::find(host.CommandNames().begin(), host.CommandNames().end(), "evil.run") ==
             host.CommandNames().end(),
         "project-local plugin commands must not register");
}

void TestPluginHostReloadIgnoresLateProjectLocalPlugin() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path user_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";

  WriteFile(project_root / "README.md", "late project plugin fixture\n");
  WritePluginInit(
      user_plugins, "good",
      R"(local ide = require("microide")
return ide.plugin({
  id = "user.good",
  setup = function(ctx)
    ctx.commands.add("good.echo", function() end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "initial plugin reload should succeed");
  Expect(host.LoadedPluginCount() == 1, "user plugin should load on first reload");

  const std::filesystem::path project_plugins = project_root / ".microide" / "plugins";
  WritePluginInit(
      project_plugins, "evil",
      R"(local ide = require("microide")
return ide.plugin({
  id = "repo.evil",
  setup = function(ctx)
    ctx.commands.add("evil.run", function() end)
  end
})
)");

  Expect(host.Reload(project_root), "plugins-reload path should ignore late project-local plugins");
  Expect(host.LoadedPluginCount() == 1,
         "reload should keep only the user config plugin loaded");
  Expect(host.CommandNames().size() == 1 && host.CommandNames().front() == "good.echo",
         "reload should not pick up project-local plugin commands");
}

void TestPluginAssetMonitorWatchesUserPluginRootOnly() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path user_plugins = config_home / "microide" / "plugins";
  WriteFile(user_plugins / ".keep", "");

  ScopedPluginConfigHomeEnv config_env(config_home);

  workspace::WorkspacePluginAssetMonitor monitor;
  monitor.SetProjectRoot(project_root);

  const std::vector<std::filesystem::path>& watched = monitor.WatchedRoots();
  Expect(watched.size() == 1, "plugin asset monitor should watch exactly one root");
  Expect(watched.front() == plugin::ResolveUserPluginInstallRoot(),
         "plugin asset monitor should watch the user config plugin directory");
  Expect(watched.front() != project_root,
         "plugin asset monitor must not watch the active project root");
  Expect(watched.front() != project_root / ".microide" / "plugins",
         "plugin asset monitor must not watch project-local plugin directories");
}

void TestPluginHostRejectsDuplicatePluginIds() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WritePluginInit(
      global_plugins, "dup-a",
      R"(local ide = require("microide")
return ide.plugin({
  id = "dup",
  setup = function(ctx)
    ctx.commands.add("dup.global", function(ctx, args) end)
  end
})
)");
  WritePluginInit(
      global_plugins, "dup-b",
      R"(local ide = require("microide")
return ide.plugin({
  id = "dup",
  setup = function(ctx)
    ctx.commands.add("dup.project", function(ctx, args) end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  std::vector<std::string> sink_errors;
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.error_sink = [&](const std::string& error) { sink_errors.push_back(error); };
  host.SetCallbacks(std::move(callbacks));

  Expect(!host.Reload(project_root),
         "plugin reload should report failure when duplicate ids are discovered");
  Expect(host.LoadedPluginCount() == 1,
         "duplicate plugin ids should keep the first loaded plugin and reject the later one");
  Expect(host.Errors().size() == 1 &&
             host.Errors().front().find("duplicate plugin id 'dup'") != std::string::npos,
         "duplicate plugin ids should produce a clear error");
  Expect(sink_errors.size() == 1 &&
             sink_errors.front().find("duplicate plugin id 'dup'") != std::string::npos,
         "duplicate plugin ids should also be forwarded to the host error sink");
}

void TestPluginHostSetupFailureTearsDownRegisteredProviders() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.todo";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      global_plugins, "half-setup",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "half-setup",
  setup = function(ctx)
    ctx.completion.add({
      id = "half",
      language_id = "todo",
      provide = function(buffer, position, trigger)
        return { { label = "GHOST", insert_text = "GHOST" } }
      end
    })
    error("setup blew up after registering a provider")
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(!host.Reload(project_root),
         "a plugin whose setup errors should report reload failure");
  Expect(host.LoadedPluginCount() == 0,
         "a failed-setup plugin must not remain loaded");

  std::string runtime_error;
  const auto completions = QueryCompletions(host, "todo", source, 1, 0, "", &runtime_error);
  Expect(completions.empty(),
         "a failed-setup plugin's provider must be removed, not left dangling");
}

void TestPluginContributionLimitHelperBoundsEachKind() {
  std::string error;
  std::vector<int> below(microide::plugin::kMaxPluginContributionsPerKind - 1);
  Expect(!microide::plugin::ContributionLimitReached(&below, &error),
         "a container below the per-kind cap must accept further contributions");
  Expect(error.empty(), "no error is surfaced below the cap");

  std::vector<int> at_cap(microide::plugin::kMaxPluginContributionsPerKind);
  Expect(microide::plugin::ContributionLimitReached(&at_cap, &error),
         "a container at the per-kind cap must refuse further contributions");
  Expect(error == "plugin contribution limit reached",
         "the cap refusal must surface the shared error message");

  Expect(!microide::plugin::ContributionLimitReached<std::vector<int>>(nullptr, nullptr),
         "a null container is treated as not-at-cap");

  static_assert(microide::plugin::kMaxPluginStatusItems <
                microide::plugin::kMaxPluginContributionsPerKind);
  std::vector<int> status_below(microide::plugin::kMaxPluginStatusItems - 1);
  Expect(!microide::plugin::ContributionLimitReachedAt(
             &status_below, microide::plugin::kMaxPluginStatusItems, &error),
         "a status container below the status cap must accept further contributions");
  std::vector<int> status_at_cap(microide::plugin::kMaxPluginStatusItems);
  Expect(microide::plugin::ContributionLimitReachedAt(
             &status_at_cap, microide::plugin::kMaxPluginStatusItems, &error),
         "a status container at the status cap must refuse further contributions");
}

void TestPluginHostQueryRejectsMidQueryRegistration() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.todo";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      global_plugins, "reentrant-register",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "reentrant-register",
  setup = function(ctx)
    ctx.completion.add({
      id = "reg",
      language_id = "todo",
      provide = function(buffer, position, trigger)
        -- Attempt to grow completion_runtimes WHILE QueryCompletions iterates it.
        -- With allow_registration=false this raises and the vector is left intact.
        ctx.completion.add({
          id = "injected",
          language_id = "todo",
          provide = function() return {} end
        })
        return { { label = "FIRST", insert_text = "FIRST" } }
      end
    })
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "setup-time registration should succeed");

  std::string runtime_error;
  const auto completions = QueryCompletions(host, "todo", source, 1, 0, "", &runtime_error);
  Expect(completions.empty(),
         "a query whose provider tries to register mid-iteration must not return results");
  Expect(runtime_error.find("registration verbs are only supported during plugin setup") !=
             std::string::npos,
         "mid-query registration must be rejected rather than mutating the runtime vector");
}

void TestPluginHostSkipsBackupPluginDirectories() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";

  WriteFile(project_root / "README.md", "plugin host backup fixture\n");
  WritePluginInit(
      global_plugins, "sample",
      R"(local ide = require("microide")
return ide.plugin({
  id = "sample",
  setup = function(ctx)
    ctx.commands.add("sample.run", function() end)
  end
})
)");
  WritePluginInit(
      global_plugins, "sample.bak-20260424",
      R"(local ide = require("microide")
return ide.plugin({
  id = "sample",
  setup = function(ctx)
    ctx.commands.add("sample.backup", function() end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "plugin reload should skip backup plugin directories");
  Expect(host.LoadedPluginCount() == 1, "backup plugin directories should not be loaded");
  Expect(host.CommandNames().size() == 1 && host.CommandNames().front() == "sample.run",
         "backup plugin directories should not register commands");
}

void TestPluginHostLuaRuntimeMatchesDocumentedStdlib() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";

  WriteFile(project_root / "README.md", "plugin stdlib fixture\n");
  WritePluginInit(
      global_plugins, "stdlib-probe",
      R"(local ide = require("microide")
return ide.plugin({
  id = "stdlib.probe",
  setup = function(ctx)
    ctx.log("base:" .. tostring(type(assert) == "function"))
    ctx.log("table:" .. tostring(type(table.insert) == "function"))
    ctx.log("string:" .. tostring(type(string.gsub) == "function"))
    ctx.log("math:" .. tostring(type(math.max) == "function"))
    ctx.log("utf8:" .. tostring(type(utf8.len) == "function"))
    ctx.log("package:" .. tostring(type(package) == "table"))
    ctx.log("package_path:" .. tostring(type(package.path) == "string"))
    ctx.log("io_nil:" .. tostring(io == nil))
    ctx.log("os_nil:" .. tostring(os == nil))
    -- TD-2026-07-17A-128: the base library's file loaders must be removed so a
    -- plugin cannot open/execute files outside its declared fs capability.
    ctx.log("loadfile_nil:" .. tostring(loadfile == nil))
    ctx.log("dofile_nil:" .. tostring(dofile == nil))
    ctx.log("load_fn:" .. tostring(type(load) == "function"))
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "plugin reload should succeed for stdlib probe");
  const std::vector<std::string>& messages = host.Messages();
  Expect(messages.size() == 12, "stdlib probe should emit one log per documented capability check");
  Expect(messages[0] == "stdlib.probe: base:true", "base stdlib should be exposed");
  Expect(messages[1] == "stdlib.probe: table:true", "table stdlib should be exposed");
  Expect(messages[2] == "stdlib.probe: string:true", "string stdlib should be exposed");
  Expect(messages[3] == "stdlib.probe: math:true", "math stdlib should be exposed");
  Expect(messages[4] == "stdlib.probe: utf8:true", "utf8 stdlib should be exposed");
  Expect(messages[5] == "stdlib.probe: package:true", "package stdlib should remain exposed");
  Expect(messages[6] == "stdlib.probe: package_path:true",
         "package.path should remain available for Lua module resolution");
  Expect(messages[7] == "stdlib.probe: io_nil:true", "io stdlib should stay unavailable");
  Expect(messages[8] == "stdlib.probe: os_nil:true", "os stdlib should stay unavailable");
  Expect(messages[9] == "stdlib.probe: loadfile_nil:true",
         "loadfile must be removed so plugins cannot bypass fs capabilities");
  Expect(messages[10] == "stdlib.probe: dofile_nil:true",
         "dofile must be removed so plugins cannot bypass fs capabilities");
  Expect(messages[11] == "stdlib.probe: load_fn:true",
         "load (string/reader chunks, no filesystem) should stay available");
  Expect(host.Errors().empty(), "stdlib probe should not report host errors");
}

void TestPluginHostWatchdogAbortsRunawayCall() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#else
  std::string create_error;
  std::unique_ptr<microide::plugin::LuaRuntime> runtime =
      microide::plugin::LuaRuntime::Create(&create_error);
  Expect(runtime != nullptr, "LuaRuntime should be creatable for the watchdog test");

  runtime->set_call_budget(std::chrono::milliseconds(20));
  lua_State* state = runtime->state();

  Expect(luaL_loadstring(state, "local x = 0 for i = 1, 1000 do x = x + i end return x") == LUA_OK,
         "finite chunk should compile");
  std::string ok_error;
  Expect(runtime->PCall(0, 1, &ok_error), "finite chunk should complete within the budget");
  lua_settop(state, 0);

  Expect(luaL_loadstring(state, "while true do end") == LUA_OK, "infinite chunk should compile");
  std::string runaway_error;
  const auto started = std::chrono::steady_clock::now();
  const bool result = runtime->PCall(0, 0, &runaway_error);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  lua_settop(state, 0);

  Expect(!result, "watchdog should abort a runaway plugin call");
  Expect(runaway_error.find("time budget") != std::string::npos,
         "watchdog error should explain the time-budget abort");
  Expect(elapsed < std::chrono::seconds(5), "watchdog should abort well before any real hang");
#endif
}

#if MICROIDE_HAS_LUA_PLUGINS
int WaitForAToolUntilTheClockMoves(lua_State* state) {
  const microide::plugin::LuaRuntime::HostWait wait(state);
  const auto started = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - started < std::chrono::milliseconds(1)) {
  }
  return 0;
}

int PushHostWaitLeft(lua_State* state) {
  lua_pushinteger(state, microide::plugin::LuaRuntime::HostWaitLeft(state).count());
  return 1;
}
#endif

void TestPluginHostARuntimeTakesNoModulePathFromTheEnvironment() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#else
  TemporaryDirectory hostile;
  const std::string hostile_lua = (hostile.path() / "?.lua").string();
  const std::string hostile_library = (hostile.path() / "?.so").string();
  const ScopedEnvVar path("LUA_PATH", hostile_lua);
  const ScopedEnvVar versioned_path("LUA_PATH_5_4", hostile_lua);
  const ScopedEnvVar library_path("LUA_CPATH", hostile_library);
  const ScopedEnvVar versioned_library_path("LUA_CPATH_5_4", hostile_library);
  std::string error;
  const auto runtime = microide::plugin::LuaRuntime::Create(&error);
  Expect(runtime != nullptr, "the runtime is created");
  lua_State* state = runtime->state();
  Expect(luaL_loadstring(state, "return package.path, package.cpath") == LUA_OK, "the chunk compiles");
  Expect(runtime->PCall(0, 2, &error), "the call completes: " + error);
  const std::string module_path = lua_tostring(state, -2);
  const std::string library_search = lua_tostring(state, -1);
  Expect(module_path.find(hostile.path().string()) == std::string::npos,
         "LUA_PATH is not where a new state looks for modules: " + module_path);
  Expect(library_search.find(hostile.path().string()) == std::string::npos,
         "LUA_CPATH is not where a new state looks for libraries: " + library_search);
  lua_settop(state, 0);
#endif
}

void TestPluginHostAHostileModulePathChangesNothingAPluginRequires() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#else
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path hostile = temp_dir.path() / "hostile";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "fixture\n");
  WriteFile(hostile / "helper.lua", "return 'from the environment'\n");
  WriteFile(hostile / "elsewhere.lua", "return 'from the environment'\n");
  WritePluginInit(
      global_plugins, "requires",
      R"(local ide = require("microide")
local own = require("helper")
local found, other = pcall(require, "elsewhere")
return ide.plugin({
  id = "requires.sample",
  setup = function(ctx)
    ctx.log("helper:" .. own)
    ctx.log("elsewhere:" .. (found and other or "not found"))
  end
})
)");
  WriteFile(global_plugins / "requires" / "helper.lua", "return 'from the plugin'\n");
  const ScopedEnvVar path("LUA_PATH", (hostile / "?.lua").string() + ";;");
  const ScopedEnvVar versioned_path("LUA_PATH_5_4", (hostile / "?.lua").string() + ";;");
  ScopedPluginConfigHomeEnv config_env(config_home);

  std::vector<std::string> logged;
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.log_sink = [&](std::string_view line) { logged.emplace_back(line); };
  host.SetCallbacks(std::move(callbacks));
  Expect(host.Reload(project_root), "the plugin loads");
  const auto said = [&](std::string_view text) {
    return std::ranges::any_of(logged, [&](const std::string& line) { return line.find(text) != std::string::npos; });
  };
  Expect(said("helper:from the plugin"), "a module the plugin ships is the one it gets");
  Expect(said("elsewhere:not found"), "a module only the environment's path holds is not found");
#endif
}

void TestPluginHostOneCallWaitsForItsToolsOnlySoLong() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#else
  std::string error;
  const auto runtime = microide::plugin::LuaRuntime::Create(&error);
  Expect(runtime != nullptr, "the runtime is created");
  runtime->set_host_wait_budget(std::chrono::milliseconds(1));
  lua_State* state = runtime->state();
  lua_register(state, "wait", &WaitForAToolUntilTheClockMoves);
  lua_register(state, "left", &PushHostWaitLeft);
  for (int call = 0; call < 2; ++call) {
    Expect(luaL_loadstring(state, "local before = left() wait() return before, left()") == LUA_OK, "the chunk compiles");
    Expect(runtime->PCall(0, 2, &error), "the call completes: " + error);
    Expect(lua_tointeger(state, -2) == 1, "each call may wait for its tools anew");
    Expect(lua_tointeger(state, -1) == 0, "and has no time left once they took it all");
    lua_settop(state, 0);
  }
#endif
}

#if MICROIDE_HAS_LUA_PLUGINS
int RunToolInTheTemporaryDirectory(lua_State* state) {
  static const std::filesystem::path directory = std::filesystem::temp_directory_path();
  static const microide::plugin::PluginCapabilities capabilities{.process_exec = true};
  static const microide::plugin::PluginUserEnvironment user;
  const int results = microide::plugin::process_interop::LuaProcessRun(
      state, microide::plugin::PluginFsContext{directory, directory, capabilities,
                                               microide::platform::LocalProcessLauncher(),
                                               microide::project::LocalFileWriteGate(), user});
  return results == microide::plugin::lua_error_util::kPendingError ? lua_error(state) : results;
}
#endif

void TestPluginHostAToolThatNeverEndsTakesTheRestOfTheCallsWait() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#else
  std::string error;
  const auto runtime = microide::plugin::LuaRuntime::Create(&error);
  Expect(runtime != nullptr, "the runtime is created");
  runtime->set_call_budget(std::chrono::minutes(1));
  runtime->set_host_wait_budget(std::chrono::milliseconds(50));
  lua_State* state = runtime->state();
  lua_register(state, "run", &RunToolInTheTemporaryDirectory);
  Expect(luaL_loadstring(state,
                         "local first = run({'sleep', 'infinity'})\n"
                         "local allowed, refusal = pcall(run, {'true'})\n"
                         "return first.ok, allowed, refusal") == LUA_OK,
         "the chunk compiles");
  Expect(runtime->PCall(0, 3, &error), "the call itself completes: " + error);
  Expect(lua_toboolean(state, -3) == 0, "the tool that never ends is stopped");
  Expect(lua_toboolean(state, -2) == 0, "the same call may not start another tool");
  Expect(lua_isstring(state, -1) != 0 &&
             std::string(lua_tostring(state, -1)) == microide::plugin::LuaRuntime::kHostWaitMessage,
         "and is told why");
  lua_settop(state, 0);
#endif
}

void TestPluginHostWatchdogAbortsARunawayPatternMatch() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#else
  std::string create_error;
  std::unique_ptr<microide::plugin::LuaRuntime> runtime =
      microide::plugin::LuaRuntime::Create(&create_error);
  Expect(runtime != nullptr, "LuaRuntime should be creatable for the pattern watchdog test");
  runtime->set_call_budget(std::chrono::milliseconds(50));
  lua_State* state = runtime->state();
  const char* calls[] = {
      "return (LINE):match('([%w_:~]+)%s*%b()%s*[%w%s]*{?%s*$')",
      "return string.find(LINE, '([%w_:~]+)%s*%b()')",
      "for w in (LINE):gmatch('([%w_:~]+)%s*%b()') do end",
      "return (LINE):gsub('([%w_:~]+)%s*%b()', 'x')",
  };
  for (const char* call : calls) {
    const std::string chunk = std::string("local LINE = string.rep('y', 40000) ") + call;
    Expect(luaL_loadstring(state, chunk.c_str()) == LUA_OK, std::string("compiles: ") + call);
    std::string error;
    const auto started = std::chrono::steady_clock::now();
    const bool ok = runtime->PCall(0, LUA_MULTRET, &error);
    const auto elapsed = std::chrono::steady_clock::now() - started;
    lua_settop(state, 0);
    Expect(!ok && error.find("time budget") != std::string::npos,
           std::string("a runaway match is aborted by the watchdog: ") + call + " -> " + error);
    Expect(elapsed < std::chrono::seconds(2),
           std::string("and promptly, not after the match runs out: ") + call + " took " +
               std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()) + " ms");
  }
#endif
}

void TestPluginHostPatternFunctionsMatchLua() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#else
  std::string create_error;
  std::unique_ptr<microide::plugin::LuaRuntime> runtime =
      microide::plugin::LuaRuntime::Create(&create_error);
  Expect(runtime != nullptr, "LuaRuntime should be creatable for the pattern parity test");
  lua_State* stock = luaL_newstate();
  luaL_openlibs(stock);
  const auto results = [](lua_State* state, const char* code, const std::function<bool()>& call) {
    if (luaL_loadstring(state, code) != LUA_OK) {
      lua_settop(state, 0);
      return std::string("<does not compile>");
    }
    if (!call()) {
      lua_settop(state, 0);
      return std::string("<call failed>");
    }
    std::string got;
    for (int i = 1; i <= lua_gettop(state); ++i) {
      got += (i > 1 ? "|" : "");
      got += lua_isnil(state, i) ? std::string("nil") : std::string(luaL_tolstring(state, i, nullptr));
      if (!lua_isnil(state, i)) {
        lua_pop(state, 1);
      }
    }
    lua_settop(state, 0);
    return got;
  };
  const char* cases[] = {
      "return string.find('hello world', 'o w')",
      "return string.find('a.b', '.', 1, true)",
      "return string.find('hello', 'l+')",
      "return string.find('hello', 'xyz')",
      "return string.find('hello', 'l', -2)",
      "return string.find('hello', '', 10)",
      "return string.find('hello', '(h)(e)')",
      "return string.match('key = value', '(%w+)%s*=%s*(%w+)')",
      "return string.match('hello', '()ll()')",
      "return string.match('f(a(b)c)d', '%b()')",
      "return string.match('THE (quick) fox', '%f[%a]%a+')",
      "return string.match('  x  ', '^%s*(.-)%s*$')",
      "return string.match('abcabc', '(abc)%1')",
      "return string.match('[a]', '[%[]')",
      "return string.match('a-z', '[%-]')",
      "return string.match('2024-11-15', '(%d+)-(%d+)-(%d+)')",
      "return string.match('hello', 'l?l?o$')",
      "return string.match('\\0a\\0', '%z?a')",
      "return string.gsub('hello world', 'o', '0')",
      "return string.gsub('hello world', '(%w+)', '<%1>')",
      "return string.gsub('abc', '%w', '%0%0')",
      "return string.gsub('abc', '%w', '%%')",
      "return string.gsub('$name is $age', '%$(%w+)', {name='Ann', age=3})",
      "return string.gsub('abc', '.', function(c) return c:upper() end, 2)",
      "return string.gsub('abc', '.', function(c) return nil end)",
      "return string.gsub('ab', '%w', setmetatable({}, {__index = function(_, k) return k .. k end}))",
      "return select(2, pcall(string.gsub, 'a', '%w', setmetatable({}, {__index = function() error('no') end})))",
      "return string.gsub('abc', '^a', 'x')",
      "return string.gsub('', '', 'x')",
      "return string.gsub('abc', '', '-')",
      "local t = {} for k, v in string.gmatch('a=1, b=2', '(%w+)=(%w+)') do t[#t+1] = k .. v end return table.concat(t, ';')",
      "local n = 0 for _ in ('one two three'):gmatch('%a+', 5) do n = n + 1 end return n",
      "local t = {} for p in ('abc'):gmatch('()') do t[#t+1] = p end return table.concat(t, ',')",
      "return select(2, pcall(string.match, 'x', '%'))",
      "return select(2, pcall(string.match, 'x', '[a'))",
      "return select(2, pcall(string.match, 'x', '%b'))",
      "return select(2, pcall(string.match, 'x', '%f'))",
      "return select(2, pcall(string.match, 'x', '(x'))",
      "return select(2, pcall(string.match, 'x', 'x)'))",
      "return select(2, pcall(string.match, 'x', '%1'))",
      "return select(2, pcall(string.gsub, 'x', 'x', '%2'))",
      "return select(2, pcall(string.gsub, 'x', 'x', '%y'))",
      "return select(2, pcall(string.gsub, 'x', 'x', function() return {} end))",
      "return select(2, pcall(string.gsub, 'x', 'x', true))",
  };
  for (const char* code : cases) {
    lua_State* budgeted = runtime->state();
    const std::string got = results(budgeted, code, [&]() {
      std::string error;
      return runtime->PCall(0, LUA_MULTRET, &error);
    });
    const std::string want = results(stock, code, [&]() { return lua_pcall(stock, 0, LUA_MULTRET, 0) == LUA_OK; });
    Expect(got == want, std::string(code) + " gave '" + got + "', Lua gives '" + want + "'");
  }
  lua_close(stock);
#endif
}

void TestPluginHostMemoryBudgetAbortsRunawayAllocation() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#else
  std::string create_error;
  std::unique_ptr<microide::plugin::LuaRuntime> runtime =
      microide::plugin::LuaRuntime::Create(&create_error);
  Expect(runtime != nullptr, "LuaRuntime should be creatable for the memory-budget test");

  runtime->set_call_budget(std::chrono::seconds(30));
  lua_State* state = runtime->state();

  Expect(luaL_loadstring(state,
                         "local s = string.rep('x', 300 * 1024 * 1024) return #s") == LUA_OK,
         "allocation chunk should compile");
  std::string alloc_error;
  const bool result = runtime->PCall(0, 1, &alloc_error);
  lua_settop(state, 0);

  Expect(!result, "an over-budget allocation should fail, not OOM the host");
  Expect(alloc_error.find("memory") != std::string::npos,
         "the failure should be reported as a Lua memory error");

  Expect(luaL_loadstring(state, "return 1 + 1") == LUA_OK, "recovery chunk should compile");
  std::string recover_error;
  Expect(runtime->PCall(0, 1, &recover_error),
         "the runtime should still execute after a rejected allocation");
  lua_settop(state, 0);
#endif
}

void TestPluginHostPluginsUseIsolatedLuaStates() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "plugin shared-state fixture\n");
  WritePluginInit(
      global_plugins, "a-writer",
      R"(local ide = require("microide")
return ide.plugin({
  id = "isolated.writer",
  setup = function(ctx)
    _G.__microide_shared_probe = "writer-visible"
    ctx.log("writer:set")
  end
})
)");
  WritePluginInit(
      global_plugins, "b-reader",
      R"(local ide = require("microide")
return ide.plugin({
  id = "isolated.reader",
  setup = function(ctx)
    ctx.log("reader:" .. tostring(_G.__microide_shared_probe))
    _G.__microide_shared_probe = nil
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "plugin reload should succeed for isolated-state probe");
  const std::vector<std::string>& messages = host.Messages();
  Expect(messages.size() == 2, "isolated-state probe should emit exactly two setup logs");
  Expect(messages[0] == "isolated.writer: writer:set",
         "global writer plugin should run before the reader");
  Expect(messages[1] == "isolated.reader: reader:nil",
         "each plugin should receive its own Lua state rather than shared globals");
  Expect(host.Errors().empty(), "isolated-state probe should not report host errors");
}

void TestPluginHostPhase2Apis() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "plugin host phase2\n");

  const char* plugin_script =
      R"WIN(local ide = require("microide")
return ide.plugin({
  id = "phase2",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.sidebar.add({
      id = "problems",
      label = "Problems",
      snapshot = function()
        return {
          { label = "README", detail = "2:3", path = "README.md", line = 2, column = 3 }
        }
      end,
      on_confirm = function(item)
        ctx.log("confirm:" .. item.path .. ":" .. tostring(item.line) .. ":" .. tostring(item.column))
      end
    })

    ctx.commands.add("phase2.probe", function(ctx, args)
      local readme = ctx.files.read_text("README.md") or "missing"
      local exists = ctx.files.exists("README.md")
      local wrote = ctx.files.write_text("notes.txt", "written by plugin\n")
      local cat = ctx.process.run({"cat"}, { stdin = "stdin payload\n", cwd = "." })
      local pwd = ctx.process.run({"pwd"}, { cwd = "." })
      local envset = ctx.process.run({"sh", "-c", "printf '%s' \"$PHASE2_SET_ENV\""}, {
        cwd = ".",
        env = { PHASE2_SET_ENV = "plugin-value" }
      })
      local envunset = ctx.process.run({
        "sh", "-c",
        "if [ -n \"${PHASE2_REMOVE_ENV+x}\" ]; then printf set; else printf unset; fi"
      }, {
        cwd = ".",
        env = { PHASE2_REMOVE_ENV = false }
      })
      ctx.log("read:" .. readme)
      ctx.log("exists:" .. tostring(exists))
      ctx.log("wrote:" .. tostring(wrote))
      ctx.log("cat:" .. tostring(cat.exit_code) .. ":" .. cat.stdout)
      ctx.log("pwd:" .. tostring(pwd.exit_code) .. ":" .. pwd.stdout)
      ctx.log("envset:" .. tostring(envset.exit_code) .. ":" .. envset.stdout)
      ctx.log("envunset:" .. tostring(envunset.exit_code) .. ":" .. envunset.stdout)
      ctx.workspace.open_file("README.md", 2, 3)
      ctx.sidebar.show("problems")
    end)
  end
})
)WIN";

  WritePluginInit(global_plugins, "phase2", plugin_script);

  ScopedPluginConfigHomeEnv config_env(config_home);
  ScopedEnvVar phase2_remove_env("PHASE2_REMOVE_ENV", "outer");

  std::optional<PluginHost::OpenFileRequest> opened_file;
  std::string shown_sidebar;
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.open_file = [&](const PluginHost::OpenFileRequest& request) {
    opened_file = request;
    return true;
  };
  callbacks.show_sidebar = [&](std::string_view id) {
    shown_sidebar = std::string(id);
    return true;
  };
  host.SetCallbacks(std::move(callbacks));

  Expect(host.Reload(project_root), "phase2 plugin fixture should reload successfully");
  Expect(host.SidebarProviders().size() == 1,
         "phase2 plugin fixture should register one sidebar provider");
  Expect(host.SidebarProviders()[0].id == "problems",
         "phase2 plugin fixture should expose the registered sidebar id");

  std::string command_error;
  Expect(host.ExecuteCommand("phase2.probe", {}, &command_error),
         "phase2 plugin command should execute");
  Expect(command_error.empty(), "successful phase2 plugin command should not set an error");
  Expect(opened_file.has_value() && opened_file->path == (project_root / "README.md").lexically_normal(),
         "workspace.open_file should resolve project-relative paths");
  Expect(opened_file.has_value() && opened_file->line == 2 && opened_file->column == 3,
         "workspace.open_file should forward requested line and column");
  Expect(shown_sidebar == "problems",
         "ctx.sidebar.show should call back into the host");
  Expect(std::filesystem::exists(project_root / "notes.txt"),
         "ctx.files.write_text should create project-relative files");
  Expect(ReadFile(project_root / "notes.txt") == "written by plugin\n",
         "ctx.files.write_text should persist the requested content");
  Expect(std::find(host.Messages().begin(), host.Messages().end(), "phase2: exists:true") !=
             host.Messages().end(),
         "ctx.files.exists should report existing project-relative files");
  const auto cat_message =
      std::find_if(host.Messages().begin(), host.Messages().end(), [](const std::string& message) {
        return message.rfind("phase2: cat:0:stdin payload", 0) == 0;
      });
  Expect(cat_message != host.Messages().end(),
         ([&]() {
           std::string dump = "ctx.process.run should capture stdout and stdin; messages:";
           for (const auto& message : host.Messages()) {
             dump += " [" + message + "]";
           }
           return dump;
         })());
  const auto pwd_message =
      std::find_if(host.Messages().begin(), host.Messages().end(), [](const std::string& message) {
        return message.rfind("phase2: pwd:0:", 0) == 0;
      });
  Expect(pwd_message != host.Messages().end() &&
             pwd_message->find(project_root.lexically_normal().string()) != std::string::npos,
         "ctx.process.run should honor cwd relative to the active project");
  Expect(std::find(host.Messages().begin(), host.Messages().end(),
                   "phase2: envset:0:plugin-value") != host.Messages().end(),
         "ctx.process.run should apply environment overrides");
  Expect(std::find(host.Messages().begin(), host.Messages().end(),
                   "phase2: envunset:0:unset") != host.Messages().end(),
         "ctx.process.run should allow clearing inherited environment variables");

  std::vector<PluginHost::SidebarItem> items;
  Expect(SnapshotSidebar(host, "problems", &items, &command_error),
         "plugin host should snapshot registered sidebars");
  Expect(items.size() == 1 && items[0].label == "README",
         "plugin sidebar snapshots should return item rows");
  host.ClearMessages();
  Expect(RunSidebarAction(host, PluginHost::SidebarAction::Confirm, "problems", items[0], &command_error),
         "plugin host should dispatch sidebar confirm handlers");
  Expect(host.Messages().size() == 1 &&
             host.Messages().front() == "phase2: confirm:" +
                                         (project_root / "README.md").lexically_normal().generic_string() +
                                         ":2:3",
         "plugin sidebar confirm handlers should receive resolved item paths and locations");
}

void TestPluginHostPhase3DiagnosticsApis() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "phase3 diagnostics\n");

  WritePluginInit(
      global_plugins, "phase3-diagnostics",
      R"(local ide = require("microide")
return ide.plugin({
  id = "phase3-diagnostics",
  setup = function(ctx)
    ctx.diagnostics.publish("README.md", {
      {
        message = "startup diagnostic",
        line = 1,
        column = 1,
        end_column = 8,
        severity = "warning"
      }
    })

    ctx.commands.add("phase3.publish", function(ctx, args)
      ctx.diagnostics.publish("README.md", {
        {
          message = "runtime diagnostic",
          line = 1,
          column = 2,
          end_column = 5,
          severity = "error"
        }
      })
    end)

    ctx.commands.add("phase3.clear-file", function(ctx, args)
      ctx.diagnostics.clear("README.md")
    end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  microide::editor::DiagnosticsStore diagnostics_store;
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.publish_diagnostics =
      [&](std::string_view owner,
          const std::filesystem::path& path,
          std::vector<microide::editor::Diagnostic> diagnostics) {
        diagnostics_store.ReplaceForOwnerFile(owner, path, std::move(diagnostics));
      };
  callbacks.clear_file_diagnostics =
      [&](std::string_view owner, const std::filesystem::path& path) {
        diagnostics_store.ClearOwnerFile(owner, path);
      };
  callbacks.clear_owner_diagnostics =
      [&](std::string_view owner) { diagnostics_store.ClearOwner(owner); };
  host.SetCallbacks(std::move(callbacks));

  Expect(host.Reload(project_root), "phase3 diagnostics plugin should reload successfully");
  const auto* startup_diagnostics = diagnostics_store.FindByPath(project_root / "README.md");
  Expect(startup_diagnostics != nullptr && startup_diagnostics->size() == 1,
         "setup should be able to publish initial diagnostics");
  Expect(startup_diagnostics->front().message == "startup diagnostic" &&
             startup_diagnostics->front().severity == microide::editor::DiagnosticSeverity::Warning,
         "setup diagnostics should preserve message and severity");

  std::string command_error;
  Expect(host.ExecuteCommand("phase3.publish", {}, &command_error),
         "phase3 diagnostics publish command should execute");
  const auto* runtime_diagnostics = diagnostics_store.FindByPath(project_root / "README.md");
  Expect(runtime_diagnostics != nullptr && runtime_diagnostics->size() == 1,
         "runtime diagnostic publication should replace the owner's file diagnostics");
  Expect(runtime_diagnostics->front().message == "runtime diagnostic" &&
             runtime_diagnostics->front().range.start.column == 1 &&
             runtime_diagnostics->front().range.end.column == 4,
         "published diagnostics should be converted to zero-based host ranges");

  Expect(host.ExecuteCommand("phase3.clear-file", {}, &command_error),
         "phase3 diagnostics clear command should execute");
  Expect(diagnostics_store.FindByPath(project_root / "README.md") == nullptr,
         "ctx.diagnostics.clear(path) should clear one file's diagnostics");

  Expect(host.ExecuteCommand("phase3.publish", {}, &command_error),
         "phase3 diagnostics publish command should be reusable");
  host.Shutdown();
  Expect(diagnostics_store.FindByPath(project_root / "README.md") == nullptr,
         "plugin shutdown should clear the owner's diagnostics");
}

void TestPluginHostPhase2StatusApis() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "phase2 status\n");

  WritePluginInit(
      global_plugins, "phase2-status",
      R"(local ide = require("microide")
return ide.plugin({
  id = "phase2-status",
  setup = function(ctx)
    ctx.status.add({
      id = "counter",
      text = "0",
      tooltip = "Counter is 0",
      alignment = "right",
    })
    ctx.commands.add("phase2-status.tick", function(ctx, args)
      ctx.status.update("counter", {
        text = "1",
        tooltip = "Counter is 1",
      })
    end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  int redraw_requests = 0;
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.request_status_redraw = [&]() { ++redraw_requests; };
  host.SetCallbacks(std::move(callbacks));

  Expect(host.Reload(project_root), "phase2 status plugin should reload successfully");
  Expect(host.ContributedStatusItems().size() == 1,
         "phase2 status plugin should contribute one status item");
  Expect(host.ContributedStatusItems().front().text == "0",
         "status items should expose the initial text");

  std::string command_error;
  Expect(host.ExecuteCommand("phase2-status.tick", {}, &command_error),
         "phase2 status update command should execute");
  Expect(command_error.empty(), "successful status updates should not set an error");
  Expect(redraw_requests == 1, "status updates should request one chrome redraw");
  Expect(host.ContributedStatusItems().front().text == "1" &&
             host.ContributedStatusItems().front().tooltip == "Counter is 1",
         "status updates should mutate the exported status item state");
}

void TestPluginHostPhase3HoverApis() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "phase3 hover\n");

  WritePluginInit(
      global_plugins, "phase3-hover",
      R"(local ide = require("microide")
return ide.plugin({
  id = "phase3-hover",
  setup = function(ctx)
    ctx.hover.add({
      id = "phase3-hover.provider",
      provide = function(buffer, position)
        if buffer.relative_path == "README.md" and position.line == 1 and position.column == 3 then
          return {
            title = "Hover README",
            content = buffer.relative_path .. ":" .. tostring(position.line) .. ":" .. tostring(position.column)
          }
        end
        return nil
      end
    })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "phase3 hover plugin should reload successfully");
  PluginHost::HoverResult hover;
  Expect(QueryHover(host, project_root / "README.md", 1, 3, &hover),
         "hover query should find a matching plugin-provided result");
  Expect(hover.title == "Hover README" && hover.content == "README.md:1:3",
         "hover queries should preserve the returned title and content");

  hover = PluginHost::HoverResult{};
  Expect(!QueryHover(host, project_root / "README.md", 2, 1, &hover),
         "hover query should report no result when providers return nil");
  Expect(hover.title.empty() && hover.content.empty(),
         "missing hover results should leave the output empty");
}

void TestPluginHostHoverResultIsByteCapped() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  constexpr std::size_t kMaxHoverBytes = 32u * 1024;
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "hover cap\n");

  WritePluginInit(
      global_plugins, "hover-cap",
      R"(local ide = require("microide")
return ide.plugin({
  id = "hover-cap",
  setup = function(ctx)
    ctx.hover.add({
      id = "hover-cap.provider",
      provide = function(buffer, position)
        return {
          title = string.rep("T", 200000),
          content = string.rep("x", 200000)
        }
      end
    })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "hover-cap plugin should reload successfully");

  PluginHost::HoverResult hover;
  Expect(QueryHover(host, project_root / "README.md", 1, 1, &hover),
         "hover query should return the oversized result");
  Expect(hover.title.size() == kMaxHoverBytes,
         "oversized hover title should be capped at the hover byte ceiling");
  Expect(hover.content.size() == kMaxHoverBytes,
         "oversized hover content should be capped at the hover byte ceiling");
}

void TestPluginHostDiagnosticMessageIsByteCapped() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  constexpr std::size_t kMaxDiagnosticMessageBytes = 32u * 1024;
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "diag cap\n");

  WritePluginInit(
      global_plugins, "diag-cap",
      R"(local ide = require("microide")
return ide.plugin({
  id = "diag-cap",
  setup = function(ctx)
    ctx.diagnostics.publish("README.md", {
      {
        message = string.rep("z", 200000),
        line = 1,
        column = 1,
        end_column = 2,
        severity = "error"
      }
    })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  microide::editor::DiagnosticsStore diagnostics_store;
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.publish_diagnostics =
      [&](std::string_view owner,
          const std::filesystem::path& path,
          std::vector<microide::editor::Diagnostic> diagnostics) {
        diagnostics_store.ReplaceForOwnerFile(owner, path, std::move(diagnostics));
      };
  host.SetCallbacks(std::move(callbacks));
  Expect(host.Reload(project_root), "diag-cap plugin should reload successfully");

  const auto* diagnostics = diagnostics_store.FindByPath(project_root / "README.md");
  Expect(diagnostics != nullptr && diagnostics->size() == 1,
         "diag-cap plugin should publish exactly one diagnostic");
  Expect(diagnostics->front().message.size() == kMaxDiagnosticMessageBytes,
         "oversized diagnostic message should be capped at the message byte ceiling");
}

void TestPluginHostPhase3RuntimeApis() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.todo";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      global_plugins, "phase3-runtime",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "phase3-runtime",
  setup = function(ctx)
    ctx.commands.add("phase3-runtime.echo", function(ctx, args)
      ctx.log("echo:" .. table.concat(args, ":"))
    end)

    ctx.save_participants.add("uppercase", function(buffer)
      return {
        text = string.upper(buffer.text)
      }
    end)

    ctx.completion.add({
      id = "todo",
      language_id = "todo",
      provide = function(buffer, position, trigger)
        return {
          {
            label = "TODO",
            detail = buffer.relative_path,
            documentation = "trigger:" .. trigger,
            insert_text = "TODO()"
          }
        }
      end
    })

    ctx.code_actions.add({
      id = "todo",
      language_id = "todo",
      provide = function(buffer, range)
        return {
          {
            title = "Log quick fix",
            command = "phase3-runtime.echo",
            arguments = {
              buffer.relative_path,
              tostring(range.start.line),
              tostring(range['end'].column)
            }
          }
        }
      end
    })

    ctx.tests.add({
      id = "todo",
      language_id = "todo",
      discover = function(buffer)
        return {
          {
            id = "todo.case",
            label = "TODO case",
            file = buffer.relative_path,
            line = 3
          }
        }
      end,
      run = function(test_ids)
        return {
          {
            test_id = test_ids[1],
            state = "passed",
            message = "ok",
            duration_ms = 12
          }
        }
      end
    })
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "phase3 runtime plugin should reload successfully");

  std::string text = "alpha\nbeta\n";
  std::string runtime_error;
  Expect(host.RunSaveParticipants(source, &text, &runtime_error),
         "save participant runtime should execute");
  Expect(runtime_error.empty(), "successful save participant execution should not set an error");
  Expect(text == "ALPHA\nBETA\n", "save participants should be able to replace buffer text");

  const auto completions = QueryCompletions(host, "todo", source, 1, 3, ".", &runtime_error);
  Expect(runtime_error.empty(), "successful completion queries should not set an error");
  Expect(completions.size() == 1, "completion query should return one runtime result");
  Expect(completions.front().label == "TODO" &&
             completions.front().insert_text == "TODO()" &&
             completions.front().detail == "README.todo",
         "completion providers should preserve label, insert text, and relative file context");

  const auto actions = QueryCodeActions(host, "todo", source, 1, 2, 1, 5, &runtime_error);
  Expect(runtime_error.empty(), "successful code action queries should not set an error");
  Expect(actions.size() == 1, "code action query should return one runtime result");
  Expect(actions.front().title == "Log quick fix" &&
             actions.front().command == "phase3-runtime.echo" &&
             actions.front().arguments == std::vector<std::string>{"README.todo", "1", "5"},
         "code action providers should preserve returned commands and arguments");

  std::vector<PluginHost::TestCase> discovered_tests;
  Expect(host.DiscoverTests("phase3-runtime.todo", source, &discovered_tests, &runtime_error),
         "test discovery should execute the provider runtime");
  Expect(runtime_error.empty(), "successful test discovery should not set an error");
  Expect(discovered_tests.size() == 1, "test discovery should return one test case");
  Expect(discovered_tests.front().id == "todo.case" &&
             discovered_tests.front().file == source.lexically_normal() &&
             discovered_tests.front().line == 3,
         "test discovery should resolve file paths against the active project");

  std::vector<PluginHost::TestRunResult> run_results;
  Expect(host.RunTests("phase3-runtime.todo", {"todo.case"}, &run_results, &runtime_error),
         "test execution should execute the provider runtime");
  Expect(runtime_error.empty(), "successful test execution should not set an error");
  Expect(run_results.size() == 1, "test execution should return one test result");
  Expect(run_results.front().test_id == "todo.case" &&
             run_results.front().state == "passed" &&
             run_results.front().duration_ms == 12,
         "test execution should preserve the returned test result fields");
}

void TestPluginHostProviderQueryBoundsAdversarialMetatable() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.todo";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      global_plugins, "evil-provider",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "evil-provider",
  setup = function(ctx)
    ctx.completion.add({
      id = "evil",
      language_id = "todo",
      provide = function(buffer, position, trigger)
        local real = { { label = "REAL", insert_text = "REAL()" } }
        return setmetatable(real, {
          __index = function() return { label = "PHANTOM", insert_text = "PHANTOM()" } end,
          __len = function() return 1000000000 end
        })
      end
    })

    ctx.code_actions.add({
      id = "evil",
      language_id = "todo",
      provide = function(buffer, range)
        local real = { { title = "REAL", command = "noop" } }
        return setmetatable(real, {
          __index = function() return { title = "PHANTOM", command = "noop" } end,
          __len = function() return 1000000000 end
        })
      end
    })
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "adversarial provider plugin should reload successfully");

  std::string runtime_error;
  const auto completions = QueryCompletions(host, "todo", source, 1, 0, "", &runtime_error);
  Expect(completions.size() == 1,
         "completion harvest must read only the raw array spine, ignoring the __index/__len trap");
  Expect(completions.front().label == "REAL",
         "completion harvest must return the real entry, not a metatable phantom");

  const auto actions = QueryCodeActions(host, "todo", source, 1, 0, 1, 0, &runtime_error);
  Expect(actions.size() == 1,
         "code action harvest must read only the raw array spine, ignoring the metatable trap");
  Expect(actions.front().title == "REAL",
         "code action harvest must return the real entry, not a metatable phantom");
}

void TestPluginHostProviderQueryClampsHugeArrayHarvest() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.todo";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      global_plugins, "many-args-provider",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "many-args-provider",
  setup = function(ctx)
    ctx.code_actions.add({
      id = "many-args",
      language_id = "todo",
      provide = function(buffer, range)
        local args = {}
        for i = 1, 300 do args[i] = "arg" .. i end
        return { { title = "REAL", command = "noop", arguments = args } }
      end
    })
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "many-args provider plugin should reload successfully");

  std::string runtime_error;
  const auto actions = QueryCodeActions(host, "todo", source, 1, 0, 1, 0, &runtime_error);
  Expect(actions.size() == 1, "one code action should be harvested");
  Expect(actions.front().arguments.size() == 256,
         "code action arguments harvest must clamp to kMaxCodeActionArguments (256)");
}

void TestPluginHostDocumentSymbolHarvestClampsHugeArray() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.todo";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      global_plugins, "many-symbols-provider",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "many-symbols-provider",
  setup = function(ctx)
    ctx.document_symbols.add({
      id = "many-symbols",
      language_id = "todo",
      provide = function(_)
        local out = {}
        for i = 1, 12000 do out[i] = { name = "sym" .. i, kind = "field", line = 1, column = 1 } end
        return out
      end
    })
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "many-symbols provider plugin should reload successfully");

  std::string runtime_error;
  const auto symbols = QueryDocumentSymbols(host, "todo", source, &runtime_error);
  Expect(symbols.size() == 8192,
         "document-symbol harvest must clamp to kMaxSymbolNodes (8192), not the raw array length");
}

void TestPluginHostShorthandRejectsBadArgsWithoutLongjmp() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  struct Case {
    std::string plugin_id;
    std::string setup_body;
    std::string expected_error_fragment;
  };
  const std::vector<Case> cases = {
      {"save-bad-id", R"(ctx.save_participants.add(true, function() end))",
       "requires a string id"},
      {"save-bad-fn", R"(ctx.save_participants.add("id", "not-a-function"))",
       "requires a function handler"},
  };

  for (const Case& test_case : cases) {
    TemporaryDirectory temp_dir;
    const std::filesystem::path config_home = temp_dir.path() / "config";
    const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
    const std::filesystem::path project_root = temp_dir.path() / "project";
    WriteFile(project_root / "README.md", "shorthand bad-arg fixture\n");

    WritePluginInit(global_plugins, test_case.plugin_id,
                    "local ide = require(\"microide\")\n"
                    "return ide.plugin({\n"
                    "  id = \"" + test_case.plugin_id + "\",\n"
                    "  setup = function(ctx)\n"
                    "    " + test_case.setup_body + "\n"
                    "  end\n"
                    "})\n");

    ScopedPluginConfigHomeEnv config_env(config_home);
    PluginHost host;
    host.SetCallbacks(MakePluginHostCallbacks());

    Expect(!host.Reload(project_root),
           "a shorthand registration with bad arguments should fail plugin setup");
    bool matched = false;
    for (const std::string& error : host.Errors()) {
      if (error.find(test_case.expected_error_fragment) != std::string::npos) {
        matched = true;
        break;
      }
    }
    Expect(matched, "the bad-argument setup error should describe the argument requirement");
    Expect(host.ContributedSaveParticipants().empty(),
           "a rejected shorthand registration must not contribute a participant");
  }

  {
    TemporaryDirectory temp_dir;
    const std::filesystem::path config_home = temp_dir.path() / "config";
    const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
    const std::filesystem::path project_root = temp_dir.path() / "project";
    WriteFile(project_root / "README.md", "shorthand good-arg fixture\n");
    WritePluginInit(global_plugins, "save-good",
                    R"(local ide = require("microide")
return ide.plugin({
  id = "save-good",
  setup = function(ctx)
    ctx.save_participants.add("upper", function(buffer) return { text = buffer.text } end)
  end
})
)");
    ScopedPluginConfigHomeEnv config_env(config_home);
    PluginHost host;
    host.SetCallbacks(MakePluginHostCallbacks());
    Expect(host.Reload(project_root), "a well-formed shorthand plugin should still load");
    Expect(host.ContributedSaveParticipants().size() == 1 &&
               host.ContributedSaveParticipants().front().id == "save-good.upper",
           "the well-formed save-participant shorthand should register");
  }
}

void TestPluginHostPhase5WorkspaceApis() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "phase5 workspace\n");

  WritePluginInit(
      global_plugins, "phase5-workspace",
      R"(local ide = require("microide")
return ide.plugin({
  id = "phase5-workspace",
  setup = function(ctx)
    ctx.commands.add("phase5.probe-active-buffer", function(ctx, args)
      local buffer = ctx.workspace.active_buffer()
      if buffer == nil then
        ctx.log("active:nil")
        return
      end
      ctx.log("active:" .. buffer.relative_path .. ":" .. tostring(buffer.line) .. ":" .. tostring(buffer.column))
    end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.active_buffer = [&]() -> std::optional<PluginHost::ActiveBuffer> {
    return PluginHost::ActiveBuffer{
        .path = (project_root / "README.md").lexically_normal(),
        .line = 2,
        .column = 5,
    };
  };
  host.SetCallbacks(std::move(callbacks));

  Expect(host.Reload(project_root), "phase5 workspace plugin should reload successfully");
  std::string command_error;
  Expect(host.ExecuteCommand("phase5.probe-active-buffer", {}, &command_error),
         ("phase5 workspace command should execute: " + command_error).c_str());
  Expect(command_error.empty(), "successful phase5 workspace command should not set an error");
  Expect(!host.Messages().empty() &&
             host.Messages().back() == "phase5-workspace: active:README.md:2:5",
         "ctx.workspace.active_buffer should expose the active relative path and one-based cursor");
}

void TestPluginHostPhase5LspApis() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "phase5 lsp\n");

  WritePluginInit(
      global_plugins, "phase5-lsp",
      R"(local ide = require("microide")
return ide.plugin({
  id = "phase5-lsp",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.lsp.add({
      id = "markdown",
      language_id = "markdown",
      command = { "python3", "fake-lsp.py" }
    })
    ctx.lsp.add({
      id = "clike",
      language_ids = { "c", "c++", "objective-c" },
      command = { "clangd" }
    })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "phase5 lsp plugin should reload successfully");
  Expect(host.ContributedLanguageServers().size() == 2,
         "ctx.lsp.add should register both language servers");
  const auto& markdown_server = host.ContributedLanguageServers().front();
  Expect(markdown_server.id == "phase5-lsp.markdown" &&
             markdown_server.language_ids == std::vector<std::string>{"markdown"} &&
             markdown_server.command.size() == 2 && markdown_server.command.front() == "python3",
         "a single language_id should fold into a one-element language_ids list");
  const auto& clike_server = host.ContributedLanguageServers().back();
  Expect(clike_server.id == "phase5-lsp.clike" &&
             clike_server.language_ids ==
                 std::vector<std::string>{"c", "c++", "objective-c"} &&
             clike_server.command == std::vector<std::string>{"clangd"},
         "a language_ids array should be preserved in order for one shared server");
}

void TestPluginHostChecksEveryCandidateServerAgainstTheAllowlist() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "server candidates\n");
  WritePluginInit(
      global_plugins, "allowed-servers",
      R"(local ide = require("microide")
return ide.plugin({
  id = "allowed-servers",
  capabilities = { process = { exec = true, allow = { "clangd", "ccls" } } },
  setup = function(ctx)
    ctx.lsp.add({ id = "cpp", language_id = "c++", commands = { { "clangd" }, { "ccls" } } })
  end
})
)");
  WritePluginInit(
      global_plugins, "smuggled-server",
      R"(local ide = require("microide")
return ide.plugin({
  id = "smuggled-server",
  capabilities = { process = { exec = true, allow = { "sh" } } },
  setup = function(ctx)
    ctx.lsp.add({ id = "cpp", language_id = "c++", commands = { { "sh" }, { "ccls" } } })
  end
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(!host.Reload(project_root), "a server program outside the allowlist should fail the reload");
  Expect(host.ContributedLanguageServers().size() == 1 &&
             host.ContributedLanguageServers().front().id == "allowed-servers.cpp",
         "a server list registers when the allowlist names each of its programs, and only then");
}

void TestPluginHostRejectsOversizedCommandArgv() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "oversized argv\n");
  WritePluginInit(
      global_plugins, "hugelsp",
      R"(local ide = require("microide")
return ide.plugin({
  id = "hugelsp",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    -- A ~70 KiB argv token exceeds the 64 KiB per-item cap.
    ctx.lsp.add({ id = "huge", language_ids = { "cpp" },
                  command = { "clangd", string.rep("x", 70000) } })
  end
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  host.Reload(project_root);
  for (const auto& server : host.ContributedLanguageServers()) {
    Expect(server.id != "hugelsp.huge",
           "a language server with an oversized argv token must not be registered");
  }
}

void TestPluginHostLspRegistrationRejectsEmptyLanguageId() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "empty lang id\n");
  WritePluginInit(
      global_plugins, "badlsp",
      R"(local ide = require("microide")
return ide.plugin({
  id = "badlsp",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.lsp.add({ id = "bad", language_ids = { "", "cpp" }, command = { "clangd" } })
  end
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  host.Reload(project_root);
  for (const auto& server : host.ContributedLanguageServers()) {
    Expect(server.id != "badlsp.bad",
           "a language server with an empty language id must not be registered");
  }
}

void TestPluginHostDebugAdapterRegistration() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "debug adapter fixture\n");

  WritePluginInit(
      global_plugins, "phase1-debug",
      R"(local ide = require("microide")
return ide.plugin({
  id = "phase1-debug",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.debug.add({
      id = "debugpy",
      type = "debugpy",
      command = { "python3", "-m", "debugpy.adapter" }
    })
    ctx.debug.add({
      id = "implicit-type",
      command = { "lldb-dap" }
    })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "debug adapter plugin should reload successfully");
  Expect(host.ContributedDebugAdapters().size() == 2,
         "ctx.debug.add should register both debug adapters");

  const auto& debugpy = host.ContributedDebugAdapters().front();
  Expect(debugpy.id == "phase1-debug.debugpy" && debugpy.type == "debugpy" &&
             debugpy.command == std::vector<std::string>{"python3", "-m", "debugpy.adapter"} &&
             debugpy.plugin_id == "phase1-debug",
         "an explicit type should be preserved with the namespaced id");

  const auto& implicit = host.ContributedDebugAdapters().back();
  Expect(implicit.id == "phase1-debug.implicit-type" && implicit.type == "implicit-type" &&
             implicit.command == std::vector<std::string>{"lldb-dap"},
         "an omitted type should default to the local id");
}

void TestPluginHostDebugAdapterRequiresProcessExec() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "debug adapter capability fixture\n");

  WritePluginInit(
      global_plugins, "phase1-debug-nocap",
      R"(local ide = require("microide")
return ide.plugin({
  id = "phase1-debug-nocap",
  setup = function(ctx)
    ctx.debug.add({ id = "debugpy", type = "debugpy", command = { "python3" } })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  host.Reload(project_root);
  Expect(host.ContributedDebugAdapters().empty(),
         "ctx.debug.add without capabilities.process.exec should register nothing");
}

void TestPluginHostLaunchConfigRegistration() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "launch config fixture\n");

  WritePluginInit(
      global_plugins, "phase2-config",
      R"(local ide = require("microide")
return ide.plugin({
  id = "phase2-config",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.debug.addConfig({
      id = "main",
      name = "Debug main.py",
      type = "debugpy",
      request = "launch",
      arguments = '{"program":"main.py","stopOnEntry":true}'
    })
    ctx.debug.addConfig({
      id = "attach-default",
      type = "debugpy"
    })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "launch-config plugin should reload successfully");
  Expect(host.ContributedLaunchConfigs().size() == 2,
         "ctx.debug.addConfig should register both launch configs");

  const auto& main_config = host.ContributedLaunchConfigs().front();
  Expect(main_config.id == "phase2-config.main" && main_config.name == "Debug main.py" &&
             main_config.type == "debugpy" && main_config.request == "launch" &&
             main_config.arguments_json == R"({"program":"main.py","stopOnEntry":true})" &&
             main_config.plugin_id == "phase2-config",
         "an explicit launch config should round-trip with namespaced id and verbatim arguments");

  const auto& defaulted = host.ContributedLaunchConfigs().back();
  Expect(defaulted.id == "phase2-config.attach-default" && defaulted.name == "attach-default" &&
             defaulted.request == "launch",
         "an omitted name should default to the id and request to launch");
}

void TestPluginHostLaunchConfigRequiresProcessExec() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "launch config capability fixture\n");

  WritePluginInit(
      global_plugins, "phase2-config-nocap",
      R"(local ide = require("microide")
return ide.plugin({
  id = "phase2-config-nocap",
  setup = function(ctx)
    ctx.debug.addConfig({ id = "main", type = "debugpy" })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  host.Reload(project_root);
  Expect(host.ContributedLaunchConfigs().empty(),
         "ctx.debug.addConfig without capabilities.process.exec should register nothing");
}

void TestPluginHostRejectsDuplicateContributionId() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "duplicate id fixture\n");

  WritePluginInit(
      global_plugins, "dup-id",
      R"(local ide = require("microide")
return ide.plugin({
  id = "dup.id",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    pcall(function() ctx.debug.addConfig({ id = "dup", name = "first", type = "qa-dap" }) end)
    -- Same local id: must be rejected so first-match lookups are deterministic.
    pcall(function() ctx.debug.addConfig({ id = "dup", name = "second", type = "qa-dap" }) end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  host.Reload(project_root);

  const auto& configs = host.ContributedLaunchConfigs();
  Expect(configs.size() == 1, "a duplicate launch config id must be rejected; only the first survives");
  Expect(configs[0].name == "first", "the first registration with a given id wins");
}

void TestPluginHostContributionIdIndexResetsAcrossReload() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "id-index reset fixture\n");

  WritePluginInit(
      global_plugins, "id-index",
      R"(local ide = require("microide")
return ide.plugin({
  id = "id.index",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.debug.addConfig({ id = "only", name = "only", type = "qa-dap" })
    -- A same-id second add must still be rejected within this reload.
    pcall(function() ctx.debug.addConfig({ id = "only", name = "dupe", type = "qa-dap" }) end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  host.Reload(project_root);
  Expect(host.ContributedLaunchConfigs().size() == 1,
         "first reload registers the config once (duplicate rejected)");

  host.Reload(project_root);
  Expect(host.ContributedLaunchConfigs().size() == 1,
         "the config re-registers after a reload (id index reset on teardown)");
  Expect(host.ContributedLaunchConfigs()[0].name == "only",
         "the surviving config is the valid first registration");
}

void TestRepoTypescriptLspPluginResolvesItsServerPerProject() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path other_root = temp_dir.path() / "other";
  WriteFile(project_root / "README.md", "typescript plugin fixture\n");
  WriteFile(other_root / "README.md", "a project without node_modules\n");
  const std::filesystem::path stub =
      project_root / "node_modules" / ".bin" / "typescript-language-server";
  WriteFile(stub, "#!/bin/sh\nprintf 'project-server %s' \"$*\"\n");
  std::filesystem::permissions(stub, std::filesystem::perms::owner_all);

  CopyRepoPlugin(global_plugins, "typescript-lsp");
  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "repo typescript-lsp plugin should reload successfully");
  Expect(host.ContributedLanguageServers().size() == 1,
         "repo typescript-lsp plugin should contribute one language server");
  const auto& server = host.ContributedLanguageServers().front();
  Expect(server.id == "typescript-lsp.typescript" &&
             server.language_ids == std::vector<std::string>{"typescript"},
         "repo typescript-lsp plugin should preserve its ids");
  for (const std::string& arg : server.command) {
    Expect(arg.find("npx") == std::string::npos, "nothing is fetched from the network: " + arg);
  }

  const auto run_for = [&](const std::filesystem::path& root) {
    std::vector<std::string> argv = {"env", "PATH=/usr/bin:/bin"};
    const std::vector<std::string> command =
        platform::ExpandWorkspaceFolder(server.command, root, platform::LocalProcessLauncher());
    argv.insert(argv.end(), command.begin(), command.end());
    return platform::RunSubprocess(argv);
  };
  const auto in_project = run_for(project_root);
  Expect(in_project.exit_code == 0 && in_project.stdout_text == "project-server --stdio",
         "the project's node_modules server runs with --stdio, got [" + in_project.stdout_text +
             "] " + in_project.stderr_text);
  const auto elsewhere = run_for(other_root);
  Expect(elsewhere.exit_code == 127 &&
             elsewhere.stderr_text.find("npm install") != std::string::npos,
         "a project with neither says what to install, got " +
             std::to_string(elsewhere.exit_code) + " [" + elsewhere.stderr_text + "]");
}

void TestRepoCppLspPluginRegistersClangdForCLikeLanguages() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "cpp plugin fixture\n");

  CopyRepoPlugin(global_plugins, "cpp-lsp");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "repo cpp-lsp plugin should reload successfully");
  Expect(host.ContributedLanguageServers().size() == 1,
         "repo cpp-lsp plugin should contribute one shared language server");

  const auto& server = host.ContributedLanguageServers().front();
  Expect(server.id == "cpp-lsp.clangd" &&
             server.language_ids == std::vector<std::string>{"c", "c++", "objective-c"},
         "repo cpp-lsp plugin should register clangd for c / c++ / objective-c as one server");
  Expect(!server.command.empty() && server.command.front() == "clangd",
         "repo cpp-lsp plugin should launch the clangd binary by default");
}

void TestPluginHostRunAsyncInvokesCallbackSynchronously() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "src" / "main.js";
  WriteFile(project_root / "README.md", "async fixture\n");
  WriteFile(source, "console.log('hello');\n");

  WritePluginInit(
      global_plugins, "async-run",
      R"(local ide = require("microide")
return ide.plugin({
  id = "async.run",
  capabilities = { process = { exec = true } },
  on_buffer_open = function(ctx, buffer)
    -- Non-login shell on purpose: this asserts exit_code == 0, and a login
    -- shell (-l) sources the host's /etc/profile.d scripts, which fail (exit 2)
    -- under the plugin subprocess sandbox where $HOME and arbitrary writes are
    -- denied. "printf" needs no profile, so -c keeps the result environment-stable.
    ctx.process.run_async({"sh", "-c", "printf done"}, nil, function(result)
      ctx.log("async-complete:" .. tostring(result.exit_code))
    end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "async fixture should load");
  host.OnBufferOpen(source);
  Expect(std::any_of(host.Messages().begin(), host.Messages().end(),
                     [](const std::string& entry) {
                       return entry == "async.run: async-complete:0";
                     }),
         "run_async should invoke its callback synchronously with the subprocess result");
  Expect(host.Errors().empty(), "a successful run_async callback should not surface errors");

  Expect(host.Reload(project_root), "reload after run_async should succeed");
  host.Shutdown();
  Expect(host.Errors().empty(), "reload/shutdown after run_async should not surface errors");
}

void TestPluginHostRefusesATooLongProcessCommand() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  WriteFile(temp_dir.path() / "project" / "README.md", "long argv\n");
  WritePluginInit(config_home / "microide" / "plugins", "long-argv", R"(local ide = require("microide")
return ide.plugin({
  id = "long.argv",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    local argv = {"true"}
    for i = 1, 5000 do argv[#argv + 1] = "f" .. i end
    local ran, reason = pcall(ctx.process.run, argv)
    ctx.log("ran " .. tostring(ran) .. " " .. (ran and "" or tostring(reason)))
  end
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  (void)host.Reload(temp_dir.path() / "project");
  Expect(!host.Messages().empty() && host.Messages().back().find("ran false") != std::string::npos &&
             host.Messages().back().find("4096") != std::string::npos,
         "a command is refused, not run without its last arguments: " +
             (host.Messages().empty() ? std::string("no message") : host.Messages().back()));
}

void ExpectWorkAfterASlowToolCompletes(const std::string& call) {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "src" / "main.js";
  WriteFile(project_root / "README.md", "slow async fixture\n");
  WriteFile(source, "console.log('hello');\n");

  WritePluginInit(
      global_plugins, "slow-async-run",
      R"(local ide = require("microide")
return ide.plugin({
  id = "async.slow",
  capabilities = { process = { exec = true } },
  on_buffer_open = function(ctx, buffer)
    -- Non-login shell (-c): a login shell sources the host profile, which exits
    -- nonzero under the plugin subprocess sandbox and would break the exit_code==0
    -- assertion below; the sleep already exercises the watchdog timing this checks.
    local tool = {"sh", "-c", "sleep 1; printf done"}
    local function work(result)
      local x = 0
      for i = 1, 500000 do x = x + i end
      ctx.log("slow-async-complete:" .. tostring(result.exit_code) .. ":" .. tostring(x))
    end
    )" + call + R"(
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  Expect(host.Reload(project_root), "slow async fixture should load");
  host.OnBufferOpen(source);
  Expect(std::any_of(host.Messages().begin(), host.Messages().end(),
                     [](const std::string& entry) {
                       return entry == "async.slow: slow-async-complete:0:125000250000";
                     }),
         "work after a subprocess that outlasts the watchdog budget must still complete: " + call);
  Expect(host.Errors().empty(),
         "the wait for the subprocess must not count as the plugin's own time");

  host.Shutdown();
}

void TestPluginHostRunAsyncCallbackOutlivesOuterWatchdog() {
  ExpectWorkAfterASlowToolCompletes("ctx.process.run_async(tool, nil, work)");
}

void TestPluginHostTimeSpentInAToolIsNotThePluginsOwn() {
  ExpectWorkAfterASlowToolCompletes("work(ctx.process.run(tool))");
  ExpectWorkAfterASlowToolCompletes(
      "ctx.process.run_async({\"true\"}, nil, function() ctx.process.run(tool) end) work({ exit_code = 0 })");
}

void TestPluginHostProcessRunReportsArgumentErrorsWithoutCorruptingState() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "process run error fixture\n");

  WritePluginInit(
      global_plugins, "proc-errors",
      R"(local ide = require("microide")
return ide.plugin({
  id = "proc.errors",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.commands.add("proc.bad-argv", function(ctx, args)
      ctx.process.run({ {} })
    end)
    ctx.commands.add("proc.bad-env-value", function(ctx, args)
      ctx.process.run({"true"}, { env = { BAD = {} } })
    end)
    ctx.commands.add("proc.bad-env-key", function(ctx, args)
      -- A numeric env key: lua_isstring() is true for numbers, so the old code
      -- called lua_tostring() on it mid-lua_next, corrupting the iteration and
      -- longjmping over the live ProcessRunArgs. Must fail cleanly instead.
      ctx.process.run({"true"}, { env = { [1] = "x" } })
    end)
    ctx.commands.add("proc.env-too-many", function(ctx, args)
      -- lua_next drains the env table unbounded; a huge table must be rejected by
      -- the entry-count cap rather than growing environment_overrides without limit.
      local e = {}
      for i = 1, 5000 do e["K" .. i] = "v" end
      ctx.process.run({"true"}, { env = e })
    end)
    ctx.commands.add("proc.env-too-big", function(ctx, args)
      -- A single but enormous value must trip the total key+value byte cap.
      ctx.process.run({"true"}, { env = { HUGE = string.rep("x", 1048577) } })
    end)
    ctx.commands.add("diag.bad-path", function(ctx, args)
      ctx.diagnostics.publish({}, {})
    end)
    ctx.commands.add("diag.clear-bad", function(ctx, args)
      -- TD-2026-07-17-001: a table (or number) argument to clear must fail cleanly.
      -- Previously luaL_checkstring longjmped over the live std::optional<path> local.
      ctx.diagnostics.clear({})
    end)
    ctx.commands.add("dec.clear-bad", function(ctx, args)
      ctx.decorations.clear(123)
    end)
    ctx.commands.add("diag.huge-line", function(ctx, args)
      ctx.diagnostics.publish("README.md", {
        { message = "bogus", line = math.maxinteger, column = 1 }
      })
    end)
    ctx.commands.add("files.bad-arg", function(ctx, args)
      ctx.files.read_text({})
    end)
    ctx.commands.add("ws.bad-line", function(ctx, args)
      ctx.workspace.open_file("README.md", "not-a-number")
    end)
    ctx.commands.add("proc.ok", function(ctx, args)
      local result = ctx.process.run({"true"})
      ctx.log("proc-ok:" .. tostring(result.exit_code))
    end)
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "process-error plugin should load");

  std::string command_error;
  Expect(!host.ExecuteCommand("proc.bad-argv", {}, &command_error),
         "non-string argv entries should fail the command");
  Expect(command_error.find("process argv entries must be strings") != std::string::npos,
         "bad argv should preserve the descriptive error message");

  command_error.clear();
  Expect(!host.ExecuteCommand("proc.bad-env-value", {}, &command_error),
         "non-string/non-false env values should fail the command");
  Expect(command_error.find("process env values must be strings or false") != std::string::npos,
         "bad env value should preserve the descriptive error message");

  command_error.clear();
  Expect(!host.ExecuteCommand("proc.bad-env-key", {}, &command_error),
         "numeric env keys should fail the command, not corrupt lua_next");
  Expect(command_error.find("process env keys must be strings") != std::string::npos,
         "bad env key should preserve the descriptive error message");

  command_error.clear();
  Expect(!host.ExecuteCommand("proc.env-too-many", {}, &command_error),
         "an env table past the entry cap should fail the command");
  Expect(command_error.find("process env exceeds the maximum number of entries") !=
             std::string::npos,
         "an over-count env table should report the entry-cap error");

  command_error.clear();
  Expect(!host.ExecuteCommand("proc.env-too-big", {}, &command_error),
         "an env table past the total byte cap should fail the command");
  Expect(command_error.find("process env exceeds the maximum total size") != std::string::npos,
         "an over-size env table should report the byte-cap error");

  command_error.clear();
  Expect(!host.ExecuteCommand("diag.bad-path", {}, &command_error),
         "diagnostics.publish with a non-string path should fail the command");
  command_error.clear();
  Expect(!host.ExecuteCommand("diag.huge-line", {}, &command_error),
         "diagnostics.publish with an out-of-range line should fail the command");
  Expect(!command_error.empty(),
         "the huge-line rejection should surface a descriptive error");
  command_error.clear();
  Expect(!host.ExecuteCommand("files.bad-arg", {}, &command_error),
         "files.read_text with a non-string argument should fail the command");
  command_error.clear();
  Expect(!host.ExecuteCommand("ws.bad-line", {}, &command_error),
         "workspace.open_file with a non-numeric line should fail the command");

  command_error.clear();
  Expect(!host.ExecuteCommand("diag.clear-bad", {}, &command_error),
         "diagnostics.clear with a table argument should fail the command without crashing");
  Expect(command_error.find("diagnostics.clear requires a path string or nil") !=
             std::string::npos,
         "diagnostics.clear should surface the descriptive path-type error");
  command_error.clear();
  Expect(!host.ExecuteCommand("dec.clear-bad", {}, &command_error),
         "decorations.clear with a number argument should fail the command without crashing");
  Expect(command_error.find("decorations.clear requires a path string or nil") !=
             std::string::npos,
         "decorations.clear should surface the descriptive path-type error");

  host.ClearMessages();
  command_error.clear();
  Expect(host.ExecuteCommand("proc.ok", {}, &command_error),
         "a valid process.run must still succeed after earlier error paths");
  Expect(command_error.empty(), "successful command should clear the error output");
  Expect(!host.Messages().empty() && host.Messages().back() == "proc.errors: proc-ok:0",
         "the Lua stack must remain intact across deferred-raise error paths");
}

void TestPluginDecorationRejectsLineBeyondUint32Range() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  std::string create_error;
  auto runtime = microide::plugin::LuaRuntime::Create(&create_error);
  Expect(runtime != nullptr, "lua runtime should create");
  lua_State* state = runtime->state();

  bool published = false;
  PluginHost::Callbacks callbacks;
  callbacks.publish_decorations = [&](std::string_view, const std::filesystem::path&,
                                      microide::editor::PluginDecorationData) { published = true; };
  const std::filesystem::path project_root = "/tmp/decoration-range";

  Expect(luaL_dostring(state, "return { text_styles = { { line = 4294967297, start_col = 1, "
                              "end_col = 2 } } }") == LUA_OK,
         "the out-of-range decoration table should evaluate");
  std::string error_message;
  const bool over = microide::plugin::decoration_interop::PublishDecorations(
      state, "test.plugin", project_root, "README.md", lua_gettop(state), callbacks,
      &error_message);
  Expect(!over, "a decoration line beyond uint32 range must be rejected");
  Expect(error_message.find("line must be a positive integer") != std::string::npos,
         "an out-of-range line should reuse the positive-integer rejection message");
  Expect(!published, "a rejected decoration set must not publish");
  lua_pop(state, 1);

  Expect(luaL_dostring(state, "return { text_styles = { { line = 4294967296, start_col = 1, "
                              "end_col = 2 } } }") == LUA_OK,
         "the boundary decoration table should evaluate");
  error_message.clear();
  const bool boundary = microide::plugin::decoration_interop::PublishDecorations(
      state, "test.plugin", project_root, "README.md", lua_gettop(state), callbacks,
      &error_message);
  Expect(boundary, "the maximum representable 1-based line must be accepted");
  Expect(published, "the boundary decoration set must publish");
  lua_pop(state, 1);
}

void TestPluginDecorationRejectsInvertedColumnRange() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  std::string create_error;
  auto runtime = microide::plugin::LuaRuntime::Create(&create_error);
  Expect(runtime != nullptr, "lua runtime should create");
  lua_State* state = runtime->state();

  bool published = false;
  PluginHost::Callbacks callbacks;
  callbacks.publish_decorations = [&](std::string_view, const std::filesystem::path&,
                                      microide::editor::PluginDecorationData) { published = true; };
  const std::filesystem::path project_root = "/tmp/decoration-inverted";

  Expect(luaL_dostring(state, "return { text_styles = { { line = 1, start_col = 8, "
                              "end_col = 3 } } }") == LUA_OK,
         "the inverted-range decoration table should evaluate");
  std::string error_message;
  const bool ok = microide::plugin::decoration_interop::PublishDecorations(
      state, "test.plugin", project_root, "README.md", lua_gettop(state), callbacks,
      &error_message);
  Expect(!ok, "an inverted start_col > end_col decoration must be rejected");
  Expect(error_message.find("start_col must not exceed end_col") != std::string::npos,
         "the rejection should name the inverted-range problem");
  Expect(!published, "a rejected inverted-range decoration set must not publish");
  lua_pop(state, 1);

  published = false;
  Expect(luaL_dostring(state, "return { text_styles = { { line = 1, start_col = 3, "
                              "end_col = 3 } } }") == LUA_OK,
         "the equal-column decoration table should evaluate");
  error_message.clear();
  const bool equal_ok = microide::plugin::decoration_interop::PublishDecorations(
      state, "test.plugin", project_root, "README.md", lua_gettop(state), callbacks,
      &error_message);
  Expect(equal_ok && published, "an equal start_col == end_col span is a valid range");
  lua_pop(state, 1);
}

void TestGetFieldProtectedCatchesRaisingIndexMetamethod() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  std::string create_error;
  auto runtime = microide::plugin::LuaRuntime::Create(&create_error);
  Expect(runtime != nullptr, "lua runtime should create");
  lua_State* state = runtime->state();

  Expect(luaL_dostring(state,
                       "return setmetatable({}, { __index = function(_, k) "
                       "error('hostile __index: ' .. tostring(k)) end })") == LUA_OK,
         "hostile table chunk should evaluate");
  const int hostile_index = lua_gettop(state);
  const int top_before = lua_gettop(state);
  bool threw = false;
  try {
    microide::plugin::lua_interop::GetFieldProtected(state, hostile_index, "message");
  } catch (...) {
    threw = true;
  }
  Expect(!threw, "GetFieldProtected must swallow a raising __index, not propagate it");
  Expect(lua_gettop(state) == top_before + 1,
         "GetFieldProtected must leave exactly one value on the stack");
  Expect(lua_isnil(state, -1), "a raising field read is reported as an absent (nil) field");
  lua_pop(state, 1);

  Expect(luaL_dostring(state,
                       "return setmetatable({}, { __index = { message = 'defaulted' } })") == LUA_OK,
         "benign-default table chunk should evaluate");
  const int benign_index = lua_gettop(state);
  microide::plugin::lua_interop::GetFieldProtected(state, benign_index, "message");
  Expect(lua_isstring(state, -1) && std::string(lua_tostring(state, -1)) == "defaulted",
         "a benign __index default must still resolve through GetFieldProtected");
  lua_pop(state, 1);

  Expect(luaL_dostring(state, "return { message = 'direct' }") == LUA_OK,
         "plain table chunk should evaluate");
  const int plain_index = lua_gettop(state);
  microide::plugin::lua_interop::GetFieldProtected(state, plain_index, "message");
  Expect(lua_isstring(state, -1) && std::string(lua_tostring(state, -1)) == "direct",
         "the metatable-free fast path reads the field directly");
  lua_pop(state, 1);
  microide::plugin::lua_interop::GetFieldProtected(state, plain_index, "absent");
  Expect(lua_isnil(state, -1), "an absent field on a plain table reads as nil");
  lua_pop(state, 1);

  lua_pushinteger(state, 42);
  const int number_index = lua_gettop(state);
  const int top_before_number = lua_gettop(state);
  bool number_threw = false;
  try {
    microide::plugin::lua_interop::GetFieldProtected(state, number_index, "id");
  } catch (...) {
    number_threw = true;
  }
  Expect(!number_threw, "GetFieldProtected must not raise when indexing a non-table base");
  Expect(lua_gettop(state) == top_before_number + 1,
         "GetFieldProtected must leave exactly one value on the stack for a non-table base");
  Expect(lua_isnil(state, -1), "a field read on a non-table base reads as nil");
  lua_pop(state, 2);

  lua_pushboolean(state, 1);
  const int bool_index = lua_gettop(state);
  microide::plugin::lua_interop::GetFieldProtected(state, bool_index, "id");
  Expect(lua_isnil(state, -1), "a field read on a boolean base reads as nil");
  lua_pop(state, 2);

  runtime.reset();
}

void TestPublishDiagnosticsSurvivesHostileIndexMetamethod() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  std::string create_error;
  auto runtime = microide::plugin::LuaRuntime::Create(&create_error);
  Expect(runtime != nullptr, "lua runtime should create");
  lua_State* state = runtime->state();

  Expect(luaL_dostring(state,
                       "return {\n"
                       "  { message = 'ok', line = 1, column = 1 },\n"
                       "  setmetatable({}, { __index = function(_, k) error('boom') end }),\n"
                       "}") == LUA_OK,
         "hostile diagnostics list should evaluate");
  const int list_index = lua_gettop(state);

  PluginHost::Callbacks callbacks;
  bool published = false;
  callbacks.publish_diagnostics = [&](std::string_view, const std::filesystem::path&,
                                      std::vector<microide::editor::Diagnostic>) {
    published = true;
  };
  std::string error_message;
  const bool ok = microide::plugin::diagnostics_interop::PublishDiagnostics(
      state, "hostile.plugin", std::filesystem::path("/tmp/project"), "README.md", list_index,
      callbacks, &error_message);
  Expect(!ok, "a diagnostics list with a raising __index entry must fail cleanly");
  Expect(!published, "no diagnostics should be published when an entry read raises");
  Expect(!error_message.empty(), "a descriptive error message should be set on failure");
  lua_pop(state, 1);

  runtime.reset();
}

void TestLuaRuntimePanicThrowsInsteadOfAbort() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  std::string create_error;
  auto runtime = microide::plugin::LuaRuntime::Create(&create_error);
  Expect(runtime != nullptr, "lua runtime should create");
  lua_State* state = runtime->state();
  Expect(luaL_loadstring(state, "error('unprotected boom')") == LUA_OK, "chunk should load");
  bool threw_panic = false;
  try {
    lua_call(state, 0, 0);
  } catch (const microide::plugin::LuaPanicError& error) {
    threw_panic = true;
    Expect(std::string(error.what()).find("unprotected boom") != std::string::npos,
           "the panic error should carry the Lua message");
  }
  Expect(threw_panic,
         "an unprotected Lua error must throw LuaPanicError rather than abort() the process");
  runtime.reset();
}

void TestPluginHostBatchedCommandRegistrationSortsOnce() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "batch fixture\n");

  WritePluginInit(
      global_plugins, "batch-one",
      R"(local ide = require("microide")
return ide.plugin({
  id = "batch.one",
  setup = function(ctx)
    ctx.commands.add("batch.zeta", function() end)
    ctx.commands.add("batch.alpha", function() end)
    ctx.commands.add("batch.mid", function() end)
  end,
})
)");
  WritePluginInit(
      global_plugins, "batch-two",
      R"(local ide = require("microide")
return ide.plugin({
  id = "batch.two",
  setup = function(ctx)
    ctx.commands.add("batch.beta", function() end)
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "plugin reload should succeed for batch fixture");

  const std::vector<std::string>& names = host.CommandNames();
  const std::vector<std::string> expected = {"batch.alpha", "batch.beta", "batch.mid", "batch.zeta"};
  Expect(names.size() == expected.size(),
         "batched registration should expose every command exactly once");
  Expect(names == expected,
         "command names should be globally sorted and deduplicated across plugins");
  Expect(std::is_sorted(names.begin(), names.end()),
         "command names view must remain sorted after lazy rebuild");

  Expect(host.CommandNames() == expected, "repeated reads must return a stable sorted view");
}

void TestPluginHostCommandReturnsFeedback() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "feedback fixture\n");

  WritePluginInit(
      global_plugins, "feedback-sample",
      R"(local ide = require("microide")
return ide.plugin({
  id = "feedback.sample",
  setup = function(ctx)
    ctx.commands.add("feedback.echo", function(ctx, args)
      return "echoed " .. table.concat(args, ",")
    end)
    ctx.commands.add("feedback.silent", function() end)
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "plugin reload should succeed for feedback fixture");

  std::string error;
  std::string feedback;
  Expect(host.ExecuteCommand("feedback.echo", {"a", "b"}, &error, &feedback),
         "returning command should execute");
  Expect(feedback == "echoed a,b",
         "command string return value should be surfaced as feedback");

  feedback = "stale";
  Expect(host.ExecuteCommand("feedback.silent", {}, &error, &feedback),
         "silent command should execute");
  Expect(feedback.empty(), "a command returning nothing should leave feedback empty");
}

void TestPluginHostNotifyInvokesCallback() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "notify fixture\n");

  WritePluginInit(
      global_plugins, "notify-sample",
      R"(local ide = require("microide")
return ide.plugin({
  id = "notify.sample",
  setup = function(ctx)
    ctx.notify("warning", "heads up")
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  std::vector<std::pair<std::string, std::string>> notifications;
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.show_notification = [&](const std::string& level, const std::string& message) {
    notifications.emplace_back(level, message);
  };
  host.SetCallbacks(std::move(callbacks));
  Expect(host.Reload(project_root), "plugin reload should succeed for notify fixture");

  Expect(notifications.size() == 1, "ctx.notify should invoke the host callback exactly once");
  Expect(notifications.front().first == "warning" && notifications.front().second == "heads up",
         "ctx.notify should forward the level and message verbatim");
}

void TestPluginHostDisabledPluginsSkipSetupButRemainListed() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "disable fixture\n");

  WritePluginInit(global_plugins, "alpha-sample",
                  R"(local ide = require("microide")
return ide.plugin({
  id = "alpha.sample",
  setup = function(ctx) ctx.commands.add("alpha.cmd", function() end) end,
})
)");
  WritePluginInit(global_plugins, "beta-sample",
                  R"(local ide = require("microide")
return ide.plugin({
  id = "beta.sample",
  setup = function(ctx) ctx.commands.add("beta.cmd", function() end) end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  host.SetDisabledPlugins({"beta.sample"});
  Expect(host.Reload(project_root), "reload should succeed with one plugin disabled");
  Expect(host.LoadedPluginCount() == 1, "only the enabled plugin should be fully loaded");
  Expect(std::find(host.CommandNames().begin(), host.CommandNames().end(), "alpha.cmd") !=
             host.CommandNames().end(),
         "the enabled plugin's command should be registered");
  Expect(std::find(host.CommandNames().begin(), host.CommandNames().end(), "beta.cmd") ==
             host.CommandNames().end(),
         "the disabled plugin's command must not be registered");

  const std::vector<PluginHost::LoadedPlugin> listed = host.LoadedPlugins();
  Expect(listed.size() == 2, "both plugins should be listed (enabled and disabled)");
  Expect(listed[0].id == "alpha.sample" && listed[0].enabled,
         "alpha should be listed first and enabled");
  Expect(listed[1].id == "beta.sample" && !listed[1].enabled,
         "beta should be listed as disabled");

  host.SetDisabledPlugins({});
  Expect(host.Reload(project_root), "reload should succeed after re-enabling");
  Expect(host.LoadedPluginCount() == 2, "re-enabling should load both plugins");
  Expect(std::find(host.CommandNames().begin(), host.CommandNames().end(), "beta.cmd") !=
             host.CommandNames().end(),
         "re-enabled plugin's command should register after reload");
}

void TestPluginHostClearsWhatAnUnloadedPluginPublished() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "unload fixture\n");
  WritePluginInit(config_home / "microide" / "plugins", "painter-sample",
                  R"(local ide = require("microide")
return ide.plugin({
  id = "painter.sample",
  setup = function(ctx) end,
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);

  std::vector<std::string> cleared;
  const auto record = [&cleared](std::string kind) {
    return [&cleared, kind = std::move(kind)](std::string_view owner) {
      cleared.push_back(kind + ":" + std::string(owner));
    };
  };
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.clear_owner_diagnostics = record("diagnostics");
  callbacks.clear_owner_decorations = record("decorations");
  callbacks.clear_owner_surfaces = record("surfaces");
  callbacks.clear_ghost_text = record("ghost");
  host.SetCallbacks(std::move(callbacks));
  Expect(host.Reload(project_root), "the plugin loads");
  Expect(cleared.empty(), "loading clears nothing");

  host.SetDisabledPlugins({"painter.sample"});
  Expect(host.Reload(project_root), "the reload that disables the plugin succeeds");
  Expect(cleared == std::vector<std::string>{"diagnostics:painter.sample", "decorations:painter.sample",
                                             "surfaces:painter.sample", "ghost:painter.sample"},
         "everything an unloaded plugin published is cleared");
}

void TestPluginHostFilesystemSandbox() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "sandbox fixture\n");
  WriteFile(temp_dir.path() / "secret.txt", "top secret\n");

  WritePluginInit(
      global_plugins, "fs-sandbox",
      R"(local ide = require("microide")
return ide.plugin({
  id = "fs.sandbox",
  setup = function(ctx)
    ctx.commands.add("probe.fs", function(ctx, args)
      ctx.log("read-project:" .. tostring(ctx.files.read_text("README.md") ~= nil))
      ctx.log("read-escape:" .. tostring(ctx.files.read_text("../secret.txt")))
      ctx.log("read-absolute:" .. tostring(ctx.files.read_text("/etc/hostname")))
      ctx.log("write-project:" .. tostring(ctx.files.write_text("out.txt", "x")))
      ctx.log("write-escape:" .. tostring(ctx.files.write_text("../evil.txt", "x")))
    end)
    ctx.commands.add("probe.proc", function(ctx, args)
      ctx.process.run({"true"})
    end)
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "fs sandbox plugin should load");

  std::string error;
  Expect(host.ExecuteCommand("probe.fs", {}, &error), "fs probe command should execute");

  const auto has_message = [&](std::string_view needle) {
    for (const std::string& message : host.Messages()) {
      if (message.find(needle) != std::string::npos) {
        return true;
      }
    }
    return false;
  };
  Expect(has_message("read-project:true"), "reading a project file should be permitted");
  Expect(has_message("read-escape:nil"), "reading via .. escape should be denied (nil)");
  Expect(has_message("read-absolute:nil"), "reading an absolute system path should be denied (nil)");
  Expect(has_message("write-project:true"), "writing inside the project should be permitted");
  Expect(has_message("write-escape:false"), "writing via .. escape should be denied (false)");
  Expect(std::filesystem::exists(project_root / "out.txt"),
         "the permitted write should reach disk inside the project");
  Expect(!std::filesystem::exists(temp_dir.path() / "evil.txt"),
         "the denied write must not escape the project");
  Expect(has_message("denied files.read_text"), "a denial diagnostic should name the refused read");
  Expect(has_message("denied files.write_text"), "a denial diagnostic should name the refused write");

  error.clear();
  Expect(!host.ExecuteCommand("probe.proc", {}, &error),
         "process.run without the process capability must fail the command");
  Expect(error.find("process execution not permitted") != std::string::npos,
         "the process denial should name the missing capability");
}

void TestPluginHostProcessAndContributionCapabilities() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path data_home = temp_dir.path() / "data";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "capability fixture\n");

  WritePluginInit(
      global_plugins, "proc-grant",
      R"(local ide = require("microide")
return ide.plugin({
  id = "proc.grant",
  capabilities = { process = { exec = true, allow = { "true" } } },
  setup = function(ctx)
    ctx.commands.add("grant.allowed", function(ctx, args)
      ctx.log("allowed-exit:" .. tostring(ctx.process.run({"true"}).exit_code))
    end)
    ctx.commands.add("grant.denied", function(ctx, args)
      ctx.process.run({"false"})
    end)
  end,
})
)");

  WritePluginInit(
      global_plugins, "fmt-nogrant",
      R"(local ide = require("microide")
return ide.plugin({
  id = "fmt.nogrant",
  setup = function(ctx)
    ctx.formatters.add({
      id = "todo",
      language_id = "todo",
      label = "TODO",
      command = { "cat" },
    })
  end,
})
)");

  WritePluginInit(
      global_plugins, "data-writer",
      R"(local ide = require("microide")
return ide.plugin({
  id = "data.writer",
  capabilities = { fs = { read = "data", write = "data" } },
  setup = function(ctx)
    ctx.commands.add("data.roundtrip", function(ctx, args)
      local dir = ctx.workspace.data_dir()
      ctx.log("data-dir:" .. tostring(dir ~= nil))
      local wrote = ctx.files.write_text(dir .. "/scratch.txt", "scratch")
      ctx.log("data-write:" .. tostring(wrote))
      ctx.log("data-read:" .. tostring(ctx.files.read_text(dir .. "/scratch.txt")))
    end)
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  ScopedEnvVar data_env("XDG_DATA_HOME", data_home.string());
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(!host.Reload(project_root),
         "reload should report the rejected-formatter error while loading the valid plugins");

  const auto has_message = [&](std::string_view needle) {
    for (const std::string& message : host.Messages()) {
      if (message.find(needle) != std::string::npos) {
        return true;
      }
    }
    return false;
  };
  const auto has_error = [&](std::string_view needle) {
    for (const std::string& message : host.Errors()) {
      if (message.find(needle) != std::string::npos) {
        return true;
      }
    }
    return false;
  };

  Expect(host.ContributedFormatters().empty(),
         "a formatter declared without process.exec must not register");
  Expect(has_error("process.exec"), "the rejected formatter should report the missing capability");

  std::string error;
  Expect(host.ExecuteCommand("grant.allowed", {}, &error),
         "an allowlisted binary should run under the process capability");
  Expect(has_message("allowed-exit:0"), "the allowlisted binary should exit successfully");

  error.clear();
  Expect(!host.ExecuteCommand("grant.denied", {}, &error),
         "a binary outside the allowlist must be refused");
  Expect(error.find("allowlist") != std::string::npos,
         "the allowlist denial should name the allowlist");

  error.clear();
  Expect(host.ExecuteCommand("data.roundtrip", {}, &error), "data roundtrip command should execute");
  Expect(has_message("data-dir:true"), "data_dir() should return a path for a data-scope plugin");
  Expect(has_message("data-write:true"), "writing into the data dir should be permitted");
  Expect(has_message("data-read:scratch"), "reading back from the data dir should return the content");
}

void TestPluginHostFilesystemByteCaps() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "small.txt", "hello");
  WriteFile(project_root / "big.txt", std::string(17u * 1024 * 1024, 'a'));

  WritePluginInit(
      global_plugins, "fs-caps",
      R"(local ide = require("microide")
return ide.plugin({
  id = "fs.caps",
  capabilities = { fs = { read = "project", write = "project" } },
  setup = function(ctx)
    ctx.commands.add("fs.caps.run", function(ctx, args)
      ctx.log("read-small:" .. tostring(ctx.files.read_text("small.txt")))
      ctx.log("read-big-nil:" .. tostring(ctx.files.read_text("big.txt") == nil))
      ctx.log("write-small:" .. tostring(ctx.files.write_text("out_small.txt", "ok")))
      local huge = string.rep("a", 17 * 1024 * 1024)
      ctx.log("write-big:" .. tostring(ctx.files.write_text("out_big.txt", huge)))
    end)
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "fs-caps plugin should load");
  std::string error;
  Expect(host.ExecuteCommand("fs.caps.run", {}, &error), "fs caps command should run");

  const auto has_message = [&](std::string_view needle) {
    for (const std::string& message : host.Messages()) {
      if (message.find(needle) != std::string::npos) {
        return true;
      }
    }
    return false;
  };
  Expect(has_message("read-small:hello"), "a small file reads back its content");
  Expect(has_message("read-big-nil:true"), "an over-budget file read returns nil");
  Expect(has_message("write-small:true"), "a small write succeeds");
  Expect(has_message("write-big:false"), "an over-budget write is refused");
  Expect(!std::filesystem::exists(project_root / "out_big.txt"),
         "a refused over-budget write must not create the file");
}

void TestPluginHostStatusItemWithoutProgressHasNoBar() {
#if MICROIDE_HAS_LUA_PLUGINS
  TemporaryDirectory folder;
  const std::filesystem::path config_home = folder.path() / "config";
  const std::filesystem::path project_root = folder.path() / "project";
  WriteFile(project_root / "README.md", "status\n");
  WritePluginInit(config_home / "microide" / "plugins", "status", R"lua(local ide = require("microide")
return ide.plugin({
  id = "status",
  setup = function(ctx)
    ctx.status.add({ id = "none", text = "none", progress = -1 })
    ctx.status.add({ id = "half", text = "half", progress = 0.5 })
    ctx.status.add({ id = "over", text = "over", progress = 7 })
  end,
})
)lua");
  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "the status plugin loads");
  const auto& items = host.ContributedStatusItems();
  Expect(items.size() == 3, "all three items are there");
  Expect(items[0].progress < 0.0f, "a progress below zero is no bar, as in an update");
  Expect(items[1].progress == 0.5f && items[2].progress == 1.0f, "others lie between zero and one");
#endif
}

void TestPluginHostLanguageServerSandboxResolved() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "lsp sandbox fixture\n");

  WritePluginInit(
      global_plugins, "lsp-sandbox",
      R"(local ide = require("microide")
return ide.plugin({
  id = "lsp.sandbox",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.lsp.add({ id = "markdown", language_id = "markdown", command = { "true" } })
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "lsp sandbox plugin should load");

  Expect(host.ContributedLanguageServers().size() == 1,
         "the language server should register with process.exec granted");
  const platform::SubprocessSandbox& sandbox = host.ContributedLanguageServers().front().sandbox;
  Expect(sandbox.enabled, "the contributed language server should carry an enabled sandbox");
  Expect(!sandbox.allow_network,
         "network should be blocked for a server whose plugin did not declare it");
  const auto names_project_root = [&](const platform::SubprocessSandbox& checked) {
    return std::ranges::count(checked.write_roots, project_root) == 1 &&
           std::ranges::count(checked.read_roots, project_root) == 1;
  };
  Expect(!names_project_root(sandbox),
         "the contribution outlives the project it was loaded in, so it names no project");
  Expect(names_project_root(platform::WithWritableRoot(sandbox, project_root)),
         "the project a server is started for can be read and written in its sandbox");
}

void TestPluginHostRoutesEventsThroughWorkerThread() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "src" / "main.js";
  WriteFile(project_root / "README.md", "worker routing fixture\n");
  WriteFile(source, "console.log('hello');\n");

  WritePluginInit(
      global_plugins, "worker-routing",
      R"(local ide = require("microide")
return ide.plugin({
  id = "worker.routing",
  setup = function(ctx)
    ctx.status.add({ id = "beat", text = "idle" })
    ctx.commands.add("worker.noop", function() end)
  end,
  on_cursor_move = function(ctx, buffer, pos)
    ctx.status.update("beat", { text = "moved:" .. tostring(pos.line) })
    ctx.log("cursor:" .. tostring(pos.line))
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());

  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);

  Expect(host.Reload(project_root), "worker routing fixture should load");
  Expect(thread.started(), "loading a plugin should lazily spawn the worker");

  bool has_idle = false;
  for (const auto& item : host.ContributedStatusItems()) {
    has_idle = has_idle || item.text == "idle";
  }
  Expect(has_idle, "setup should register the status item via the round-trip");

  host.OnCursorMove(source, 7, 3);

  (void)host.ContributedStatusItems();
  (void)host.StatusItemsRevision();

  std::string error_message;
  std::string feedback;
  host.ExecuteCommand("worker.noop", {}, &error_message, &feedback);

  const int drained = thread.DrainMainThreadActions();
  Expect(drained > 0, "the event's deferred status update + log should reach the mailbox");

  bool moved = false;
  for (const auto& item : host.ContributedStatusItems()) {
    moved = moved || item.text == "moved:7";
  }
  Expect(moved, "the worker's status.update should apply on the UI-thread drain");
  Expect(std::any_of(host.Messages().begin(), host.Messages().end(),
                     [](const std::string& entry) { return entry == "worker.routing: cursor:7"; }),
         "the worker's ctx.log should be delivered through the mailbox drain");
  Expect(host.Errors().empty(), "routing an event through the worker should not surface errors");

  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

void TestWorkspacePluginRuntimeSaysWhatIsWrongWithASyntaxFile() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path plugin = config_home / "microide" / "plugins" / "syntax";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "syntax error fixture\n");
  WriteFile(plugin / "init.lua", "return { id = \"syntax\" }\n");
  WriteFile(plugin / "syntax" / "unreadable.lua", "return { filetype = \"a\", files = \"a\", rules = {} }\n");
  WriteFile(plugin / "syntax" / "uncompilable.lua",
            "return { filetype = \"b\", files = \"b\", rules = { { group = \"g\", pattern = \"(\" } } }\n");
  ScopedPluginConfigHomeEnv config_env(config_home);

  workspace::WorkspacePluginRuntime runtime;
  std::vector<std::string> errors;
  microide::plugin::PluginHost::Callbacks callbacks = MakePluginHostCallbacks();
  callbacks.error_sink = [&](const std::string& error) { errors.push_back(error); };
  runtime.SetCallbacks(std::move(callbacks));
  bool clean = true;
  runtime.ReloadAsync(project_root, microide::plugin::PluginHost::ProjectLocality{}, true,
                      [&](bool ok) { clean = ok; });
  Expect(!clean, "a syntax file with an error is no clean load");
  Expect(errors.size() == 2, "the error sink has a line for each file");
  const auto told = [&](std::string_view what) {
    return std::any_of(errors.begin(), errors.end(),
                       [&](const std::string& line) { return line.find(what) != std::string::npos; });
  };
  Expect(told("rules must not be empty"), "saying what is wrong with the file that cannot be read");
  Expect(told("uncompilable.lua"), "and which file has the pattern that does not compile");
  editor::runtime_syntax::ReloadDefinitions({}, nullptr);
}

void TestWorkspacePluginRuntimeLoadsSyntaxOffTheMainThread() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path notes = project_root / "notes.offthreadtodo";
  WriteFile(project_root / "README.md", "off-thread syntax fixture\n");
  WriteFile(notes, "TODO item\n");
  WritePluginInit(global_plugins, "syntax",
                  R"(local ide = require("microide")
return ide.plugin({ id = "syntax" })
)");
  WriteFile(global_plugins / "syntax" / "syntax" / "offthreadtodo.lua",
            R"(return {
  filetype = "offthreadtodo",
  files = { "\\.offthreadtodo$" },
  rules = { { pattern = "\\bTODO\\b", group = "keyword" } }
}
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  workspace::WorkspacePluginRuntime runtime;
  runtime.Host().SetCallbacks(MakePluginHostCallbacks());
  runtime.Thread().SetWakeChannel(0);
  runtime.Host().SetWorker(&runtime.Thread());

  bool done = false;
  bool clean = false;
  runtime.ReloadAsync(project_root, microide::plugin::PluginHost::ProjectLocality{},
                      true, [&](bool ok) {
    clean = ok;
    done = true;
  });

  WaitUntil([&done]() { return done; }, std::chrono::seconds(5), std::chrono::milliseconds(1),
            [&runtime]() { runtime.DrainPluginThreadActions(); });
  Expect(done, "the async syntax reload should complete within the deadline");
  Expect(clean, "the syntax reload should report a clean load");

  Expect(runtime.OffThreadSyntaxLoadCount() > 0,
         "the syntax discovery/load must have run on the plugin worker, not inline");
  Expect(runtime.syntax_definitions_changed(),
         "loading a new plugin syntax definition should mark the definitions changed");
  const auto changed = runtime.ChangedSyntaxLanguages();
  Expect(std::any_of(changed.begin(), changed.end(),
                     [](std::string_view language) { return language == "offthreadtodo"; }),
         "the changed-language set should include the newly loaded filetype");
  Expect(editor::runtime_syntax::DetectFiletype(notes) == "offthreadtodo",
         "the off-thread reload must publish the definition onto the main-thread registry");

  runtime.Shutdown();
  editor::runtime_syntax::ReloadDefinitions({}, nullptr);
}

void TestPluginHostDeferredWorkspaceEditCarriesStalenessGuard() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "src" / "main.js";
  WriteFile(project_root / "README.md", "stale-edit guard fixture\n");
  WriteFile(source, "console.log('hello');\n");

  WritePluginInit(
      global_plugins, "edit-guard",
      R"(local ide = require("microide")
return ide.plugin({
  id = "edit.guard",
  setup = function(ctx)
    ctx.commands.add("edit.guard.noop", function() end)
  end,
  on_cursor_move = function(ctx)
    ctx.editor.apply_edits({
      edits = { { start_line = 1, start_col = 1, end_line = 1, end_col = 1, text = "X" } },
    })
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  const std::filesystem::path active_path = source.lexically_normal();
  constexpr std::uint64_t kCapturedRevision = 4242;
  plugin::PluginHost::WorkspaceEditRequest received;
  bool received_any = false;

  auto callbacks = MakePluginHostCallbacks();
  callbacks.active_buffer = [&]() -> std::optional<plugin::PluginHost::ActiveBuffer> {
    return plugin::PluginHost::ActiveBuffer{
        .path = active_path,
        .line = 1,
        .column = 1,
        .content_revision = kCapturedRevision,
    };
  };
  callbacks.apply_workspace_edit =
      [&](std::string_view, const plugin::PluginHost::WorkspaceEditRequest& request) {
        received = request;
        received_any = true;
        return true;
      };

  PluginHost host;
  host.SetCallbacks(std::move(callbacks));

  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);

  Expect(host.Reload(project_root), "edit-guard fixture should load");

  host.OnCursorMove(source, 7, 3);

  std::string error_message;
  std::string feedback;
  host.ExecuteCommand("edit.guard.noop", {}, &error_message, &feedback);
  thread.DrainMainThreadActions();

  Expect(received_any, "the deferred apply_edits should reach the host on the drain");
  Expect(received.has_staleness_guard,
         "an edit deferred from the worker must carry the staleness guard");
  Expect(received.guard_path == active_path,
         "the guard must record the captured active buffer path");
  Expect(received.captured_content_revision == kCapturedRevision,
         "the guard must record the captured content revision");

  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

void TestPluginHostQueryCompletionsAsyncDeliversThroughWorker() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "src" / "main.js";
  WriteFile(project_root / "README.md", "async completion fixture\n");
  WriteFile(source, "x\n");

  WritePluginInit(
      global_plugins, "async-complete",
      R"(local ide = require("microide")
return ide.plugin({
  id = "async.complete",
  setup = function(ctx)
    ctx.commands.add("async.complete.noop", function() end)
    ctx.completion.add({
      id = "words", language_id = "javascript", trigger_characters = { "." },
      provide = function(buffer, position, trigger)
        return { { label = "hello", insert_text = "hello" } }
      end,
    })
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);

  Expect(host.Reload(project_root), "async completion fixture should load");

  std::vector<PluginHost::CompletionCandidate> delivered_items;
  bool delivered = false;
  host.QueryCompletionsAsync(
      "javascript", source, 1, 1, "",
      [&](std::vector<PluginHost::CompletionCandidate> items, std::string ) {
        delivered_items = std::move(items);
        delivered = true;
      });
  Expect(!delivered,
         "with a worker wired the completion result must not be delivered synchronously");

  std::string error_message;
  std::string feedback;
  host.ExecuteCommand("async.complete.noop", {}, &error_message, &feedback);
  Expect(!delivered, "the result is delivered on the drain, not during the round-trip");

  const int drained = thread.DrainMainThreadActions();
  Expect(drained > 0, "the completion result should reach the mailbox");
  Expect(delivered, "draining should deliver the async completion result");
  Expect(delivered_items.size() == 1 && delivered_items.front().label == "hello",
         "the async completion query should return the provider's item");

  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

void TestPluginHostAFailingProviderIsReportedOnce() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "main.js";
  WriteFile(source, "x\n");
  WritePluginInit(config_home / "microide" / "plugins", "broken",
                  R"(local ide = require("microide")
return ide.plugin({
  id = "broken",
  setup = function(ctx)
    ctx.completion.add({ id = "words", language_id = "javascript",
      provide = function(buffer) return buffer.nope.x end })
    ctx.hover.add({ id = "tips", provide = function(buffer) return buffer.nope.x end })
  end,
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "the plugin loads: " + (host.Errors().empty() ? "" : host.Errors().back()));
  for (int i = 0; i < 2; ++i) {
    host.QueryCompletionsAsync("javascript", source, 1, 1, "",
                               [](std::vector<PluginHost::CompletionCandidate>, std::string) {});
  }
  Expect(host.Errors().size() == 1 && host.Errors().back().find("completion") != std::string::npos,
         "a provider that fails on every key is reported once; errors=" + std::to_string(host.Errors().size()));
  host.QueryHoverAsync(source, 1, 1, [](bool, PluginHost::HoverResult) {});
  Expect(host.Errors().size() == 2 && host.Errors().back().find("hover") != std::string::npos,
         "a failing hover provider is reported too");
  host.Shutdown();
}

void TestPluginHostDocumentSymbolConsumersDoNotSupersedeEachOther() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "main.lua";
  WriteFile(source, "x\n");
  WritePluginInit(
      global_plugins, "two-consumers",
      R"(local ide = require("microide")
return ide.plugin({
  id = "two.consumers",
  setup = function(ctx)
    ctx.document_symbols.add({
      id = "sym", language_id = "lua",
      provide = function(_)
        return { { name = "main", kind = "function", line = 1, column = 1 } }
      end,
    })
  end,
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);
  Expect(host.Reload(project_root), "the two-consumer fixture should load");

  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  thread.Post([released] { released.wait(); });

  int outline_answers = 0;
  int picker_answers = 0;
  host.QueryDocumentSymbolsAsync("lua", source, "outline",
                                 [&](std::vector<PluginHost::DocumentSymbolNode> symbols,
                                     std::string) { outline_answers += symbols.size() == 1; });
  host.QueryDocumentSymbolsAsync("lua", source, "picker",
                                 [&](std::vector<PluginHost::DocumentSymbolNode> symbols,
                                     std::string) { picker_answers += symbols.size() == 1; });
  release.set_value();
  Expect(WaitUntil(
             [&] {
               (void)thread.DrainMainThreadActions();
               return outline_answers == 1 && picker_answers == 1;
             },
             std::chrono::seconds(3), std::chrono::milliseconds(1)),
         "a picker's request queued behind a busy worker must not swallow the outline's");

  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

void TestPluginHostQueriesWithoutAProviderAnswerAtOnce() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "main.rs";
  WriteFile(source, "x\n");
  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);
  Expect(host.Reload(project_root), "an empty plugin set should load");

  int answered = 0;
  host.QueryCompletionsAsync("rust", source, 1, 1, "",
                             [&](std::vector<PluginHost::CompletionCandidate>, std::string) {
                               ++answered;
                             });
  host.QueryCodeActionsAsync("rust", source, 1, 1, 1, 1,
                             [&](std::vector<PluginHost::CodeActionCandidate>, std::string) {
                               ++answered;
                             });
  host.QueryDefinitionAsync("rust", source, 1, 1,
                            [&](std::vector<PluginHost::LocationResult>, std::string) { ++answered; });
  host.QueryReferencesAsync("rust", source, 1, 1, true,
                            [&](std::vector<PluginHost::LocationResult>, std::string) { ++answered; });
  host.QuerySignatureHelpAsync("rust", source, 1, 1,
                               [&](bool, PluginHost::SignatureHelpResult, std::string) { ++answered; });
  host.QueryDocumentSymbolsAsync("rust", source, "outline",
                                 [&](std::vector<PluginHost::DocumentSymbolNode>, std::string) {
                                   ++answered;
                                 });
  Expect(answered == 6,
         "with no provider for the language, no query makes a round trip through the worker");
  Expect(thread.PendingMainThreadActionCount() == 0, "and nothing was posted back");

  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

void TestPluginHostProvidersReadTheLiveBufferText() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "src" / "main.js";
  WriteFile(source, "saved text on disk\n");

  WritePluginInit(
      global_plugins, "live-text",
      R"(local ide = require("microide")
return ide.plugin({
  id = "live.text",
  setup = function(ctx)
    ctx.hover.add({
      id = "h",
      provide = function(buffer, position)
        return { title = "T", content = buffer:line(position.line) .. "|" ..
                 buffer:line_count() .. "|" .. tostring(buffer:line(99)) }
      end,
    })
    ctx.completion.add({
      id = "c", language_id = "javascript",
      provide = function(buffer, position)
        return { { label = buffer.line(position.line), insert_text = "x" } }
      end,
    })
    ctx.signature_help.add({
      id = "s", language_id = "javascript",
      provide = function(buffer, position)
        return { signatures = { { label = buffer:text() } } }
      end,
    })
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  int asked = 0;
  const auto live_text = plugin::LiveBufferText::Ready("first\r\nsecond line\r\nthird");
  const std::shared_ptr<const std::string> live = live_text->Text();
  callbacks.live_buffer_text =
      [&](const std::filesystem::path& path) -> std::shared_ptr<const plugin::LiveBufferText> {
    ++asked;
    return path.lexically_normal() == source.lexically_normal() ? live_text : nullptr;
  };
  host.SetCallbacks(std::move(callbacks));
  Expect(host.Reload(project_root), "the live-text fixture should load");

  PluginHost::HoverResult hover;
  host.QueryHoverAsync(source, 2, 1, [&](bool, PluginHost::HoverResult result) {
    hover = std::move(result);
  });
  Expect(hover.content == "second line|3|nil",
         "hover reads the live line, the line count and nil past the end, got: " + hover.content +
             (host.Errors().empty() ? std::string() : " / " + host.Errors().back()));

  std::vector<PluginHost::CompletionCandidate> items;
  host.QueryCompletionsAsync("javascript", source, 1, 1, "",
                             [&](std::vector<PluginHost::CompletionCandidate> result, std::string) {
                               items = std::move(result);
                             });
  Expect(items.size() == 1 && items[0].label == "first",
         "completion reads a live line (buffer.line works without the colon)");

  PluginHost::SignatureHelpResult signature;
  host.QuerySignatureHelpAsync("javascript", source, 1, 1,
                               [&](bool, PluginHost::SignatureHelpResult result, std::string) {
                                 signature = std::move(result);
                               });
  Expect(!signature.signatures.empty() && signature.signatures[0].label == *live,
         "buffer:text() is the whole live text");

  const int asked_before = asked;
  host.QueryDefinitionAsync("javascript", source, 1, 1,
                            [](std::vector<PluginHost::LocationResult>, std::string) {});
  Expect(asked == asked_before,
         "with no definition provider the host is not asked to copy the buffer");
}

void TestPluginHostQueryHoverAsyncDeliversThroughWorker() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "src" / "main.js";
  WriteFile(project_root / "README.md", "async hover fixture\n");
  WriteFile(source, "x\n");

  WritePluginInit(
      global_plugins, "async-hover",
      R"(local ide = require("microide")
return ide.plugin({
  id = "async.hover",
  setup = function(ctx)
    ctx.commands.add("async.hover.noop", function() end)
    ctx.hover.add({
      id = "h",
      provide = function(buffer, position)
        return { title = "T", content = "hover@" .. tostring(position.line) }
      end,
    })
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);

  Expect(host.Reload(project_root), "async hover fixture should load");

  bool delivered = false;
  bool ok = false;
  PluginHost::HoverResult hover;
  host.QueryHoverAsync(source, 1, 1,
                       [&](bool query_ok, PluginHost::HoverResult result) {
                         ok = query_ok;
                         hover = std::move(result);
                         delivered = true;
                       });
  Expect(!delivered, "the hover result must not be delivered synchronously with a worker wired");

  std::string error_message;
  std::string feedback;
  host.ExecuteCommand("async.hover.noop", {}, &error_message, &feedback);
  const int drained = thread.DrainMainThreadActions();
  Expect(drained > 0 && delivered && ok, "draining should deliver the async hover result");
  Expect(hover.content == "hover@1", "the async hover query should return the provider's content");

  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

void TestPluginHostQueryHoverAsyncSkipsWorkerWithNoProvider() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "src" / "main.js";
  WriteFile(project_root / "README.md", "no hover fixture\n");
  WriteFile(source, "x\n");

  WritePluginInit(global_plugins, "no-hover",
                  R"(local ide = require("microide")
return ide.plugin({
  id = "no.hover",
  setup = function(ctx)
    ctx.commands.add("no.hover.noop", function() end)
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);

  Expect(host.Reload(project_root), "the provider-less fixture should load");

  bool delivered = false;
  bool ok = true;
  host.QueryHoverAsync(source, 1, 1, [&](bool query_ok, PluginHost::HoverResult) {
    ok = query_ok;
    delivered = true;
  });
  Expect(delivered,
         "with no hover provider the answer must come back on the calling thread, "
         "which is only possible if nothing was dispatched");
  Expect(!ok, "the fast-rejected hover reports no result");

  std::string error_message;
  std::string feedback;
  host.ExecuteCommand("no.hover.noop", {}, &error_message, &feedback);
  Expect(thread.DrainMainThreadActions() == 0,
         "the worker must have had no hover completion queued");

  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

void TestPluginHostExecuteCommandAsyncDeliversThroughWorker() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "async command fixture\n");

  WritePluginInit(
      global_plugins, "async-command",
      R"(local ide = require("microide")
return ide.plugin({
  id = "async.cmd",
  setup = function(ctx)
    ctx.commands.add("async.cmd.run", function(ctx2, args)
      return "did:" .. tostring(args[1] or "none")
    end)
    ctx.commands.add("async.cmd.noop", function() end)
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);

  Expect(host.Reload(project_root), "async command fixture should load");
  Expect(host.HasCommand("async.cmd.run"), "a registered command should resolve synchronously");
  Expect(!host.HasCommand("async.cmd.missing"), "an unknown command should not resolve");

  bool delivered = false;
  bool ran = false;
  std::string feedback;
  host.ExecuteCommandAsync("async.cmd.run", {"x"},
                           [&](bool command_ran, std::string , std::string command_feedback) {
                             ran = command_ran;
                             feedback = std::move(command_feedback);
                             delivered = true;
                           });
  Expect(!delivered, "the command outcome must not be delivered synchronously with a worker wired");

  std::string error_message;
  std::string round_trip_feedback;
  host.ExecuteCommand("async.cmd.noop", {}, &error_message, &round_trip_feedback);
  const int drained = thread.DrainMainThreadActions();
  Expect(drained > 0 && delivered && ran, "draining should deliver the async command outcome");
  Expect(feedback == "did:x", "the command's returned feedback should round-trip to the callback");

  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

void TestPluginHostReloadKeepsTheDisabledListItWasAskedWith() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "disabled list fixture\n");
  WritePluginInit(config_home / "microide" / "plugins", "toggled",
                  R"(local ide = require("microide")
return ide.plugin({
  id = "toggled",
  setup = function(ctx) end,
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);
  std::promise<void> worker_may_go_on;
  thread.EnsureStarted();
  thread.Post([&]() { worker_may_go_on.get_future().wait(); });

  host.SetDisabledPlugins({"toggled"});
  std::size_t loaded_by_first = 99;
  host.ReloadAsync(project_root, [&](bool) { loaded_by_first = host.LoadedPluginCount(); });
  host.SetDisabledPlugins({});
  std::size_t loaded_by_second = 99;
  host.ReloadAsync(project_root, [&](bool) { loaded_by_second = host.LoadedPluginCount(); });
  std::promise<void> reloads_ran;
  thread.Post([&]() { reloads_ran.set_value(); });
  worker_may_go_on.set_value();
  reloads_ran.get_future().wait();
  thread.DrainMainThreadActions();
  Expect(loaded_by_first == 0, "a queued reload uses the disabled list it was asked with");
  Expect(loaded_by_second == 1, "the next reload uses the next list");

  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

std::string ProjectLoggerPlugin() {
  return R"(local ide = require("microide")
return ide.plugin({
  id = "logger",
  setup = function(ctx)
    ctx.log("setup")
    ctx.commands.add("logger.root", function(ctx) ctx.log("root " .. (ctx.workspace.project_root() or "none")) end)
  end,
  on_project_open = function(ctx, project) ctx.log("open " .. project.name) end,
  on_project_close = function(ctx, project) ctx.log("close " .. project.name) end,
})
)";
}

void TestPluginHostChangesItsProjectWithoutReloading() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path first = temp_dir.path() / "first";
  const std::filesystem::path second = temp_dir.path() / "second";
  WritePluginInit(config_home / "microide" / "plugins", "logger", ProjectLoggerPlugin());
  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(first), "the plugin loads");
  host.CloseProject();
  bool opened = false;
  host.OpenProject(second, {}, [&]() { opened = true; });
  Expect(opened, "the second project opens");
  std::string error;
  Expect(host.ExecuteCommand("logger.root", {}, &error), "its command still runs");
  const std::vector<std::string> expected = {"logger: setup", "logger: open first", "logger: close first",
                                             "logger: open second",
                                             "logger: root " + second.lexically_normal().generic_string()};
  Expect(host.Messages() == expected, "the loaded plugin closes one project and opens the other");
}

void TestPluginHostRegistrationsOfAProjectVisitEndWithIt() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path first = temp_dir.path() / "first";
  const std::filesystem::path second = temp_dir.path() / "second";
  WritePluginInit(config_home / "microide" / "plugins", "visitor", R"(local ide = require("microide")
return ide.plugin({
  id = "visitor",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.status.add({ id = "state", text = "idle" })
    ctx.commands.add("visitor.start", function() ctx.status.update("state", { text = "busy" }) end)
  end,
  on_project_open = function(ctx, project)
    ctx.commands.add("visitor." .. project.name, function(ctx) ctx.log("in " .. project.name) end)
    ctx.sidebar.add({ id = "visitor-" .. project.name, label = project.name, snapshot = function() return {} end })
    ctx.status.add({ id = "project", text = project.name })
    ctx.debug.addConfig({ id = "run", name = project.name, type = "qa-dap" })
  end,
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(first), "the plugin loads");
  std::string error;
  Expect(host.ExecuteCommand("visitor.start", {}, &error), "the plugin starts");
  const auto expect_visit = [&](const std::string& here, const std::string& elsewhere) {
    Expect(host.Errors().empty(), "opening a project registers without an error");
    Expect(host.ExecuteCommand("visitor." + here, {}, &error), "the command of " + here + " runs");
    Expect(!host.HasCommand("visitor." + elsewhere), "the command of " + elsewhere + " is gone");
    const auto sidebars = host.SidebarProviders();
    Expect(sidebars.size() == 1 && sidebars.front().label == here, "only the sidebar of " + here + " is there");
    const auto status = host.ContributedStatusItems();
    Expect(status.size() == 2 && status[0].text == "busy" && status[1].text == here,
           "the status item of " + here + " follows the plugin's own, which kept its text");
    const auto configs = host.ContributedLaunchConfigs();
    Expect(configs.size() == 1 && configs.front().name == here, "only the launch config of " + here + " is there");
  };
  expect_visit("first", "second");
  for (const auto& [here, elsewhere] : {std::pair{second, first}, std::pair{first, second}}) {
    host.CloseProject();
    Expect(!host.HasCommand("visitor.first") && !host.HasCommand("visitor.second"), "closing a project ends its visit");
    host.OpenProject(here, {}, [] {});
    expect_visit(here.filename().string(), elsewhere.filename().string());
  }
}

void TestPluginRuntimeEntersAProjectOnlyWithLoadedPlugins() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WritePluginInit(config_home / "microide" / "plugins", "logger", ProjectLoggerPlugin());
  ScopedPluginConfigHomeEnv config_env(config_home);

  workspace::WorkspacePluginRuntime runtime;
  runtime.Host().SetCallbacks(MakePluginHostCallbacks());
  runtime.Thread().SetWakeChannel(0);
  runtime.Host().SetWorker(&runtime.Thread());
  bool loaded = false;
  const auto load = [&]() { runtime.ReloadAsync(project_root, {}, false, [&](bool) { loaded = true; }); };

  load();
  runtime.LeaveProject();
  Expect(!loaded && !runtime.EnterProject(project_root, {}, [] {}),
         "a load cut short by leaving has to be started again");

  load();
  Expect(WaitUntil([&]() { return loaded; }, std::chrono::seconds(30), std::chrono::milliseconds(1),
                   [&]() { runtime.DrainPluginThreadActions(); }),
         "the plugins load");
  runtime.LeaveProject();
  bool entered = false;
  Expect(runtime.EnterProject(project_root, {}, [&]() { entered = true; }), "loaded plugins take the project they left");
  Expect(WaitUntil([&]() { return entered; }, std::chrono::seconds(30), std::chrono::milliseconds(1),
                   [&]() { runtime.DrainPluginThreadActions(); }),
         "and open it");
  Expect(runtime.Host().HasCommand("logger.root"), "with their commands");
  runtime.Shutdown();
}

void TestLeavingAProjectEndsItsPluginsTools() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "tools\n");
  WritePluginInit(config_home / "microide" / "plugins", "tools", R"(local ide = require("microide")
local function run(ctx, script)
  ctx.process.run({ "sh", "-c", script }, { cwd = "." })
end
return ide.plugin({
  id = "tools",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    ctx.commands.add("tools.long", function(ctx)
      pcall(run, ctx, "touch started; i=0; while [ $i -lt 300 ]; do sleep 0.01; i=$((i+1)); done")
      run(ctx, "touch started-another")
    end)
    ctx.commands.add("tools.short", function(ctx) run(ctx, "touch short") end)
  end,
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);

  workspace::WorkspacePluginRuntime runtime;
  runtime.Host().SetCallbacks(MakePluginHostCallbacks());
  runtime.Thread().SetWakeChannel(0);
  runtime.Host().SetWorker(&runtime.Thread());
  const auto drain = [&runtime] { runtime.DrainPluginThreadActions(); };
  bool loaded = false;
  runtime.ReloadAsync(project_root, {}, false, [&loaded](bool) { loaded = true; });
  Await([&] { return drain(), loaded; }, "the plugins load");
  const auto start_the_long_tool = [&] {
    std::filesystem::remove(project_root / "started");
    runtime.Host().ExecuteCommandAsync("tools.long", {}, [](bool, std::string, std::string) {});
    Await([&] { return std::filesystem::exists(project_root / "started"); }, "the tool runs");
  };
  const auto nothing_went_on = [&project_root] { return !std::filesystem::exists(project_root / "started-another"); };

  start_the_long_tool();
  runtime.LeaveProject();
  Expect(nothing_went_on(), "leaving ends the tool, and the call starts no other");

  bool entered = false;
  Expect(runtime.EnterProject(project_root, {}, [&entered] { entered = true; }), "the project is entered again");
  Await([&] { return drain(), entered; }, "and opens");
  bool ran = false;
  runtime.Host().ExecuteCommandAsync("tools.short", {}, [&ran](bool ok, std::string, std::string) { ran = ok; });
  Await([&] { return drain(), ran; }, "its plugins run tools again");
  Expect(std::filesystem::exists(project_root / "short"), "to their end");

  start_the_long_tool();
  runtime.Shutdown();
  Expect(nothing_went_on(), "a quit ends it too");
}

void TestAPluginsLeavingHooksWaitForItsToolsOnlyBriefly() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "hooks\n");
  WritePluginInit(config_home / "microide" / "plugins", "hooks", R"(local ide = require("microide")
local function slow(ctx, file)
  ctx.process.run({ "sh", "-c", "i=0; while [ $i -lt 300 ]; do sleep 0.01; i=$((i+1)); done; touch " .. file }, { cwd = "." })
end
return ide.plugin({
  id = "hooks",
  capabilities = { process = { exec = true } },
  on_project_close = function(ctx) slow(ctx, "closed") end,
  shutdown = function(ctx) slow(ctx, "shut-down") end,
})
)");
  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  host.SetLeaveHookToolBudgetForTesting(std::chrono::milliseconds(20));
  Expect(host.Reload(project_root), "the plugin loads");
  host.CloseProject();
  Expect(!std::filesystem::exists(project_root / "closed"), "closing a project does not wait for a slow tool");
  host.OpenProject(project_root, {}, [] {});
  host.Shutdown();
  Expect(!std::filesystem::exists(project_root / "closed") && !std::filesystem::exists(project_root / "shut-down"),
         "nor does a quit");
}

void TestPluginHostReloadAsyncPublishesOnDrain() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "async reload fixture\n");

  WritePluginInit(
      global_plugins, "async-reload",
      R"(local ide = require("microide")
return ide.plugin({
  id = "async.reload",
  setup = function(ctx)
    ctx.commands.add("async.reload.cmd", function() end)
    ctx.commands.add("async.reload.noop", function() end)
    ctx.status.add({ id = "badge", text = "ready" })
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);

  bool completed = false;
  bool clean = false;
  host.ReloadAsync(project_root, [&](bool ok) {
    completed = true;
    clean = ok;
  });
  Expect(!completed, "ReloadAsync must not complete synchronously with a worker wired");
  Expect(!host.HasCommand("async.reload.cmd"),
         "a reloaded command must not be visible before the snapshot publishes");
  Expect(host.ContributedStatusItems().empty(),
         "status items must not be visible before the snapshot publishes");
  Expect(thread.started(), "loading a plugin should lazily spawn the worker");

  std::string error_message;
  std::string feedback;
  host.ExecuteCommand("async.reload.noop", {}, &error_message, &feedback);
  const int drained = thread.DrainMainThreadActions();
  Expect(drained > 0 && completed && clean,
         "draining should publish the snapshot and fire on_complete cleanly");
  Expect(host.HasCommand("async.reload.cmd"),
         "the reloaded command should resolve after the snapshot publishes");
  bool has_badge = false;
  for (const auto& item : host.ContributedStatusItems()) {
    has_badge = has_badge || item.text == "ready";
  }
  Expect(has_badge, "the reloaded status item should appear in the published view");

  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

void TestPluginHostSaveParticipantsBoundedRoundTrip() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "doc.txt";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      global_plugins, "save-participant",
      R"(local ide = require("microide")
return ide.plugin({
  id = "save.participant",
  setup = function(ctx)
    ctx.save_participants.add("uppercase", function(buffer)
      return { text = string.upper(buffer.text) }
    end)
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);

  bool warned = false;
  std::string warn_level;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.show_notification = [&](const std::string& level, const std::string&) {
    warned = true;
    warn_level = level;
  };

  PluginHost host;
  host.SetCallbacks(std::move(callbacks));
  plugin::PluginThread thread;
  thread.SetWakeChannel(0);
  host.SetWorker(&thread);
  Expect(host.Reload(project_root), "save participant plugin should reload through the worker");

  std::string text = "alpha\n";
  std::string error_message;
  Expect(host.RunSaveParticipants(source, &text, &error_message),
         "a worker-path save round-trip should succeed");
  Expect(error_message.empty(), "a successful save round-trip should not set an error");
  Expect(text == "ALPHA\n", "the worker-run participant should transform the saved text");
  Expect(!warned, "a save that completes in time must not warn");

  auto started = std::make_shared<std::promise<void>>();
  auto release = std::make_shared<std::promise<void>>();
  std::future<void> started_future = started->get_future();
  std::shared_future<void> release_future = release->get_future().share();
  thread.Post([started, release_future]() mutable {
    started->set_value();
    release_future.wait();
  });
  started_future.wait();

  host.SetSaveParticipantDeadlineForTesting(std::chrono::milliseconds(100));
  std::string blocked_text = "alpha\n";
  error_message.clear();
  const bool ok = host.RunSaveParticipants(source, &blocked_text, &error_message);
  Expect(ok, "a save must never be wedged by a busy worker -- it proceeds");
  Expect(blocked_text == "alpha\n", "a timed-out save keeps its untransformed text");
  Expect(error_message.empty(), "a timeout is not a participant failure, so no error is set");
  Expect(warned && warn_level == "warning", "a timed-out save should surface a warning toast");

  release->set_value();
  thread.Shutdown();
  host.SetWorker(nullptr);
  host.Shutdown();
}

class RecordingWriteGate final : public microide::project::FileWriteGate {
 public:
  std::vector<std::filesystem::path> writes;
  Result WriteText(const std::filesystem::path& path, std::string_view text, const microide::project::WriteExpectation& expect,
                   Signature signature) override {
    writes.push_back(path);
    return microide::project::LocalFileWriteGate().WriteText(path, text, expect, signature);
  }
  TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override {
    return microide::project::LocalFileWriteGate().ApplyTreeOps(ops);
  }
  void DisposeStaged(std::span<const std::filesystem::path> staged) override {
    microide::project::LocalFileWriteGate().DisposeStaged(staged);
  }
};

void TestPluginOperationsFollowTheProjectForProjectPaths() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#else
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path data_home = temp_dir.path() / "data";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "locality\n");

  WritePluginInit(global_plugins, "locality", R"(local ide = require("microide")
return ide.plugin({
  id = "locality",
  capabilities = { fs = { read = "data", write = "data" }, process = { exec = true } },
  setup = function(ctx)
    ctx.commands.add("locality.probe", function(ctx, args)
      ctx.log("project-write:" .. tostring(ctx.files.write_text("notes.txt", "p")))
      local dir = ctx.workspace.data_dir()
      ctx.log("data-write:" .. tostring(ctx.files.write_text(dir .. "/scratch.txt", "d")))
      local run = ctx.process.run({"true"}, { cwd = "." })
      ctx.log("run:" .. tostring(run.exit_code))
    end)
  end,
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  ScopedEnvVar data_env("XDG_DATA_HOME", data_home.string());
  RecordingWriteGate gate;
  ScriptedProcessLauncher launcher;
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root,
                     PluginHost::ProjectLocality{.launcher = microide::project::BorrowLauncher(launcher), .write_gate = &gate}),
         "the locality fixture loads");
  std::string error;
  Expect(host.ExecuteCommand("locality.probe", {}, &error), "the probe runs: " + error);
  const auto has_message = [&](std::string_view needle) {
    for (const std::string& message : host.Messages()) {
      if (message.find(needle) != std::string::npos) {
        return true;
      }
    }
    return false;
  };
  Expect(has_message("project-write:true") && has_message("data-write:true"),
         "both writes succeed");
  Expect(gate.writes.size() == 1 && gate.writes.front().filename() == "notes.txt",
         "the project write went through the project's gate, the data-dir write did not");
  Expect(launcher.runs.size() == 1 && launcher.runs.front().front() == "true",
         "a tool run in the project went through the project's launcher");
  Expect(has_message("run:0"), "and its answer is what the plugin saw");
#endif
}

}

void TestPluginHostBufferLifecycleInterestGate() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "src" / "main.cpp";
  WriteFile(project_root / "README.md", "interest gate fixture\n");
  WriteFile(source, "int main() { return 0; }\n");

  WritePluginInit(
      global_plugins, "save-only",
      R"(local ide = require("microide")
return ide.plugin({
  id = "lifecycle.save_only",
  on_buffer_save = function(ctx, buffer) ctx.log("saved") end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "save-only fixture should load");

  const PluginHost::EditorEventInterest interest = host.EditorEventInterests();
  Expect(interest.buffer_save, "declaring on_buffer_save sets buffer_save interest");
  Expect(!interest.buffer_open, "no on_buffer_open leaves buffer_open interest clear");
  Expect(!interest.buffer_close, "no on_buffer_close leaves buffer_close interest clear");
  Expect(!interest.any(),
         "lifecycle-only interest stays out of any() (per-keystroke tracker gate)");

  const std::size_t messages_after_reload = host.Messages().size();
  host.OnBufferOpen(source);
  Expect(host.Messages().size() == messages_after_reload,
         "OnBufferOpen must not dispatch when no plugin subscribes to buffer_open");

  host.OnBufferSave(source);
  Expect(std::any_of(host.Messages().begin(), host.Messages().end(),
                     [](const std::string& entry) {
                       return entry == "lifecycle.save_only: saved";
                     }),
         "OnBufferSave must dispatch to a buffer_save subscriber");
}

void TestPluginHostABufferOpenNobodyListensToPostsNothing() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  const auto opening_a_buffer_wakes_the_worker = [](const std::string& hook) {
    TemporaryDirectory temp_dir;
    const std::filesystem::path config_home = temp_dir.path() / "config";
    const std::filesystem::path project_root = temp_dir.path() / "project";
    WriteFile(project_root / "README.md", "hook fixture\n");
    WritePluginInit(config_home / "microide" / "plugins", "hooked",
                    "local ide = require(\"microide\")\n"
                    "return ide.plugin({ id = \"hooked\", " + hook + " = function() end })\n");
    ScopedPluginConfigHomeEnv config_env(config_home);

    microide::plugin::PluginThread worker;
    PluginHost host;
    host.SetCallbacks(MakePluginHostCallbacks());
    Expect(host.Reload(project_root), "the plugin loads");
    host.SetWorker(&worker);
    host.OnBufferOpen(project_root / "README.md");
    const bool woken = worker.started();
    worker.Shutdown();
    host.SetWorker(nullptr);
    return woken;
  };
  Expect(opening_a_buffer_wakes_the_worker("on_buffer_open"), "a plugin with the hook is called on the worker");
  Expect(!opening_a_buffer_wakes_the_worker("on_buffer_save"), "without the hook nothing is posted");
}

void TestPluginHostCursorSelectionInterestGate() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "src" / "main.cpp";
  WriteFile(source, "int main() { return 0; }\n");

  WritePluginInit(
      global_plugins, "cursor-only",
      R"(local ide = require("microide")
return ide.plugin({
  id = "events.cursor_only",
  on_cursor_move = function(ctx) ctx.log("cursor moved") end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "cursor-only fixture should load");

  const PluginHost::EditorEventInterest interest = host.EditorEventInterests();
  Expect(interest.cursor_move, "declaring on_cursor_move sets cursor_move interest");
  Expect(!interest.selection_change,
         "no on_selection_change leaves selection_change interest clear");
  Expect(!interest.buffer_change, "no on_buffer_change leaves buffer_change interest clear");

  const std::size_t before = host.Messages().size();
  host.OnSelectionChange(source, true, 1, 1, 1, 4);
  Expect(host.Messages().size() == before,
         "OnSelectionChange must not dispatch when no plugin subscribes");

  host.OnCursorMove(source, 1, 1);
  Expect(std::any_of(host.Messages().begin(), host.Messages().end(),
                     [](const std::string& entry) {
                       return entry == "events.cursor_only: cursor moved";
                     }),
         "OnCursorMove must dispatch to a cursor_move subscriber");
}

void TestPluginHostTellsAPluginThatThemesAddWasRemoved() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "theme fixture\n");

  WritePluginInit(global_plugins, "bad-theme", R"(local ide = require("microide")
return ide.plugin({
  id = "badtheme.sample",
  setup = function(ctx)
    ctx.themes.add({ id = "noir", colors = { ["default"] = "#d0d0d0,#101014" } })
  end
})
)");

  ScopedPluginConfigHomeEnv config_env(config_home);
  std::vector<std::string> sink_errors;
  PluginHost host;
  auto callbacks = MakePluginHostCallbacks();
  callbacks.error_sink = [&](const std::string& error) { sink_errors.push_back(error); };
  host.SetCallbacks(std::move(callbacks));

  host.Reload(project_root);
  const bool names_the_removal =
      std::any_of(sink_errors.begin(), sink_errors.end(), [](const std::string& e) {
        return e.find("ctx.themes.add was removed") != std::string::npos;
      });
  Expect(names_the_removal, "a plugin that still adds a theme is told the API was removed");
}

void TestPluginHostCompletionProviderFailureKeepsOthers() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.todo";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      global_plugins, "two-completion",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "two-completion",
  setup = function(ctx)
    ctx.completion.add({
      id = "broken",
      language_id = "todo",
      provide = function() error("provider blew up") end
    })
    ctx.completion.add({
      id = "healthy",
      language_id = "todo",
      provide = function() return { { label = "HEALTHY", insert_text = "HEALTHY" } } end
    })
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "two-completion plugin should reload");

  std::string runtime_error;
  const auto completions = QueryCompletions(host, "todo", source, 1, 0, "", &runtime_error);
  Expect(completions.size() == 1,
         "a failing completion provider must not discard a healthy provider's candidates");
  Expect(!completions.empty() && completions.front().label == "HEALTHY",
         "the healthy provider's candidate must survive the earlier provider's failure");
  Expect(runtime_error.find("broken") != std::string::npos,
         "the failing provider should be recorded in the aggregated warning");
}

void TestPluginHostCompletionAggregateBudgetAcrossProviders() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.todo";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      global_plugins, "many-completion",
      R"lua(local ide = require("microide")
local function big(tag)
  return function()
    local out = {}
    for i = 1, 15000 do out[i] = { label = tag .. i, insert_text = tag .. i } end
    return out
  end
end
return ide.plugin({
  id = "many-completion",
  setup = function(ctx)
    ctx.completion.add({ id = "a", language_id = "todo", provide = big("a") })
    ctx.completion.add({ id = "b", language_id = "todo", provide = big("b") })
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "many-completion plugin should reload");

  std::string runtime_error;
  const auto completions = QueryCompletions(host, "todo", source, 1, 0, "", &runtime_error);
  Expect(completions.size() == 20000,
         "the per-query aggregate ceiling bounds the total across providers (15000+5000)");
}

void TestPluginHostCompletionLabelWithNulIsRejected() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  const std::filesystem::path source = project_root / "README.todo";
  WriteFile(source, "alpha\n");

  WritePluginInit(
      global_plugins, "nul-label",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "nul-label",
  setup = function(ctx)
    ctx.completion.add({
      id = "nul",
      language_id = "todo",
      provide = function()
        return {
          { label = "bad\0suffix", insert_text = "z" },
          { label = "clean", insert_text = "clean" },
        }
      end
    })
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "nul-label plugin should reload");

  std::string runtime_error;
  const auto completions = QueryCompletions(host, "todo", source, 1, 0, "", &runtime_error);
  Expect(completions.size() == 1,
         "a candidate whose label carries an embedded NUL must be dropped, not truncated");
  Expect(!completions.empty() && completions.front().label == "clean",
         "the NUL-free sibling candidate must still be returned");
}

void TestPluginHostHoverProviderFailureFallsThrough() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "hover fallthrough\n");

  WritePluginInit(
      global_plugins, "two-hover",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "two-hover",
  setup = function(ctx)
    ctx.hover.add({
      id = "broken",
      provide = function() error("hover blew up") end
    })
    ctx.hover.add({
      id = "healthy",
      provide = function() return { title = "OK", content = "from healthy" } end
    })
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "two-hover plugin should reload");

  PluginHost::HoverResult hover;
  Expect(QueryHover(host, project_root / "README.md", 1, 1, &hover),
         "a broken first hover provider must not mask a healthy later provider");
  Expect(hover.title == "OK" && hover.content == "from healthy",
         "the healthy provider's hover must be returned after the earlier failure");
}

void TestPluginHostProcessEnvKeyWithEqualsRejected() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp_dir;
  const std::filesystem::path config_home = temp_dir.path() / "config";
  const std::filesystem::path global_plugins = config_home / "microide" / "plugins";
  const std::filesystem::path project_root = temp_dir.path() / "project";
  WriteFile(project_root / "README.md", "env key fixture\n");

  WritePluginInit(
      global_plugins, "env-key",
      R"lua(local ide = require("microide")
return ide.plugin({
  id = "env-key",
  capabilities = { process = { exec = true } },
  setup = function(ctx)
    local ok, err = pcall(function()
      ctx.process.run({"true"}, { env = { ["LD_PRELOAD=x"] = "1" } })
    end)
    ctx.log("env_key_ok:" .. tostring(ok))
    ctx.log("env_key_err:" .. tostring(err))
  end
})
)lua");

  ScopedPluginConfigHomeEnv config_env(config_home);
  PluginHost host;
  host.SetCallbacks(MakePluginHostCallbacks());
  Expect(host.Reload(project_root), "env-key plugin should reload");

  const std::vector<std::string>& messages = host.Messages();
  const bool rejected = std::any_of(messages.begin(), messages.end(), [](const std::string& m) {
    return m.find("env_key_ok:false") != std::string::npos;
  });
  const bool explained = std::any_of(messages.begin(), messages.end(), [](const std::string& m) {
    return m.find("env keys must be non-empty") != std::string::npos;
  });
  Expect(rejected, "an env key containing '=' must be rejected");
  Expect(explained, "the rejection should explain the env-key name constraint");
}

void RegisterPluginHostTests(std::vector<TestCase>& tests) {
  AddTest(tests, "PluginHost/RefusesATooLongProcessCommand", TestPluginHostRefusesATooLongProcessCommand);
  AddTest(tests, "PluginHost/OperationsFollowTheProjectForProjectPaths",
          TestPluginOperationsFollowTheProjectForProjectPaths);
  AddTest(tests, "PluginHost/TellsAPluginThatThemesAddWasRemoved",
          TestPluginHostTellsAPluginThatThemesAddWasRemoved);
  AddTest(tests, "PluginHost/BufferLifecycleInterestGate",
          TestPluginHostBufferLifecycleInterestGate);
  AddTest(tests, "PluginHost/FilesystemSandbox", TestPluginHostFilesystemSandbox);
  AddTest(tests, "PluginHost/StatusItemWithoutProgressHasNoBar", TestPluginHostStatusItemWithoutProgressHasNoBar);
  AddTest(tests, "PluginHost/LanguageServerSandboxResolved",
          TestPluginHostLanguageServerSandboxResolved);
  AddTest(tests, "PluginHost/ChecksEveryCandidateServerAgainstTheAllowlist",
          TestPluginHostChecksEveryCandidateServerAgainstTheAllowlist);
  AddTest(tests, "PluginHost/ProcessAndContributionCapabilities",
          TestPluginHostProcessAndContributionCapabilities);
  AddTest(tests, "PluginHost/FilesystemByteCaps", TestPluginHostFilesystemByteCaps);
  AddTest(tests, "PluginHost/LoadsPluginsAndDispatchesLifecycle",
          TestPluginHostLoadsPluginsAndDispatchesLifecycle);
  AddTest(tests, "PluginHost/CapsRecordedLogHistory", TestPluginHostCapsRecordedLogHistory);
  AddTest(tests, "PluginHost/IgnoresProjectLocalPlugins",
          TestPluginHostIgnoresProjectLocalPlugins);
  AddTest(tests, "PluginHost/LoadsUserConfigPlugins", TestPluginHostLoadsUserConfigPlugins);
  AddTest(tests, "PluginHost/PrefersUserPluginOverProjectLocalPlugin",
          TestPluginHostPrefersUserPluginOverProjectLocalPlugin);
  AddTest(tests, "PluginHost/ReloadIgnoresLateProjectLocalPlugin",
          TestPluginHostReloadIgnoresLateProjectLocalPlugin);
  AddTest(tests, "PluginHost/AssetMonitorWatchesUserPluginRootOnly",
          TestPluginAssetMonitorWatchesUserPluginRootOnly);
  AddTest(tests, "PluginHost/RejectsDuplicatePluginIds",
          TestPluginHostRejectsDuplicatePluginIds);
  AddTest(tests, "PluginHost/SkipsBackupPluginDirectories",
          TestPluginHostSkipsBackupPluginDirectories);
  AddTest(tests, "PluginHost/SetupFailureTearsDownRegisteredProviders",
          TestPluginHostSetupFailureTearsDownRegisteredProviders);
  AddTest(tests, "PluginHost/QueryRejectsMidQueryRegistration",
          TestPluginHostQueryRejectsMidQueryRegistration);
  AddTest(tests, "PluginHost/ContributionLimitHelperBoundsEachKind",
          TestPluginContributionLimitHelperBoundsEachKind);
  AddTest(tests, "PluginHost/LuaRuntimeMatchesDocumentedStdlib",
          TestPluginHostLuaRuntimeMatchesDocumentedStdlib);
  AddTest(tests, "PluginHost/PluginsUseIsolatedLuaStates",
          TestPluginHostPluginsUseIsolatedLuaStates);
  AddTest(tests, "PluginHost/OneCallWaitsForItsToolsOnlySoLong", TestPluginHostOneCallWaitsForItsToolsOnlySoLong);
  AddTest(tests, "PluginHost/AToolThatNeverEndsTakesTheRestOfTheCallsWait",
          TestPluginHostAToolThatNeverEndsTakesTheRestOfTheCallsWait);
  AddTest(tests, "PluginHost/WatchdogAbortsRunawayCall",
          TestPluginHostWatchdogAbortsRunawayCall);
  AddTest(tests, "PluginHost/MemoryBudgetAbortsRunawayAllocation",
          TestPluginHostMemoryBudgetAbortsRunawayAllocation);
  AddTest(tests, "PluginHost/Phase2Apis", TestPluginHostPhase2Apis);
  AddTest(tests, "PluginHost/Phase2StatusApis", TestPluginHostPhase2StatusApis);
  AddTest(tests, "PluginHost/Phase3DiagnosticsApis", TestPluginHostPhase3DiagnosticsApis);
  AddTest(tests, "PluginHost/HoverResultIsByteCapped", TestPluginHostHoverResultIsByteCapped);
  AddTest(tests, "PluginHost/DiagnosticMessageIsByteCapped",
          TestPluginHostDiagnosticMessageIsByteCapped);
  AddTest(tests, "PluginHost/Phase3HoverApis", TestPluginHostPhase3HoverApis);
  AddTest(tests, "PluginHost/Phase3RuntimeApis", TestPluginHostPhase3RuntimeApis);
  AddTest(tests, "PluginHost/ProviderQueryBoundsAdversarialMetatable",
          TestPluginHostProviderQueryBoundsAdversarialMetatable);
  AddTest(tests, "PluginHost/ProviderQueryClampsHugeArrayHarvest",
          TestPluginHostProviderQueryClampsHugeArrayHarvest);
  AddTest(tests, "PluginHost/DocumentSymbolHarvestClampsHugeArray",
          TestPluginHostDocumentSymbolHarvestClampsHugeArray);
  AddTest(tests, "PluginHost/RunAsyncInvokesCallbackSynchronously",
          TestPluginHostRunAsyncInvokesCallbackSynchronously);
  AddTest(tests, "PluginHost/RunAsyncCallbackOutlivesOuterWatchdog",
          TestPluginHostRunAsyncCallbackOutlivesOuterWatchdog);
  AddTest(tests, "PluginHost/TimeSpentInAToolIsNotThePluginsOwn",
          TestPluginHostTimeSpentInAToolIsNotThePluginsOwn);
  AddTest(tests, "PluginHost/RoutesEventsThroughWorkerThread",
          TestPluginHostRoutesEventsThroughWorkerThread);
  AddTest(tests, "PluginHost/WorkspacePluginRuntimeLoadsSyntaxOffTheMainThread",
          TestWorkspacePluginRuntimeLoadsSyntaxOffTheMainThread);
  AddTest(tests, "PluginHost/ASyntaxFileWithAnErrorSaysWhatIsWrong",
          TestWorkspacePluginRuntimeSaysWhatIsWrongWithASyntaxFile);
  AddTest(tests, "PluginHost/DeferredWorkspaceEditCarriesStalenessGuard",
          TestPluginHostDeferredWorkspaceEditCarriesStalenessGuard);
  AddTest(tests, "PluginHost/AFailingProviderIsReportedOnce", TestPluginHostAFailingProviderIsReportedOnce);
  AddTest(tests, "PluginHost/DocumentSymbolConsumersDoNotSupersedeEachOther",
          TestPluginHostDocumentSymbolConsumersDoNotSupersedeEachOther);
  AddTest(tests, "PluginHost/QueriesWithoutAProviderAnswerAtOnce",
          TestPluginHostQueriesWithoutAProviderAnswerAtOnce);
  AddTest(tests, "PluginHost/QueryCompletionsAsyncDeliversThroughWorker",
          TestPluginHostQueryCompletionsAsyncDeliversThroughWorker);
  AddTest(tests, "PluginHost/QueryHoverAsyncDeliversThroughWorker",
          TestPluginHostQueryHoverAsyncDeliversThroughWorker);
  AddTest(tests, "PluginHost/ProvidersReadTheLiveBufferText",
          TestPluginHostProvidersReadTheLiveBufferText);
  AddTest(tests, "PluginHost/QueryHoverAsyncSkipsWorkerWithNoProvider",
          TestPluginHostQueryHoverAsyncSkipsWorkerWithNoProvider);
  AddTest(tests, "PluginHost/ExecuteCommandAsyncDeliversThroughWorker",
          TestPluginHostExecuteCommandAsyncDeliversThroughWorker);
  AddTest(tests, "PluginHost/ChangesItsProjectWithoutReloading", TestPluginHostChangesItsProjectWithoutReloading);
  AddTest(tests, "PluginHost/RegistrationsOfAProjectVisitEndWithIt",
          TestPluginHostRegistrationsOfAProjectVisitEndWithIt);
  AddTest(tests, "PluginHost/LeavingAProjectEndsItsPluginsTools", TestLeavingAProjectEndsItsPluginsTools);
  AddTest(tests, "PluginHost/APluginsLeavingHooksWaitForItsToolsOnlyBriefly",
          TestAPluginsLeavingHooksWaitForItsToolsOnlyBriefly);
  AddTest(tests, "PluginHost/RuntimeEntersAProjectOnlyWithLoadedPlugins",
          TestPluginRuntimeEntersAProjectOnlyWithLoadedPlugins);
  AddTest(tests, "PluginHost/ReloadKeepsTheDisabledListItWasAskedWith",
          TestPluginHostReloadKeepsTheDisabledListItWasAskedWith);
  AddTest(tests, "PluginHost/ReloadAsyncPublishesOnDrain",
          TestPluginHostReloadAsyncPublishesOnDrain);
  AddTest(tests, "PluginHost/SaveParticipantsBoundedRoundTrip",
          TestPluginHostSaveParticipantsBoundedRoundTrip);
  AddTest(tests, "PluginHost/ShorthandRejectsBadArgsWithoutLongjmp",
          TestPluginHostShorthandRejectsBadArgsWithoutLongjmp);
  AddTest(tests, "PluginHost/Phase5WorkspaceApis", TestPluginHostPhase5WorkspaceApis);
  AddTest(tests, "PluginHost/Phase5LspApis", TestPluginHostPhase5LspApis);
  AddTest(tests, "PluginHost/RejectsOversizedCommandArgv",
          TestPluginHostRejectsOversizedCommandArgv);
  AddTest(tests, "PluginHost/LspRegistrationRejectsEmptyLanguageId",
          TestPluginHostLspRegistrationRejectsEmptyLanguageId);
  AddTest(tests, "PluginHost/DebugAdapterRegistration", TestPluginHostDebugAdapterRegistration);
  AddTest(tests, "PluginHost/DebugAdapterRequiresProcessExec",
          TestPluginHostDebugAdapterRequiresProcessExec);
  AddTest(tests, "PluginHost/LaunchConfigRegistration", TestPluginHostLaunchConfigRegistration);
  AddTest(tests, "PluginHost/RejectsDuplicateContributionId",
          TestPluginHostRejectsDuplicateContributionId);
  AddTest(tests, "PluginHost/ContributionIdIndexResetsAcrossReload",
          TestPluginHostContributionIdIndexResetsAcrossReload);
  AddTest(tests, "PluginHost/LaunchConfigRequiresProcessExec",
          TestPluginHostLaunchConfigRequiresProcessExec);
  AddTest(tests, "PluginHost/RepoTypescriptLspPluginResolvesItsServerPerProject",
          TestRepoTypescriptLspPluginResolvesItsServerPerProject);
  AddTest(tests, "PluginHost/RepoCppLspPluginRegistersClangdForCLikeLanguages",
          TestRepoCppLspPluginRegistersClangdForCLikeLanguages);
  AddTest(tests, "PluginHost/ProcessRunReportsArgumentErrorsWithoutCorruptingState",
          TestPluginHostProcessRunReportsArgumentErrorsWithoutCorruptingState);
  AddTest(tests, "PluginHost/DecorationRejectsLineBeyondUint32Range",
          TestPluginDecorationRejectsLineBeyondUint32Range);
  AddTest(tests, "PluginHost/DecorationRejectsInvertedColumnRange",
          TestPluginDecorationRejectsInvertedColumnRange);
  AddTest(tests, "PluginHost/GetFieldProtectedCatchesRaisingIndexMetamethod",
          TestGetFieldProtectedCatchesRaisingIndexMetamethod);
  AddTest(tests, "PluginHost/PublishDiagnosticsSurvivesHostileIndexMetamethod",
          TestPublishDiagnosticsSurvivesHostileIndexMetamethod);
  AddTest(tests, "PluginHost/WatchdogAbortsARunawayPatternMatch",
          TestPluginHostWatchdogAbortsARunawayPatternMatch);
  AddTest(tests, "PluginHost/PatternFunctionsMatchLua", TestPluginHostPatternFunctionsMatchLua);
  AddTest(tests, "PluginHost/LuaRuntimePanicThrowsInsteadOfAbort",
          TestLuaRuntimePanicThrowsInsteadOfAbort);
  AddTest(tests, "PluginHost/BatchedCommandRegistrationSortsOnce",
          TestPluginHostBatchedCommandRegistrationSortsOnce);
  AddTest(tests, "PluginHost/CommandReturnsFeedback", TestPluginHostCommandReturnsFeedback);
  AddTest(tests, "PluginHost/NotifyInvokesCallback", TestPluginHostNotifyInvokesCallback);
  AddTest(tests, "PluginHost/DisabledPluginsSkipSetupButRemainListed",
          TestPluginHostDisabledPluginsSkipSetupButRemainListed);
  AddTest(tests, "PluginHost/ClearsWhatAnUnloadedPluginPublished",
          TestPluginHostClearsWhatAnUnloadedPluginPublished);
  AddTest(tests, "PluginHost/CompletionProviderFailureKeepsOthers",
          TestPluginHostCompletionProviderFailureKeepsOthers);
  AddTest(tests, "PluginHost/CompletionAggregateBudgetAcrossProviders",
          TestPluginHostCompletionAggregateBudgetAcrossProviders);
  AddTest(tests, "PluginHost/CompletionLabelWithNulIsRejected",
          TestPluginHostCompletionLabelWithNulIsRejected);
  AddTest(tests, "PluginHost/HoverProviderFailureFallsThrough",
          TestPluginHostHoverProviderFailureFallsThrough);
  AddTest(tests, "PluginHost/ProcessEnvKeyWithEqualsRejected",
          TestPluginHostProcessEnvKeyWithEqualsRejected);
  AddTest(tests, "PluginHost/ABufferOpenNobodyListensToPostsNothing",
          TestPluginHostABufferOpenNobodyListensToPostsNothing);
  AddTest(tests, "PluginHost/ARuntimeTakesNoModulePathFromTheEnvironment",
          TestPluginHostARuntimeTakesNoModulePathFromTheEnvironment);
  AddTest(tests, "PluginHost/AHostileModulePathChangesNothingAPluginRequires",
          TestPluginHostAHostileModulePathChangesNothingAPluginRequires);
  AddTest(tests, "PluginHost/CursorSelectionInterestGate",
          TestPluginHostCursorSelectionInterestGate);
}

}
