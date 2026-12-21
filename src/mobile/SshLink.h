#pragma once

#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <variant>

#include "mobile/HostsRecord.h"
#include "mobile/SecretBytes.h"
#include "project/remote/RemoteStreamLink.h"

namespace microide::mobile {

enum class SshStage : std::uint8_t { Connect, HostKey, Authenticate, Exec };

struct HostKeyRefusal {
  Hop hop = Hop::Target;
  std::string pinned;
  std::string offered;
  std::string offered_file;
};

struct SshFailure {
  SshStage stage = SshStage::Connect;
  std::string message;
  std::optional<HostKeyRefusal> host_key;
};

class SshStream final : public project::remote::RemoteStream {
 public:
  struct Parts;
  explicit SshStream(std::unique_ptr<Parts> parts);
  ~SshStream() override;
  SshStream(const SshStream&) = delete;
  SshStream& operator=(const SshStream&) = delete;

  int TakeFd() override;
  project::remote::StreamExit WaitForExit(std::chrono::milliseconds wait) override;

 private:
  std::unique_ptr<Parts> parts_;
};

inline constexpr std::chrono::seconds kOpenBudget{30};

std::variant<std::unique_ptr<SshStream>, SshFailure> OpenExecStream(
    const Host& host, const SecretBytes& private_key, std::string_view command, std::chrono::milliseconds budget,
    const std::shared_ptr<project::remote::StreamCancel>& cancel);

project::remote::StreamOpened OpenLinkStream(const Host& host, const SecretBytes& private_key, std::string_view command,
                                             const std::shared_ptr<project::remote::StreamCancel>& cancel);

}
