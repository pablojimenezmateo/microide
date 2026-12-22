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
  const auto same_path = [](const std::filesystem::path& path) { return path; };
  const bool attaching = !request.attach.empty();
  OpenRequest rooted = request;
  rooted.root = request.working_directory;
  auto channel = attaching ? project::remote::RemoteTerminalChannel::Attach(connection_->client(), request.attach.handle,
                                                                            session, same_path)
                           : project::remote::RemoteTerminalChannel::Open(connection_->client(), rooted, session,
                                                                          same_path);
  if (channel == nullptr) {
    util::SetError(error, "the host is not connected");
    return nullptr;
  }
  connection_->Track(channel);
  if (attaching) {
    channel->ClaimSize();
  }
  return channel;
}

}
