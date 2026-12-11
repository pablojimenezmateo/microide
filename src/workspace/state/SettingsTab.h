#pragma once

#include <cstddef>
#include <optional>

#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

struct TabLocation {
  std::size_t group = 0;
  std::size_t tab = 0;
};

inline std::optional<TabLocation> FindSettingsTab(const ProjectWorkspaceState& state) {
  for (std::size_t g = 0; g < state.editor_groups.size(); ++g) {
    const EditorGroup& group = state.editor_groups[g];
    for (std::size_t t = 0; t < group.open_tabs.size(); ++t) {
      if (group.open_tabs[t].kind == TabEntry::Kind::Settings) {
        return TabLocation{.group = g, .tab = t};
      }
    }
  }
  return std::nullopt;
}

inline std::optional<std::size_t> GroupShowingSettings(const ProjectWorkspaceState& state) {
  for (std::size_t g = 0; g < state.editor_groups.size(); ++g) {
    const EditorGroup& group = state.editor_groups[g];
    if (group.has_active_tab() && group.active_tab().kind == TabEntry::Kind::Settings) {
      return g;
    }
  }
  return std::nullopt;
}

inline bool SettingsTabHasFocus(const ProjectWorkspaceState& state) {
  const EditorGroup& group = state.focused_group();
  return state.surface.focus == FocusTarget::Editor && group.has_active_tab() &&
         group.active_tab().kind == TabEntry::Kind::Settings;
}

inline TabEntry MakeSettingsTab() {
  TabEntry tab;
  tab.kind = TabEntry::Kind::Settings;
  tab.title = "Settings";
  return tab;
}

}
