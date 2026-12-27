#include "project/remote/NotesHubOverStream.h"

#include <utility>

#include "project/remote/RemoteServerClient.h"

namespace microide::project::remote {

namespace {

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

NotesHubConnector NotesHubOverStream(RemoteStreamLink::Config config) {
  config.hello.named_root = std::string(kNotesRootName);
  config.hello.root.clear();
  config.max_backoff = kMostTimeBetweenHubTries;
  return [config = std::move(config)](NotesHubConnection::Listener listener) {
    return std::make_unique<StreamHub>(config, std::move(listener));
  };
}

}
