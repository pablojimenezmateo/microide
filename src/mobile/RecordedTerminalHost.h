#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "platform/ProcessLauncher.h"
#include "terminal/TerminalHostChannel.h"

namespace microide::mobile {

class RecordedTerminalHost final : public platform::ProcessLauncher, public terminal::HostTerminalSource {
 public:
  RecordedTerminalHost(std::filesystem::path recording, std::filesystem::path shell, std::string after,
                       std::size_t prefetch_lines);

  bool Ready() const override { return true; }
  std::shared_ptr<terminal::TerminalHostChannel> OpenTerminal(const OpenRequest& request,
                                                              terminal::TerminalSession& session,
                                                              std::string* error) const override;

  std::vector<std::string> ResolveArgv(std::vector<std::string> argv) const override;
  std::filesystem::path ResolveWorkingDirectory(std::filesystem::path cwd) const override;
  std::filesystem::path LocalPathFromHost(std::filesystem::path host_path) const override;
  platform::SubprocessResult Run(std::vector<std::string> argv, platform::SubprocessOptions options) const override;
  bool is_local() const override { return false; }
  std::string_view description() const override { return "recording"; }

 private:
  std::filesystem::path recording_;
  std::filesystem::path shell_;
  std::string after_;
  std::size_t prefetch_lines_;
};

}
