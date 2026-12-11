#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "plugin/PluginHost.h"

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
  int scroll_row = 0;
};

}
