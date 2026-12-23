#pragma once

#include <memory>

#include "mobile/MobileBridge.h"
#include "project/remote/RemoteStreamLink.h"
#include "util/WakePipe.h"

struct MiLink {
  explicit MiLink(microide::project::remote::StreamOpener opener);

  microide::util::WakePipe wake;
  std::unique_ptr<microide::project::remote::RemoteStreamLink> link;
};
