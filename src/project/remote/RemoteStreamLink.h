#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <variant>

#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteProtocol.h"

namespace microide::project::remote {

class RemoteServerClient;

struct StreamExit {
  bool known = false;
  std::optional<std::uint32_t> code;
  std::string signal;
  std::string stderr_tail;
};

class RemoteStream {
 public:
  virtual ~RemoteStream() = default;
  virtual int TakeFd() = 0;
  virtual StreamExit WaitForExit(std::chrono::milliseconds wait) = 0;
};

struct StreamRefusal {
  bool lasting = false;
  std::string message;
};

using StreamOpened = std::variant<std::unique_ptr<RemoteStream>, StreamRefusal>;
using StreamOpener = std::function<StreamOpened(std::string_view command)>;

enum class AttachOutcome : std::uint8_t { Ready, NoServer, Incompatible, Failed };

struct StreamAttach {
  AttachOutcome outcome = AttachOutcome::Failed;
  std::shared_ptr<RemoteServerClient> client;
  std::string message;
  StreamExit exit;
};

StreamAttach AttachOverStream(RemoteStream& stream, const HelloRequest& hello,
                              std::function<void(std::string_view reason)> closed = {});

class RemoteStreamLink {
 public:
  enum class State : std::uint8_t {
    Connecting,
    Ready,
    Reconnecting,
    Offline,
    Refused,
    NoServer,
    Incompatible,
    Stopped
  };

  static std::string_view StateName(State state);

  struct Status {
    State state = State::Stopped;
    std::string message;
    std::chrono::milliseconds retry_in{0};
  };
  using Listener = std::function<void(const Status&)>;

  struct Config {
    StreamOpener opener;
    HelloRequest hello;
    std::chrono::milliseconds min_backoff{1000};
    std::chrono::milliseconds max_backoff{30000};
  };

  RemoteStreamLink(Config config, Listener listener);
  ~RemoteStreamLink();
  RemoteStreamLink(const RemoteStreamLink&) = delete;
  RemoteStreamLink& operator=(const RemoteStreamLink&) = delete;

  void Connect();
  void Stop();
  [[nodiscard]] Status status() const;
  [[nodiscard]] const std::shared_ptr<RemoteConnection>& connection() const { return connection_; }

 private:
  enum class Wake : std::uint8_t { None, Connect, LinkDied, Stop, Quit };

  struct Attached {
    std::unique_ptr<RemoteStream> stream;
    std::shared_ptr<RemoteServerClient> client;
  };

  struct LinkSignal {
    std::mutex mutex;
    RemoteStreamLink* link = nullptr;
  };

  void Run();
  void ConnectUntilSettled(std::optional<std::string> lost);
  std::optional<Status> Attempt();
  [[nodiscard]] bool Alive() const;
  void Report(State state, std::string message = {}, std::chrono::milliseconds retry_in = {});
  Wake Take(std::string* reason);
  bool Interrupted(std::chrono::milliseconds delay);
  void Post(Wake wake, std::string_view reason = {});

  Config config_;
  Listener listener_;
  std::shared_ptr<RemoteConnection> connection_ = std::make_shared<RemoteConnection>();
  std::shared_ptr<LinkSignal> signal_ = std::make_shared<LinkSignal>();
  Attached attached_;

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  Wake pending_ = Wake::None;
  std::string lost_reason_;
  Status status_;
  std::thread thread_;
};

}
