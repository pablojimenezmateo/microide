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

#include "project/remote/ReconnectPace.h"
#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteProtocol.h"
#include "util/PosixFd.h"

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

class StreamCancel : public std::enable_shared_from_this<StreamCancel> {
 public:
  class Registration {
   public:
    Registration() = default;
    Registration(std::shared_ptr<StreamCancel> cancel, std::uint64_t id) : cancel_(std::move(cancel)), id_(id) {}
    Registration(Registration&&) noexcept = default;
    Registration& operator=(Registration&& other) noexcept;
    Registration(const Registration&) = delete;
    Registration& operator=(const Registration&) = delete;
    ~Registration() { Release(); }

   private:
    void Release();

    std::shared_ptr<StreamCancel> cancel_;
    std::uint64_t id_ = 0;
  };

  [[nodiscard]] Registration ShutDownOnCancel(util::UniqueFd duplicate);
  void Cancel();
  [[nodiscard]] bool cancelled() const;

 private:
  mutable std::mutex mutex_;
  bool cancelled_ = false;
  std::uint64_t registration_id_ = 0;
  util::UniqueFd shut_down_;
};

using StreamOpened = std::variant<std::unique_ptr<RemoteStream>, StreamRefusal>;
using StreamOpener =
    std::function<StreamOpened(std::string_view command, const std::shared_ptr<StreamCancel>& cancel)>;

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
  [[nodiscard]] bool WaitsBeforeReconnecting(const std::string& lost);
  void ConnectUntilSettled(std::optional<std::string> lost);
  std::shared_ptr<StreamCancel> BeginAttempt();
  void EndAttempt();
  std::optional<Status> Attempt(const std::shared_ptr<StreamCancel>& cancel);
  [[nodiscard]] bool Alive() const;
  void Report(State state, std::string message = {}, std::chrono::milliseconds retry_in = {});
  Wake Take(std::string* reason);
  bool Interrupted(std::chrono::milliseconds delay);
  void Post(Wake wake, std::string_view reason = {});

  Config config_;
  ReconnectPace pace_{config_.min_backoff, config_.max_backoff};
  Listener listener_;
  std::shared_ptr<RemoteConnection> connection_ = std::make_shared<RemoteConnection>();
  std::shared_ptr<LinkSignal> signal_ = std::make_shared<LinkSignal>();
  Attached attached_;

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  Wake pending_ = Wake::None;
  std::string lost_reason_;
  std::shared_ptr<StreamCancel> attempt_cancel_;
  Status status_;
  std::thread thread_;
};

}
