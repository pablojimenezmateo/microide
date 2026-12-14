#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "util/SmallVector.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

struct SidebarViewSpec {
  std::string_view id;
  std::string_view label;
  SidebarMode mode = SidebarMode::None;
  bool contextual = false;
  ActionId opened_by = ActionId::SidebarShow;
  std::string_view rail_setting = {};
};

struct SidebarViewInfo {
  std::string_view id;
  std::string_view label;
  SidebarMode mode = SidebarMode::None;
};

struct SidebarViewRequest {
  std::optional<SidebarViewInfo> view;
  std::filesystem::path root;
  std::string query;
};

std::span<const SidebarViewSpec> BuiltinSidebarViewSpecs();
const SidebarViewSpec* FindBuiltinSidebarView(std::string_view id);
const SidebarViewSpec* FindBuiltinSidebarView(SidebarMode mode);
std::vector<SidebarViewInfo> SidebarViews(const plugin::PluginHost& plugin_host);
std::optional<SidebarViewInfo> FindSidebarView(std::string_view id,
                                               const plugin::PluginHost& plugin_host);

inline SidebarMode SidebarModeForViewId(std::string_view view_id,
                                        const plugin::PluginHost& plugin_host) {
  if (view_id.empty()) {
    return SidebarMode::None;
  }
  const auto view = FindSidebarView(view_id, plugin_host);
  return view.has_value() ? view->mode : SidebarMode::None;
}
SidebarViewRequest ParseSidebarViewRequest(const std::vector<std::string>& args,
                                          const plugin::PluginHost& plugin_host);

using OrderedSidebarViewList = util::SmallVector<SidebarViewInfo, 16>;
using HiddenRailPlaces = util::SmallVector<std::string_view, 8>;

OrderedSidebarViewList OrderedSidebarViews(const plugin::PluginHost& plugin_host);

template <typename SettingShown>
HiddenRailPlaces HiddenRailPlacesFromSettings(SettingShown&& shown) {
  HiddenRailPlaces hidden;
  for (const SidebarViewSpec& spec : BuiltinSidebarViewSpecs()) {
    if (!spec.rail_setting.empty() && !shown(spec.rail_setting)) {
      hidden.push_back(spec.id);
    }
  }
  return hidden;
}

OrderedSidebarViewList RailSidebarViews(const plugin::PluginHost& plugin_host,
                                        std::span<const std::string_view> hidden,
                                        std::string_view shown_view_id);

}
