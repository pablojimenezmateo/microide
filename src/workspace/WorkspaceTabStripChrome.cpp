#include "workspace/state/WorkspaceAgentState.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/WorkspaceTabStripChrome.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "util/Fnv1a.h"
#include "workspace/services/LayoutModeService.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/coordinators/WorkspaceTabCoordinator.h"

namespace {

std::uint64_t EditorTabsLabelFingerprint(
    const microide::workspace::EditorGroup& group) {
  std::uint64_t fingerprint = microide::util::kFnv1aOffsetBasis;
  for (const auto& tab : group.open_tabs) {
    fingerprint = microide::util::Fnv1aByte(
        fingerprint, microide::workspace::TabCountsAsUnsaved(tab) ? 1u : 0u);
    fingerprint = microide::util::Fnv1aBytes(fingerprint, tab.title);
    fingerprint = microide::util::Fnv1aByte(fingerprint, 0u);
    fingerprint = microide::util::Fnv1aByte(fingerprint, static_cast<std::uint8_t>(tab.kind));
    fingerprint = microide::util::Fnv1aBytes(fingerprint, tab.path.native());
    if (tab.compare.has_value()) {
      fingerprint = microide::util::Fnv1aBytes(fingerprint, tab.compare->left_label);
      fingerprint = microide::util::Fnv1aBytes(fingerprint, tab.compare->right_label);
    }
    if (tab.merge.has_value()) {
      fingerprint = microide::util::Fnv1aBytes(fingerprint, tab.merge->incoming_label);
      fingerprint = microide::util::Fnv1aBytes(fingerprint, tab.merge->current_label);
    }
  }
  return fingerprint;
}

}

namespace microide::workspace {

namespace {

SDL_Color ProjectTabBadgeColor(const ProjectWorkspaceState& state,
                               const std::filesystem::path& root) {
  return ResolveProjectTabBadgeColor(state, root);
}

}

void WorkspaceTabStripChrome::Configure(WorkspaceContext& context,
                                        TabStripService& tab_strip_service,
                                        LayoutModeService& layout_mode_service,
                                        WorkspaceOutputChannels& output_channels,
                                        Operations operations) {
  context_ = &context;
  tab_strip_service_ = &tab_strip_service;
  layout_mode_service_ = &layout_mode_service;
  output_channels_ = &output_channels;
  operations_ = std::move(operations);
}

std::uint64_t WorkspaceTabStripChrome::ComputeProjectStripFingerprint() const {
  const ProjectCatalogState& catalog = context_->project_catalog;
  std::uint64_t fingerprint = util::kFnv1aOffsetBasis;
  fingerprint = util::Fnv1aValue(fingerprint, catalog.entries.size());
  fingerprint = util::Fnv1aValue(
      fingerprint, static_cast<std::uint64_t>(layout_mode_service_->CurrentMode()));
  fingerprint = util::Fnv1aValue(fingerprint, tab_strip_service_->GeometryEpoch());
  for (std::size_t i = 0; i < catalog.entries.size(); ++i) {
    const std::filesystem::path& root = operations_.project_catalog_root(i);
    fingerprint = util::Fnv1aBytes(fingerprint, root.native());
    fingerprint = util::Fnv1aValue(
        fingerprint,
        TabCoordinator::ProjectHasDirtyTab(catalog, context_->current_project_state, i) ? 1u : 0u);
    const bool is_active_project =
        !context_->current_project_state.root.empty() && i == catalog.active_index;
    const ProjectWorkspaceState* project = is_active_project ? &context_->current_project_state
                                                             : operations_.project_catalog_entry(i);
    std::uint64_t color_key = 0;
    if (project != nullptr && project->project_base_color.has_value()) {
      const SDL_Color color = *project->project_base_color;
      color_key = 1ull | (static_cast<std::uint64_t>(color.r) << 8) |
                  (static_cast<std::uint64_t>(color.g) << 16) |
                  (static_cast<std::uint64_t>(color.b) << 24) |
                  (static_cast<std::uint64_t>(color.a) << 32);
    }
    fingerprint = util::Fnv1aValue(fingerprint, color_key);
    fingerprint = util::Fnv1aValue(
        fingerprint,
        (!is_active_project && project != nullptr && TerminalPanelService::HasUnseenTerminalActivity(*project) ? 1u : 0u) |
            (project != nullptr && TerminalTabsNeedYou(project->terminal_tabs) ? 2u : 0u));
    std::uint64_t remote_key = 0;
    if (context_->ProjectCatalogId(i).IsRemote()) {
      remote_key = 1u + (project != nullptr
                             ? static_cast<std::uint64_t>(editor::WorstRemoteStage(project->remote_status))
                             : static_cast<std::uint64_t>(editor::WelcomeStageState::Active));
    }
    fingerprint = util::Fnv1aValue(fingerprint, remote_key);
    fingerprint = util::Fnv1aValue(fingerprint, project != nullptr ? project->remote_status_revision : 0u);
  }
  return fingerprint;
}

const WorkspaceTabStripChrome::ProjectStripSourceCache&
WorkspaceTabStripChrome::RefreshProjectStripSources() const {
  ProjectStripSourceCache& sources = project_strip_sources_;
  const std::uint64_t fingerprint = ComputeProjectStripFingerprint();
  if (sources.valid && sources.fingerprint == fingerprint) {
    return sources;
  }

  const std::size_t entry_count = context_->project_catalog.entries.size();
  sources.fingerprint = fingerprint;
  sources.widths.clear();
  sources.display_titles.clear();
  sources.tooltip_labels.clear();
  sources.badge_styles.clear();
  sources.widths.reserve(entry_count);
  sources.display_titles.reserve(entry_count);
  sources.tooltip_labels.reserve(entry_count);
  sources.badge_styles.reserve(entry_count);
  for (std::size_t i = 0; i < entry_count; ++i) {
    const project::ProjectId& id = context_->ProjectCatalogId(i);
    const std::filesystem::path& root = operations_.project_catalog_root(i);
    const bool is_active_project =
        !context_->current_project_state.root.empty() &&
        i == context_->project_catalog.active_index;
    const ProjectWorkspaceState* project = is_active_project ? &context_->current_project_state
                                                             : operations_.project_catalog_entry(i);
    std::string secondary_title;
    std::optional<editor::WelcomeStageState> remote_state;
    if (const project::ProjectId::Remote* remote = id.remote(); remote != nullptr) {
      secondary_title = std::string(kFactSeparator) + remote->host;
      remote_state = project != nullptr ? editor::WorstRemoteStage(project->remote_status)
                                        : editor::WelcomeStageState::Active;
    }
    if (project != nullptr && project->root_missing) {
      secondary_title = std::string(kFactSeparator) + "folder missing";
    }
    sources.display_titles.push_back(operations_.project_tab_display_title(i));
    sources.tooltip_labels.push_back(operations_.project_tab_tooltip_label(i));
    sources.widths.push_back(tab_strip_service_->MeasureProjectTabWidth(
        sources.display_titles.back(), secondary_title, operations_.measure_width));
    sources.badge_styles.push_back(ProjectTabBadgeStyle{
        .text = tab_strip_service_->BuildProjectBadgeText(id.Label()),
        .color = project != nullptr ? ProjectTabBadgeColor(*project, root)
                                    : DefaultProjectBaseColor(root),
        .show_badge = layout_mode_service_->CurrentMode() != LayoutMode::Compact,
        .secondary_title = std::move(secondary_title),
        .remote_state = remote_state,
        .needs_you = project != nullptr && TerminalTabsNeedYou(project->terminal_tabs),
        .unseen_activity =
            !is_active_project && project != nullptr && TerminalPanelService::HasUnseenTerminalActivity(*project),
        .dirty = TabCoordinator::ProjectHasDirtyTab(context_->project_catalog, context_->current_project_state, i),
    });
  }
  ++sources.version;
  sources.valid = true;
  visible_project_tabs_cache_.valid = false;
  return sources;
}

void WorkspaceTabStripChrome::EnsureActiveProjectVisible() {
  if (context_->project_catalog.entries.empty()) {
    context_->project_catalog.tab_scroll_index = 0;
    return;
  }

  const ProjectStripSourceCache& sources = RefreshProjectStripSources();
  const auto window_rect = operations_.current_window_rect();
  const float strip_width = window_rect.has_value() ? window_rect->w : 1440.0f;
  tab_strip_service_->EnsureActiveProjectVisible(context_->project_catalog, strip_width,
                                                 sources.widths);
}

const std::vector<VisibleStripTab>& WorkspaceTabStripChrome::ComputeVisibleProjectTabs(
    const SDL_FRect& project_tab_strip) const {
  VisibleProjectTabsCache& cache = visible_project_tabs_cache_;
  const ProjectCatalogState& catalog = context_->project_catalog;
  if (catalog.entries.empty()) {
    cache.valid = false;
    cache.tabs.clear();
    return cache.tabs;
  }

  const ProjectStripSourceCache& sources = RefreshProjectStripSources();
  const bool strip_matches =
      cache.strip.x == project_tab_strip.x && cache.strip.y == project_tab_strip.y &&
      cache.strip.w == project_tab_strip.w && cache.strip.h == project_tab_strip.h;
  if (cache.valid && cache.source_version == sources.version && strip_matches &&
      cache.active_index == catalog.active_index &&
      cache.tab_scroll_index == catalog.tab_scroll_index) {
    return cache.tabs;
  }

  cache.tabs = tab_strip_service_->ComputeVisibleProjectTabs(
      catalog, project_tab_strip, sources.widths, sources.display_titles, sources.tooltip_labels,
      sources.badge_styles);
  cache.source_version = sources.version;
  cache.strip = project_tab_strip;
  cache.active_index = catalog.active_index;
  cache.tab_scroll_index = catalog.tab_scroll_index;
  cache.valid = true;
  return cache.tabs;
}

namespace {

std::size_t ClampGroupIndex(const ProjectWorkspaceState& state, std::size_t group_index) {
  if (state.editor_groups.empty()) {
    return 0;
  }
  return std::min(group_index, state.editor_groups.size() - 1);
}

}

void WorkspaceTabStripChrome::EnsureActiveTabVisible() {
  EnsureActiveTabVisibleForGroup(context_->current_project_state.focused_group_index);
}

void WorkspaceTabStripChrome::EnsureActiveTabVisibleForAllGroups() {
  const std::size_t group_count = context_->current_project_state.editor_groups.size();
  for (std::size_t i = 0; i < group_count; ++i) {
    EnsureActiveTabVisibleForGroup(i);
  }
}

void WorkspaceTabStripChrome::EnsureActiveTabVisibleForGroup(std::size_t group_index) {
  ProjectWorkspaceState& state = context_->current_project_state;
  group_index = ClampGroupIndex(state, group_index);
  if (group_index >= state.editor_groups.size()) {
    return;
  }
  const float tab_strip_width = operations_.editor_group_tab_strip_width
                                    ? operations_.editor_group_tab_strip_width(group_index)
                                    : 1440.0f;
  tab_strip_service_->EnsureActiveEditorTabVisible(
      state.editor_groups[group_index], group_index, tab_strip_width, operations_.measure_width,
      [this, group_index](std::size_t i) { return operations_.editor_tab_display_title(group_index, i); },
      [this, group_index](std::size_t i) { return operations_.editor_tab_tooltip_label(group_index, i); },
      EditorTabsLabelFingerprint(state.editor_groups[group_index]));
}

const std::vector<VisibleStripTab>& WorkspaceTabStripChrome::ComputeVisibleTabs(
    const SDL_FRect& tab_strip) const {
  return ComputeVisibleTabsForGroup(context_->current_project_state.focused_group_index, tab_strip);
}

const std::vector<VisibleStripTab>& WorkspaceTabStripChrome::ComputeVisibleTabsForGroup(
    std::size_t group_index, const SDL_FRect& tab_strip) const {
  const ProjectWorkspaceState& state = context_->current_project_state;
  group_index = ClampGroupIndex(state, group_index);
  if (group_index >= state.editor_groups.size()) {
    return TabStripService::EmptyVisibleTabs();
  }
  return tab_strip_service_->ComputeVisibleEditorTabs(
      state.editor_groups[group_index], group_index, tab_strip, operations_.measure_width,
      [this, group_index](std::size_t i) { return operations_.editor_tab_display_title(group_index, i); },
      [this, group_index](std::size_t i) { return operations_.editor_tab_tooltip_label(group_index, i); },
      EditorTabsLabelFingerprint(state.editor_groups[group_index]));
}

TabStripOverflowControls WorkspaceTabStripChrome::ComputeProjectTabOverflowControls(
    const SDL_FRect& project_tab_strip,
    const std::vector<VisibleStripTab>& visible_tabs) const {
  return tab_strip_service_->ComputeProjectTabOverflowControls(project_tab_strip, visible_tabs,
                                                               context_->project_catalog);
}

TabStripOverflowControls WorkspaceTabStripChrome::ComputeTabOverflowControls(
    const SDL_FRect& tab_strip,
    const std::vector<VisibleStripTab>& visible_tabs) const {
  return ComputeTabOverflowControlsForGroup(context_->current_project_state.focused_group_index,
                                            tab_strip, visible_tabs);
}

TabStripOverflowControls WorkspaceTabStripChrome::ComputeTabOverflowControlsForGroup(
    std::size_t group_index,
    const SDL_FRect& tab_strip,
    const std::vector<VisibleStripTab>& visible_tabs) const {
  const ProjectWorkspaceState& state = context_->current_project_state;
  group_index = ClampGroupIndex(state, group_index);
  if (group_index >= state.editor_groups.size()) {
    return {};
  }
  return tab_strip_service_->ComputeEditorTabOverflowControls(tab_strip, visible_tabs,
                                                              state.editor_groups[group_index]);
}

const std::vector<VisibleStripTab>& WorkspaceTabStripChrome::ComputeVisibleBottomPanelTabs(
    const SDL_FRect& panel_header) const {
  return tab_strip_service_->ComputeVisibleBottomPanelTabs(context_->current_project_state, panel_header,
                                                           layout_mode_service_->CurrentMode(), operations_.measure_width,
                                                           output_channels_->Channels());
}

TabStripOverflowControls WorkspaceTabStripChrome::ComputeBottomPanelTabOverflowControls(
    const SDL_FRect& panel_header,
    const std::vector<VisibleStripTab>& visible_tabs) const {
  return tab_strip_service_->ComputeBottomPanelTabOverflowControls(
      context_->current_project_state, panel_header, layout_mode_service_->CurrentMode(),
      visible_tabs, output_channels_->Channels());
}

bool WorkspaceTabStripChrome::ScrollProjectTabStrip(int direction) {
  return tab_strip_service_->ScrollProjectTabStrip(context_->project_catalog, direction);
}

bool WorkspaceTabStripChrome::ScrollEditorTabStrip(int direction) {
  return ScrollEditorTabStripForGroup(context_->current_project_state.focused_group_index, direction);
}

bool WorkspaceTabStripChrome::ScrollEditorTabStripForGroup(std::size_t group_index, int direction) {
  ProjectWorkspaceState& state = context_->current_project_state;
  group_index = ClampGroupIndex(state, group_index);
  if (group_index >= state.editor_groups.size()) {
    return false;
  }
  const bool scrolled =
      tab_strip_service_->ScrollEditorTabStrip(state.editor_groups[group_index], group_index, direction);
  if (scrolled && operations_.request_frame) {
    operations_.request_frame();
  }
  return scrolled;
}

bool WorkspaceTabStripChrome::ScrollBottomPanelTabStrip(int direction) {
  const bool scrolled = tab_strip_service_->ScrollBottomPanelTabStrip(context_->current_project_state, direction,
                                                                      output_channels_->Channels());
  if (scrolled && operations_.request_bottom_panel_frame) {
    operations_.request_bottom_panel_frame();
  }
  return scrolled;
}

bool WorkspaceTabStripChrome::ActivateBottomPanelTab(std::size_t model_index) {
  const std::vector<BottomPanelTabModel>& tabs = tab_strip_service_->BuildBottomPanelTabs(
      context_->current_project_state, output_channels_->Channels());
  if (model_index >= tabs.size()) {
    return false;
  }

  const BottomPanelTabModel& tab = tabs[model_index];
  switch (tab.kind) {
    case BottomPanelTabKind::Terminal:
      if (tab.terminal_index >= context_->current_project_state.terminal_tabs.size()) {
        return false;
      }
      context_->current_project_state.active_terminal_tab_index = tab.terminal_index;
      context_->current_project_state.panel.content = PanelContentKind::Terminal;
      break;
    case BottomPanelTabKind::Output:
      operations_.show_output_channel(tab.output_channel_id);
      break;
    case BottomPanelTabKind::PluginSurface:
      context_->current_project_state.panel.content = PanelContentKind::PluginSurface;
      context_->current_project_state.panel.surface_owner = tab.surface_owner;
      context_->current_project_state.panel.surface_id = tab.surface_id;
      context_->current_project_state.panel.surface_scroll_y = 0;
      break;
  }

  context_->current_project_state.surface.focus = FocusTarget::Panel;
  operations_.request_bottom_panel_frame();
  return true;
}

bool WorkspaceTabStripChrome::CloseBottomPanelTab(std::size_t model_index) {
  const std::vector<BottomPanelTabModel>& tabs = tab_strip_service_->BuildBottomPanelTabs(
      context_->current_project_state, output_channels_->Channels());
  if (model_index >= tabs.size()) {
    return false;
  }

  const BottomPanelTabModel& tab = tabs[model_index];
  switch (tab.kind) {
    case BottomPanelTabKind::Terminal:
      operations_.close_terminal_tab(tab.terminal_index);
      break;
    case BottomPanelTabKind::Output:
      operations_.close_output_channel_tab(tab.output_channel_id);
      break;
    case BottomPanelTabKind::PluginSurface: {
      auto& state = context_->current_project_state;
      if (auto* pres = state.plugin_presentation.get()) {
        pres->surfaces.SetPreviewSlot(tab.surface_owner, tab.surface_id,
                                      editor::SurfacePreviewSlot::None);
      }
      if (state.panel.content == PanelContentKind::PluginSurface &&
          state.panel.surface_owner == tab.surface_owner &&
          state.panel.surface_id == tab.surface_id) {
        ClearBottomPanelContent(state);
        state.panel.surface_owner.clear();
        state.panel.surface_id.clear();
      }
      break;
    }
  }

  operations_.request_bottom_panel_frame();
  return true;
}

template <typename TitleOf>
std::span<const MenuItemSpec> WorkspaceTabStripChrome::HiddenTabMenuItems(ActionId action,
                                                                         const std::vector<VisibleStripTab>& visible,
                                                                         std::size_t total,
                                                                         const TitleOf& title_of) const {
  hidden_tab_rows_.clear();
  hidden_tab_menu_items_.clear();
  if (visible.empty()) {
    return {};
  }
  const auto hide = [&](std::size_t index) {
    hidden_tab_rows_.push_back(HiddenTabRow{.label = title_of(index), .number = std::to_string(index + 1)});
  };
  for (std::size_t index = 0; index < std::min(visible.front().index, total); ++index) {
    hide(index);
  }
  for (std::size_t index = visible.back().index + 1; index < total; ++index) {
    hide(index);
  }
  hidden_tab_menu_items_.reserve(hidden_tab_rows_.size());
  for (const HiddenTabRow& row : hidden_tab_rows_) {
    hidden_tab_menu_items_.push_back(MenuItemSpec{
        .action = action,
        .label = row.label,
        .args = std::array<std::string_view, 2>{row.number, {}},
        .arg_count = 1,
    });
  }
  return hidden_tab_menu_items_;
}

std::span<const MenuItemSpec> WorkspaceTabStripChrome::HiddenProjectTabMenuItems(
    const std::vector<VisibleStripTab>& visible) const {
  const ProjectStripSourceCache& sources = RefreshProjectStripSources();
  return HiddenTabMenuItems(ActionId::ProjectSwitch, visible, sources.display_titles.size(),
                            [&](std::size_t index) { return sources.display_titles[index]; });
}

std::span<const MenuItemSpec> WorkspaceTabStripChrome::HiddenEditorTabMenuItems(
    std::size_t group_index, const std::vector<VisibleStripTab>& visible) const {
  const std::vector<EditorGroup>& groups = context_->current_project_state.editor_groups;
  const std::size_t total = group_index < groups.size() ? groups[group_index].open_tabs.size() : 0;
  const std::span<const std::string> titles = tab_strip_service_->EditorTabDisplayTitles(group_index);
  return HiddenTabMenuItems(ActionId::TabSwitch, visible, titles.size() == total ? total : 0,
                            [&](std::size_t index) { return titles[index]; });
}

std::span<const MenuItemSpec> WorkspaceTabStripChrome::HiddenBottomPanelTabMenuItems(
    const std::vector<VisibleStripTab>& visible) const {
  const std::vector<BottomPanelTabModel>& tabs =
      tab_strip_service_->BuildBottomPanelTabs(context_->current_project_state, output_channels_->Channels());
  return HiddenTabMenuItems(ActionId::PanelTabSelect, visible, tabs.size(),
                            [&](std::size_t index) { return tabs[index].label; });
}

}
