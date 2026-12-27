#pragma once

#include <netdb.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "project/remote/RemoteStreamLink.h"
#include "util/PosixFd.h"

namespace microide::mobile {

inline constexpr std::string_view kDialCancelled = "cancelled";

struct DialedSocket {
  util::UniqueFd fd;
  project::remote::StreamCancel::Registration on_cancel;
};

[[nodiscard]] std::optional<DialedSocket> DialFirstReachable(
    const addrinfo* addresses, const std::shared_ptr<project::remote::StreamCancel>& cancel,
    std::chrono::steady_clock::time_point deadline, std::string* error);

[[nodiscard]] std::optional<DialedSocket> DialHost(const std::string& address, std::uint16_t port,
                                                   const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                                   std::chrono::steady_clock::time_point deadline, std::string* error);

}
