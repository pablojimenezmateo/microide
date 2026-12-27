#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "mobile/HostsRecord.h"
#include "mobile/SecretBytes.h"
#include "mobile/SshLink.h"
#include "project/remote/RemoteProtocol.h"

namespace microide::mobile {

enum class KeyCheckOutcome : std::uint8_t {
  Ready,
  WrongScope,
  HostKeyRefused,
  KeyRefused,
  Unreachable,
  NoServer,
  Incompatible,
  Failed
};

struct KeyCheckResult {
  KeyCheckOutcome outcome = KeyCheckOutcome::Failed;
  std::string message;
  std::optional<HostKeyRefusal> host_key;
  std::int64_t protocol = 0;
  std::string release;
  project::remote::StreamExit exit;
};

std::string_view KeyCheckOutcomeName(KeyCheckOutcome outcome);

KeyCheckResult CheckKey(const Host& host, const SecretBytes& private_key, project::remote::LinkScope expected,
                        std::string_view release, const std::shared_ptr<project::remote::StreamCancel>& cancel);

}
