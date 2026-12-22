#include "architecture/PluginArchitectureRules.h"

#include "architecture/ArchitectureFileScanner.h"
#include "architecture/SourcePattern.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace microide::tests::architecture {

RuleResult CheckPluginTranslationUnitSize(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "plugin translation unit size";
  result.hard_fail = true;
  for (const auto& entry : std::filesystem::directory_iterator(repo_root / "src/plugin")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp") {
      continue;
    }
    const std::size_t lines = CountCodeLinesInFile(entry.path());
    if (lines > 800) {
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = 1,
          .message = "plugin translation units should stay at or below 800 code lines "
                     "(comments and blank lines excluded)",
      });
    }
  }
  return result;
}

RuleResult CheckSinglePluginReloadPerActivation(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "single plugin reload per ActivateProjectState";
  result.hard_fail = true;
  const std::filesystem::path service_cpp = repo_root / "src/workspace/services/ProjectCatalogService.cpp";
  if (!RequireRuleTarget(result, service_cpp)) {
    return result;
  }
  const std::string text = ReadText(service_cpp);
  const std::vector<bool> is_code = BuildCodeMask(text);
  const SourcePattern activate_pattern(R"(ProjectCatalogService::ActivateProjectState\s*\([^)]*\)\s*\{)");
  SourceMatch match;
  if (!Search(text, match, activate_pattern)) {
    return result;
  }
  const std::size_t body_start = static_cast<std::size_t>(match.position()) + match.length() - 1;
  std::size_t depth = 0;
  std::size_t body_end = text.size();
  for (std::size_t i = body_start; i < text.size(); ++i) {
    if (i < is_code.size() && !is_code[i]) {
      continue;
    }
    if (text[i] == '{') {
      ++depth;
    } else if (text[i] == '}') {
      --depth;
      if (depth == 0) {
        body_end = i;
        break;
      }
    }
  }
  const SourcePattern reload_pattern(
      R"((reload_plugins_for_current_project|ReloadPluginsForCurrentProject)\s*\()");
  for (SourceMatchIterator it(text.begin() + static_cast<std::ptrdiff_t>(body_start),
                                text.begin() + static_cast<std::ptrdiff_t>(body_end),
                                reload_pattern),
       end;
       it != end; ++it) {
    const std::size_t pos = body_start + static_cast<std::size_t>(it->position());
    if (pos < is_code.size() && !is_code[pos]) {
      continue;
    }
    result.violations.push_back(Violation{
        .path = service_cpp,
        .line = LineNumberAt(text, pos),
        .message = "ActivateProjectState must not call reload_plugins_for_current_project; "
                   "first init goes through initialize_current_project, reactivation through "
                   "refresh_plugin_surfaces_for_reactivation",
    });
  }
  return result;
}

RuleResult CheckEssentialEditorCppModulesDoNotTouchLuaState(
    const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "Lua VM pointers stay out of language/fold/shape helpers";
  result.hard_fail = true;
  const std::array<std::string_view, 4> paths = {
      "src/workspace/WorkspaceLanguageContract.cpp",
      "src/editor/FoldingModel.cpp",
      "src/editor/IndentGuides.cpp",
      "src/editor/SnippetEngine.cpp",
  };
  const SourcePattern lua_pointer(R"(\blua_State\s*\*)");
  for (const std::string_view relative : paths) {
    const std::filesystem::path path = repo_root / relative;
    if (!std::filesystem::exists(path)) {
      result.violations.push_back(Violation{
          .path = path,
          .line = 1,
          .message = "expected editor essential translation unit",
      });
      continue;
    }
    const std::string file_text = ReadRuleTarget(result, path);
    AppendCodeMaskRegexViolations(
        result, path, file_text, lua_pointer,
        "WorkspaceLanguageContract/FoldingModel/IndentGuides/SnippetEngine must stay Lua-free "
        "at the type level (lua_State* leaks implementation coupling)");
  }
  return result;
}


RuleResult CheckNoProjectLocalPluginDiscovery(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "home-only plugin discovery";
  result.hard_fail = true;
  const std::array<std::string_view, 4> forbidden_literals = {
      ".microide/plugins",
      "project_local",
      "project-scope",
      "project-local plugin",
  };
  const SourcePattern discover_with_project_root(
      R"(DiscoverPluginRoots\s*\(\s*[^)]*(current_project_root|project_root|ProjectRoot))");

  const auto scan_file = [&](const std::filesystem::path& path) {
    const std::string text = ReadRuleTarget(result, path);
    const std::vector<bool> is_code = BuildCodeMask(text);
    for (const std::string_view literal : forbidden_literals) {
      for (const std::size_t pos : FindCodeLiteralOccurrences(text, literal)) {
        if (pos < is_code.size() && !is_code[pos]) {
          continue;
        }
        result.violations.push_back(Violation{
            .path = path,
            .line = LineNumberAt(text, pos),
            .message = "plugin discovery must stay home-only; remove project-local seam: " +
                       std::string(literal),
        });
      }
    }
    AppendCodeMaskRegexViolations(
        result, path, text, discover_with_project_root,
        "plugin discovery must not accept a project root for install scanning");
  };

  const std::filesystem::path plugin_dir = repo_root / "src/plugin";
  if (std::filesystem::exists(plugin_dir)) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(plugin_dir)) {
      if (!entry.is_regular_file()) {
        continue;
      }
      const std::string ext = entry.path().extension().string();
      if (ext != ".h" && ext != ".hpp" && ext != ".cpp" && ext != ".inc") {
        continue;
      }
      scan_file(entry.path());
    }
  }

  const std::array<std::string_view, 2> workspace_plugin_files = {
      "src/workspace/WorkspacePluginAssetMonitor.cpp",
      "src/workspace/WorkspacePluginAssetMonitor.h",
  };
  for (const std::string_view relative : workspace_plugin_files) {
    const std::filesystem::path path = repo_root / relative;
    if (std::filesystem::exists(path)) {
      scan_file(path);
    }
  }
  return result;
}

RuleResult CheckPluginLuaErrorDoesNotLongjmpOverCppLocals(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "plugin Lua errors do not longjmp over C++ locals";
  result.hard_fail = true;
  const std::filesystem::path plugin_dir = repo_root / "src/plugin";
  if (!RequireRuleTarget(result, plugin_dir)) {
    return result;
  }
  const SourcePattern lua_error_call(R"(\bluaL_error\s*\()");
  for (const auto& entry : std::filesystem::recursive_directory_iterator(plugin_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string ext = entry.path().extension().string();
    if (ext != ".cpp" && ext != ".inc" && ext != ".h" && ext != ".hpp") {
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, lua_error_call,
        "raise Lua errors via lua_error_util::PushMessage + lua_error after C++ locals "
        "destruct; luaL_error longjmps over them (UB + leak). See src/plugin/LuaError.h");
  }
  return result;
}

RuleResult CheckPluginFieldReadsAreMetamethodProtected(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "plugin field reads are metamethod-protected (no raw lua_getfield/gettable/geti)";
  result.hard_fail = true;
  const std::filesystem::path plugin_dir = repo_root / "src/plugin";
  if (!RequireRuleTarget(result, plugin_dir)) {
    return result;
  }
  const SourcePattern raw_field_read(R"(\blua_get(field|table|i)\s*\()");
  for (const auto& entry : std::filesystem::recursive_directory_iterator(plugin_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string ext = entry.path().extension().string();
    if (ext != ".cpp" && ext != ".inc" && ext != ".h" && ext != ".hpp") {
      continue;
    }
    if (entry.path().filename() == "PluginLuaInterop.cpp") {
      continue;
    }
    if (entry.path().filename() == "LuaBudgetedPatterns.cpp") {
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, raw_field_read,
        "harvest plugin table fields via lua_interop::GetFieldProtected; raw "
        "lua_getfield/lua_gettable/lua_geti invoke __index and can longjmp over live "
        "C++ locals (UB + leak). Indexed reads use lua_rawgeti. See PluginLuaInterop.h");
  }
  return result;
}

RuleResult CheckLuaStaysBehindPluginBoundary(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "lua_State stays behind the src/plugin boundary";
  result.hard_fail = true;
  const std::filesystem::path src_dir = repo_root / "src";
  if (!RequireRuleTarget(result, src_dir)) {
    return result;
  }
  const SourcePattern lua_state_token(R"(\blua_State\b)");
  const SourcePattern lua_header_include(
      R"(#\s*include\s*[<"](?:lua|lualib|lauxlib|luaconf)\.(?:h|hpp)[">])");
  const SourcePattern plugin_header_include(R"(#\s*include\s*"(plugin/[^"]+)\")");

  const auto has_code_match = [](const std::string& text, const std::vector<bool>& is_code,
                                 const SourcePattern& pattern) {
    for (SourceMatchIterator it(text.begin(), text.end(), pattern), end; it != end; ++it) {
      const std::size_t pos = static_cast<std::size_t>(it->position());
      if (pos >= is_code.size() || is_code[pos]) {
        return true;
      }
    }
    return false;
  };

  std::map<std::string, bool> direct_exposure;
  std::map<std::string, std::vector<std::string>> header_includes;
  const std::filesystem::path plugin_dir = src_dir / "plugin";
  if (std::filesystem::exists(plugin_dir)) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(plugin_dir)) {
      if (!entry.is_regular_file()) {
        continue;
      }
      const std::string ext = entry.path().extension().string();
      if (ext != ".h" && ext != ".hpp") {
        continue;
      }
      const std::string key =
          "plugin/" + std::filesystem::relative(entry.path(), plugin_dir).generic_string();
      const std::string text = ReadText(entry.path());
      const std::vector<bool> is_code = BuildCodeMask(text);
      direct_exposure[key] = has_code_match(text, is_code, lua_state_token) ||
                             has_code_match(text, is_code, lua_header_include);
      for (SourceMatchIterator it(text.begin(), text.end(), plugin_header_include), end;
           it != end; ++it) {
        const std::size_t pos = static_cast<std::size_t>(it->position());
        if (pos < is_code.size() && !is_code[pos]) {
          continue;
        }
        header_includes[key].push_back((*it)[1].str());
      }
    }
  }
  std::map<std::string, int> exposure_memo;
  const std::function<bool(const std::string&)> exposes = [&](const std::string& key) -> bool {
    const auto direct = direct_exposure.find(key);
    if (direct == direct_exposure.end()) {
      return true;
    }
    if (direct->second) {
      return true;
    }
    const auto memo = exposure_memo.find(key);
    if (memo != exposure_memo.end()) {
      return memo->second == 1;
    }
    exposure_memo[key] = -1;
    bool exposed = false;
    const auto includes = header_includes.find(key);
    if (includes != header_includes.end()) {
      for (const std::string& next : includes->second) {
        if (exposure_memo.count(next) && exposure_memo[next] == -1) {
          continue;
        }
        if (exposes(next)) {
          exposed = true;
          break;
        }
      }
    }
    exposure_memo[key] = exposed ? 1 : 0;
    return exposed;
  };

  for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string ext = entry.path().extension().string();
    if (ext != ".h" && ext != ".hpp" && ext != ".cpp" && ext != ".inc") {
      continue;
    }
    const std::string generic = entry.path().generic_string();
    if (generic.find("/src/plugin/") != std::string::npos) {
      continue;
    }
    if (generic.ends_with("src/editor/SyntaxDefinitionLoader.cpp")) {
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, lua_state_token,
        "lua_State must stay behind src/plugin (TD-2026-07-16-22); route through the "
        "Lua-free host surfaces (PluginHost.h / PluginThread.h)");
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, lua_header_include,
        "Lua headers must stay behind src/plugin (TD-2026-07-16-22)");
    const std::vector<bool> is_code = BuildCodeMask(text);
    for (SourceMatchIterator it(text.begin(), text.end(), plugin_header_include), end;
         it != end; ++it) {
      const std::size_t pos = static_cast<std::size_t>(it->position());
      if (pos < is_code.size() && !is_code[pos]) {
        continue;
      }
      const std::string included = (*it)[1].str();
      if (exposes(included)) {
        result.violations.push_back(Violation{
            .path = entry.path(),
            .line = LineNumberAt(text, pos),
            .message = "includes Lua-exposing plugin header \"" + included +
                       "\"; outward-facing plugin headers must stay Lua-free at the type "
                       "level (TD-2026-07-16-22)",
        });
      }
    }
  }
  return result;
}

RuleResult CheckCoreIsNetworkFree(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "core binary is network-free";
  result.hard_fail = true;
  const std::filesystem::path src_dir = repo_root / "src";
  if (!RequireRuleTarget(result, src_dir)) {
    return result;
  }
  const SourcePattern network_client(
      R"((curl_easy|curl_global|curl/curl\.h|libcurl|gethostbyname|getaddrinfo|openssl/|SSL_CTX|SSL_connect|<arpa/inet|httplib|cpr::|boost/asio|<asio))");
  for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string ext = entry.path().extension().string();
    if (ext != ".cpp" && ext != ".inc" && ext != ".h" && ext != ".hpp") {
      continue;
    }
    if (entry.path().generic_string().find("/src/mobile/") != std::string::npos) {
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, network_client,
        "the core binary must not link or call a network client (HTTP/TLS/DNS); plugins "
        "reach the network in their own sandboxed subprocess and the host consumes only "
        "their local output. See the network-isolation guarantee in CLAUDE.md / the plan.");
  }
  return result;
}

RuleResult CheckNoUnwiredMcpScaffolding(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "no unwired contribution scaffolding in src/plugin";
  result.hard_fail = true;
  const std::filesystem::path plugin_dir = repo_root / "src/plugin";
  if (!RequireRuleTarget(result, plugin_dir)) {
    return result;
  }
  const SourcePattern stub_token(
      R"(\b(Mcp|McpTool|RegisterMcpTool|InvokeMcpTool|AiProvider|ExternalAgent)\b)");
  for (const auto& entry : std::filesystem::recursive_directory_iterator(plugin_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string ext = entry.path().extension().string();
    if (ext != ".cpp" && ext != ".inc" && ext != ".h" && ext != ".hpp") {
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, stub_token,
        "a never-dispatched contribution stub (MCP tool / AI provider / external agent) was "
        "deleted as dead code; do not re-add unwired scaffolding. A real feature needs a "
        "Lua-API registry verb, host runtime storage, teardown wiring, and a consumer.");
  }
  return result;
}

const std::vector<NamedRule>& PluginArchitectureRuleList() {
  static const std::vector<NamedRule> rules = {
      {"CheckNoProjectLocalPluginDiscovery", CheckNoProjectLocalPluginDiscovery},
      {"CheckSinglePluginReloadPerActivation", CheckSinglePluginReloadPerActivation},
      {"CheckEssentialEditorCppModulesDoNotTouchLuaState",
       CheckEssentialEditorCppModulesDoNotTouchLuaState},
      {"CheckPluginTranslationUnitSize", CheckPluginTranslationUnitSize},
      {"CheckPluginLuaErrorDoesNotLongjmpOverCppLocals",
       CheckPluginLuaErrorDoesNotLongjmpOverCppLocals},
      {"CheckPluginFieldReadsAreMetamethodProtected", CheckPluginFieldReadsAreMetamethodProtected},
      {"CheckLuaStaysBehindPluginBoundary", CheckLuaStaysBehindPluginBoundary},
      {"CheckCoreIsNetworkFree", CheckCoreIsNetworkFree},
      {"CheckNoUnwiredMcpScaffolding", CheckNoUnwiredMcpScaffolding},
  };
  return rules;
}

std::vector<RuleResult> RunPluginArchitectureRules(const std::filesystem::path& repo_root) {
  std::vector<RuleResult> results;
  results.reserve(PluginArchitectureRuleList().size());
  for (const NamedRule& rule : PluginArchitectureRuleList()) {
    results.push_back(rule.fn(repo_root));
  }
  return results;
}

}
