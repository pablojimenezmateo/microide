#include "workspace/services/LiveDockService.h"

#include <algorithm>
#include <cstdint>
#include <string_view>

#include "editor/WelcomeView.h"
#include "util/Fnv1a.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/services/AgentStatusService.h"

namespace microide::workspace {
namespace {

bool HostConnected(const ProjectWorkspaceState& state) {
  return state.id.IsRemote() && !state.remote_status.empty() &&
         editor::WorstRemoteStage(state.remote_status) == editor::WelcomeStageState::Done;
}

std::string Counted(std::uint32_t count, std::string_view one, std::string_view many) {
  return std::to_string(count).append(" ").append(count == 1 ? one : many);
}

}

std::string LiveDockService::FoldedText(std::uint32_t needs_you, std::uint32_t working, std::string_view host,
                                        bool host_connected) {
  std::string agents = needs_you > 0 ? Counted(needs_you, "needs you", "need you")
                       : working > 0 ? Counted(working, "working", "working")
                                     : std::string();
  std::string host_line =
      host.empty() ? std::string() : std::string(host).append(" ").append(host_connected ? "connected" : "connecting");
  return JoinHintSegments({agents, host_line});
}

std::uint64_t LiveDockService::Fingerprint() const {
  const ProjectWorkspaceState& current = context_.current_project_state;
  std::uint64_t hash = util::Fnv1aValue(util::kFnv1aOffsetBasis, context_.agent_status.revision);
  hash = util::Fnv1aValue(hash, current.remote_status_revision);
  hash = util::Fnv1aValue(hash, context_.live_dock.host_revision);
  hash = util::Fnv1aValue(hash, HostConnected(current) ? 1u : 0u);
  if (context_.agent_status.records > 0) {
    hash = AgentStatusService::FoldAgentNames(hash, AgentStatusService::ProjectsOf(context_));
  }
  return current.id.FoldIdentity(hash);
}

bool LiveDockService::Refresh() {
  LiveDockState& dock = context_.live_dock;
  const bool rebuilt = RebuildRows();
  const std::string& wanted = context_.current_project_state.sidebar.dock_selected;
  if (rebuilt || dock.selected_row != wanted) {
    dock.selected_row = wanted;
    dock.selected_index = static_cast<std::size_t>(-1);
    for (std::size_t i = 0; dock.rows != nullptr && !wanted.empty() && i < dock.rows->size(); ++i) {
      if ((*dock.rows)[i].id == wanted) {
        dock.selected_index = i;
        break;
      }
    }
  }
  return rebuilt;
}

bool LiveDockService::RebuildRows() {
  const std::uint64_t fingerprint = Fingerprint();
  LiveDockState& dock = context_.live_dock;
  if (fingerprint == dock.fingerprint) {
    return false;
  }
  dock.fingerprint = fingerprint;
  ++dock.revision;
  const AgentStatusState& agents = context_.agent_status;
  const ProjectWorkspaceState& current = context_.current_project_state;
  dock.host_connected = HostConnected(current);
  const project::ProjectId::Remote* remote = current.id.remote();
  dock.host = dock.host_connected && remote != nullptr ? remote->host : std::string();
  dock.present = agents.records > 0 || dock.host_connected;
  dock.attention = agents.needs_you > 0;
  dock.folded_text = FoldedText(agents.needs_you, agents.working, dock.host, dock.host_connected);
  std::vector<plugin::PluginHost::SidebarItem> rows;
  if (agents.records > 0) {
    rows = AgentStatusService(context_).Rows();
  }
  if (dock.host_connected) {
    rows.insert(rows.end(), dock.host_rows.begin(), dock.host_rows.end());
  }
  dock.rows = rows.empty() ? nullptr : std::make_shared<const std::vector<plugin::PluginHost::SidebarItem>>(std::move(rows));
  return true;
}

void LiveDockService::Invalidate() {
  context_.live_dock.fingerprint = 0;
}

std::string_view LiveDockService::WantedHost(const WorkspaceContext& context) {
  const LiveDockState& dock = context.live_dock;
  return Expanded(context) && dock.host_connected && context.current_project_state.sidebar.visible
             ? std::string_view(dock.host)
             : std::string_view{};
}

bool LiveDockService::Present(const WorkspaceContext& context) {
  return context.live_dock.present;
}

bool LiveDockService::Expanded(const WorkspaceContext& context) {
  return Present(context) && context.current_project_state.sidebar.dock_expanded;
}

bool LiveDockService::Focus(std::string row) {
  if (!SetExpanded(true)) {
    return false;
  }
  const auto& rows = context_.live_dock.rows;
  if (row.empty() && rows != nullptr && !rows->empty()) {
    row = rows->front().id;
  }
  Select(std::move(row));
  return true;
}

void LiveDockService::FitScroll(ScrollableListLayout list) {
  LiveDockState& dock = context_.live_dock;
  dock.scroll_row = std::clamp(dock.scroll_row, 0, list.max_scroll);
  if (dock.revealed_row == dock.selected_row) {
    return;
  }
  dock.revealed_row = dock.selected_row;
  if (dock.rows == nullptr || dock.selected_index >= dock.rows->size()) {
    return;
  }
  list.scroll_row = dock.scroll_row;
  dock.scroll_row = RevealScrollableListIndex(list, static_cast<int>(dock.selected_index));
}

void LiveDockService::Select(std::string row) {
  context_.current_project_state.sidebar.dock_selected = std::move(row);
}

bool LiveDockService::SetExpanded(bool expanded) {
  if (!Present(context_)) {
    return false;
  }
  context_.current_project_state.sidebar.dock_expanded = expanded;
  return true;
}

float LiveDockService::RequestedHeight(const WorkspaceContext& context) {
  if (!Present(context) || !context.current_project_state.sidebar.visible) {
    return 0.0f;
  }
  if (!Expanded(context)) {
    return ui::kHeaderHeight;
  }
  return ui::kHeaderHeight + static_cast<float>(context.live_dock.line_count) * ui::kRowHeight;
}

}
