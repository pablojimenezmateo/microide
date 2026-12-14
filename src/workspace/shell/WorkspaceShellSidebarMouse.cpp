#include <memory>

#include "workspace/render/GitSidebarPaint.h"
#include "workspace/render/SidebarDockPaint.h"
#include "workspace/render/SidebarListPaint.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/services/TerminalPanelService.h"

#include "workspace/ProjectSearchPanelLayout.h"
#include "workspace/git/GitSidebarHeaderLayout.h"

#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/actions/WorkspaceActionCoordinator.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/coordinators/WorkspacePathMutationCoordinator.h"
#include "workspace/coordinators/WorkspaceSidebarMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/services/LiveDockService.h"
#include "workspace/services/SidebarService.h"

namespace microide::workspace {

SidebarMouseCoordinator& WorkspaceShell::MakeSidebarMouseCoordinator() {
  if (glue_->sidebar_mouse_coordinator != nullptr) {
    return *glue_->sidebar_mouse_coordinator;
  }
  glue_->sidebar_mouse_coordinator = std::make_unique<SidebarMouseCoordinator>(
      context_.current_project_state, context_.live_dock, context_.interaction_state,
      SidebarMouseCoordinator::Services{
          .sidebar = MakeSidebarService(),
          .menus = MakeMenuCoordinator(),
      },
      SidebarMouseCoordinator::Operations{
          .active_sidebar_mode = [this]() { return ActiveSidebarMode(); },
          .begin_project_search_edit =
              [this](ProjectSearchEditField field) { BeginProjectSearchEdit(field); },
          .commit_project_search_edit = [this]() { CommitProjectSearchEdit(); },
          .toggle_project_search_pattern_mode = [this]() { ToggleProjectSearchPatternMode(); },
          .cycle_project_search_case_mode = [this]() { CycleProjectSearchCaseMode(); },
          .toggle_project_search_hidden_files = [this]() { ToggleProjectSearchHiddenFiles(); },
          .toggle_project_search_scope_expanded =
              [this]() { ToggleProjectSearchScopeExpanded(); },
          .request_project_search_replace_all = [this]() { RequestProjectSearchReplaceAll(); },
          .build_project_search_line_map = [this]() { return BuildProjectSearchLineMap(); },
          .compute_project_search_sidebar_list_layout =
              [this](const SDL_FRect& rect, std::size_t count) {
                return ComputeProjectSearchSidebarListLayout(rect, count);
              },
          .open_file_at_location =
              [this](const std::filesystem::path& path, std::size_t line, std::size_t column) {
                OpenFileAtLocation(path, line, column);
              },
          .seed_buffer_search_from_project_search =
              [this]() { OpenBufferSearchFromProjectSearchResult(); },
          .git_changes_header = [this](const SDL_FRect& rect) { return GitChangesHeader(rect); },
          .git_section_actions = [this](const SDL_FRect& rect) { return GitSectionActionsOnScreen(rect); },
          .open_git_commit_workflow = [this]() { return OpenCommitWorkflow(); },
          .confirm_commit_workflow = [this]() { return RequestCommitWorkflowCommit(); },
          .git_sidebar_outgoing_base_button_rect =
              [this](const SDL_FRect& rect) { return GitSidebarOutgoingBaseButtonRect(rect); },
          .execute_action =
              [this](ActionId id, const std::vector<std::string>& args, ActionSource source) {
                return ActionCoordinator(MakeActionContext()).Execute(id, args, source);
              },
          .git_sidebar_list_top = [this](const SDL_FRect& rect) { return GitSidebarListTop(rect); },
          .build_git_sidebar_lines =
              [this]() -> const std::vector<GitSidebarLine>& { return BuildGitSidebarLines(); },
          .compute_git_sidebar_list_layout =
              [this](const SDL_FRect& rect, std::size_t count) {
                return ComputeGitSidebarListLayout(rect, count);
              },
          .painted_git_sidebar_list =
              [this]() {
                SidebarMouseCoordinator::Operations::PaintedGitList painted;
                const PaintedGitSidebarList list = PaintedGitSidebarListOf(frame_state_);
                if (list.lines != nullptr) {
                  painted.lines = list.lines;
                  painted.layout = *list.layout;
                  for (const GitPanelRowPaint& row : frame_state_.git_panel.rows) {
                    if (row.base_button.w > 0.0f) {
                      painted.outgoing_base_button = row.base_button;
                    }
                  }
                }
                return painted;
              },
          .empty_state_action_at =
              [this](SDL_FPoint point) { return SidebarEmptyStateActionAt(frame_state_, point); },
          .resolve_git_sidebar_entry =
              [this](const GitSidebarLine& line) {
                return ResolvePaintedGitEntry(frame_state_, line, context_.current_project_state.sidebar.git);
              },
          .toggle_git_sidebar_directory_collapsed =
              [this](const std::string& tree_node_key) {
                return ToggleGitSidebarDirectoryCollapsed(tree_node_key);
              },
          .dispatch_git_sidebar_action =
              [this](GitSidebarActionId action, std::size_t index) {
                return DispatchGitSidebarAction(action, index);
              },
          .compute_problems_sidebar_list_layout =
              [this](const SDL_FRect& rect, std::size_t count) {
                return ComputeProblemsSidebarListLayout(rect, count);
              },
          .compute_tests_sidebar_list_layout =
              [this](const SDL_FRect& rect, std::size_t count) {
                return ComputeTestsSidebarListLayout(rect, count);
              },
          .compute_plugin_sidebar_list_layout =
              [this](const SDL_FRect& rect, std::size_t count) {
                return ComputePluginSidebarListLayout(rect, count);
              },
          .open_selected_plugin_sidebar_item =
              [this](KeyboardAfterOpen keyboard) { return OpenSelectedPluginSidebarItem(keyboard); },
          .toggle_plugin_sidebar_item = [this]() { return ToggleSelectedPluginSidebarItem(); },
          .panel_header = [this](const WorkspaceLayout& layout) { return SidebarPanelHeader(layout); },
          .compute_tree_sidebar_list_layout =
              [this](const SDL_FRect& rect, std::size_t count) {
                return ComputeTreeSidebarListLayout(rect, count);
              },
          .sidebar_dock_list =
              [this](const SDL_FRect& dock) {
                return SidebarDockList(dock, LiveDockService::Expanded(context_) ? context_.live_dock.wrap : nullptr,
                                       context_.live_dock.scroll_row);
              },
          .compute_editor_group_rects =
              [this](const WorkspaceLayout& layout) { return ComputeEditorGroupRectsForState(layout); },
          .editor_split_room =
              [this](std::size_t group, const SDL_FRect& area) {
                return EditorSplitRoomAt(context_.current_project_state.editor_split, group, area);
              },
          .terminal_drop_rect = [this](const WorkspaceLayout& layout) -> std::optional<SDL_FRect> {
            if (!BottomPanelVisible() || context_.current_project_state.panel.content != PanelContentKind::Terminal) {
              return std::nullopt;
            }
            return BottomPanelContentRect(layout);
          },
          .open_path_in_group =
              [this](const std::filesystem::path& path, std::size_t group) {
                EditorTabService& tabs = MakeEditorTabService();
                if (!tabs.FocusEditorGroupAt(group)) {
                  return false;
                }
                OpenFile(path);
                context_.current_project_state.surface.focus = FocusTarget::Editor;
                return true;
              },
          .open_path_in_new_group =
              [this](const std::filesystem::path& path, std::size_t group, EditorSplitOrientation orientation,
                     bool insert_before) {
                EditorTabService& tabs = MakeEditorTabService();
                if (!tabs.FocusEditorGroupAt(group)) {
                  return false;
                }
                OpenFile(path);
                context_.current_project_state.surface.focus = FocusTarget::Editor;
                const EditorGroup& target = context_.current_project_state.focused_group();
                if (target.open_tabs.size() >= 2) {
                  return tabs.MoveTabToNewGroup(group, target.active_tab_index, group, orientation, insert_before);
                }
                if (!tabs.SplitEditorGroup(orientation)) {
                  return false;
                }
                if (insert_before) {
                  (void)tabs.MoveEditorGroupInDirection(orientation == EditorSplitOrientation::Vertical
                                                            ? EditorGroupDirection::Left
                                                            : EditorGroupDirection::Up);
                }
                return true;
              },
          .paste_tree_path =
              [this](const std::filesystem::path& source, bool cut, const std::filesystem::path& folder) {
                EditorTabService& editor_tabs = MakeEditorTabService();
                PromptSurfaceService& prompt_surfaces = MakePromptSurfaceService();
                std::string refusal =
                    MakePathMutationCoordinator(editor_tabs, prompt_surfaces).PastePath(source, cut, folder);
                if (!refusal.empty()) {
                  Notify(NotificationService::Tone::Warning, refusal);
                }
                return refusal;
              },
          .type_path_into_terminal =
              [this](const std::filesystem::path& path) {
                context_.current_project_state.surface.focus = FocusTarget::Panel;
                MakeTextInputCoordinator().PasteTextIntoTerminal(
                    MakeTerminalPanelService().DroppedPathText(ActiveTerminalPane(), path));
              },
      });
  return *glue_->sidebar_mouse_coordinator;
}

}
