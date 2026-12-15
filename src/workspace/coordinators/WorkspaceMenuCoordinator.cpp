#include <memory>

#include "workspace/coordinators/WorkspaceMenuCoordinator.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "util/PerformanceTrace.h"
#include "workspace/MenuPopupGeometry.h"
#include "workspace/actions/WorkspaceActionCoordinator.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"
#include "workspace/shell/WorkspaceShell.h"

namespace microide::workspace {

MenuCoordinator::MenuCoordinator(MenuSurfaceState& menu_state, Operations operations)
    : menu_state_(menu_state), operations_(std::move(operations)) {}

namespace {

template <typename Items, typename Enabled>
int FirstEnabledIndex(const Items& items, const Enabled& enabled) {
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (enabled(items[i])) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

template <typename Items, typename Enabled>
int NextEnabledIndex(const Items& items, int current_index, int delta, const Enabled& enabled) {
  if (items.empty() || delta == 0) {
    return -1;
  }
  const int item_count = static_cast<int>(items.size());
  int index = current_index < 0 ? (delta > 0 ? -1 : 0) : current_index;
  for (int step = 0; step < item_count; ++step) {
    index = (index + delta + item_count) % item_count;
    if (enabled(items[static_cast<std::size_t>(index)])) {
      return index;
    }
  }
  return current_index;
}

}

int MenuCoordinator::FirstEnabledMenuItemIndex(MenuId id) const {
  return FirstEnabledIndex(operations_.menu_items(id), operations_.is_menu_item_enabled);
}

int MenuCoordinator::OpeningMenuItemIndex(MenuId id) const {
  const std::span<const MenuItemSpec> items = operations_.menu_items(id);
  const bool lists_values = !items.empty() && std::ranges::all_of(items, [](const MenuItemSpec& item) {
    return item.separator || item.checkable;
  });
  if (lists_values) {
    for (std::size_t i = 0; i < items.size(); ++i) {
      if (!items[i].separator && operations_.is_menu_item_enabled(items[i]) &&
          operations_.is_menu_item_checked(items[i])) {
        return static_cast<int>(i);
      }
    }
  }
  return FirstEnabledMenuItemIndex(id);
}

int MenuCoordinator::NextEnabledMenuItemIndex(MenuId id, int current_index, int delta) const {
  return NextEnabledIndex(operations_.menu_items(id), current_index, delta,
                          operations_.is_menu_item_enabled);
}

void MenuCoordinator::OweMenuFrame() { operations_.request_frame(); }

void MenuCoordinator::OpenMenuBarMenu(MenuId id) { OpenMenu(id, std::nullopt); }

void MenuCoordinator::OpenAnchoredMenu(MenuId id, const SDL_FRect& anchor_rect) {
  OpenMenu(id, anchor_rect);
}

void MenuCoordinator::OpenMenu(MenuId id, std::optional<SDL_FRect> anchor_rect) {
  OweMenuFrame();
  if (id == MenuId::None) {
    CloseMenuBar();
    return;
  }
  CloseTreeContextMenu();
  CaptureMenuContext(menu_state_, operations_.menu_context());
  menu_state_.menu_bar_open = true;
  menu_state_.active_menu_id = id;
  menu_state_.active_menu_item_index = OpeningMenuItemIndex(id);
  menu_state_.hovered_popup_row_index = -1;
  menu_state_.active_menu_anchor_rect = anchor_rect;
  CloseSubmenu();
  OweMenuFrame();
}

std::size_t MenuCoordinator::MenuOverflowItemCount() const {
  return operations_.overflow_menu_bar_items().size();
}

bool MenuCoordinator::OpenMenuOverflowItem(std::size_t index) {
  const MenuBarOverflowIds overflow = operations_.overflow_menu_bar_items();
  const std::optional<SDL_FRect> chevron = operations_.menu_overflow_chevron_rect();
  if (index >= overflow.size() || !chevron.has_value()) {
    return false;
  }
  const SDL_FRect row = MenuOverflowPopupRowRect(ComputeMenuOverflowPopupRect(*chevron, overflow.size()), index);
  const MenuId picked = overflow[index];
  CloseMenuOverflowPopup();
  OpenAnchoredMenu(picked, row);
  return true;
}

void MenuCoordinator::CloseMenuOverflowPopup() {
  if (menu_state_.overflow_popup_open) {
    operations_.request_frame();
  }
  workspace::CloseMenuOverflowPopup(menu_state_);
}

void MenuCoordinator::OpenSubmenu(MenuId id, const SDL_FRect& anchor_rect) {
  OweMenuFrame();
  menu_state_.active_submenu_id = id;
  menu_state_.active_submenu_item_index = OpeningMenuItemIndex(id);
  menu_state_.hovered_submenu_row_index = -1;
  menu_state_.active_submenu_anchor_rect = anchor_rect;
  OweMenuFrame();
}

void MenuCoordinator::CloseSubmenu() {
  OweMenuFrame();
  menu_state_.active_submenu_id = MenuId::None;
  menu_state_.active_submenu_item_index = -1;
  menu_state_.hovered_submenu_row_index = -1;
  menu_state_.active_submenu_anchor_rect.reset();
  OweMenuFrame();
}

void MenuCoordinator::CloseMenuBar() {
  OweMenuFrame();
  menu_state_.menu_bar_open = false;
  menu_state_.active_menu_id = MenuId::None;
  menu_state_.active_menu_item_index = -1;
  menu_state_.hovered_popup_row_index = -1;
  menu_state_.active_menu_anchor_rect.reset();
  CloseSubmenu();
  OweMenuFrame();
}

bool MenuCoordinator::ExecuteMenuItem(MenuId menu_id, std::size_t item_index) {
  const auto items = operations_.menu_items(menu_id);
  if (items.empty() || item_index >= items.size()) {
    return false;
  }

  const MenuItemSpec& item = items[item_index];
  if (!operations_.is_menu_item_enabled(item)) {
    return true;
  }
  if (item.submenu != MenuId::None) {
    if (const auto item_rect = operations_.menu_popup_item_rect(menu_id, item_index);
        item_rect.has_value()) {
      OpenSubmenu(item.submenu, *item_rect);
      return true;
    }
    CloseSubmenu();
    return true;
  }

  menu_state_.last_run_menu_id = menu_id;
  menu_state_.last_run_item_index = item_index;
  ++menu_state_.rows_run;
  static const bool qa_dry_run = util::PerformanceTrace::FlagEnabled("MICROIDE_QA_MENU_DRY_RUN");
  if (qa_dry_run) {
    CloseMenuBar();
    return true;
  }

  if (operations_.execute_custom_menu_item != nullptr &&
      operations_.execute_custom_menu_item(menu_id, item_index)) {
    CloseMenuBar();
    return true;
  }

  std::vector<std::string> args;
  args.reserve(item.arg_count);
  for (std::size_t i = 0; i < item.arg_count; ++i) {
    args.emplace_back(item.args[i]);
  }
  CloseMenuBar();
  if (!item.command_name.empty()) {
    return operations_.execute_command_name(item.command_name, args, ActionSource::Menu);
  }
  return operations_.execute_action(item.action, args, ActionSource::Menu);
}

bool MenuCoordinator::SwitchMenuBarMenu(int delta) {
  if (menu_state_.active_menu_id == MenuId::None || delta == 0 ||
      menu_state_.active_menu_anchor_rect.has_value() ||
      !IsMenuBarTopLevelMenu(menu_state_.active_menu_id)) {
    return false;
  }
  util::InlineVector<MenuId, kMaxMenuBarItems> bar;
  for (const MenuSpec& spec : WorkspaceMenuSpecs()) {
    if (IsMenuBarTopLevelMenu(spec.id)) {
      bar.push_back(spec.id);
    }
  }
  const auto current = std::find(bar.begin(), bar.end(), menu_state_.active_menu_id);
  if (current == bar.end()) {
    return false;
  }
  const int count = static_cast<int>(bar.size());
  const int next_index =
      (static_cast<int>(std::distance(bar.begin(), current)) + delta % count + count) % count;
  OpenMenuBarMenu(bar[static_cast<std::size_t>(next_index)]);
  return true;
}

bool MenuCoordinator::MoveActiveMenuItem(int delta) {
  if (!menu_state_.menu_bar_open || menu_state_.active_menu_id == MenuId::None) {
    return false;
  }
  menu_state_.active_menu_item_index =
      NextEnabledMenuItemIndex(menu_state_.active_menu_id, menu_state_.active_menu_item_index, delta);
  return menu_state_.active_menu_item_index >= 0;
}

void MenuCoordinator::OpenTreeContextMenu(TreeContextTargetKind target,
                                          const std::filesystem::path& path,
                                          const SDL_FRect& anchor_rect,
                                          std::size_t line) {
  OweMenuFrame();
  CloseMenuBar();
  CaptureMenuContext(menu_state_, operations_.menu_context());
  menu_state_.tree_context_menu.open = true;
  menu_state_.tree_context_menu.target = target;
  menu_state_.tree_context_menu.items.clear();
  AppendMenuItemsInContext(WorkspaceTreeContextMenuItems(target), menu_state_.menu_context,
                           menu_state_.tree_context_menu.items);
  menu_state_.tree_context_menu.path = path.lexically_normal();
  menu_state_.tree_context_menu.line = line;
  menu_state_.tree_context_menu.anchor_rect = anchor_rect;
  menu_state_.tree_context_menu.active_item_index = FirstEnabledTreeContextMenuItemIndex();
  OweMenuFrame();
}

void MenuCoordinator::CloseTreeContextMenu() {
  if (!menu_state_.tree_context_menu.open) {
    return;
  }
  OweMenuFrame();
  menu_state_.tree_context_menu = TreeContextMenuState{};
  OweMenuFrame();
}

bool MenuCoordinator::ExecuteTreeContextMenuItem(std::size_t item_index) {
  const std::vector<MenuItemSpec>& items = menu_state_.tree_context_menu.items;
  if (item_index >= items.size()) {
    return false;
  }

  const MenuItemSpec& item = items[item_index];
  if (!operations_.is_menu_item_enabled(item)) {
    return true;
  }

  std::vector<std::string> args;
  args.reserve(item.arg_count);
  for (std::size_t i = 0; i < item.arg_count; ++i) {
    args.emplace_back(item.args[i]);
  }
  const bool handled = operations_.execute_action(item.action, args, ActionSource::ContextMenu);
  CloseTreeContextMenu();
  return handled;
}

int MenuCoordinator::FirstEnabledTreeContextMenuItemIndex() const {
  return FirstEnabledIndex(menu_state_.tree_context_menu.items, operations_.is_menu_item_enabled);
}

int MenuCoordinator::NextEnabledTreeContextMenuItemIndex(int current_index, int delta) const {
  return NextEnabledIndex(menu_state_.tree_context_menu.items, current_index, delta,
                          operations_.is_menu_item_enabled);
}

MenuCoordinator& WorkspaceShell::MakeMenuCoordinator() {
  if (glue_->menu_coordinator != nullptr) {
    return *glue_->menu_coordinator;
  }
  glue_->menu_coordinator = std::make_unique<MenuCoordinator>(
      context_.menu_state,
      MenuCoordinator::Operations{
          .request_frame = [this]() { RequestPreparedFrame(); },
          .menu_items = [this](MenuId id) { return MenuItems(id); },
          .is_menu_item_enabled =
              [this](const MenuItemSpec& item) { return IsMenuItemEnabled(item); },
          .is_menu_item_checked = [this](const MenuItemSpec& item) { return IsMenuItemChecked(item); },
          .menu_context = [this] { return MakeActionAvailability().CurrentMenuContext(); },
          .overflow_menu_bar_items =
              [this]() -> MenuBarOverflowIds {
                const auto layout = CurrentWorkspaceLayout();
                return layout.has_value() ? ComputeOverflowMenuBarItems(layout->menu_bar)
                                          : MenuBarOverflowIds{};
              },
          .menu_overflow_chevron_rect =
              [this]() -> std::optional<SDL_FRect> {
                const auto layout = CurrentWorkspaceLayout();
                return layout.has_value() ? MenuOverflowChevronRect(layout->menu_bar) : std::nullopt;
              },
          .menu_popup_item_rect =
              [this](MenuId id, std::size_t item_index) -> std::optional<SDL_FRect> {
                const auto layout = CurrentWorkspaceLayout();
                if (!layout.has_value()) {
                  return std::nullopt;
                }
                const auto popup_rect = ComputePopupMenuRect(layout->menu_bar, id);
                if (!popup_rect.has_value()) {
                  return std::nullopt;
                }
                return PopupRowRectByIndex(MenuItems(id), *popup_rect, item_index);
              },
          .execute_custom_menu_item =
              [this](MenuId id, std::size_t item_index) {
                return ExecuteCustomMenuItem(id, item_index);
              },
          .execute_action =
              [this](ActionId id, const std::vector<std::string>& args, ActionSource source) {
                return ActionCoordinator(MakeActionContext()).Execute(id, args, source);
              },
          .execute_command_name =
              [this](std::string_view command_name,
                     const std::vector<std::string>& args,
                     ActionSource source) {
                return ExecuteCommandName(command_name, args, source);
              },
      });
  return *glue_->menu_coordinator;
}

}
