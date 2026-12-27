#include "project/remote/NotesHubConnection.h"

#include <chrono>
#include <utility>

#include "project/remote/RemoteServerClient.h"

namespace microide::project::remote {

namespace {

class HostSessionHub final : public NotesHubConnection {
 public:
  HostSessionHub(RemoteHostSession::Config config, Listener listener)
      : host_(config.target.Display()),
        listener_(std::move(listener)),
        session_(std::move(config), [this](const RemoteHostSession::Status& status) { listener_(Translate(status)); }) {}

  void Connect() override { session_.Connect(); }
  void Disconnect() override { session_.Disconnect(); }
  [[nodiscard]] const std::shared_ptr<RemoteConnection>& connection() const override { return session_.connection(); }

 private:
  [[nodiscard]] Status Translate(const RemoteHostSession::Status& status) const {
    using Session = RemoteHostSession::State;
    switch (status.state) {
      case Session::Ready:
        return {.state = State::Ready, .reason = {}, .served = status.named_root};
      case Session::NeedsAuth:
        return {.state = State::NeedsUser, .reason = "Sign in to " + host_ + " to sync notes.", .served = {}};
      case Session::Connecting:
      case Session::StartingServer:
      case Session::Installing:
        return {};
      case Session::Disconnected:
        if (status.error.empty()) {
          return {};
        }
        break;
      case Session::Reconnecting:
      case Session::Offline:
        break;
    }
    return {.state = State::Offline, .reason = status.error, .served = {}};
  }

  std::string host_;
  Listener listener_;
  RemoteHostSession session_;
};

}

NotesHubConnector NotesHubOverHostSession(RemoteHostSession::Config config) {
  config.named_root = std::string(kNotesRootName);
  config.workspace_root.clear();
  config.retry_failed_connect = true;
  config.max_backoff = kMostTimeBetweenHubTries;
  return [config = std::move(config)](NotesHubConnection::Listener listener) {
    return std::make_unique<HostSessionHub>(config, std::move(listener));
  };
}

}
