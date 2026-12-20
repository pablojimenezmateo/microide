#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "platform/ProcessLauncher.h"
#include "terminal/TerminalHostChannel.h"

namespace microide::mobile {

class TerminalOnlyLauncher : public platform::ProcessLauncher, public terminal::HostTerminalSource {
 public:
  std::vector<std::string> ResolveArgv(std::vector<std::string> argv) const final { return argv; }
  std::filesystem::path ResolveWorkingDirectory(std::filesystem::path cwd) const final { return cwd; }
  std::filesystem::path LocalPathFromHost(std::filesystem::path host_path) const final { return host_path; }
  platform::SubprocessResult Run(std::vector<std::string>, platform::SubprocessOptions) const final { return {}; }
  bool is_local() const final { return false; }
};

}
