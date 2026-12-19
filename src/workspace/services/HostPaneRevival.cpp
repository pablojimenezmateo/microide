#include "workspace/services/HostPaneRevival.h"

#include <algorithm>

namespace microide::workspace {

namespace {

bool ListsATerminalNotHeld(const HostRootListing& listing, std::span<const std::uint64_t> held) {
  return std::ranges::any_of(listing.handles, [held](std::uint64_t handle) {
    return std::ranges::find(held, handle) == held.end();
  });
}

HostPaneFate FateOf(const terminal::HostIdentity& recorded, std::string_view epoch,
                    const std::optional<HostRootListing>& listing, std::span<const std::uint64_t> held) {
  const bool same_server = !epoch.empty() && recorded.epoch == epoch;
  if (!listing.has_value()) {
    return same_server ? HostPaneFate::Reattach : HostPaneFate::StartFresh;
  }
  if (same_server) {
    const bool listed = std::ranges::find(listing->handles, recorded.handle) != listing->handles.end();
    return listed || !listing->complete ? HostPaneFate::Reattach : HostPaneFate::ClosedElsewhere;
  }
  return ListsATerminalNotHeld(*listing, held) ? HostPaneFate::Rebuilt : HostPaneFate::StartFresh;
}

}

HostPaneRevivalPlan PlanHostPaneRevival(std::span<const terminal::HostIdentity> recorded, std::string_view epoch,
                                        const std::optional<HostRootListing>& listing,
                                        std::span<const std::uint64_t> held) {
  HostPaneRevivalPlan plan;
  plan.fates.reserve(recorded.size());
  for (const terminal::HostIdentity& identity : recorded) {
    const HostPaneFate fate = FateOf(identity, epoch, listing, held);
    plan.fates.push_back(fate);
    switch (fate) {
      case HostPaneFate::Reattach:
        ++plan.claims.reattached;
        break;
      case HostPaneFate::StartFresh:
        ++plan.claims.started_fresh;
        break;
      case HostPaneFate::ClosedElsewhere:
        ++plan.claims.closed_elsewhere;
        break;
      case HostPaneFate::Rebuilt:
        ++plan.claims.rebuilt;
        break;
    }
  }
  return plan;
}

}
