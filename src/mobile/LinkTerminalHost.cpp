#include "mobile/LinkTerminalHost.h"

#include <filesystem>
#include <utility>

#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteTerminalChannel.h"
#include "util/ErrorOut.h"

namespace microide::mobile {

LinkTerminalHost::LinkTerminalHost(std::shared_ptr<project::remote::RemoteConnection> connection)
    : connection_(std::move(connection)) {}

bool LinkTerminalHost::Ready() const {
  const std::shared_ptr<project::remote::RemoteServerClient> client = connection_->client();
  return client != nullptr && client->connected();
}

std::shared_ptr<terminal::TerminalHostChannel> LinkTerminalHost::OpenTerminal(const OpenRequest& request,
                                                                             terminal::TerminalSession& session,
                                                                             std::string* error) const {
  auto channel = project::remote::RemoteTerminalChannel::Attach(
      connection_->client(), request.attach.handle, session, [](const std::filesystem::path& path) { return path; });
  if (channel == nullptr) {
    util::SetError(error, "the host is not connected");
    return nullptr;
  }
  connection_->Track(channel);
  channel->ClaimSize();
  return channel;
}

}
