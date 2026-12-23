#include "workspace/notes/NotesPlaceTargets.h"

#include <utility>

#include "project/NotesLibrary.h"
#include "workspace/notes/NotesSyncProblems.h"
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

bool IsNotesRowTarget(TreeContextTargetKind kind) {
  switch (kind) {
    case TreeContextTargetKind::NoteRow:
    case TreeContextTargetKind::NotesFolder:
    case TreeContextTargetKind::NotesSyncLine:
    case TreeContextTargetKind::NotesSyncHeld:
    case TreeContextTargetKind::NotesSyncSave:
    case TreeContextTargetKind::NotesSyncCopy:
    case TreeContextTargetKind::NotesSyncNews:
      return true;
    default:
      return false;
  }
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
    return IsNotesRowTarget(menu.target) ? NotesRowTarget{.kind = menu.target, .path = menu.path} : NotesRowTarget{};
  }
  const PluginSidebarState& place = sidebar.plugin;
  if (!NotesPlaceShown(sidebar) || place.selected_index >= place.items.size()) {
    return {};
  }
  return NotesTargetOfRow(place.items[place.selected_index]).value_or(NotesRowTarget{});
}

std::optional<NotesRowTarget> NotesTargetOfRow(const plugin::PluginHost::SidebarItem& row) {
  if (row.id == kNotesSyncLineRowId) {
    return NotesRowTarget{.kind = TreeContextTargetKind::NotesSyncLine};
  }
  if (std::optional<NotesSyncProblem> problem = NotesSyncProblemOfRow(row.id)) {
    return NotesRowTarget{.kind = MenuTargetOf(problem->kind), .path = std::move(problem->target)};
  }
  if (row.path.empty()) {
    return std::nullopt;
  }
  const bool folder = row.collapsible || row.empty_state;
  return NotesRowTarget{.kind = folder ? TreeContextTargetKind::NotesFolder : TreeContextTargetKind::NoteRow,
                        .path = row.path,
                        .empty_row = row.empty_state};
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
