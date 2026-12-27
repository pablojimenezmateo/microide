#pragma once

#include <memory>

#include "mobile/MobileBridge.h"
#include "project/remote/RemoteStreamLink.h"
#include "util/WakePipe.h"

struct MiCancel {
  std::shared_ptr<microide::project::remote::StreamCancel> cancel =
      std::make_shared<microide::project::remote::StreamCancel>();
};

struct MiLink {
  explicit MiLink(microide::project::remote::StreamOpener opener);

  microide::util::WakePipe wake;
  std::unique_ptr<microide::project::remote::RemoteStreamLink> link;
};
