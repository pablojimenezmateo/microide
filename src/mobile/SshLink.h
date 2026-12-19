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

namespace microide::mobile {

enum class SshStage : std::uint8_t { Connect, HostKey, Authenticate, Exec };

struct HostKeyRefusal {
  Hop hop = Hop::Target;
  std::string pinned;
  std::string offered;
};

struct SshFailure {
  SshStage stage = SshStage::Connect;
  std::string message;
  std::optional<HostKeyRefusal> host_key;
};

struct ExitState {
  bool known = false;
  std::optional<std::uint32_t> code;
  std::string signal;
  std::string stderr_tail;
};

class SshStream {
 public:
  struct Parts;
  explicit SshStream(std::unique_ptr<Parts> parts);
  ~SshStream();
  SshStream(const SshStream&) = delete;
  SshStream& operator=(const SshStream&) = delete;

  int TakeFd();
  ExitState WaitForExit(std::chrono::milliseconds wait);

 private:
  std::unique_ptr<Parts> parts_;
};

std::variant<std::unique_ptr<SshStream>, SshFailure> OpenExecStream(const Host& host, const SecretBytes& private_key,
                                                                    std::string_view command);

}
