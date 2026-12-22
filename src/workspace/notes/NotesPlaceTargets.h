#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "plugin/PluginHost.h"
#include "workspace/state/WorkspaceMenuState.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

struct ProjectWorkspaceState;

struct NotesRowTarget {
  TreeContextTargetKind kind = TreeContextTargetKind::None;
  std::filesystem::path path;
  bool empty_row = false;
};

[[nodiscard]] std::optional<TreeContextTargetKind> NotesTargetKindOf(const plugin::PluginHost::SidebarItem& row);
[[nodiscard]] NotesRowTarget NotesTargetOf(const SidebarState& sidebar, const TreeContextMenuState& menu);
[[nodiscard]] std::string NotesFolderForNew(const NotesRowTarget& target);
[[nodiscard]] bool IsMovableNotesTarget(const NotesRowTarget& target);
[[nodiscard]] std::optional<std::filesystem::path> NoteCommandTarget(const ProjectWorkspaceState& state,
                                                                     const TreeContextMenuState& menu,
                                                                     const std::filesystem::path& active_tab);
[[nodiscard]] std::optional<std::filesystem::path> NoteOrFolderCommandTarget(const ProjectWorkspaceState& state,
                                                                             const TreeContextMenuState& menu,
                                                                             const std::filesystem::path& active_tab);

}
