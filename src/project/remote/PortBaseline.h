#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "project/remote/RemoteServerClient.h"

namespace microide::project::remote {

class PortBaseline {
 public:
  [[nodiscard]] bool taken() const { return listeners_.has_value(); }
  void Take(const RemoteServerClient::HostPorts& listening);
  [[nodiscard]] std::vector<std::uint16_t> ForgetGone(const RemoteServerClient::HostPorts& listening);
  [[nodiscard]] bool TakesTheForwardingDecision(std::uint16_t port, const RemoteServerClient::HostPorts& listening);

 private:
  std::optional<std::map<std::uint16_t, std::vector<std::uint64_t>>> listeners_;
  std::set<std::uint16_t> decided_;
};

}
