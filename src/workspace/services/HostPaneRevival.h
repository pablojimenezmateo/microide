#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "terminal/TerminalHostChannel.h"

namespace microide::workspace {

struct HostRootListing {
  std::vector<std::uint64_t> handles;
  bool complete = true;
};

enum class HostPaneFate : std::uint8_t {
  Reattach,
  StartFresh,
  ClosedElsewhere,
  Rebuilt,
};

[[nodiscard]] constexpr bool PaneIsRemoved(HostPaneFate fate) {
  return fate == HostPaneFate::ClosedElsewhere || fate == HostPaneFate::Rebuilt;
}

struct HostTerminalClaims {
  std::vector<std::uint64_t> handles;
  std::size_t reattached = 0;
  std::size_t started_fresh = 0;
  std::size_t closed_elsewhere = 0;
  std::size_t rebuilt = 0;
  bool operator==(const HostTerminalClaims&) const = default;
};

struct HostPaneRevivalPlan {
  std::vector<HostPaneFate> fates;
  HostTerminalClaims claims;
};

[[nodiscard]] HostPaneRevivalPlan PlanHostPaneRevival(std::span<const terminal::HostIdentity> recorded,
                                                      std::string_view epoch,
                                                      const std::optional<HostRootListing>& listing,
                                                      std::span<const std::uint64_t> held);

}
