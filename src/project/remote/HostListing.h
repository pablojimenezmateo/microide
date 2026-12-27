#pragma once

#include <optional>
#include <set>
#include <string>

#include "project/remote/MirrorStore.h"
#include "project/remote/RemoteWorkspace.h"

namespace microide::project::remote {

struct HostListing : RemoteWorkspace::Manifest {
  std::set<std::string> held_unlisted;
};

[[nodiscard]] std::optional<HostListing> FetchHostListing(RemoteWorkspace& workspace, const MirrorStore& store,
                                                          std::string* error);

}
