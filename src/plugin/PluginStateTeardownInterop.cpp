#include "plugin/PluginStateTeardownInterop.h"

#if MICROIDE_HAS_LUA_PLUGINS

#include <algorithm>
#include <cstddef>

#include "plugin/PluginRegistryInterop.h"
#include "util/InvokeIfSet.h"

namespace microide::plugin::state_teardown_interop {

void ClearPluginPublications(const runtime_types::PluginInstance* plugin,
                             const PluginHost::Callbacks& callbacks) {
  if (plugin == nullptr || plugin->id.empty()) {
    return;
  }
  util::InvokeIfSet(callbacks.clear_owner_diagnostics, plugin->id);
  util::InvokeIfSet(callbacks.clear_owner_decorations, plugin->id);
  util::InvokeIfSet(callbacks.clear_owner_surfaces, plugin->id);
  util::InvokeIfSet(callbacks.clear_ghost_text, plugin->id);
}

void DestroyPluginState(runtime_types::PluginInstance* plugin) {
  if (plugin == nullptr || plugin->state == nullptr) {
    return;
  }

  auto unref = [&](int* ref) {
    if (*ref != LUA_NOREF && *ref != LUA_REFNIL) {
      luaL_unref(plugin->state, LUA_REGISTRYINDEX, *ref);
      *ref = LUA_NOREF;
    }
  };
  unref(&plugin->setup_ref);
  unref(&plugin->on_project_open_ref);
  unref(&plugin->on_project_close_ref);
  unref(&plugin->on_buffer_open_ref);
  unref(&plugin->on_buffer_save_ref);
  unref(&plugin->on_buffer_change_ref);
  unref(&plugin->on_cursor_move_ref);
  unref(&plugin->on_selection_change_ref);
  unref(&plugin->on_buffer_close_ref);
  unref(&plugin->shutdown_ref);
  plugin->runtime.reset();
  plugin->state = nullptr;
}

namespace {

void Unref(lua_State* state, int ref) {
  if (ref != LUA_NOREF && ref != LUA_REFNIL) {
    luaL_unref(state, LUA_REGISTRYINDEX, ref);
  }
}

template <typename Entry>
void ReleaseRefs(const Entry& entry) {
  if constexpr (requires { entry.function_ref; }) {
    Unref(entry.state, entry.function_ref);
  }
  if constexpr (requires { entry.provide_ref; }) {
    Unref(entry.state, entry.provide_ref);
  }
  if constexpr (requires { entry.snapshot_ref; }) {
    Unref(entry.state, entry.snapshot_ref);
  }
  if constexpr (requires { entry.confirm_ref; }) {
    Unref(entry.state, entry.confirm_ref);
    Unref(entry.state, entry.toggle_ref);
  }
  if constexpr (requires { entry.discover_ref; }) {
    Unref(entry.state, entry.discover_ref);
    Unref(entry.state, entry.run_ref);
  }
  if constexpr (requires { entry.login_ref; }) {
    Unref(entry.state, entry.login_ref);
    Unref(entry.state, entry.refresh_ref);
    Unref(entry.state, entry.logout_ref);
  }
}

template <typename Visit>
void ForEachOrderedList(const ContributionLists& lists, Visit&& visit) {
  visit(*lists.menu_entries);
  visit(*lists.keybindings);
  visit(*lists.settings);
  visit(*lists.status_item_order);
  visit(*lists.formatters);
  visit(*lists.save_participants);
  visit(*lists.virtual_documents);
  visit(*lists.save_participant_runtimes);
  visit(*lists.completions);
  visit(*lists.completion_runtimes);
  visit(*lists.code_actions);
  visit(*lists.code_action_runtimes);
  visit(*lists.language_query_runtimes);
  visit(*lists.language_servers);
  visit(*lists.debug_adapters);
  visit(*lists.launch_configs);
  visit(*lists.tasks);
  visit(*lists.tools);
  visit(*lists.test_providers);
  visit(*lists.test_provider_runtimes);
  visit(*lists.scm_providers);
  visit(*lists.scm_provider_runtimes);
  visit(*lists.annotation_providers);
  visit(*lists.annotation_provider_runtimes);
  visit(*lists.auth_providers);
  visit(*lists.auth_provider_runtimes);
  visit(*lists.bracket_sets);
  visit(*lists.comment_markers);
  visit(*lists.indent_rules);
  visit(*lists.snippets);
  visit(*lists.file_icon_themes);
}

template <typename Entries, typename Gone>
void EraseReleasing(Entries& entries, Gone&& gone) {
  std::erase_if(entries, [&](const auto& entry) {
    if (!gone(entry)) {
      return false;
    }
    if constexpr (requires { entry.second; }) {
      ReleaseRefs(entry.second);
    } else {
      ReleaseRefs(entry);
    }
    return true;
  });
}

void RebuildNameLists(const ContributionLists& lists) {
  registry_interop::RebuildCommandNames(*lists.commands, lists.command_names);
  registry_interop::RebuildSidebarProviders(*lists.sidebars, lists.sidebar_providers);
  std::erase_if(*lists.hover_provider_order, [&](const std::string& id) { return !lists.hovers->contains(id); });
}

template <typename Entries>
std::unordered_set<std::string> KeysOf(const Entries& entries) {
  std::unordered_set<std::string> keys;
  for (const auto& entry : entries) {
    keys.insert(entry.first);
  }
  return keys;
}

}

void UnregisterContributionsForState(lua_State* state, const runtime_types::PluginInstance* plugin,
                                     const ContributionLists& lists) {
  const auto of_state = [state](const auto& entry) { return entry.second.state == state; };
  EraseReleasing(*lists.commands, of_state);
  EraseReleasing(*lists.sidebars, of_state);
  EraseReleasing(*lists.hovers, of_state);
  RebuildNameLists(lists);
  if (plugin == nullptr) {
    return;
  }
  const std::string plugin_id = plugin->id;
  EraseReleasing(*lists.status_items, [&](const auto& entry) { return entry.second.plugin_id == plugin_id; });
  ForEachOrderedList(lists, [&](auto& entries) {
    EraseReleasing(entries, [&](const auto& entry) { return entry.plugin_id == plugin_id; });
  });
}

ContributionMarks MarkContributions(const ContributionLists& lists) {
  ContributionMarks marks{
      .list_sizes = {},
      .commands = KeysOf(*lists.commands),
      .sidebars = KeysOf(*lists.sidebars),
      .hovers = KeysOf(*lists.hovers),
      .status_items = KeysOf(*lists.status_items),
  };
  ForEachOrderedList(lists, [&](const auto& entries) { marks.list_sizes.push_back(entries.size()); });
  return marks;
}

void RemoveContributionsSince(const ContributionMarks& marks, const ContributionLists& lists) {
  const auto not_in = [](const std::unordered_set<std::string>& keys) {
    return [&keys](const auto& entry) { return !keys.contains(entry.first); };
  };
  EraseReleasing(*lists.commands, not_in(marks.commands));
  EraseReleasing(*lists.sidebars, not_in(marks.sidebars));
  EraseReleasing(*lists.hovers, not_in(marks.hovers));
  EraseReleasing(*lists.status_items, not_in(marks.status_items));
  RebuildNameLists(lists);
  std::size_t list = 0;
  ForEachOrderedList(lists, [&](auto& entries) {
    const auto first_removed = entries.begin() + static_cast<std::ptrdiff_t>(marks.list_sizes[list++]);
    std::for_each(first_removed, entries.end(), [](const auto& entry) { ReleaseRefs(entry); });
    entries.erase(first_removed, entries.end());
  });
}

}

#endif
