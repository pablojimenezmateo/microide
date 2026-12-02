#include "util/StringUtil.h"
#include "workspace/services/CompareReviewService.h"
#include "workspace/shell/WorkspaceShell.h"

#include <algorithm>

#include "util/PerformanceCounters.h"
#include "workspace/MenuPopupGeometry.h"
#include "workspace/SettingFlags.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"

namespace microide::workspace {

namespace {

}

WorkspaceShell::VisibleMenuBarItems WorkspaceShell::ComputeVisibleMenuBarItems(
    const SDL_FRect& menu_bar) const {
  util::AddPerformanceCounter(util::PerfCounterId::WorkspaceMenuBarLayouts);
  VisibleMenuBarItems items;
  if (layout_mode_service_.CurrentMode() == LayoutMode::Compact) {
    return items;
  }
  float x = menu_bar.x + 8.0f;
  const float y = menu_bar.y + 3.0f;
  const float height = std::max(18.0f, menu_bar.h - 6.0f);
  const auto window_buttons = ComputeVisibleWindowControlButtons(menu_bar);
  const float chevron_reserve = kWorkspaceMenuOverflowChevronWidth + 4.0f;
  const float available_right = window_buttons.empty()
                                    ? menu_bar.x + menu_bar.w - 8.0f
                                    : window_buttons.front().rect.x - 8.0f;

  struct SpecWidth {
    const char* label = nullptr;
    float raw_width = 0.0f;
  };
  static thread_local std::array<SpecWidth, kMaxMenuBarItems> spec_label_width_cache{};
  static thread_local std::size_t spec_label_cache_generation = 0;
  if (text_renderer_.MetricsGeneration() != spec_label_cache_generation) {
    spec_label_width_cache = {};
    spec_label_cache_generation = text_renderer_.MetricsGeneration();
  }
  util::InlineVector<std::pair<MenuId, float>, kMaxMenuBarItems> measured;
  float total_x = x;
  bool any_overflow = false;
  std::size_t spec_index = 0;
  for (const MenuSpec& spec : MenuSpecs()) {
    const std::size_t index = spec_index++;
    if (!IsMenuBarTopLevelMenu(spec.id)) {
      continue;
    }
    const char* key = spec.label.data();
    float raw_width;
    if (index < spec_label_width_cache.size()) {
      SpecWidth& slot = spec_label_width_cache[index];
      if (slot.label != key) {
        util::AddPerformanceCounter(util::PerfCounterId::WorkspaceMenuBarLabelMeasures);
        slot = SpecWidth{.label = key, .raw_width = text_renderer_.MeasureWidth(spec.label)};
      }
      raw_width = slot.raw_width;
    } else {
      util::AddPerformanceCounter(util::PerfCounterId::WorkspaceMenuBarLabelMeasures);
      raw_width = text_renderer_.MeasureWidth(spec.label);
    }
    const float width = std::clamp(raw_width + 28.0f, 56.0f, 116.0f);
    measured.emplace_back(spec.id, width);
    total_x += width + 4.0f;
  }
  const float content_right = measured.empty() ? total_x : total_x - 4.0f;
  any_overflow = content_right > available_right;
  const float max_x = any_overflow ? available_right - chevron_reserve : available_right;

  for (const auto& [id, width] : measured) {
    if (x + width > max_x) {
      break;
    }
    items.push_back(VisibleMenuBarItem{
        .id = id,
        .rect = MakeRect(x, y, width, height),
        .active = context_.menu_state.menu_bar_open && id == context_.menu_state.active_menu_id,
    });
    x += width + 4.0f;
  }
  return items;
}

WorkspaceShell::MenuBarOverflowIds WorkspaceShell::ComputeOverflowMenuBarItems(
    const SDL_FRect& menu_bar) const {
  const auto visible = ComputeVisibleMenuBarItems(menu_bar);
  MenuBarOverflowIds overflow;
  std::size_t consumed = 0;
  for (const MenuSpec& spec : MenuSpecs()) {
    if (!IsMenuBarTopLevelMenu(spec.id)) {
      continue;
    }
    if (consumed < visible.size() && visible[consumed].id == spec.id) {
      ++consumed;
      continue;
    }
    overflow.push_back(spec.id);
  }
  return overflow;
}

std::optional<SDL_FRect> WorkspaceShell::MenuOverflowChevronRect(
    const SDL_FRect& menu_bar) const {
  const auto overflow = ComputeOverflowMenuBarItems(menu_bar);
  if (overflow.empty()) {
    return std::nullopt;
  }
  const auto window_buttons = ComputeVisibleWindowControlButtons(menu_bar);
  const float available_right = window_buttons.empty()
                                    ? menu_bar.x + menu_bar.w - 8.0f
                                    : window_buttons.front().rect.x - 8.0f;
  const float y = menu_bar.y + 3.0f;
  const float height = std::max(18.0f, menu_bar.h - 6.0f);
  const float x = available_right - kWorkspaceMenuOverflowChevronWidth;
  return MakeRect(x, y, kWorkspaceMenuOverflowChevronWidth, height);
}

WorkspaceShell::VisibleWindowControlButtons WorkspaceShell::ComputeVisibleWindowControlButtons(
    const SDL_FRect& menu_bar) const {
  VisibleWindowControlButtons buttons;
  if (!CurrentWindowChromeState().custom_enabled) {
    return buttons;
  }

  const float button_size = std::max(18.0f, menu_bar.h - 6.0f);
  const float total_width =
      button_size * 3.0f + kWorkspaceWindowControlButtonGap * 2.0f;
  const float start_x =
      menu_bar.x + std::max(0.0f, menu_bar.w - total_width -
                                      kWorkspaceWindowControlButtonRightInset);
  const float y = menu_bar.y + (menu_bar.h - button_size) * 0.5f;
  static constexpr auto kButtonIds = std::to_array<WindowControlButtonId>({
      WindowControlButtonId::Minimize,
      WindowControlButtonId::Maximize,
      WindowControlButtonId::Close,
  });
  static_assert(kButtonIds.size() == kWindowControlButtonCount,
                "kWindowControlButtonCount sizes the inline storage this loop fills");

  float x = start_x;
  for (WindowControlButtonId id : kButtonIds) {
    const SDL_FRect rect = MakeRect(x, y, button_size, button_size);
    buttons.push_back(VisibleWindowControlButton{
        .id = id,
        .rect = rect,
        .hovered =
            last_mouse_position_valid_ &&
            Contains(WindowControlButtonHitRect(rect), last_mouse_x_, last_mouse_y_),
    });
    x += button_size + kWorkspaceWindowControlButtonGap;
  }
  return buttons;
}

std::optional<SDL_FRect> WorkspaceShell::ComputePopupMenuRect(
    const SDL_FRect& anchor_rect,
    std::span<const MenuItemSpec> items,
    const SDL_FRect& bounds) const {
  if (items.empty()) {
    return std::nullopt;
  }

  struct PopupWidthCacheEntry {
    const MenuItemSpec* items_data = nullptr;
    std::size_t items_size = 0;
    std::uint8_t lsp_state = 0;
    int lsp_indexed_count = 0;
    float raw_width = 0.0f;
    float total_height = 0.0f;
  };
  static thread_local std::array<PopupWidthCacheEntry, 6> popup_width_cache;
  static thread_local std::size_t popup_width_cache_next = 0;
  static thread_local std::size_t popup_cache_generation = 0;
  if (text_renderer_.MetricsGeneration() != popup_cache_generation) {
    popup_width_cache = {};
    popup_width_cache_next = 0;
    popup_cache_generation = text_renderer_.MetricsGeneration();
  }

  const LspClient::ReadinessSnapshot& readiness = MenuLspReadiness();
  const std::uint8_t lsp_state = static_cast<std::uint8_t>(readiness.state);

  float raw_width = 172.0f;
  float total_height = 12.0f;
  bool found_cached = false;
  for (const auto& entry : popup_width_cache) {
    if (entry.items_data == items.data() && entry.items_size == items.size() &&
        entry.lsp_state == lsp_state &&
        entry.lsp_indexed_count == readiness.indexed_count) {
      raw_width = entry.raw_width;
      total_height = entry.total_height;
      found_cached = true;
      break;
    }
  }
  if (!found_cached) {
    for (const MenuItemSpec& item : items) {
      if (item.separator) {
        total_height += kWorkspaceMenuPopupSeparatorHeight;
        continue;
      }
      float label_width = text_renderer_.MeasureWidth(MenuItemLabel(item, false));
      if (const std::string_view reason = ActionAvailability::PossibleDisabledReason(item.action);
          !reason.empty()) {
        label_width += text_renderer_.MeasureWidth(" ()") + text_renderer_.MeasureWidth(reason);
      }
      raw_width = std::max(raw_width, label_width + text_renderer_.MeasureWidth(MenuItemAccelerator(item)) + 68.0f);
      total_height += kWorkspaceMenuPopupItemHeight;
    }
    popup_width_cache[popup_width_cache_next] = PopupWidthCacheEntry{
        .items_data = items.data(),
        .items_size = items.size(),
        .lsp_state = lsp_state,
        .lsp_indexed_count = readiness.indexed_count,
        .raw_width = raw_width,
        .total_height = total_height,
    };
    popup_width_cache_next = (popup_width_cache_next + 1) % popup_width_cache.size();
  }

  float width = std::max(raw_width, 172.0f);
  float height = total_height;
  const float top_limit = bounds.y + 4.0f;
  const float bottom_limit = bounds.y + bounds.h - 4.0f;
  float y = anchor_rect.y + std::max(0.0f, anchor_rect.h) - 1.0f;
  const float below = bottom_limit - y;
  const float above_edge = std::min(anchor_rect.y + 1.0f, bottom_limit);
  const float above = above_edge - top_limit;
  if (height > below && height <= above) {
    y = above_edge - height;
  } else if (height > below) {
    const bool opens_upward = above > below;
    height = std::max(kWorkspaceMenuPopupItemHeight + kPopupInset * 2.0f, std::max(below, above));
    if (opens_upward) {
      y = above_edge - height;
    }
    const std::size_t columns = PopupColumnsAtHeight(items, height);
    width = (raw_width - kPopupInset * 2.0f) * static_cast<float>(columns) +
            kPopupColumnGap * static_cast<float>(columns - 1) + kPopupInset * 2.0f;
  }
  const float max_width = std::max(172.0f, bounds.w - 8.0f);
  width = std::clamp(width, 172.0f, max_width);
  const float x = std::clamp(anchor_rect.x, bounds.x + 4.0f,
                             bounds.x + std::max(4.0f, bounds.w - width - 4.0f));
  y = std::clamp(y, bounds.y + 4.0f, bounds.y + std::max(4.0f, bounds.h - height - 4.0f));
  return MakeRect(x, y, width, height);
}

std::optional<SDL_FRect> WorkspaceShell::ComputePopupMenuRect(const SDL_FRect& menu_bar,
                                                              MenuId id) const {
  const MenuSpec* menu = FindMenuSpec(id);
  if (menu == nullptr) {
    return std::nullopt;
  }
  const auto items = MenuItems(id);

  const SDL_FRect bounds = CurrentWindowRect().value_or(
      MakeRect(0.0f, 0.0f, menu_bar.w, std::max(menu_bar.y + menu_bar.h + 320.0f, menu_bar.h)));
  if (context_.menu_state.active_menu_anchor_rect.has_value() && id == context_.menu_state.active_menu_id) {
    return ComputePopupMenuRect(*context_.menu_state.active_menu_anchor_rect, items, bounds);
  }

  const auto menu_bar_items = ComputeVisibleMenuBarItems(menu_bar);
  const auto bar_it =
      std::find_if(menu_bar_items.begin(), menu_bar_items.end(),
                   [id](const VisibleMenuBarItem& item) { return item.id == id; });
  if (bar_it == menu_bar_items.end()) {
    return std::nullopt;
  }
  return ComputePopupMenuRect(bar_it->rect, items, bounds);
}

void WorkspaceShell::ComputeVisiblePopupMenuItemsInto(
    std::span<const MenuItemSpec> items,
    int active_item_index,
    const SDL_FRect& popup_rect,
    std::vector<VisiblePopupMenuItem>& out) const {
  out.clear();
  out.reserve(items.size());
  const ActionAvailability& availability = MakeActionAvailability();
  ForEachPopupRow(items, popup_rect, [&](std::size_t i, const SDL_FRect& rect) {
    const MenuItemSpec& item = items[i];
    out.push_back(VisiblePopupMenuItem{
        .index = i,
        .rect = rect,
        .enabled = IsMenuItemEnabled(item, availability),
        .checked = IsMenuItemChecked(item),
        .hovered = static_cast<int>(i) == active_item_index,
        .separator = item.separator,
    });
    return true;
  });
}

std::vector<WorkspaceShell::VisiblePopupMenuItem> WorkspaceShell::ComputeVisiblePopupMenuItems(
    std::span<const MenuItemSpec> items,
    int active_item_index,
    const SDL_FRect& popup_rect) const {
  std::vector<VisiblePopupMenuItem> visible_items;
  ComputeVisiblePopupMenuItemsInto(items, active_item_index, popup_rect, visible_items);
  return visible_items;
}

std::vector<WorkspaceShell::VisiblePopupMenuItem> WorkspaceShell::ComputeVisiblePopupMenuItems(
    MenuId id,
    const SDL_FRect& popup_rect) const {
  const auto items = MenuItems(id);
  return items.empty() ? std::vector<VisiblePopupMenuItem>{}
                       : ComputeVisiblePopupMenuItems(items, context_.menu_state.active_menu_item_index,
                                                      popup_rect);
}

std::string_view WorkspaceShell::MenuItemLabel(const MenuItemSpec& item, bool with_reason) const {
  if (item.action == ActionId::DebugBreakpointToggleEnabled) {
    return context_.menu_state.tree_context_menu.breakpoint_enabled ? "Disable Breakpoint"
                                                                    : "Enable Breakpoint";
  }
  if (item.action == ActionId::GitStageToggleEntry) {
    const auto& git = context_.current_project_state.sidebar.git;
    const bool staged = git.selected_index < git.entries.size() &&
                        git.entries[git.selected_index].staged;
    return staged ? "Unstage" : "Stage";
  }
  if ((item.action == ActionId::CopyBranchReviewNotes || item.action == ActionId::TerminalInsertBranchReviewNotes) &&
      !item.label.empty()) {
    const std::size_t count = ReviewCommentCount(context_.current_project_state, ActiveCompareTab(),
                                                 ReviewCommentMenuScope(context_.menu_state.tree_context_menu));
    if (count == 0) {
      return item.label;
    }
    thread_local std::string composed;
    composed.assign(item.label);
    composed += " (";
    util::AppendUnsigned(composed, count);
    composed += ")";
    return composed;
  }
  const ActionSpec* command_action =
      item.command_name.empty() ? nullptr : FindActionByCommand(item.command_name);
  const ActionId effective_action =
      command_action != nullptr ? command_action->id : item.action;

  const auto lsp_label = [&](std::string_view ready_label) -> std::string_view {
    if (PluginServesLspMenuAction(effective_action)) {
      return ready_label;
    }
    thread_local std::string composed;
    return LspDrivenMenuActionLabel(
        effective_action, ready_label,
        MenuLspReadiness(), composed);
  };

  const auto reasoned = [&](std::string_view label) -> std::string_view {
    const std::string_view reason =
        with_reason ? MakeActionAvailability().DisabledReason(effective_action) : std::string_view();
    if (reason.empty()) {
      return label;
    }
    thread_local std::string composed;
    composed.assign(label);
    composed += " (";
    composed += reason;
    composed += ")";
    return composed;
  };

  if (!item.label.empty()) {
    return IsLspDrivenMenuAction(effective_action) ? lsp_label(item.label) : reasoned(item.label);
  }
  if (!item.command_name.empty()) {
    if (command_action != nullptr && !command_action->label.empty()) {
      return IsLspDrivenMenuAction(effective_action) ? lsp_label(command_action->label)
                                                     : command_action->label;
    }
    if (command_action != nullptr && !command_action->command_name.empty()) {
      return command_action->command_name;
    }
    return item.command_name;
  }
  if (const ActionSpec* action = FindWorkspaceActionSpec(item.action); action != nullptr) {
    if (!action->label.empty()) {
      return IsLspDrivenMenuAction(effective_action) ? lsp_label(action->label) : reasoned(action->label);
    }
    if (!action->command_name.empty()) {
      return action->command_name;
    }
  }
  return {};
}

std::string_view WorkspaceShell::MenuItemAccelerator(const MenuItemSpec& item) const {
  if (item.submenu != MenuId::None) {
    return ">";
  }
  if (!item.accelerator.empty()) {
    return item.accelerator;
  }
  if (!item.command_name.empty()) {
    if (const ActionSpec* action = FindActionByCommand(item.command_name);
        action != nullptr && !action->accelerator.empty()) {
      return action->accelerator;
    }
  }
  if (const ActionSpec* action = FindWorkspaceActionSpec(item.action);
      action != nullptr && !action->accelerator.empty()) {
    return action->accelerator;
  }
  return {};
}

bool WorkspaceShell::PluginServesLspMenuAction(ActionId id) const {
  switch (id) {
    case ActionId::GoToDefinition:
      return lsp_service_.HasActivePluginDefinitionProvider();
    case ActionId::FindReferences:
      return lsp_service_.HasActivePluginReferencesProvider();
    default:
      return false;
  }
}

bool WorkspaceShell::IsMenuItemEnabled(const MenuItemSpec& item) const {
  return IsMenuItemEnabled(item, MakeActionAvailability());
}

bool WorkspaceShell::IsMenuItemEnabled(const MenuItemSpec& item,
                                       const ActionAvailability& availability) const {
  if (item.separator) {
    return false;
  }

  const ActionSpec* command_action =
      item.command_name.empty() ? nullptr : FindActionByCommand(item.command_name);
  const ActionId effective_action =
      command_action != nullptr ? command_action->id : item.action;

  if (!item.command_name.empty() && command_action == nullptr) {
    return plugin_runtime_.Host().HasCommand(item.command_name);
  }

  if (IsLspDrivenMenuAction(effective_action) && !PluginServesLspMenuAction(effective_action) &&
      !IsLspMenuActionReady(MenuLspReadiness())) {
    return false;
  }

  if (effective_action == ActionId::Files) {
    return !context_.current_project_state.root.empty();
  }
  if (effective_action == ActionId::Focus && item.arg_count > 0) {
    if (item.args[0] == "sidebar") {
      return context_.current_project_state.sidebar.visible;
    }
    if (item.args[0] == "panel") {
      return ActiveTerminalPane() != nullptr;
    }
    return true;
  }
  if ((effective_action == ActionId::SidebarShow || effective_action == ActionId::SidebarToggle) &&
      item.arg_count > 0) {
    if (FindBuiltinSidebarView(item.args[0]) != nullptr) {
      return !context_.current_project_state.root.empty();
    }
    return FindSidebarView(item.args[0], plugin_runtime_.Host()).has_value();
  }

  return availability.IsEnabled(effective_action);
}

bool WorkspaceShell::IsMenuItemChecked(const MenuItemSpec& item) const {
  if (!item.checkable) {
    return false;
  }

  if (item.action == ActionId::SidebarToggle) {
    return context_.current_project_state.sidebar.visible;
  }
  if (item.action == ActionId::DebugPaneToggle) {
    return context_.current_project_state.debug_pane.visible;
  }
  if (item.action == ActionId::DebugToggleEnabled) {
    return SettingFlagEnabled(GetSettingValue("debug.enabled"));
  }
  if (item.action == ActionId::Wrap) {
    return context_.current_project_state.editor_preferences.soft_wrap;
  }
  if (item.action == ActionId::ToggleStatusBar) {
    return layout_mode_service_.StatusBarVisible();
  }
  if (item.action == ActionId::PanelToggle) {
    return BottomPanelVisible();
  }
  if (item.action == ActionId::PanelToggleMaximized) {
    return BottomPanelVisible() && context_.current_project_state.panel.maximized;
  }
  if (item.action == ActionId::ToggleLayoutMode) {
    return layout_mode_service_.CurrentMode() == LayoutMode::Compact;
  }
  if (item.action == ActionId::SidebarShow && item.arg_count > 0) {
    const std::optional<SidebarViewInfo> view = FindSidebarView(item.args[0], plugin_runtime_.Host());
    if (view.has_value()) {
      if (view->mode == SidebarMode::Search && context_.current_project_state.sidebar.temporary) {
        return false;
      }
      return context_.current_project_state.sidebar.visible && context_.current_project_state.sidebar.view_id == view->id;
    }
  }
  if (const char* setting_key = EditorEssentialsCapabilitySettingKey(item.action);
      setting_key != nullptr) {
    return SettingFlagEnabled(GetSettingValue(setting_key));
  }
  return false;
}

std::optional<SDL_FRect> WorkspaceShell::ActiveSubmenuRect(const SDL_FRect& menu_bar) const {
  if (context_.menu_state.active_submenu_id == MenuId::None ||
      !context_.menu_state.active_submenu_anchor_rect.has_value()) {
    return std::nullopt;
  }
  const MenuSpec* submenu = FindMenuSpec(context_.menu_state.active_submenu_id);
  if (submenu == nullptr) {
    return std::nullopt;
  }
  const auto submenu_items = MenuItems(context_.menu_state.active_submenu_id);
  const SDL_FRect bounds = CurrentWindowRect().value_or(
      MakeRect(0.0f, 0.0f, menu_bar.w, std::max(menu_bar.y + menu_bar.h + 320.0f, menu_bar.h)));
  SDL_FRect anchor = *context_.menu_state.active_submenu_anchor_rect;
  anchor.x += anchor.w - 1.0f;
  return ComputePopupMenuRect(anchor, submenu_items, bounds);
}

std::filesystem::path WorkspaceShell::SelectedTreePath() const {
  const project::TreeEntry* entry = SelectedTreeEntry();
  return entry == nullptr ? std::filesystem::path{} : entry->path.lexically_normal();
}

std::filesystem::path WorkspaceShell::ResolveTreeActionPath(ActionSource source) const {
  if (source == ActionSource::ContextMenu && context_.menu_state.tree_context_menu.open &&
      !context_.menu_state.tree_context_menu.path.empty()) {
    return context_.menu_state.tree_context_menu.path.lexically_normal();
  }
  return SelectedTreePath();
}

std::optional<SDL_FRect> WorkspaceShell::ComputeTreeContextMenuRect() const {
  const auto window_rect = CurrentWindowRect();
  if (!context_.menu_state.tree_context_menu.open || !window_rect.has_value()) {
    return std::nullopt;
  }
  return ComputePopupMenuRect(context_.menu_state.tree_context_menu.anchor_rect,
                              WorkspaceTreeContextMenuItems(context_.menu_state.tree_context_menu.target),
                              *window_rect);
}

}
