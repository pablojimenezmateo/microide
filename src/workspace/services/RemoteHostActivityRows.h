#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "plugin/PluginHost.h"
#include "project/remote/RemoteProtocol.h"

namespace microide::workspace {

struct HostActivityInput {
  std::string host;
  std::string connection_state;
  std::string server_release;
  std::string waiting_release;
  const project::remote::ServerStatus* status = nullptr;
  std::vector<std::string> own_roots;
  const std::set<std::string, std::less<>>* collapsed = nullptr;
  bool beside_other_hosts = false;
};
inline constexpr std::string_view kSoleHostGroupRowId = "group:host";
std::string HostRowPrefix(std::string_view host);
std::string HostGroupRowId(std::string_view host);
std::vector<plugin::PluginHost::SidebarItem> BuildHostActivityRows(const HostActivityInput& input);
inline constexpr std::string_view kDockHostRowId = "dock:host";
inline constexpr std::string_view kDockSummaryRowId = "dock:summary";
std::vector<plugin::PluginHost::SidebarItem> BuildDockHostRows(std::string_view host, std::string_view connection_state,
                                                               const project::remote::ServerStatus* status);

struct HostRowId {
  enum class Kind { Group, Server, Workspace, Terminal, Process, Host };
  Kind kind = Kind::Group;
  std::uint64_t handle = 0;
  std::string_view name;
  std::string_view host;
};
std::optional<HostRowId> ParseHostRowId(std::string_view id);

}
