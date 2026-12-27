#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteHostSession.h"
#include "project/remote/RemoteProtocol.h"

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

inline constexpr std::chrono::milliseconds kMostTimeBetweenHubTries{60000};

using NotesHubConnector = std::function<std::unique_ptr<NotesHubConnection>(NotesHubConnection::Listener)>;

[[nodiscard]] NotesHubConnector NotesHubOverHostSession(RemoteHostSession::Config config);

}
