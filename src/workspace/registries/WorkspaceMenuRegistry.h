#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "project/GitCommandUtil.h"
#include "util/InlineVector.h"
#include "workspace/ToolbarLayout.h"
#include "workspace/registries/MenuId.h"
#include "workspace/actions/WorkspaceActionTypes.h"
#include "workspace/lsp/WorkspaceLspClient.h"

namespace microide::plugin {
class PluginHost;
}

namespace microide::workspace {

enum class TreeContextTargetKind {
  None,
  File,
  Directory,
  Root,
  Background,
  BreakpointLine,
  GitEntry,
  ResultRow,
  DebugValueRow,
  GitReviewScope,
  NoteRow,
  NotesFolder,
  NotesBackground,
  NotesSyncLine,
  NotesSyncHeld,
  NotesSyncSave,
  NotesSyncCopy,
  NotesSyncNews,
};

struct MenuItemSpec {
  ActionId action = ActionId::Colorscheme;
  std::string_view label;
  std::string_view accelerator;
  std::array<std::string_view, 2> args{};
  std::size_t arg_count = 0;
  bool separator = false;
  bool checkable = false;
  MenuId submenu = MenuId::None;
  std::string_view command_name;
};

struct MenuSpec {
  MenuId id = MenuId::None;
  std::string_view label;
  std::span<const MenuItemSpec> items;
};

inline constexpr std::size_t kMaxMenuBarItems = 24;

inline constexpr std::size_t kWindowControlButtonCount = 3;

struct VisibleMenuBarItem {
  MenuId id = MenuId::None;
  SDL_FRect rect{};
  bool active = false;
};

using VisibleMenuBarItems = util::InlineVector<VisibleMenuBarItem, kMaxMenuBarItems>;
using MenuBarOverflowIds = util::InlineVector<MenuId, kMaxMenuBarItems>;

struct MenuContext {
  bool remote_project = false;
  bool host_connected = false;
  bool debugger_enabled = false;
  bool debug_session = false;
  bool compare_selection = false;
  bool tabs_to_the_left = false;
  bool tabs_to_the_right = false;
  project::GitAvailability git = project::GitAvailability::Unknown;
};

bool MenuItemInContext(const MenuItemSpec& item, const MenuContext& context);
void AppendMenuItemsInContext(std::span<const MenuItemSpec> items, const MenuContext& context,
                              std::vector<MenuItemSpec>& out);

std::span<const MenuSpec> WorkspaceMenuSpecs();
const MenuSpec* FindWorkspaceMenuSpec(MenuId id);
std::span<const MenuItemSpec> WorkspacePlaceMenuItems();
std::string_view WorkspacePlaceName(std::string_view view_id);
MenuItemSpec OverflowMenuItem(const ToolbarItem& item);
std::span<const MenuItemSpec> WorkspaceTreeContextMenuItems(TreeContextTargetKind target);
bool IsLspDrivenMenuAction(ActionId id);
std::string_view LspMenuActionFeatureId(ActionId id);
std::string_view LspMenuActionDisabledReason(ActionId id,
                                             bool served_by_plugin,
                                             const LspClient::ReadinessSnapshot& snapshot);

MenuId ParseMenuId(std::string_view name);

struct ContributedMenuItemView {
  std::string id;
  std::string action;
  std::string label;
  std::string accelerator;
  bool separator_before = false;
  std::string plugin_id;
};

std::vector<ContributedMenuItemView> ContributedMenuItems(
    MenuId menu_id,
    const plugin::PluginHost& plugin_host);

struct ResolvedMenu {
  struct ContributedText {
    std::string label;
    std::string accelerator;
    std::string command_name;
  };
  std::vector<ContributedText> contributed;
  std::vector<MenuItemSpec> items;
  std::span<const MenuItemSpec> shown;
  std::uint64_t opening = 0;
};

}
