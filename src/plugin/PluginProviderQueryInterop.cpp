#include "plugin/PluginProviderQueryInterop.h"

#if MICROIDE_HAS_LUA_PLUGINS

#include <algorithm>
#include <limits>

#include "plugin/PluginLuaInterop.h"
#include "util/TextFileIO.h"
#include "util/ErrorOut.h"

namespace microide::plugin::provider_query_interop {
namespace {

constexpr lua_Integer kMaxCompletionCandidates = 20000;
constexpr lua_Integer kMaxCodeActions = 4096;
constexpr lua_Integer kMaxCodeActionArguments = 256;
constexpr lua_Integer kMaxDiscoveredTests = 20000;
constexpr lua_Integer kMaxTestRunResults = 20000;
constexpr lua_Integer kMaxAuthScopes = 4096;

constexpr lua_Integer kMaxAggregateCompletionCandidates = 20000;
constexpr lua_Integer kMaxAggregateCodeActions = 4096;

constexpr int ReadTestLineOrAbsent(lua_Integer raw) {
  if (raw <= 0 || raw > static_cast<lua_Integer>(std::numeric_limits<int>::max())) {
    return 0;
  }
  return static_cast<int>(raw);
}

constexpr int ClampDurationMs(lua_Integer raw) {
  if (raw < 0) {
    return 0;
  }
  if (raw > static_cast<lua_Integer>(std::numeric_limits<int>::max())) {
    return std::numeric_limits<int>::max();
  }
  return static_cast<int>(raw);
}

}

std::vector<PluginHost::CompletionCandidate> QueryCompletions(
    std::string_view language_id,
    const std::filesystem::path& path,
    std::size_t line,
    std::size_t column,
    std::string_view trigger_character,
    const std::vector<runtime_types::CompletionRuntime>& completion_runtimes,
    const std::function<const runtime_types::PluginInstance*(lua_State*)>& find_plugin_by_state,
    const std::function<void(lua_State*, const std::filesystem::path&)>& push_buffer_context,
    std::string* error_message) {
  std::vector<PluginHost::CompletionCandidate> results;
  for (const auto& provider : completion_runtimes) {
    if (provider.language_id != language_id) {
      continue;
    }
    if (static_cast<lua_Integer>(results.size()) >= kMaxAggregateCompletionCandidates) {
      break;
    }
    lua_State* state = provider.state;
    const lua_interop::StackResetGuard stack_guard(state);
    lua_rawgeti(state, LUA_REGISTRYINDEX, provider.provide_ref);
    push_buffer_context(state, path);
    lua_interop::PushPosition(state, line, column);
    lua_pushlstring(state, trigger_character.data(), trigger_character.size());
    const runtime_types::PluginInstance* plugin = find_plugin_by_state(state);
    std::string call_error;
    if (plugin == nullptr || !plugin->runtime || !plugin->runtime->PCall(3, 1, &call_error)) {
      lua_interop::AppendProviderFailure(error_message, "completion", provider.id, call_error);
      continue;
    }
    if (lua_istable(state, -1)) {
      const int array_index = lua_absindex(state, -1);
      const lua_Integer remaining =
          kMaxAggregateCompletionCandidates - static_cast<lua_Integer>(results.size());
      const lua_Integer count = std::min<lua_Integer>(
          std::min<lua_Integer>(static_cast<lua_Integer>(lua_rawlen(state, array_index)),
                                 kMaxCompletionCandidates),
          remaining);
      for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(state, array_index, i);
        if (!lua_istable(state, -1)) {
          lua_pop(state, 1);
          continue;
        }
        PluginHost::CompletionCandidate candidate;
        candidate.label = lua_interop::ReadStringField(state, -1, "label");
        candidate.detail = lua_interop::ReadStringField(state, -1, "detail");
        candidate.documentation = lua_interop::ReadStringField(state, -1, "documentation");
        candidate.insert_text = lua_interop::ReadStringField(state, -1, "insert_text");
        if (candidate.insert_text.empty()) {
          candidate.insert_text = lua_interop::ReadStringField(state, -1, "insertText");
        }
        if (candidate.insert_text.empty()) {
          candidate.insert_text = candidate.label;
        }
        lua_interop::GetFieldProtected(state, -1, "is_snippet");
        if (lua_isboolean(state, -1)) {
          candidate.is_snippet = lua_toboolean(state, -1) != 0;
        }
        lua_pop(state, 1);
        lua_interop::GetFieldProtected(state, -1, "snippet");
        if (lua_isboolean(state, -1) && lua_toboolean(state, -1) != 0) {
          candidate.is_snippet = true;
        }
        lua_pop(state, 1);
        if (!candidate.label.empty()) {
          results.push_back(std::move(candidate));
        }
        lua_pop(state, 1);
      }
    }
    lua_pop(state, 1);
  }
  return results;
}

std::vector<PluginHost::CodeActionCandidate> QueryCodeActions(
    std::string_view language_id,
    const std::filesystem::path& path,
    std::size_t start_line,
    std::size_t start_column,
    std::size_t end_line,
    std::size_t end_column,
    const std::vector<runtime_types::CodeActionRuntime>& code_action_runtimes,
    const std::function<const runtime_types::PluginInstance*(lua_State*)>& find_plugin_by_state,
    const std::function<void(lua_State*, const std::filesystem::path&)>& push_buffer_context,
    std::string* error_message) {
  std::vector<PluginHost::CodeActionCandidate> results;
  for (const auto& provider : code_action_runtimes) {
    if (provider.language_id != language_id) {
      continue;
    }
    if (static_cast<lua_Integer>(results.size()) >= kMaxAggregateCodeActions) {
      break;
    }
    lua_State* state = provider.state;
    const lua_interop::StackResetGuard stack_guard(state);
    lua_rawgeti(state, LUA_REGISTRYINDEX, provider.provide_ref);
    push_buffer_context(state, path);
    lua_interop::PushRange(state, start_line, start_column, end_line, end_column);
    const runtime_types::PluginInstance* plugin = find_plugin_by_state(state);
    std::string call_error;
    if (plugin == nullptr || !plugin->runtime || !plugin->runtime->PCall(2, 1, &call_error)) {
      lua_interop::AppendProviderFailure(error_message, "code action", provider.id, call_error);
      continue;
    }
    if (lua_istable(state, -1)) {
      const int array_index = lua_absindex(state, -1);
      const lua_Integer remaining =
          kMaxAggregateCodeActions - static_cast<lua_Integer>(results.size());
      const lua_Integer count = std::min<lua_Integer>(
          std::min<lua_Integer>(static_cast<lua_Integer>(lua_rawlen(state, array_index)),
                                 kMaxCodeActions),
          remaining);
      for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(state, array_index, i);
        if (!lua_istable(state, -1)) {
          lua_pop(state, 1);
          continue;
        }
        PluginHost::CodeActionCandidate action;
        action.title = lua_interop::ReadStringField(state, -1, "title");
        action.command = lua_interop::ReadStringField(state, -1, "command");
        lua_interop::GetFieldProtected(state, -1, "arguments");
        if (lua_istable(state, -1)) {
          const int args_index = lua_absindex(state, -1);
          const lua_Integer args_count = std::min<lua_Integer>(
              static_cast<lua_Integer>(lua_rawlen(state, args_index)), kMaxCodeActionArguments);
          for (lua_Integer arg_index = 1; arg_index <= args_count; ++arg_index) {
            lua_rawgeti(state, args_index, arg_index);
            if (auto arg = lua_interop::ToHostString(state, -1)) {
              action.arguments.push_back(std::move(*arg));
            }
            lua_pop(state, 1);
          }
        }
        lua_pop(state, 1);
        if (!action.title.empty()) {
          results.push_back(std::move(action));
        }
        lua_pop(state, 1);
      }
    }
    lua_pop(state, 1);
  }
  return results;
}

bool DiscoverTests(
    std::string_view provider_id,
    const std::filesystem::path& path,
    const std::filesystem::path& current_project_root,
    const std::vector<runtime_types::TestProviderRuntime>& test_provider_runtimes,
    const std::function<const runtime_types::PluginInstance*(lua_State*)>& find_plugin_by_state,
    const std::function<void(lua_State*, const std::filesystem::path&)>& push_buffer_context,
    const std::function<std::filesystem::path(const std::filesystem::path&,
                                              const std::filesystem::path&)>&
        resolve_runtime_path,
    std::vector<PluginHost::TestCase>* tests,
    std::string* error_message) {
  const auto it =
      std::find_if(test_provider_runtimes.begin(), test_provider_runtimes.end(),
                   [provider_id](const auto& provider) { return provider.id == provider_id; });
  if (it == test_provider_runtimes.end()) {
    return util::Fail(error_message, "unknown test provider: " + std::string(provider_id));
  }
  if (it->discover_ref == LUA_NOREF || it->discover_ref == LUA_REFNIL) {
    return true;
  }

  lua_State* state = it->state;
  const lua_interop::StackResetGuard stack_guard(state);
  const runtime_types::PluginInstance* plugin = find_plugin_by_state(state);
  lua_rawgeti(state, LUA_REGISTRYINDEX, it->discover_ref);
  push_buffer_context(state, path);
  std::string call_error;
  if (plugin == nullptr || !plugin->runtime || !plugin->runtime->PCall(1, 1, &call_error)) {
    if (error_message != nullptr) {
      *error_message =
          "test discovery provider '" + std::string(provider_id) + "' failed: " + call_error;
    }
    return false;
  }
  if (lua_istable(state, -1)) {
    const int array_index = lua_absindex(state, -1);
    const lua_Integer count = std::min<lua_Integer>(
        static_cast<lua_Integer>(lua_rawlen(state, array_index)), kMaxDiscoveredTests);
    for (lua_Integer i = 1; i <= count; ++i) {
      lua_rawgeti(state, array_index, i);
      if (!lua_istable(state, -1)) {
        lua_pop(state, 1);
        continue;
      }
      PluginHost::TestCase test;
      test.id = lua_interop::ReadStringField(state, -1, "id");
      test.label = lua_interop::ReadStringField(state, -1, "label");
      const std::string file = lua_interop::ReadStringField(state, -1, "file");
      if (!file.empty()) {
        test.file = resolve_runtime_path(current_project_root, std::filesystem::path(file));
      } else {
        test.file = path.lexically_normal();
      }
      test.parent_id = lua_interop::ReadStringField(state, -1, "parent_id");
      lua_interop::GetFieldProtected(state, -1, "line");
      if (lua_isinteger(state, -1)) {
        test.line = ReadTestLineOrAbsent(lua_tointeger(state, -1));
      }
      lua_pop(state, 1);
      if (!test.id.empty()) {
        tests->push_back(std::move(test));
      }
      lua_pop(state, 1);
    }
  }
  lua_pop(state, 1);
  return true;
}

bool RunTests(
    std::string_view provider_id,
    const std::vector<std::string>& test_ids,
    const std::vector<runtime_types::TestProviderRuntime>& test_provider_runtimes,
    const std::function<const runtime_types::PluginInstance*(lua_State*)>& find_plugin_by_state,
    std::vector<PluginHost::TestRunResult>* results,
    std::string* error_message) {
  const auto it =
      std::find_if(test_provider_runtimes.begin(), test_provider_runtimes.end(),
                   [provider_id](const auto& provider) { return provider.id == provider_id; });
  if (it == test_provider_runtimes.end()) {
    return util::Fail(error_message, "unknown test provider: " + std::string(provider_id));
  }
  if (it->run_ref == LUA_NOREF || it->run_ref == LUA_REFNIL) {
    return util::Fail(error_message, "test provider '" + std::string(provider_id) + "' does not support run");
  }

  lua_State* state = it->state;
  const lua_interop::StackResetGuard stack_guard(state);
  const runtime_types::PluginInstance* plugin = find_plugin_by_state(state);
  lua_rawgeti(state, LUA_REGISTRYINDEX, it->run_ref);
  lua_createtable(state, static_cast<int>(test_ids.size()), 0);
  for (std::size_t i = 0; i < test_ids.size(); ++i) {
    lua_pushlstring(state, test_ids[i].c_str(), test_ids[i].size());
    lua_rawseti(state, -2, static_cast<lua_Integer>(i + 1));
  }
  std::string call_error;
  if (plugin == nullptr || !plugin->runtime || !plugin->runtime->PCall(1, 1, &call_error)) {
    if (error_message != nullptr) {
      *error_message = "test provider '" + std::string(provider_id) + "' run failed: " + call_error;
    }
    return false;
  }
  if (lua_istable(state, -1)) {
    const int array_index = lua_absindex(state, -1);
    const lua_Integer count = std::min<lua_Integer>(
        static_cast<lua_Integer>(lua_rawlen(state, array_index)), kMaxTestRunResults);
    for (lua_Integer i = 1; i <= count; ++i) {
      lua_rawgeti(state, array_index, i);
      if (!lua_istable(state, -1)) {
        lua_pop(state, 1);
        continue;
      }
      PluginHost::TestRunResult result;
      result.test_id = lua_interop::ReadStringField(state, -1, "test_id");
      result.state = lua_interop::ReadStringField(state, -1, "state");
      result.message = lua_interop::ReadStringField(state, -1, "message");
      lua_interop::GetFieldProtected(state, -1, "duration_ms");
      if (lua_isinteger(state, -1)) {
        result.duration_ms = ClampDurationMs(lua_tointeger(state, -1));
      }
      lua_pop(state, 1);
      if (!result.test_id.empty()) {
        results->push_back(std::move(result));
      }
      lua_pop(state, 1);
    }
  }
  lua_pop(state, 1);
  return true;
}

bool ExecuteCommand(
    std::string_view name,
    const std::vector<std::string>& args,
    const std::unordered_map<std::string, runtime_types::PluginCommand>& commands,
    const std::function<const runtime_types::PluginInstance*(lua_State*)>& find_plugin_by_state,
    const std::function<void(lua_State*)>& push_plugin_context,
    std::string* error_message,
    std::string* feedback) {
  if (feedback != nullptr) {
    feedback->clear();
  }
  const auto it = commands.find(std::string(name));
  if (it == commands.end()) {
    util::ClearError(error_message);
    return false;
  }

  lua_State* state = it->second.state;
  const lua_interop::StackResetGuard stack_guard(state);
  const runtime_types::PluginInstance* plugin = find_plugin_by_state(state);
  lua_rawgeti(state, LUA_REGISTRYINDEX, it->second.function_ref);
  push_plugin_context(state);
  lua_createtable(state, static_cast<int>(args.size()), 0);
  for (std::size_t i = 0; i < args.size(); ++i) {
    lua_pushstring(state, args[i].c_str());
    lua_rawseti(state, -2, static_cast<lua_Integer>(i + 1));
  }

  std::string call_error;
  if (plugin == nullptr || !plugin->runtime || !plugin->runtime->PCall(2, 1, &call_error)) {
    return util::Fail(error_message, "plugin command '" + std::string(name) + "' failed: " + call_error);
  }
  if (feedback != nullptr) {
    if (lua_isstring(state, -1)) {
      *feedback = lua_tostring(state, -1);
    } else if (lua_istable(state, -1)) {
      *feedback = lua_interop::ReadStringField(state, -1, "message");
    }
  }
  util::ClearError(error_message);
  return true;
}

bool RunSaveParticipants(
    const std::filesystem::path& path,
    std::string* text,
    const std::vector<runtime_types::SaveParticipantRuntime>& save_participant_runtimes,
    const std::function<const runtime_types::PluginInstance*(lua_State*)>& find_plugin_by_state,
    const std::function<void(lua_State*, const std::filesystem::path&, std::string_view)>&
        push_buffer_context_with_text,
    std::string* error_message) {
  for (const auto& participant : save_participant_runtimes) {
    lua_State* state = participant.state;
    const lua_interop::StackResetGuard stack_guard(state);
    const runtime_types::PluginInstance* plugin = find_plugin_by_state(state);
    lua_rawgeti(state, LUA_REGISTRYINDEX, participant.function_ref);
    push_buffer_context_with_text(state, path, *text);
    std::string call_error;
    if (plugin == nullptr || !plugin->runtime || !plugin->runtime->PCall(1, 1, &call_error)) {
      return util::Fail(error_message, "save participant '" + participant.id + "' failed: " + call_error);
    }
    const auto assign_if_within_limit = [&](const char* updated, std::size_t size) {
      if (updated == nullptr) {
        return;
      }
      if (static_cast<std::uintmax_t>(size) > util::kMaxTextFileBytes) {
        lua_warning(state,
                    "microide: save participant output exceeds the maximum text file "
                    "size; discarding this transform",
                    0);
        return;
      }
      *text = std::string(updated, size);
    };
    if (lua_isstring(state, -1)) {
      std::size_t size = 0;
      const char* updated = lua_tolstring(state, -1, &size);
      assign_if_within_limit(updated, size);
    } else if (lua_istable(state, -1)) {
      lua_interop::GetFieldProtected(state, -1, "text");
      if (lua_isstring(state, -1)) {
        std::size_t size = 0;
        const char* updated = lua_tolstring(state, -1, &size);
        assign_if_within_limit(updated, size);
      }
      lua_pop(state, 1);
    }
    lua_pop(state, 1);
  }
  return true;
}

}

#endif
