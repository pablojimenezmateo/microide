#include "workspace/shell/WorkspaceShell.h"

#include <algorithm>
#include <string>
#include <utility>

#include "workspace/TabReorder.h"

namespace microide::workspace {

const std::vector<std::string>* WorkspaceShell::OutputChannelEntries(std::string_view id) const {
  return output_channels_.Entries(id);
}

ThemeService::Operations WorkspaceShell::MakeThemeServiceOperations() {
  return ThemeService::Operations{
      .notify = [this](NotificationService::Request request) { Notify(std::move(request)); },
      .clear_output = [this](std::string_view channel_id) { output_channels_.Clear(channel_id); },
      .append_output =
          [this](std::string_view channel_id, std::string_view label, std::string line) {
            output_channels_.AppendLine(channel_id, label, std::move(line));
          },
  };
}

void WorkspaceShell::ShowOutputChannel(std::string_view channel_id) {
  if (channel_id.empty()) {
    return;
  }
  auto& output = context_.current_project_state.panel.output;
  if (std::find(output.open_channel_ids.begin(), output.open_channel_ids.end(), channel_id) ==
      output.open_channel_ids.end()) {
    output.open_channel_ids.emplace_back(channel_id);
  }
  context_.current_project_state.panel.content = PanelContentKind::Output;
  output.channel_id = channel_id;
  RequestPreparedFrame();
}

bool WorkspaceShell::MoveActiveOutputTabTo(std::size_t index) {
  auto& tabs = context_.current_project_state.panel.output.open_channel_ids;
  const std::string& active_id = context_.current_project_state.panel.output.channel_id;
  if (active_id.empty()) {
    return false;
  }
  if (std::find(tabs.begin(), tabs.end(), active_id) == tabs.end()) {
    tabs.push_back(active_id);
  }
  const auto it = std::find(tabs.begin(), tabs.end(), active_id);
  std::size_t active_index = static_cast<std::size_t>(it - tabs.begin());
  return ReorderActive(tabs, active_index, index);
}

void WorkspaceShell::CloseOutputChannelTab(std::string_view channel_id) {
  auto& tabs = context_.current_project_state.panel.output.open_channel_ids;
  const auto it = std::find(tabs.begin(), tabs.end(), channel_id);
  if (it == tabs.end()) {
    return;
  }
  const std::size_t closed_index = static_cast<std::size_t>(std::distance(tabs.begin(), it));
  tabs.erase(it);

  if (context_.current_project_state.panel.content != PanelContentKind::Output ||
      context_.current_project_state.panel.output.channel_id != channel_id) {
    return;
  }

  if (!tabs.empty()) {
    const std::size_t next_index = std::min(closed_index, tabs.size() - 1);
    context_.current_project_state.panel.output.channel_id = tabs[next_index];
    return;
  }

  if (ActiveTerminalPane() != nullptr) {
    context_.current_project_state.panel.content = PanelContentKind::Terminal;
    return;
  }

  ClearBottomPanelContent(context_.current_project_state);
}

}
