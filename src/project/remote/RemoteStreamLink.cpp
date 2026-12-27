#include "project/remote/RemoteStreamLink.h"

#include <sys/socket.h>

#include <algorithm>
#include <utility>

#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerCommand.h"
#include "util/ThreadName.h"

namespace microide::project::remote {

namespace {

constexpr std::chrono::seconds kExitWait{10};
constexpr std::uint32_t kNoServerExitCode = 127;
constexpr std::string_view kNoServer = "The host has no microide server: open it once from microide on a PC";
constexpr std::string_view kStopped = "disconnected";

}

StreamCancel::Registration& StreamCancel::Registration::operator=(Registration&& other) noexcept {
  if (this != &other) {
    Release();
    cancel_ = std::move(other.cancel_);
    id_ = other.id_;
  }
  return *this;
}

void StreamCancel::Registration::Release() {
  if (cancel_ == nullptr) {
    return;
  }
  util::UniqueFd released;
  {
    std::lock_guard lock(cancel_->mutex_);
    if (cancel_->registration_id_ == id_) {
      released = std::move(cancel_->shut_down_);
    }
  }
  cancel_.reset();
}

StreamCancel::Registration StreamCancel::ShutDownOnCancel(util::UniqueFd duplicate) {
  std::lock_guard lock(mutex_);
  if (cancelled_) {
    ::shutdown(duplicate.Get(), SHUT_RDWR);
    return {};
  }
  shut_down_ = std::move(duplicate);
  return Registration(shared_from_this(), ++registration_id_);
}

void StreamCancel::Cancel() {
  std::lock_guard lock(mutex_);
  cancelled_ = true;
  if (shut_down_.IsValid()) {
    ::shutdown(shut_down_.Get(), SHUT_RDWR);
  }
}

bool StreamCancel::cancelled() const {
  std::lock_guard lock(mutex_);
  return cancelled_;
}

StreamAttach AttachOverStream(RemoteStream& stream, const HelloRequest& hello,
                              std::function<void(std::string_view reason)> closed) {
  StreamAttach attach;
  auto client = RemoteServerClient::Create();
  if (closed) {
    client->SetClosedHandler(std::move(closed));
  }
  const int fd = stream.TakeFd();
  std::string error;
  if (client->ConnectFds(fd, fd, hello, &error)) {
    attach.outcome = AttachOutcome::Ready;
    attach.client = std::move(client);
    return attach;
  }
  const bool incompatible = client->incompatible();
  client.reset();
  attach.exit = stream.WaitForExit(kExitWait);
  if (incompatible) {
    attach.outcome = AttachOutcome::Incompatible;
    attach.message = std::move(error);
  } else if (attach.exit.code == kNoServerExitCode) {
    attach.outcome = AttachOutcome::NoServer;
    attach.message = kNoServer;
  } else {
    const std::string said = LastLine(attach.exit.stderr_tail);
    attach.message = said.empty() ? std::move(error) : said;
  }
  return attach;
}

RemoteStreamLink::RemoteStreamLink(Config config, Listener listener)
    : config_(std::move(config)), listener_(std::move(listener)) {
  signal_->link = this;
  thread_ = std::thread([this] {
    util::NameCurrentThread("stream-link");
    Run();
  });
}

RemoteStreamLink::~RemoteStreamLink() {
  {
    std::lock_guard lock(signal_->mutex);
    signal_->link = nullptr;
  }
  Post(Wake::Quit);
  thread_.join();
}

std::string_view RemoteStreamLink::StateName(State state) {
  switch (state) {
    case State::Connecting:
      return "connecting";
    case State::Ready:
      return "ready";
    case State::Reconnecting:
      return "reconnecting";
    case State::Offline:
      return "offline";
    case State::Refused:
      return "refused";
    case State::NoServer:
      return "no-server";
    case State::Incompatible:
      return "incompatible";
    case State::Stopped:
      break;
  }
  return "stopped";
}

void RemoteStreamLink::Connect() { Post(Wake::Connect); }

void RemoteStreamLink::Stop() { Post(Wake::Stop); }

RemoteStreamLink::Status RemoteStreamLink::status() const {
  std::lock_guard lock(mutex_);
  return status_;
}

void RemoteStreamLink::Post(Wake wake, std::string_view reason) {
  std::shared_ptr<StreamCancel> attempt;
  {
    std::lock_guard lock(mutex_);
    if (pending_ == Wake::Quit || (wake == Wake::LinkDied && pending_ != Wake::None)) {
      return;
    }
    pending_ = wake;
    lost_reason_ = reason;
    if (wake == Wake::Stop || wake == Wake::Quit) {
      attempt = attempt_cancel_;
    }
  }
  wake_.notify_all();
  if (attempt != nullptr) {
    attempt->Cancel();
  }
}

std::shared_ptr<StreamCancel> RemoteStreamLink::BeginAttempt() {
  auto cancel = std::make_shared<StreamCancel>();
  bool stopping = false;
  {
    std::lock_guard lock(mutex_);
    attempt_cancel_ = cancel;
    stopping = pending_ == Wake::Stop || pending_ == Wake::Quit;
  }
  if (stopping) {
    cancel->Cancel();
  }
  return cancel;
}

void RemoteStreamLink::EndAttempt() {
  std::lock_guard lock(mutex_);
  attempt_cancel_.reset();
}

RemoteStreamLink::Wake RemoteStreamLink::Take(std::string* reason) {
  std::unique_lock lock(mutex_);
  wake_.wait(lock, [this] { return pending_ != Wake::None; });
  *reason = std::exchange(lost_reason_, std::string());
  return pending_ == Wake::Quit ? Wake::Quit : std::exchange(pending_, Wake::None);
}

bool RemoteStreamLink::Interrupted(std::chrono::milliseconds delay) {
  std::unique_lock lock(mutex_);
  return wake_.wait_for(lock, delay, [this] { return pending_ != Wake::None && pending_ != Wake::LinkDied; });
}

void RemoteStreamLink::Report(State state, std::string message, std::chrono::milliseconds retry_in) {
  Status status{.state = state, .message = std::move(message), .retry_in = retry_in};
  {
    std::lock_guard lock(mutex_);
    status_ = status;
  }
  if (listener_) {
    listener_(status);
  }
}

bool RemoteStreamLink::Alive() const { return attached_.client != nullptr && attached_.client->connected(); }

void RemoteStreamLink::Run() {
  for (;;) {
    std::string reason;
    const Wake wake = Take(&reason);
    switch (wake) {
      case Wake::Quit: {
        connection_->Replace(nullptr);
        if (attached_.client != nullptr) {
          attached_.client->peer().Stop();
        }
        attached_ = {};
        return;
      }
      case Wake::Stop: {
        connection_->Replace(nullptr);
        if (attached_.client != nullptr) {
          attached_.client->peer().Fail(kStopped);
          attached_.client->peer().Stop();
        }
        attached_ = {};
        Report(State::Stopped);
        break;
      }
      case Wake::Connect:
      case Wake::LinkDied:
        if (!Alive() && (wake == Wake::Connect || attached_.client != nullptr)) {
          std::optional<std::string> lost;
          if (attached_.client != nullptr) {
            lost = std::move(reason);
          }
          attached_ = {};
          if (wake == Wake::Connect) {
            pace_.Restart();
          }
          if (lost.has_value() && WaitsBeforeReconnecting(*lost)) {
            break;
          }
          ConnectUntilSettled(std::move(lost));
        }
        break;
      case Wake::None:
        break;
    }
  }
}

bool RemoteStreamLink::WaitsBeforeReconnecting(const std::string& lost) {
  const std::chrono::milliseconds pause = pace_.PauseAfterLoss(ReconnectPace::Clock::now());
  if (pause.count() == 0) {
    return false;
  }
  Report(State::Offline, lost, pause);
  return Interrupted(pause);
}

void RemoteStreamLink::ConnectUntilSettled(std::optional<std::string> lost) {
  std::chrono::milliseconds delay = config_.min_backoff;
  for (;;) {
    Report(lost.has_value() ? State::Reconnecting : State::Connecting, lost.value_or(std::string()));
    const std::shared_ptr<StreamCancel> cancel = BeginAttempt();
    const std::optional<Status> failed = Attempt(cancel);
    EndAttempt();
    if (!failed.has_value()) {
      pace_.LinkUp(ReconnectPace::Clock::now());
      Report(State::Ready);
      return;
    }
    if (cancel->cancelled()) {
      return;
    }
    Report(failed->state, failed->message, failed->state == State::Offline ? delay : std::chrono::milliseconds{});
    if (failed->state != State::Offline || Interrupted(delay)) {
      return;
    }
    delay = std::min(delay * 2, config_.max_backoff);
  }
}

std::optional<RemoteStreamLink::Status> RemoteStreamLink::Attempt(const std::shared_ptr<StreamCancel>& cancel) {
  StreamOpened opened = config_.opener(ServerChainCommand("attach"), cancel);
  if (auto* refusal = std::get_if<StreamRefusal>(&opened)) {
    return Status{.state = refusal->lasting ? State::Refused : State::Offline,
                  .message = std::move(refusal->message)};
  }
  std::unique_ptr<RemoteStream> stream = std::move(std::get<std::unique_ptr<RemoteStream>>(opened));
  StreamAttach attach = AttachOverStream(*stream, config_.hello, [signal = signal_](std::string_view reason) {
    std::lock_guard lock(signal->mutex);
    if (signal->link != nullptr) {
      signal->link->Post(Wake::LinkDied, reason);
    }
  });
  switch (attach.outcome) {
    case AttachOutcome::Ready:
      attached_ = Attached{.stream = std::move(stream), .client = attach.client};
      connection_->Replace(std::move(attach.client));
      return std::nullopt;
    case AttachOutcome::NoServer:
      return Status{.state = State::NoServer, .message = std::move(attach.message)};
    case AttachOutcome::Incompatible:
      return Status{.state = State::Incompatible, .message = std::move(attach.message)};
    case AttachOutcome::Failed:
      break;
  }
  return Status{.state = State::Offline, .message = std::move(attach.message)};
}

}
