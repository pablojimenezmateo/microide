#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>

#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

struct TabLocation {
  std::size_t group = 0;
  std::size_t tab = 0;
};

constexpr bool IsToolTab(TabEntry::Kind kind) {
  return kind == TabEntry::Kind::Settings || kind == TabEntry::Kind::Shortcuts || kind == TabEntry::Kind::MarkdownView;
}

inline std::optional<TabLocation> FindTabById(const ProjectWorkspaceState& state, std::uint64_t id) {
  for (std::size_t g = 0; g < state.editor_groups.size(); ++g) {
    const auto& tabs = state.editor_groups[g].open_tabs;
    for (std::size_t t = 0; t < tabs.size(); ++t) {
      if (tabs[t].stable_id == id) {
        return TabLocation{.group = g, .tab = t};
      }
    }
  }
  return std::nullopt;
}

inline std::optional<TabLocation> FindToolTab(const ProjectWorkspaceState& state, TabEntry::Kind kind) {
  for (std::size_t g = 0; g < state.editor_groups.size(); ++g) {
    const EditorGroup& group = state.editor_groups[g];
    for (std::size_t t = 0; t < group.open_tabs.size(); ++t) {
      if (group.open_tabs[t].kind == kind) {
        return TabLocation{.group = g, .tab = t};
      }
    }
  }
  return std::nullopt;
}

inline std::optional<std::size_t> GroupShowingTool(const ProjectWorkspaceState& state, TabEntry::Kind kind) {
  for (std::size_t g = 0; g < state.editor_groups.size(); ++g) {
    const EditorGroup& group = state.editor_groups[g];
    if (group.has_active_tab() && group.active_tab().kind == kind) {
      return g;
    }
  }
  return std::nullopt;
}

inline std::optional<TabEntry::Kind> FocusedToolTab(const ProjectWorkspaceState& state) {
  const EditorGroup& group = state.focused_group();
  if (state.surface.focus != FocusTarget::Editor || !group.has_active_tab() || !IsToolTab(group.active_tab().kind)) {
    return std::nullopt;
  }
  return group.active_tab().kind;
}

inline bool ToolTabHasFocus(const ProjectWorkspaceState& state, TabEntry::Kind kind) {
  return FocusedToolTab(state) == kind;
}

inline bool IsLexicallyNormal(const std::filesystem::path& path) {
  for (const std::filesystem::path& part : path) {
    if (part.native() == "." || part.native() == ".." || part.empty()) {
      return false;
    }
  }
  return true;
}

inline bool SameDocument(const std::filesystem::path& tab_path, const std::filesystem::path& document) {
  return tab_path == document || (!IsLexicallyNormal(tab_path) && tab_path.lexically_normal() == document);
}

inline std::optional<std::size_t> MarkdownSourceGroup(const std::vector<EditorGroup>& groups,
                                                      const std::filesystem::path& document) {
  for (std::size_t g = 0; g < groups.size(); ++g) {
    for (const TabEntry& tab : groups[g].open_tabs) {
      if (tab.kind == TabEntry::Kind::Editor && SameDocument(tab.path, document)) {
        return g;
      }
    }
  }
  return std::nullopt;
}

inline bool HasMarkdownSourceTab(const std::vector<EditorGroup>& groups, const std::filesystem::path& document) {
  return MarkdownSourceGroup(groups, document).has_value();
}

inline std::optional<TabLocation> FindMarkdownView(const ProjectWorkspaceState& state,
                                                   const std::filesystem::path& document) {
  for (std::size_t g = 0; g < state.editor_groups.size(); ++g) {
    const EditorGroup& group = state.editor_groups[g];
    for (std::size_t t = 0; t < group.open_tabs.size(); ++t) {
      const TabEntry& tab = group.open_tabs[t];
      if (tab.kind == TabEntry::Kind::MarkdownView && tab.path == document) {
        return TabLocation{.group = g, .tab = t};
      }
    }
  }
  return std::nullopt;
}

inline bool ReadingViewShownForFocusedDocument(const ProjectWorkspaceState& state) {
  const EditorGroup& group = state.focused_group();
  if (!group.has_active_tab()) {
    return false;
  }
  const TabEntry& tab = group.active_tab();
  return tab.kind == TabEntry::Kind::MarkdownView ||
         (tab.kind == TabEntry::Kind::Editor && !tab.path.empty() &&
          FindMarkdownView(state, tab.path.lexically_normal()).has_value());
}

inline void RetargetMarkdownViewTab(TabEntry& tab, const std::filesystem::path& document) {
  tab.path = document;
  tab.title = document.filename().string();
}

inline TabEntry MakeMarkdownViewTab(const std::filesystem::path& document) {
  TabEntry tab;
  tab.kind = TabEntry::Kind::MarkdownView;
  RetargetMarkdownViewTab(tab, document);
  EnsureTabStableId(tab);
  return tab;
}

inline TabEntry MakeToolTab(TabEntry::Kind kind) {
  TabEntry tab;
  tab.kind = kind;
  tab.title = kind == TabEntry::Kind::Shortcuts ? "Keyboard Shortcuts" : "Settings";
  return tab;
}

}
