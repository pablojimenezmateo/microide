#include "workspace/git/WorkspaceGitSidebarPresentation.h"
#include "workspace/coordinators/WorkspaceSidebarMouseCoordinator.h"

#include <algorithm>

#include "workspace/SidebarMetrics.h"

#include <utility>

#include "workspace/git/GitSidebarHeaderLayout.h"
#include "workspace/ProjectSearchPanelLayout.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/SidebarService.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"

namespace microide::workspace {

namespace {

SDL_FRect PointerAnchor(const SDL_Event& event) {
  return MakeRect(static_cast<float>(event.button.x), static_cast<float>(event.button.y), 1.0f,
                  1.0f);
}

std::optional<TreeContextTargetKind> NotesMenuTarget(SidebarMode mode, const plugin::PluginHost::SidebarItem& item) {
  return mode == SidebarMode::Notes ? NotesTargetKindOf(item) : std::nullopt;
}

KeyboardAfterOpen KeyboardAfterAClick(const SDL_Event& event, bool on_the_selected_row) {
  return event.button.clicks >= 2 && on_the_selected_row ? KeyboardAfterOpen::MovesToTheEditor
                                                         : KeyboardAfterOpen::StaysInPlace;
}

SDL_FRect RowAnchor(const ScrollableListLayout& list, int row) {
  const int visible = std::max(0, row - list.scroll_row);
  const SDL_FRect rect = ScrollableListRowRect(list, visible);
  return MakeRect(rect.x + 16.0f, rect.y + rect.h, 1.0f, 1.0f);
}

}

SidebarMouseCoordinator::SidebarMouseCoordinator(ProjectWorkspaceState& state,
                                                 LiveDockState& dock,
                                                 InteractionState& interaction_state,
                                                 Services services,
                                                 Operations operations)
    : state_(state),
      dock_(dock),
      interaction_state_(interaction_state),
      services_(services),
      operations_(std::move(operations)) {}

bool SidebarMouseCoordinator::HandleButtonDown(const SDL_Event& event,
                                               const WorkspaceLayout& layout) {
  if (event.button.button == SDL_BUTTON_LEFT && BeginScrollbarDrag(event, layout)) {
    return true;
  }

  if (!state_.sidebar.visible || !Contains(layout.sidebar, event.button.x, event.button.y)) {
    return false;
  }

  state_.surface.focus = FocusTarget::Sidebar;
  if (HandlePanelHeaderButtonDown(event, layout)) {
    return true;
  }
  if (event.button.button == SDL_BUTTON_LEFT && operations_.empty_state_action_at) {
    if (const auto action = operations_.empty_state_action_at(SDL_FPoint{event.button.x, event.button.y})) {
      operations_.execute_action(*action, {}, ActionSource::Menu);
      return true;
    }
  }
  const float local_y = event.button.y - SidebarListTop(layout.sidebar);
  const SidebarMode sidebar_mode = operations_.active_sidebar_mode();

  if (sidebar_mode == SidebarMode::Search) {
    return HandleSearchButtonDown(event, layout, local_y);
  }
  if (sidebar_mode == SidebarMode::Git) {
    return HandleGitButtonDown(event, layout, local_y);
  }
  if (sidebar_mode == SidebarMode::Problems) {
    return HandleProblemsButtonDown(event, layout, local_y);
  }
  if (sidebar_mode == SidebarMode::Tests) {
    return HandleTestsButtonDown(event, layout, local_y);
  }
  if (UsesPluginItemSurface(sidebar_mode)) {
    return HandlePluginButtonDown(event, layout, local_y);
  }
  return HandleTreeButtonDown(event, layout, local_y);
}

bool SidebarMouseCoordinator::HandlePanelHeaderButtonDown(const SDL_Event& event, const WorkspaceLayout& layout) {
  if (event.button.button != SDL_BUTTON_LEFT) {
    return false;
  }
  const PanelHeader header = operations_.panel_header(layout);
  const float x = event.button.x;
  const float y = event.button.y;
  if (!Contains(header.row, x, y)) {
    return false;
  }
  if (header.toolbar.OverflowButtonContains(x, y)) {
    services_.menus.OpenAnchoredMenu(MenuId::PanelHeaderOverflow, header.toolbar.overflow_button);
    return true;
  }
  if (const std::optional<ActionId> action = header.HitTest(x, y); action.has_value()) {
    return operations_.execute_action(*action, {}, ActionSource::Shortcut);
  }
  return header.toolbar.ItemAt(x, y).has_value();
}

bool SidebarMouseCoordinator::HandleSearchButtonDown(const SDL_Event& event,
                                                     const WorkspaceLayout& layout,
                                                     float local_y) {
  const bool is_right = event.button.button == SDL_BUTTON_RIGHT;
  if (event.button.button != SDL_BUTTON_LEFT && !is_right) {
    return true;
  }
  if (is_right) {
    return HandleSearchResultContextMenu(event, layout, local_y);
  }
  const SDL_FPoint point{static_cast<float>(event.button.x), static_cast<float>(event.button.y)};
  for (const auto& field : project_search_panel::SidebarSearchFieldRects(
           layout.sidebar, state_.overlay.workflow.project_search.scope_expanded)) {
    if (field.rect.w > 0.0f && Contains(field.rect, point.x, point.y)) {
      operations_.begin_project_search_edit(field.field);
      return true;
    }
  }

  const struct {
    SDL_FRect rect;
    const std::function<void()>& action;
  } buttons[] = {
      {project_search_panel::ModeButtonRect(layout.sidebar),
       operations_.toggle_project_search_pattern_mode},
      {project_search_panel::CaseButtonRect(layout.sidebar),
       operations_.cycle_project_search_case_mode},
      {project_search_panel::HiddenButtonRect(layout.sidebar),
       operations_.toggle_project_search_hidden_files},
      {project_search_panel::ScopeButtonRect(layout.sidebar),
       operations_.toggle_project_search_scope_expanded},
      {project_search_panel::ReplaceAllButtonRect(layout.sidebar),
       operations_.request_project_search_replace_all},
  };
  for (const auto& button : buttons) {
    if (Contains(button.rect, point.x, point.y)) {
      if (state_.overlay.workflow.project_search.editing) {
        operations_.commit_project_search_edit();
      }
      button.action();
      return true;
    }
  }
  if (local_y < 0.0f) {
    return true;
  }

  const auto line_map = operations_.build_project_search_line_map();
  const auto list_layout =
      operations_.compute_project_search_sidebar_list_layout(layout.sidebar, line_map.size());
  if (const auto line_index =
          ScrollableListItemAtY(list_layout, static_cast<float>(event.button.y), line_map.size());
      line_index.has_value() && line_map[*line_index] >= 0) {
    state_.overlay.workflow.project_search.selected_index =
        static_cast<std::size_t>(line_map[*line_index]);
    const auto& result =
        state_.overlay.workflow.project_search.results[state_.overlay.workflow.project_search.selected_index];
    operations_.open_file_at_location(state_.root / result.relative_path, result.line, result.column);
    if (state_.sidebar.temporary) {
      services_.sidebar.RestorePrevious();
    }
    state_.surface.focus = FocusTarget::Editor;
    operations_.seed_buffer_search_from_project_search();
  }
  return true;
}

bool SidebarMouseCoordinator::HandleSearchResultContextMenu(const SDL_Event& event,
                                                            const WorkspaceLayout& layout,
                                                            float local_y) {
  if (local_y < 0.0f) {
    return true;
  }
  const auto line_map = operations_.build_project_search_line_map();
  const auto list_layout =
      operations_.compute_project_search_sidebar_list_layout(layout.sidebar, line_map.size());
  const auto line_index =
      ScrollableListItemAtY(list_layout, static_cast<float>(event.button.y), line_map.size());
  if (!line_index.has_value() || line_map[*line_index] < 0) {
    return true;
  }
  auto& search = state_.overlay.workflow.project_search;
  search.selected_index = static_cast<std::size_t>(line_map[*line_index]);
  services_.menus.OpenTreeContextMenu(TreeContextTargetKind::ResultRow, state_.root / search.results[search.selected_index].relative_path, PointerAnchor(event));
  return true;
}

bool SidebarMouseCoordinator::OpenSelectionContextMenu(const WorkspaceLayout& layout) {
  switch (operations_.active_sidebar_mode()) {
    case SidebarMode::Search: {
      const auto& search = state_.overlay.workflow.project_search;
      if (search.selected_index >= search.results.size()) {
        return false;
      }
      const std::vector<int> line_map = operations_.build_project_search_line_map();
      const auto line = std::find(line_map.begin(), line_map.end(), static_cast<int>(search.selected_index));
      const auto list = operations_.compute_project_search_sidebar_list_layout(layout.sidebar, line_map.size());
      services_.menus.OpenTreeContextMenu(TreeContextTargetKind::ResultRow, state_.root / search.results[search.selected_index].relative_path, RowAnchor(list, line == line_map.end() ? 0 : static_cast<int>(line - line_map.begin())));
      return true;
    }
    case SidebarMode::Git: {
      const auto& git = state_.sidebar.git;
      if (git.commit_workflow.open || git.selected_index >= git.entries.size()) {
        return false;
      }
      const auto& lines = operations_.build_git_sidebar_lines();
      const auto line = std::find_if(lines.begin(), lines.end(), [&](const GitSidebarLine& candidate) {
        return candidate.kind == GitSidebarLine::Kind::Entry &&
               candidate.entry_index == static_cast<int>(git.selected_index);
      });
      const auto list = operations_.compute_git_sidebar_list_layout(layout.sidebar, lines.size());
      services_.menus.OpenTreeContextMenu(TreeContextTargetKind::GitEntry, git.entries[git.selected_index].path, RowAnchor(list, line == lines.end() ? 0 : static_cast<int>(line - lines.begin())));
      return true;
    }
    case SidebarMode::Problems: {
      const auto& problems = state_.sidebar.problems;
      if (problems.selected_index >= problems.entries.size()) {
        return false;
      }
      const auto list = operations_.compute_problems_sidebar_list_layout(layout.sidebar, problems.entries.size());
      services_.menus.OpenTreeContextMenu(TreeContextTargetKind::ResultRow, problems.entries[problems.selected_index].diagnostic.path, RowAnchor(list, static_cast<int>(problems.selected_index)));
      return true;
    }
    case SidebarMode::Tests: {
      const auto& tests = state_.sidebar.tests;
      if (tests.selected_index >= tests.entries.size()) {
        return false;
      }
      const auto list = operations_.compute_tests_sidebar_list_layout(layout.sidebar, tests.entries.size());
      services_.menus.OpenTreeContextMenu(TreeContextTargetKind::ResultRow, tests.entries[tests.selected_index].file, RowAnchor(list, static_cast<int>(tests.selected_index)));
      return true;
    }
    case SidebarMode::Notes: {
      const PluginSidebarState& place = state_.sidebar.plugin;
      if (place.selected_index >= place.items.size()) {
        return false;
      }
      const auto& item = place.items[place.selected_index];
      const auto target = NotesMenuTarget(SidebarMode::Notes, item);
      if (!target.has_value()) {
        return false;
      }
      const auto list = operations_.compute_plugin_sidebar_list_layout(layout.sidebar, place.items.size());
      services_.menus.OpenTreeContextMenu(*target, item.path, RowAnchor(list, static_cast<int>(place.selected_index)));
      return true;
    }
    case SidebarMode::Tree: {
      const auto& entries = state_.directory_tree.entries();
      const std::size_t selected = state_.directory_tree.selected_index();
      const auto list = operations_.compute_tree_sidebar_list_layout(layout.sidebar, entries.size());
      if (selected >= entries.size()) {
        services_.menus.OpenTreeContextMenu(TreeContextTargetKind::Background, {}, RowAnchor(list, 0));
        return true;
      }
      const auto& entry = entries[selected];
      const TreeContextTargetKind target = !entry.is_directory     ? TreeContextTargetKind::File
                                           : entry.path == state_.root ? TreeContextTargetKind::Root
                                                                       : TreeContextTargetKind::Directory;
      services_.menus.OpenTreeContextMenu(target, entry.path, RowAnchor(list, static_cast<int>(selected)));
      return true;
    }
    default:
      return false;
  }
}

bool SidebarMouseCoordinator::HandleGitButtonDown(const SDL_Event& event,
                                                  const WorkspaceLayout& layout,
                                                  float local_y) {
  const bool is_left = event.button.button == SDL_BUTTON_LEFT;
  const bool is_right = event.button.button == SDL_BUTTON_RIGHT;
  if (!is_left && !is_right) {
    return true;
  }
  const Operations::PaintedGitList painted =
      operations_.painted_git_sidebar_list ? operations_.painted_git_sidebar_list() : Operations::PaintedGitList{};
  if (is_left) {
    const float px = static_cast<float>(event.button.x);
    const float py = static_cast<float>(event.button.y);
    const git_sidebar_header::ChangesHeader header = operations_.git_changes_header(layout.sidebar);
    if (Contains(header.branch_chip, px, py)) {
      return operations_.execute_action(ActionId::GitSwitchBranch, {}, ActionSource::Shortcut);
    }
    auto& workflow = state_.sidebar.git.commit_workflow;
    if (Contains(header.commit_button, px, py)) {
      return workflow.open ? operations_.confirm_commit_workflow()
                           : operations_.execute_action(ActionId::GitCommit, {}, ActionSource::Shortcut);
    }
    if (!workflow.open && Contains(header.message_field, px, py)) {
      return operations_.open_git_commit_workflow();
    }
    if (const auto section = operations_.git_section_actions(layout.sidebar); section.has_value()) {
      if (Contains(section->actions.stage_all, px, py)) {
        return operations_.execute_action(ActionId::GitStageAll, {}, ActionSource::Shortcut);
      }
      if (Contains(section->actions.discard_all, px, py)) {
        return operations_.execute_action(ActionId::GitDiscardAll, {}, ActionSource::Shortcut);
      }
    }
    const std::optional<SDL_FRect> button_rect =
        painted.lines != nullptr ? painted.outgoing_base_button
                                 : operations_.git_sidebar_outgoing_base_button_rect(layout.sidebar);
    if (button_rect.has_value() && Contains(*button_rect, event.button.x, event.button.y)) {
      services_.menus.OpenAnchoredMenu(MenuId::GitOutgoingBase, *button_rect);
      return true;
    }
  }
  const float list_top =
      painted.lines != nullptr ? painted.layout.list_rect.y : operations_.git_sidebar_list_top(layout.sidebar);
  if (event.button.y < list_top || local_y < 0.0f) {
    return true;
  }

  const auto& lines = painted.lines != nullptr ? *painted.lines : operations_.build_git_sidebar_lines();
  const auto list_layout = painted.lines != nullptr
                               ? painted.layout
                               : operations_.compute_git_sidebar_list_layout(layout.sidebar, lines.size());
  const auto line_index =
      ScrollableListItemAtY(list_layout, static_cast<float>(event.button.y), lines.size());
  if (!line_index.has_value()) {
    return true;
  }

  const auto& line = lines[*line_index];
  if (is_right && (line.kind == GitSidebarLine::Kind::Directory ||
                   (line.kind == GitSidebarLine::Kind::Header && line.section == GitSidebarEntry::Section::Outgoing))) {
    const std::filesystem::path scope = state_.root / std::filesystem::path(GitSidebarDirectoryPath(line));
    services_.menus.OpenTreeContextMenu(TreeContextTargetKind::GitReviewScope, scope, PointerAnchor(event));
    return true;
  }
  if (line.kind == GitSidebarLine::Kind::Directory) {
    if (!is_left) {
      return true;
    }
    return operations_.toggle_git_sidebar_directory_collapsed != nullptr &&
           operations_.toggle_git_sidebar_directory_collapsed(line.tree_node_key);
  }
  if (line.kind != GitSidebarLine::Kind::Entry || line.entry_index < 0) {
    return true;
  }

  const std::optional<std::size_t> entry =
      operations_.resolve_git_sidebar_entry
          ? operations_.resolve_git_sidebar_entry(line)
          : (static_cast<std::size_t>(line.entry_index) < state_.sidebar.git.entries.size()
                 ? std::optional<std::size_t>(static_cast<std::size_t>(line.entry_index))
                 : std::nullopt);
  if (!entry.has_value()) {
    return true;
  }
  const bool on_the_selected_row = state_.sidebar.git.selected_index == *entry;
  state_.sidebar.git.selected_index = *entry;
  if (is_right) {
    services_.menus.OpenTreeContextMenu(TreeContextTargetKind::GitEntry, state_.sidebar.git.entries[state_.sidebar.git.selected_index].path, PointerAnchor(event));
    return true;
  }
  const bool opened = operations_.dispatch_git_sidebar_action(GitSidebarActionId::DefaultView,
                                                              state_.sidebar.git.selected_index);
  state_.surface.focus =
      !opened ? FocusTarget::Sidebar
      : KeyboardAfterAClick(event, on_the_selected_row) == KeyboardAfterOpen::MovesToTheEditor
          ? FocusTarget::Editor
          : FocusAfterASidebarClickOpens(state_, layout.sidebar_floats);
  return opened;
}

bool SidebarMouseCoordinator::HandleProblemsButtonDown(const SDL_Event& event,
                                                       const WorkspaceLayout& layout,
                                                       float local_y) {
  if (local_y < 0.0f) {
    return true;
  }

  const auto list_layout =
      operations_.compute_problems_sidebar_list_layout(layout.sidebar, state_.sidebar.problems.entries.size());
  const auto item_index = ScrollableListItemAtY(list_layout, static_cast<float>(event.button.y),
                                                state_.sidebar.problems.entries.size());
  if (!item_index.has_value()) {
    return true;
  }

  state_.sidebar.problems.selected_index = *item_index;
  services_.sidebar.RevealSelectedProblemsLine();
  if (event.button.button == SDL_BUTTON_LEFT) {
    services_.sidebar.OpenProblemItem();
  } else if (event.button.button == SDL_BUTTON_RIGHT) {
    services_.menus.OpenTreeContextMenu(TreeContextTargetKind::ResultRow, state_.sidebar.problems.entries[state_.sidebar.problems.selected_index].diagnostic.path, PointerAnchor(event));
  }
  return true;
}

bool SidebarMouseCoordinator::HandleTestsButtonDown(const SDL_Event& event,
                                                    const WorkspaceLayout& layout,
                                                    float local_y) {
  if (local_y < 0.0f) {
    return true;
  }

  const auto list_layout =
      operations_.compute_tests_sidebar_list_layout(layout.sidebar, state_.sidebar.tests.entries.size());
  const auto item_index = ScrollableListItemAtY(list_layout, static_cast<float>(event.button.y),
                                                state_.sidebar.tests.entries.size());
  if (!item_index.has_value()) {
    return true;
  }

  state_.sidebar.tests.selected_index = *item_index;
  services_.sidebar.RevealSelectedTestsLine();
  if (event.button.button == SDL_BUTTON_LEFT) {
    services_.sidebar.OpenTestItem();
  } else if (event.button.button == SDL_BUTTON_MIDDLE) {
    services_.sidebar.RunTestItem();
  } else if (event.button.button == SDL_BUTTON_RIGHT) {
    services_.menus.OpenTreeContextMenu(TreeContextTargetKind::ResultRow, state_.sidebar.tests.entries[state_.sidebar.tests.selected_index].file, PointerAnchor(event));
  }
  return true;
}

bool SidebarMouseCoordinator::HandlePluginButtonDown(const SDL_Event& event,
                                                     const WorkspaceLayout& layout,
                                                     float local_y) {
  state_.sidebar.notes_filter.editing = false;
  if (local_y < 0.0f) {
    return true;
  }

  const auto list_layout =
      operations_.compute_plugin_sidebar_list_layout(layout.sidebar, state_.sidebar.plugin.items.size());
  const auto item_index = ScrollableListItemAtY(list_layout, static_cast<float>(event.button.y),
                                                state_.sidebar.plugin.items.size());
  if (!item_index.has_value()) {
    if (event.button.button == SDL_BUTTON_RIGHT && operations_.active_sidebar_mode() == SidebarMode::Notes) {
      services_.menus.OpenTreeContextMenu(TreeContextTargetKind::NotesBackground, {}, PointerAnchor(event));
    }
    return true;
  }

  const bool on_the_selected_row = state_.sidebar.plugin.selected_index == static_cast<std::size_t>(*item_index);
  state_.sidebar.plugin.selected_index = *item_index;
  services_.sidebar.RevealSelectedPluginLine();
  if (event.button.button == SDL_BUTTON_LEFT) {
    const auto& item = state_.sidebar.plugin.items[static_cast<std::size_t>(*item_index)];
    if (item.collapsible && operations_.toggle_plugin_sidebar_item) {
      const float label_x =
          ScrollableListItemRect(list_layout, *item_index).x + SidebarRowLabelOffset(item.depth, true);
      if (static_cast<float>(event.button.x) < label_x) {
        operations_.toggle_plugin_sidebar_item();
        return true;
      }
    }
    operations_.open_selected_plugin_sidebar_item(KeyboardAfterAClick(event, on_the_selected_row));
  } else if (event.button.button == SDL_BUTTON_RIGHT) {
    const auto& item = state_.sidebar.plugin.items[static_cast<std::size_t>(*item_index)];
    if (const auto target = NotesMenuTarget(operations_.active_sidebar_mode(), item)) {
      services_.menus.OpenTreeContextMenu(*target, item.path, PointerAnchor(event));
    }
  }
  return true;
}

bool SidebarMouseCoordinator::HandleTreeButtonDown(const SDL_Event& event,
                                                   const WorkspaceLayout& layout,
                                                   float local_y) {
  if (local_y < 0.0f) {
    if (event.button.button == SDL_BUTTON_RIGHT) {
      services_.menus.OpenTreeContextMenu(TreeContextTargetKind::Background, {}, PointerAnchor(event));
    }
    return true;
  }

  const auto& entries = state_.directory_tree.entries();
  const auto list_layout = operations_.compute_tree_sidebar_list_layout(layout.sidebar, entries.size());
  const auto entry_index =
      ScrollableListItemAtY(list_layout, static_cast<float>(event.button.y), entries.size());
  if (entry_index.has_value()) {
    const bool on_the_selected_row = state_.directory_tree.selected_index() == *entry_index;
    state_.directory_tree.SetSelectedIndex(*entry_index);
    const SDL_FRect row_rect = ScrollableListItemRect(list_layout, *entry_index);
    if (Contains(row_rect, event.button.x, event.button.y) &&
        event.button.button == SDL_BUTTON_RIGHT) {
      const auto& entry = entries[*entry_index];
      const TreeContextTargetKind target =
          !entry.is_directory ? TreeContextTargetKind::File
          : entry.path == state_.root ? TreeContextTargetKind::Root
                                      : TreeContextTargetKind::Directory;
      services_.menus.OpenTreeContextMenu(target, entry.path, PointerAnchor(event));
      return true;
    }
    if (Contains(row_rect, event.button.x, event.button.y) && event.button.button == SDL_BUTTON_LEFT) {
      const auto& entry = entries[*entry_index];
      interaction_state_.path_drag = PathDragState{
          .armed = true,
          .double_click = KeyboardAfterAClick(event, on_the_selected_row) == KeyboardAfterOpen::MovesToTheEditor,
          .path = entry.path,
          .is_directory = entry.is_directory,
          .label = entry.label,
          .press_x = static_cast<float>(event.button.x),
          .press_y = static_cast<float>(event.button.y),
          .pointer_x = static_cast<float>(event.button.x),
          .pointer_y = static_cast<float>(event.button.y),
      };
      services_.sidebar.RevealSelectedTreeLine();
    }
    return true;
  }

  if (event.button.button == SDL_BUTTON_RIGHT) {
    services_.menus.OpenTreeContextMenu(TreeContextTargetKind::Background, {}, MakeRect(static_cast<float>(event.button.x), static_cast<float>(event.button.y), 1.0f,
                 1.0f));
  }
  return true;
}

}
