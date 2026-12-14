#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "plugin/PluginHost.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

struct LiveDockState {
  std::uint64_t fingerprint = 0;
  std::uint64_t revision = 0;
  bool present = false;
  bool attention = false;
  bool host_connected = false;
  std::string host;
  std::string folded_text;
  std::shared_ptr<const std::vector<plugin::PluginHost::SidebarItem>> rows;
  std::vector<plugin::PluginHost::SidebarItem> host_rows;
  std::uint64_t host_revision = 0;
  std::string subscribed_host;
  std::shared_ptr<const ScrollableListWrap> wrap;
  std::uint64_t wrap_inputs = 0;
  std::size_t line_count = 0;
  std::string selected_row;
  std::size_t selected_index = static_cast<std::size_t>(-1);
  int scroll_row = 0;
  std::string revealed_row;
};

}
