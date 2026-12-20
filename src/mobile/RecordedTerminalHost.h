#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "mobile/TerminalOnlyLauncher.h"

namespace microide::mobile {

class RecordedTerminalHost final : public TerminalOnlyLauncher {
 public:
  RecordedTerminalHost(std::filesystem::path recording, std::filesystem::path shell, std::string after,
                       std::size_t prefetch_lines);

  bool Ready() const override { return true; }
  std::shared_ptr<terminal::TerminalHostChannel> OpenTerminal(const OpenRequest& request,
                                                              terminal::TerminalSession& session,
                                                              std::string* error) const override;

  std::string_view description() const override { return "recording"; }

 private:
  std::filesystem::path recording_;
  std::filesystem::path shell_;
  std::string after_;
  std::size_t prefetch_lines_;
};

}
