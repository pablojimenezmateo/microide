#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteHostSession.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteStreamLink.h"

namespace microide::project::remote {

class NotesHubConnection {
 public:
  enum class State : std::uint8_t { Connecting, Ready, NeedsUser, Offline };
  struct Status {
    State state = State::Connecting;
    std::string reason;
    std::optional<NamedRoot> served;
  };
  using Listener = std::function<void(const Status&)>;

  virtual ~NotesHubConnection() = default;
  virtual void Connect() = 0;
  virtual void Disconnect() = 0;
  [[nodiscard]] virtual const std::shared_ptr<RemoteConnection>& connection() const = 0;
};

using NotesHubConnector = std::function<std::unique_ptr<NotesHubConnection>(NotesHubConnection::Listener)>;

[[nodiscard]] NotesHubConnector NotesHubOverHostSession(RemoteHostSession::Config config);
[[nodiscard]] NotesHubConnector NotesHubOverStream(RemoteStreamLink::Config config);

}
