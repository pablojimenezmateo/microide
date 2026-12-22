#include "workspace/notes/NotesPlaceTargets.h"

#include <utility>

#include "project/NotesLibrary.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

namespace notes = project::notes;

namespace {

bool NotesPlaceShown(const SidebarState& sidebar) {
  const SidebarViewSpec* view = FindBuiltinSidebarView(sidebar.view_id);
  return sidebar.visible && view != nullptr && view->mode == SidebarMode::Notes;
}

bool NotesPlaceHasTheKeyboard(const ProjectWorkspaceState& state) {
  const FocusTarget focus = state.surface.focus == FocusTarget::Overlay && state.overlay.visible
                                ? FocusAfterOverlay(state)
                                : state.surface.focus;
  return focus == FocusTarget::Sidebar && NotesPlaceShown(state.sidebar);
}

std::optional<std::filesystem::path> RowInHandElseOpenNote(const ProjectWorkspaceState& state,
                                                           const TreeContextMenuState& menu,
                                                           const std::filesystem::path& active_tab,
                                                           bool (*accepts)(const NotesRowTarget& row)) {
  NotesRowTarget row = NotesTargetOf(state.sidebar, menu);
  const bool row_in_hand = menu.open ? row.kind != TreeContextTargetKind::None : NotesPlaceHasTheKeyboard(state);
  if (!row_in_hand && !active_tab.empty() && notes::IsNote(active_tab)) {
    return active_tab;
  }
  return accepts(row) ? std::optional(std::move(row.path)) : std::nullopt;
}

}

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
  const PluginSidebarState& place = sidebar.plugin;
  if (!NotesPlaceShown(sidebar) || place.selected_index >= place.items.size()) {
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

std::optional<std::filesystem::path> NoteCommandTarget(const ProjectWorkspaceState& state,
                                                       const TreeContextMenuState& menu,
                                                       const std::filesystem::path& active_tab) {
  return RowInHandElseOpenNote(state, menu, active_tab, [](const NotesRowTarget& row) {
    return row.kind == TreeContextTargetKind::NoteRow;
  });
}

std::optional<std::filesystem::path> NoteOrFolderCommandTarget(const ProjectWorkspaceState& state,
                                                               const TreeContextMenuState& menu,
                                                               const std::filesystem::path& active_tab) {
  return RowInHandElseOpenNote(state, menu, active_tab, &IsMovableNotesTarget);
}

}
