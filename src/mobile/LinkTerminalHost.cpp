#include "mobile/LinkTerminalHost.h"

#include <filesystem>
#include <utility>

#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteTerminalChannel.h"
#include "util/ErrorOut.h"

namespace microide::mobile {

LinkTerminalHost::LinkTerminalHost(std::shared_ptr<project::remote::RemoteServerClient> client)
    : client_(std::move(client)) {}

bool LinkTerminalHost::Ready() const { return client_ != nullptr && client_->connected(); }

std::shared_ptr<terminal::TerminalHostChannel> LinkTerminalHost::OpenTerminal(const OpenRequest& request,
                                                                             terminal::TerminalSession& session,
                                                                             std::string* error) const {
  auto channel = project::remote::RemoteTerminalChannel::Attach(
      client_, request.attach.handle, session, [](const std::filesystem::path& path) { return path; });
  if (channel == nullptr) {
    util::SetError(error, "the host is not connected");
    return nullptr;
  }
  channel->Resize(request.rows, request.columns);
  channel->ClaimSize();
  return channel;
}

}
