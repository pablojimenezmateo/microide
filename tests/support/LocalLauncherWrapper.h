#pragma once

#include "platform/ProcessLauncher.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::tests {

class LocalLauncherWrapper : public platform::ProcessLauncher {
 public:
  std::vector<std::string> ResolveArgv(std::vector<std::string> argv) const override {
    return local().ResolveArgv(std::move(argv));
  }
  std::filesystem::path ResolveWorkingDirectory(std::filesystem::path cwd) const override {
    return local().ResolveWorkingDirectory(std::move(cwd));
  }
  std::filesystem::path LocalPathFromHost(std::filesystem::path host_path) const override {
    return local().LocalPathFromHost(std::move(host_path));
  }
  bool is_local() const override { return true; }
  std::string_view description() const override { return "local (wrapped by a test)"; }

 protected:
  static const platform::ProcessLauncher& local() { return platform::LocalProcessLauncher(); }
};

}
