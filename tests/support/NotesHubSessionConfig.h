#pragma once

#include "RemoteServerTestSupport.h"

#include "project/remote/RemoteHostSession.h"
#include "support/TestPaths.h"

#include <chrono>
#include <filesystem>
#include <string_view>

namespace microide::tests {

inline project::remote::RemoteHostSession::Config NotesHubSessionConfig(const FakeSshHost& host) {
  project::remote::RemoteHostSession::Config session;
  session.target = *project::remote::ParseRemoteHostTarget("dev@fake-host", nullptr);
  session.ssh = host.SshArgv();
  session.control_dir = host.dir.scratch() / "c";
  session.server_binary = [](std::string_view) { return std::filesystem::path(ServerBinary()); };
  session.release = "test";
  session.min_backoff = std::chrono::milliseconds(50);
  return session;
}

}
