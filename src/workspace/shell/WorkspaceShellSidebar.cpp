#include "workspace/services/RemoteHostActivityRows.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/actions/WorkspaceActionCoordinator.h"
#include "workspace/services/AgentStatusService.h"
#include "workspace/render/SidebarDockPaint.h"
#include "workspace/shell/WorkspaceShell.h"

#include "workspace/SidebarMetrics.h"
#include "workspace/UiMetrics.h"

#include "workspace/git/GitSidebarHeaderLayout.h"
#include "workspace/ProjectSearchPanelLayout.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include "workspace/render/SidebarListPaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/git/WorkspaceGitSidebarPresentation.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/SidebarRail.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/coordinators/WorkspaceSidebarCoordinator.h"

namespace microide::workspace {

namespace {


constexpr float kGitSidebarListGap = 8.0f;
constexpr float kGitSidebarHeaderMenuButtonSize = 16.0f;

}

std::optional<SDL_FRect> WorkspaceShell::GitSidebarOutgoingBaseButtonRect(
    const SDL_FRect& sidebar_rect) const {
  const auto& lines = BuildGitSidebarLines();
  const auto list_layout = ComputeGitSidebarListLayout(sidebar_rect, lines.size());
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const auto& line = lines[i];
    if (line.kind != GitSidebarLine::Kind::Header ||
        line.section != GitSidebarEntry::Section::Outgoing) {
      continue;
    }

    const int visible_row = static_cast<int>(i) - list_layout.scroll_row;
    if (visible_row < 0 || visible_row >= list_layout.visible_rows) {
      return std::nullopt;
    }

    const SDL_FRect row_rect = ScrollableListRowRect(list_layout, visible_row);
    const float size = std::min(kGitSidebarHeaderMenuButtonSize, row_rect.h - 2.0f);
    return MakeRect(row_rect.x + row_rect.w - size - 4.0f, row_rect.y + (row_rect.h - size) * 0.5f,
                    size, size);
  }
  return std::nullopt;
}

std::vector<std::string> WorkspaceShell::GitSidebarSummaryLines() const {
  std::vector<std::string> lines;

  const GitSidebarViewModel& view_model =
      workspace::CachedGitSidebarPresentation(context_.current_project_state.sidebar.git,
                                              context_.current_project_state.root,
                                              context_.current_project_state.branch_review)
          .view_model;
  lines.insert(lines.end(), view_model.summary_lines.begin(), view_model.summary_lines.end());
  if (!view_model.workflow_summary_line.empty()) {
    lines.push_back(view_model.workflow_summary_line);
  }
  if (!view_model.commit_summary_line.empty()) {
    lines.push_back(view_model.commit_summary_line);
  }
  if (!view_model.selection_summary_line.empty()) {
    lines.push_back(view_model.selection_summary_line);
  }
  return lines;
}

float WorkspaceShell::GitSidebarSummaryHeight() const {
  const GitSidebarViewModel& view_model =
      workspace::CachedGitSidebarPresentation(context_.current_project_state.sidebar.git,
                                              context_.current_project_state.root,
                                              context_.current_project_state.branch_review)
          .view_model;

  return static_cast<float>(view_model.summary_lines.size()) * git_sidebar_header::kSummaryLineHeight;
}

git_sidebar_header::ChangesHeader WorkspaceShell::GitChangesHeader(const SDL_FRect& sidebar_rect) const {
  return git_sidebar_header::LayOutChangesHeader(sidebar_rect, context_.current_project_state.sidebar.git.repo_available);
}

std::optional<git_sidebar_header::SectionActionRow> WorkspaceShell::GitSectionActionsOnScreen(
    const SDL_FRect& sidebar_rect) const {
  const auto& lines = BuildGitSidebarLines();
  const std::optional<std::size_t> line = GitSectionActionLine(lines);
  if (!line.has_value()) {
    return std::nullopt;
  }
  const auto list_layout = ComputeGitSidebarListLayout(sidebar_rect, lines.size());
  const int visible_row = static_cast<int>(*line) - list_layout.scroll_row;
  if (visible_row < 0 || visible_row >= list_layout.visible_rows) {
    return std::nullopt;
  }
  const SDL_FRect row = ScrollableListRowRect(list_layout, visible_row);
  return git_sidebar_header::SectionActionRow{.section = lines[*line].section,
                             .row = row,
                             .actions = git_sidebar_header::LayOutSectionActions(row)};
}

float WorkspaceShell::GitSidebarListTop(const SDL_FRect& sidebar_rect) const {
  const float summary_height = GitSidebarSummaryHeight();
  const float commit_height = GitSidebarCommitWorkflowHeight(sidebar_rect);
  return GitChangesHeader(sidebar_rect).bottom + summary_height +
         (summary_height > 0.0f ? kGitSidebarListGap * 0.5f : 0.0f) + commit_height +
         (commit_height > 0.0f ? kGitSidebarListGap : 0.0f);
}

ScrollableListLayout WorkspaceShell::ComputeProjectSearchSidebarListLayout(
    const SDL_FRect& sidebar_rect,
    std::size_t line_count) const {
  return ComputeScrollableListLayout(sidebar_rect, sidebar_rect.y + project_search_panel::ResultsTop(
                                         ProjectSearchScopeExpanded()),
                                     line_count, context_.current_project_state.sidebar.scroll_row, kSidebarInset,
                                     ui::kRowHeight, ui::kRowHeight - 2.0f);
}

ScrollableListLayout WorkspaceShell::ComputeGitSidebarListLayout(const SDL_FRect& sidebar_rect,
                                                                 std::size_t line_count) const {
  return ComputeScrollableListLayout(sidebar_rect, GitSidebarListTop(sidebar_rect), line_count,
                                     context_.current_project_state.sidebar.scroll_row, kSidebarInset, ui::kRowHeight,
                                     ui::kRowHeight - 2.0f, 0.0f, 0.0f, true);
}

ScrollableListLayout WorkspaceShell::ComputeTreeSidebarListLayout(const SDL_FRect& sidebar_rect,
                                                                  std::size_t line_count) const {
  return ComputeScrollableListLayout(sidebar_rect, sidebar_rect.y + kWorkspaceHeaderHeight + ui::kGapS,
                                     line_count, context_.current_project_state.sidebar.scroll_row, kSidebarInset,
                                     ui::kRowHeight, ui::kRowHeight - 2.0f);
}

ScrollableListLayout WorkspaceShell::ComputeProblemsSidebarListLayout(
    const SDL_FRect& sidebar_rect,
    std::size_t line_count) const {
  return ComputeScrollableListLayout(sidebar_rect, SidebarListTop(sidebar_rect),
                                     line_count, context_.current_project_state.sidebar.scroll_row,
                                     kSidebarInset, ui::kRowHeight, ui::kRowHeight - 2.0f);
}

ScrollableListLayout WorkspaceShell::ComputeTestsSidebarListLayout(const SDL_FRect& sidebar_rect,
                                                                   std::size_t line_count) const {
  return ComputeScrollableListLayout(sidebar_rect, SidebarListTop(sidebar_rect),
                                     line_count, context_.current_project_state.sidebar.scroll_row,
                                     kSidebarInset, ui::kRowHeight, ui::kRowHeight - 2.0f);
}

ScrollableListLayout WorkspaceShell::ComputePluginSidebarListLayout(const SDL_FRect& sidebar_rect,
                                                                    std::size_t item_count) const {
  const auto compute = [&](std::size_t units) {
    return ComputeScrollableListLayout(sidebar_rect, SidebarListTop(sidebar_rect), units,
                                       context_.current_project_state.sidebar.scroll_row, kSidebarInset,
                                       ui::kRowHeight, ui::kRowHeight - 2.0f);
  };
  const PluginSidebarState& plugin = context_.current_project_state.sidebar.plugin;
  if (ActiveSidebarMode() != SidebarMode::Agents || item_count != plugin.items.size()) {
    return compute(item_count);
  }
  const std::function<SidebarListRow(std::size_t)> row_at = [&plugin](std::size_t i) {
    return PluginSidebarListRow(plugin.items[i]);
  };
  const auto wrap_at = [&](float row_width) {
    const std::uint64_t key = SidebarListWrapKey(item_count, row_at, row_width, text_renderer_);
    auto& cache = plugin.wrap_cache;
    if (cache[1] != nullptr && cache[1]->key == key) {
      std::swap(cache[0], cache[1]);
    }
    if (cache[0] == nullptr || cache[0]->key != key) {
      cache[1] = std::move(cache[0]);
      cache[0] = WrapSidebarListRows(key, item_count, row_at, row_width, text_renderer_);
    }
    return cache[0];
  };
  std::shared_ptr<const ScrollableListWrap> wrap = wrap_at(compute(0).row_width);
  ScrollableListLayout layout = compute(wrap->lines.size());
  if (layout.max_scroll > 0) {
    wrap = wrap_at(layout.row_width);
    layout = compute(wrap->lines.size());
  }
  layout.wrap = std::move(wrap);
  return layout;
}

PanelHeader WorkspaceShell::SidebarPanelHeader(const WorkspaceLayout& layout) const {
  const ProjectWorkspaceState& state = context_.current_project_state;
  if (!state.sidebar.visible) {
    return PanelHeader{};
  }
  return LayOutPanelHeader(ActiveSidebarMode(), layout.sidebar, state.directory_tree.CanCollapseAll(),
                           SidebarShowsDetail(state.sidebar));
}

std::optional<SDL_FRect> WorkspaceShell::SidebarDockControlAt(const WorkspaceLayout& layout, float x, float y) const {
  if (!Contains(layout.sidebar_dock, x, y)) {
    return std::nullopt;
  }
  if (const SDL_FRect line = SidebarDockLineRect(layout.sidebar_dock); Contains(line, x, y)) {
    return line;
  }
  const LiveDockState& dock = context_.live_dock;
  if (!LiveDockService::Expanded(context_) || dock.rows == nullptr) {
    return std::nullopt;
  }
  const ScrollableListLayout list = SidebarDockList(layout.sidebar_dock, dock.rows->size(), dock.scroll_row);
  const std::optional<std::size_t> index = ScrollableListItemAt(list, x, y, dock.rows->size());
  return index.has_value() ? std::optional<SDL_FRect>(ScrollableListItemRect(list, *index)) : std::nullopt;
}

void WorkspaceShell::RefreshDockHostRows() {
  LiveDockState& dock = context_.live_dock;
  dock.host_rows = glue_->remote_host_service != nullptr ? glue_->remote_host_service->DockHostRows()
                                                         : std::vector<plugin::PluginHost::SidebarItem>{};
  ++dock.host_revision;
}

bool WorkspaceShell::ClickSidebarDock(const WorkspaceLayout& layout, float x, float y) {
  if (Contains(SidebarDockLineRect(layout.sidebar_dock), x, y)) {
    return ActionCoordinator(MakeActionContext()).Execute(ActionId::DockToggle, {}, ActionSource::Shortcut);
  }
  const LiveDockState& dock = context_.live_dock;
  if (!LiveDockService::Expanded(context_) || dock.rows == nullptr) {
    return true;
  }
  const std::shared_ptr<const std::vector<plugin::PluginHost::SidebarItem>> rows = dock.rows;
  const ScrollableListLayout list = SidebarDockList(layout.sidebar_dock, rows->size(), dock.scroll_row);
  const std::optional<std::size_t> index = ScrollableListItemAt(list, x, y, rows->size());
  if (!index.has_value()) {
    return true;
  }
  const plugin::PluginHost::SidebarItem& item = (*rows)[*index];
  if (item.collapsible) {
    AgentStatusService(context_).ToggleGroup(item.id);
    LiveDockService(context_).Invalidate();
    RequestPreparedFrame();
    return true;
  }
  if (item.id == kDockSummaryRowId) {
    return ActionCoordinator(MakeActionContext()).Execute(ActionId::SidebarShow, {"host"}, ActionSource::Shortcut);
  }
  const std::string_view target = AgentStatusService::RowTarget(item.id);
  return target.empty() ||
         ActionCoordinator(MakeActionContext()).Execute(ActionId::AgentsFocus, {std::string(target)}, ActionSource::Shortcut);
}

SidebarRailLayout WorkspaceShell::SidebarRail(const WorkspaceLayout& layout) const {
  const ProjectWorkspaceState& state = context_.current_project_state;
  if (!state.sidebar.visible) {
    return SidebarRailLayout{};
  }
  return ComputeSidebarRail(layout.sidebar_rail,
                            OrderedSidebarViews(plugin_runtime_.Host(), state.sidebar_policies),
                            state.sidebar.view_id);
}

const std::vector<WorkspaceShell::GitSidebarLine>& WorkspaceShell::BuildGitSidebarLines() const {
  return workspace::CachedGitSidebarPresentation(context_.current_project_state.sidebar.git,
                                                 context_.current_project_state.root,
                                                 context_.current_project_state.branch_review)
      .lines;
}

bool WorkspaceShell::ToggleGitSidebarDirectoryCollapsed(const std::string& tree_node_key) {
  if (tree_node_key.empty()) {
    return false;
  }
  auto& git = context_.current_project_state.sidebar.git;
  auto& collapsed = git.collapsed_directory_keys;
  const auto it = collapsed.find(tree_node_key);
  if (it == collapsed.end()) {
    collapsed.insert(tree_node_key);
  } else {
    collapsed.erase(it);
  }

  if (git.selected_index < git.entries.size()) {
    const std::vector<GitSidebarLine>& lines = BuildGitSidebarLines();
    if (!FindSelectedGitSidebarLineIndex(lines, git.selected_index).has_value()) {
      std::optional<std::size_t> nearest;
      for (const GitSidebarLine& line : lines) {
        if (line.kind == GitSidebarLine::Kind::Entry && line.entry_index >= 0) {
          const auto candidate = static_cast<std::size_t>(line.entry_index);
          if (candidate >= git.selected_index) {
            nearest = candidate;
            break;
          }
          nearest = candidate;
        }
      }
      if (nearest.has_value()) {
        git.selected_index = *nearest;
      }
    }
  }
  RequestPreparedFrame();
  return true;
}

std::optional<std::size_t> WorkspaceShell::SelectedGitSidebarLineIndex() const {
  if (context_.current_project_state.sidebar.git.selected_index >= context_.current_project_state.sidebar.git.entries.size()) {
    return std::nullopt;
  }

  return FindSelectedGitSidebarLineIndex(BuildGitSidebarLines(),
                                         context_.current_project_state.sidebar.git.selected_index);
}

void WorkspaceShell::SetGitOutgoingBaseChoice(OutgoingBaseChoice choice) {
  context_.current_project_state.sidebar.git.outgoing_base_choice = std::move(choice);
  MakePersistenceCoordinator().SaveSessionState();
  RequestGitSidebarRefresh(GitSidebarRefreshScope::Full);
  ConsumeGitSidebarRefresh();
}

}
