#include "project/remote/NotesHubConnection.h"

#include <chrono>
#include <utility>

#include "project/remote/RemoteServerClient.h"

namespace microide::project::remote {

namespace {

constexpr std::chrono::milliseconds kMostTimeBetweenTries{60000};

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

class StreamHub final : public NotesHubConnection {
 public:
  StreamHub(RemoteStreamLink::Config config, Listener listener)
      : listener_(std::move(listener)),
        link_(std::move(config), [this](const RemoteStreamLink::Status& status) { listener_(Translate(status)); }) {}

  void Connect() override { link_.Connect(); }
  void Disconnect() override { link_.Stop(); }
  [[nodiscard]] const std::shared_ptr<RemoteConnection>& connection() const override { return link_.connection(); }

 private:
  [[nodiscard]] Status Translate(const RemoteStreamLink::Status& status) const {
    using Link = RemoteStreamLink::State;
    switch (status.state) {
      case Link::Ready:
        return {.state = State::Ready, .reason = {}, .served = link_.connection()->client()->hello().named_root};
      case Link::Refused:
      case Link::NoServer:
      case Link::Incompatible:
        return {.state = State::NeedsUser, .reason = status.message, .served = {}};
      case Link::Connecting:
      case Link::Stopped:
        return {};
      case Link::Reconnecting:
      case Link::Offline:
        break;
    }
    return {.state = State::Offline, .reason = status.message, .served = {}};
  }

  Listener listener_;
  RemoteStreamLink link_;
};

}

NotesHubConnector NotesHubOverHostSession(RemoteHostSession::Config config) {
  config.named_root = std::string(kNotesRootName);
  config.workspace_root.clear();
  config.retry_failed_connect = true;
  config.max_backoff = kMostTimeBetweenTries;
  return [config = std::move(config)](NotesHubConnection::Listener listener) {
    return std::make_unique<HostSessionHub>(config, std::move(listener));
  };
}

NotesHubConnector NotesHubOverStream(RemoteStreamLink::Config config) {
  config.hello.named_root = std::string(kNotesRootName);
  config.hello.root.clear();
  config.max_backoff = kMostTimeBetweenTries;
  return [config = std::move(config)](NotesHubConnection::Listener listener) {
    return std::make_unique<StreamHub>(config, std::move(listener));
  };
}

}
