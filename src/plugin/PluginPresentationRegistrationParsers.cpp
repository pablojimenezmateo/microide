#include "plugin/PluginPresentationRegistrationParsers.h"

#if MICROIDE_HAS_LUA_PLUGINS

#include <algorithm>
#include <optional>
#include <string>

#include "plugin/PluginLuaInterop.h"
#include "render/ThemeFile.h"
#include "util/StringUtil.h"
#include "util/ErrorOut.h"

namespace microide::plugin::presentation_interop {
namespace {

using lua_interop::ReadOptionalStringField;

constexpr std::size_t kMaxIconRules = 1024;

std::optional<std::string> ReadHostNamespacedId(lua_State* state,
                                                std::string_view plugin_id,
                                                std::string* error_message,
                                                std::string_view kind) {
  auto id_opt = ReadOptionalStringField(state, 1, "id");
  if (!id_opt || id_opt->empty()) {
    util::SetError(error_message, std::string(kind) + " requires id");
    return std::nullopt;
  }
  return std::string(plugin_id) + "." + *id_opt;
}

}

bool RegisterFileIconTheme(lua_State* state,
                           std::string_view plugin_id,
                           std::vector<PluginHost::ContributedFileIconTheme>* themes,
                           std::string* error_message) {
  if (themes == nullptr) {
    return false;
  }
  if (lua_type(state, 1) != LUA_TTABLE) {
    return util::Fail(error_message, "file icon theme registration expects a table argument");
  }
  auto full_id = ReadHostNamespacedId(state, plugin_id, error_message, "file icon theme");
  if (!full_id) {
    return false;
  }
  PluginHost::ContributedFileIconTheme theme;
  theme.id = std::move(*full_id);
  theme.plugin_id = std::string(plugin_id);
  theme.label = ReadOptionalStringField(state, 1, "label").value_or(theme.id);

  lua_interop::GetFieldProtected(state, 1, "rules");
  if (!lua_istable(state, -1)) {
    lua_pop(state, 1);
    lua_interop::GetFieldProtected(state, 1, "icons");
  }
  if (lua_istable(state, -1)) {
    const int rules_index = lua_gettop(state);
    const std::size_t count =
        std::min<std::size_t>(static_cast<std::size_t>(lua_rawlen(state, rules_index)), kMaxIconRules);
    for (std::size_t i = 1; i <= count && theme.rules.size() < kMaxIconRules; ++i) {
      lua_rawgeti(state, rules_index, static_cast<lua_Integer>(i));
      if (lua_istable(state, -1)) {
        PluginHost::ContributedFileIconRule rule;
        auto icon = ReadOptionalStringField(state, -1, "icon");
        auto name = ReadOptionalStringField(state, -1, "name");
        auto ext = ReadOptionalStringField(state, -1, "ext");
        auto color = ReadOptionalStringField(state, -1, "color");
        if (name && !name->empty()) {
          rule.matcher = util::ToLowerAscii(*name);
          rule.match_filename = true;
        } else if (ext && !ext->empty()) {
          std::string e = util::ToLowerAscii(*ext);
          if (!e.empty() && e.front() == '.') {
            e.erase(e.begin());
          }
          rule.matcher = std::move(e);
          rule.match_filename = false;
        }
        rule.icon = icon.value_or(std::string{});
        rule.color = render::ParseHexColor(color.value_or(std::string{}))
                         .value_or(SDL_Color{0xcc, 0xcc, 0xcc, 0xff});
        if (!rule.matcher.empty() && !rule.icon.empty()) {
          theme.rules.push_back(std::move(rule));
        }
      }
      lua_pop(state, 1);
    }
  }
  lua_pop(state, 1);

  if (theme.rules.empty()) {
    return util::Fail(error_message, "file icon theme '" + theme.id + "' declares no rules");
  }
  const auto existing = std::find_if(
      themes->begin(), themes->end(),
      [&](const PluginHost::ContributedFileIconTheme& e) { return e.id == theme.id; });
  if (existing != themes->end()) {
    *existing = std::move(theme);
  } else {
    themes->push_back(std::move(theme));
  }
  return true;
}

}

#endif
