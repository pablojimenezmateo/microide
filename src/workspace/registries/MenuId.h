#pragma once

#include <cstddef>

namespace microide::workspace {

enum class MenuId {
  None,
  File,
  Edit,
  View,
  Go,
  Git,
  Remote,
  SidebarMode,
  PanelHeaderOverflow,
  TabHeaderOverflow,
  GitOutgoingBase,
  EditorContext,
  DiffContext,
  EditorTabContext,
  Terminal,
  Debug,
  Help,
  TerminalContext,
  TerminalTabContext,
  ProjectTabContext,
  ProjectTabOverflow,
  EditorTabOverflow,
  PanelTabOverflow,
  SettingChoice,
};

inline constexpr std::size_t kMenuIdCount = static_cast<std::size_t>(MenuId::SettingChoice) + 1;

constexpr bool IsHiddenTabsMenu(MenuId id) {
  return id == MenuId::ProjectTabOverflow || id == MenuId::EditorTabOverflow || id == MenuId::PanelTabOverflow;
}

constexpr bool IsMenuBarTopLevelMenu(MenuId id) {
  return id != MenuId::SidebarMode && id != MenuId::PanelHeaderOverflow && id != MenuId::TabHeaderOverflow &&
         id != MenuId::GitOutgoingBase && id != MenuId::SettingChoice &&
         id != MenuId::EditorContext && id != MenuId::DiffContext && id != MenuId::EditorTabContext &&
         id != MenuId::TerminalContext && id != MenuId::TerminalTabContext &&
         id != MenuId::ProjectTabContext && !IsHiddenTabsMenu(id) && id != MenuId::None;
}

}
