#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "plugin/PluginHost.h"
#include "workspace/state/WorkspaceMenuState.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

struct NotesRowTarget {
  TreeContextTargetKind kind = TreeContextTargetKind::None;
  std::filesystem::path path;
  bool empty_row = false;
};

[[nodiscard]] std::optional<TreeContextTargetKind> NotesTargetKindOf(const plugin::PluginHost::SidebarItem& row);
[[nodiscard]] NotesRowTarget NotesTargetOf(const SidebarState& sidebar, const TreeContextMenuState& menu);
[[nodiscard]] std::string NotesFolderForNew(const NotesRowTarget& target);
[[nodiscard]] bool IsMovableNotesTarget(const NotesRowTarget& target);

}
