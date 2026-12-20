#pragma once

#include <memory>
#include <string>

#include "mobile/MobileBridge.h"
#include "mobile/SecretBytes.h"
#include "project/remote/RemoteStreamLink.h"
#include "util/WakePipe.h"

struct MiLink {
  MiLink(std::string hosts_path, std::string host_id, microide::mobile::SecretBytes key);

  const std::string hosts_path;
  const std::string host_id;
  const microide::mobile::SecretBytes key;
  microide::util::WakePipe wake;
  std::unique_ptr<microide::project::remote::RemoteStreamLink> link;
};
