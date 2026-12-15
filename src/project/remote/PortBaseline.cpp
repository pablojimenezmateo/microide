#include "project/remote/PortBaseline.h"

#include <algorithm>

namespace microide::project::remote {
namespace {

const std::vector<std::uint64_t>& ListenerOf(const RemoteServerClient::HostPorts& listening, std::uint16_t port) {
  static const std::vector<std::uint64_t> kUnknown;
  const auto found = listening.listeners.find(port);
  return found != listening.listeners.end() ? found->second : kUnknown;
}

bool Replaced(const std::vector<std::uint64_t>& before, const std::vector<std::uint64_t>& now) {
  return !before.empty() &&
         std::ranges::any_of(now, [&before](std::uint64_t inode) { return !std::ranges::binary_search(before, inode); });
}

}

void PortBaseline::Take(const RemoteServerClient::HostPorts& listening) {
  listeners_.emplace();
  for (const std::uint16_t port : listening.ports) {
    listeners_->emplace(port, ListenerOf(listening, port));
  }
}

std::vector<std::uint16_t> PortBaseline::ForgetGone(const RemoteServerClient::HostPorts& listening) {
  std::vector<std::uint16_t> gone;
  if (!listeners_.has_value()) {
    return gone;
  }
  for (auto it = listeners_->begin(); it != listeners_->end();) {
    if (std::ranges::binary_search(listening.ports, it->first)) {
      ++it;
      continue;
    }
    gone.push_back(it->first);
    decided_.erase(it->first);
    it = listeners_->erase(it);
  }
  return gone;
}

bool PortBaseline::TakesTheForwardingDecision(std::uint16_t port, const RemoteServerClient::HostPorts& listening) {
  if (!listeners_.has_value()) {
    return false;
  }
  const std::vector<std::uint64_t>& listener = ListenerOf(listening, port);
  const auto [known, added] = listeners_->try_emplace(port, listener);
  if (!added) {
    const bool replaced = Replaced(known->second, listener);
    known->second = listener;
    if (!replaced) {
      return false;
    }
  }
  return decided_.insert(port).second;
}

}
