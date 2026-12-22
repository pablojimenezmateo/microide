#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "mobile/TerminalOnlyLauncher.h"

namespace microide::project::remote {
class RemoteConnection;
}

namespace microide::mobile {

class LinkTerminalHost final : public TerminalOnlyLauncher {
 public:
  explicit LinkTerminalHost(std::shared_ptr<project::remote::RemoteConnection> connection);

  bool Ready() const override;
  std::shared_ptr<terminal::TerminalHostChannel> OpenTerminal(const OpenRequest& request,
                                                              terminal::TerminalSession& session,
                                                              std::string* error) const override;
  std::string_view description() const override { return "host"; }

 private:
  std::shared_ptr<project::remote::RemoteConnection> connection_;
};

}
