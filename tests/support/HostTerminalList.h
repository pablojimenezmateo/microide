#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "RemoteServerTestSupport.h"
#include "platform/UnixSocket.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerPaths.h"

namespace microide::tests {

inline std::optional<std::vector<project::remote::ServerTerminal>> HostTerminalsIfAnswered(const FakeSshHost& host) {
  const int fd = platform::ConnectUnixSocket(project::remote::ServerSocketPath(host.server_dir()));
  if (fd < 0) {
    return std::nullopt;
  }
  auto client = project::remote::RemoteServerClient::Create();
  std::string error;
  if (!client->ConnectFds(fd, fd, project::remote::HelloRequest{.release = "test"}, &error)) {
    return std::nullopt;
  }
  const std::optional<project::remote::ServerStatus> status = client->Status(&error);
  if (!status.has_value()) {
    return std::nullopt;
  }
  return status->terminals.has_value() ? status->terminals->rows : std::vector<project::remote::ServerTerminal>{};
}

inline std::vector<project::remote::ServerTerminal> HostTerminals(const FakeSshHost& host) {
  return HostTerminalsIfAnswered(host).value_or(std::vector<project::remote::ServerTerminal>{});
}

inline const project::remote::ServerTerminal* Listed(const std::vector<project::remote::ServerTerminal>& rows,
                                                     std::uint64_t handle) {
  for (const project::remote::ServerTerminal& row : rows) {
    if (row.handle == handle) {
      return &row;
    }
  }
  return nullptr;
}

}
