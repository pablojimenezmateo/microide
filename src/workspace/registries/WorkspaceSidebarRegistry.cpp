#include "workspace/registries/WorkspaceSidebarRegistry.h"

#include <algorithm>
#include <array>
#include <string_view>

#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspaceUiText.h"

namespace microide::workspace {

std::span<const SidebarViewSpec> BuiltinSidebarViewSpecs() {
  static const auto kSpecs = std::to_array<SidebarViewSpec>({
      SidebarViewSpec{"agents", "Agents", SidebarMode::Agents, true},
      SidebarViewSpec{"tree", "Files", SidebarMode::Tree},
      SidebarViewSpec{"search", "Search", SidebarMode::Search, false, ActionId::ProjectSearch, "sidebar.rail.search"},
      SidebarViewSpec{"git", "Changes", SidebarMode::Git, false, ActionId::SidebarShow, "sidebar.rail.changes"},
      SidebarViewSpec{"problems", "Problems", SidebarMode::Problems, false, ActionId::SidebarShow,
                      "sidebar.rail.problems"},
      SidebarViewSpec{"tests", "Tests", SidebarMode::Tests, false, ActionId::SidebarShow, "sidebar.rail.tests"},
      SidebarViewSpec{"outline", "Outline", SidebarMode::Outline, false, ActionId::SidebarShow,
                      "sidebar.rail.outline"},
      SidebarViewSpec{"notes", kNotesPlaceName, SidebarMode::Notes, false, ActionId::SidebarShow,
                      "sidebar.rail.notes"},
      SidebarViewSpec{"host-changes", "Changed on Host", SidebarMode::HostChanges,
                      true},
      SidebarViewSpec{"host", "Host", SidebarMode::Host, true},
      SidebarViewSpec{"conflicts", "Conflicts", SidebarMode::Conflicts, true},
  });
  return kSpecs;
}

const SidebarViewSpec* FindBuiltinSidebarView(std::string_view id) {
  const auto specs = BuiltinSidebarViewSpecs();
  const auto it = std::find_if(specs.begin(), specs.end(),
                               [id](const SidebarViewSpec& spec) {
                                 return spec.id == id;
                               });
  return it == specs.end() ? nullptr : &(*it);
}

const SidebarViewSpec* FindBuiltinSidebarView(SidebarMode mode) {
  const auto specs = BuiltinSidebarViewSpecs();
  const auto it = std::find_if(specs.begin(), specs.end(),
                               [mode](const SidebarViewSpec& spec) {
                                 return spec.mode == mode;
                               });
  return it == specs.end() ? nullptr : &(*it);
}

std::vector<SidebarViewInfo> SidebarViews(const plugin::PluginHost& plugin_host) {
  std::vector<SidebarViewInfo> views;
  const auto builtins = BuiltinSidebarViewSpecs();
  const auto& plugin_providers = plugin_host.SidebarProviders();
  views.reserve(builtins.size() + plugin_providers.size());
  for (const SidebarViewSpec& spec : builtins) {
    views.push_back(SidebarViewInfo{
        .id = spec.id,
        .label = spec.label,
        .mode = spec.mode,
    });
  }
  for (const auto& provider : plugin_providers) {
    views.push_back(SidebarViewInfo{
        .id = provider.id,
        .label = provider.label,
        .mode = SidebarMode::Plugin,
    });
  }
  return views;
}

std::optional<SidebarViewInfo> FindSidebarView(std::string_view id,
                                               const plugin::PluginHost& plugin_host) {
  if (const SidebarViewSpec* builtin = FindBuiltinSidebarView(id); builtin != nullptr) {
    return SidebarViewInfo{
        .id = builtin->id,
        .label = builtin->label,
        .mode = builtin->mode,
    };
  }

  if (const auto* plugin_view = plugin_host.FindSidebarProvider(id); plugin_view != nullptr) {
    return SidebarViewInfo{
        .id = plugin_view->id,
        .label = plugin_view->label,
        .mode = SidebarMode::Plugin,
    };
  }

  return std::nullopt;
}

SidebarViewRequest ParseSidebarViewRequest(const std::vector<std::string>& args,
                                          const plugin::PluginHost& plugin_host) {
  SidebarViewRequest request;
  if (args.empty()) {
    return request;
  }

  request.view = FindSidebarView(args.front(), plugin_host);
  if (!request.view.has_value()) {
    return request;
  }

  switch (request.view->mode) {
    case SidebarMode::Tree:
      request.root =
          args.size() > 1 ? std::filesystem::path(args[1]) : std::filesystem::path{};
      break;
    case SidebarMode::Search:
      request.query = JoinCommandArguments(args, 1);
      break;
    case SidebarMode::Git:
    case SidebarMode::None:
    case SidebarMode::Plugin:
    case SidebarMode::Problems:
    case SidebarMode::Tests:
    case SidebarMode::Outline:
    case SidebarMode::HostChanges:
    case SidebarMode::Host:
    case SidebarMode::Conflicts:
    case SidebarMode::Agents:
    case SidebarMode::Notes:
      break;
  }

  return request;
}

namespace {

template <typename Keep>
OrderedSidebarViewList ListedSidebarViews(const plugin::PluginHost& plugin_host, Keep&& keep) {
  const auto builtins = BuiltinSidebarViewSpecs();
  const auto& plugin_providers = plugin_host.SidebarProviders();
  OrderedSidebarViewList result;
  result.reserve(builtins.size() + plugin_providers.size());
  for (const SidebarViewSpec& spec : builtins) {
    if (!spec.contextual && keep(spec.id)) {
      result.push_back(SidebarViewInfo{.id = spec.id, .label = spec.label, .mode = spec.mode});
    }
  }
  for (const auto& provider : plugin_providers) {
    if (keep(provider.id)) {
      result.push_back(SidebarViewInfo{.id = provider.id, .label = provider.label, .mode = SidebarMode::Plugin});
    }
  }
  return result;
}

}

OrderedSidebarViewList OrderedSidebarViews(const plugin::PluginHost& plugin_host) {
  return ListedSidebarViews(plugin_host, [](std::string_view) { return true; });
}

OrderedSidebarViewList RailSidebarViews(const plugin::PluginHost& plugin_host,
                                        std::span<const std::string_view> hidden,
                                        std::string_view shown_view_id) {
  return ListedSidebarViews(plugin_host, [&](std::string_view id) {
    return id == shown_view_id || std::ranges::find(hidden, id) == hidden.end();
  });
}

}
