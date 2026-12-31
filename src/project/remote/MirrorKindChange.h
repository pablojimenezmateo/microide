#pragma once

#include <string>
#include <vector>

#include "project/remote/MirrorReconcile.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/RemoteManifest.h"

namespace microide::project::remote {

[[nodiscard]] std::vector<std::string> RemoveLinksTheHostReplaced(const MirrorStore& store,
                                                                  const std::vector<ManifestRow>& rows);

[[nodiscard]] std::vector<std::string> MakeLinksAndFolders(const MirrorStore& store, const MirrorPlan& plan);

}
