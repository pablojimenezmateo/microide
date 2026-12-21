#include "workspace/notes/NotesPlaceTargets.h"

#include "project/NotesLibrary.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"

namespace microide::workspace {

namespace notes = project::notes;

std::string NotesFolderForNew(const NotesRowTarget& target) {
  if (target.kind == TreeContextTargetKind::NoteRow) {
    return notes::NoteFolderOf(target.path).value_or(std::string());
  }
  if (target.kind == TreeContextTargetKind::NotesFolder) {
    return notes::NotesFolderOf(target.path).value_or(std::string());
  }
  return {};
}

bool IsMovableNotesTarget(const NotesRowTarget& target) {
  if (target.empty_row) {
    return false;
  }
  if (target.kind == TreeContextTargetKind::NoteRow) {
    return true;
  }
  if (target.kind != TreeContextTargetKind::NotesFolder) {
    return false;
  }
  const std::optional<std::string> folder = notes::NotesFolderOf(target.path);
  return folder.has_value() && !folder->empty();
}

NotesRowTarget NotesTargetOf(const SidebarState& sidebar, const TreeContextMenuState& menu) {
  if (menu.open) {
    const bool on_notes =
        menu.target == TreeContextTargetKind::NoteRow || menu.target == TreeContextTargetKind::NotesFolder;
    return on_notes ? NotesRowTarget{.kind = menu.target, .path = menu.path} : NotesRowTarget{};
  }
  const SidebarViewSpec* view = FindBuiltinSidebarView(sidebar.view_id);
  const PluginSidebarState& place = sidebar.plugin;
  if (!sidebar.visible || view == nullptr || view->mode != SidebarMode::Notes ||
      place.selected_index >= place.items.size()) {
    return {};
  }
  const plugin::PluginHost::SidebarItem& row = place.items[place.selected_index];
  const std::optional<TreeContextTargetKind> kind = NotesTargetKindOf(row);
  return kind.has_value() ? NotesRowTarget{.kind = *kind, .path = row.path, .empty_row = row.empty_state} : NotesRowTarget{};
}

std::optional<TreeContextTargetKind> NotesTargetKindOf(const plugin::PluginHost::SidebarItem& row) {
  if (row.path.empty()) {
    return std::nullopt;
  }
  return row.collapsible || row.empty_state ? TreeContextTargetKind::NotesFolder : TreeContextTargetKind::NoteRow;
}

}
