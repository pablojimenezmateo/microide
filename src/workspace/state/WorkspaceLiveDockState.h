#pragma once

#include <cstdint>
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
  std::vector<plugin::PluginHost::SidebarItem> rows;
};

}
