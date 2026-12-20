#include "mobile/SshLink.h"

#include <libssh/callbacks.h>
#include <libssh/libssh.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <netdb.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include "util/PosixFd.h"

namespace microide::mobile {

namespace {

constexpr long kStalledWriteSeconds = 15;
constexpr std::size_t kStderrTailBytes = 4096;

struct KeyFree {
  void operator()(ssh_key key) const { ssh_key_free(key); }
};
using KeyHandle = std::unique_ptr<std::remove_pointer_t<ssh_key>, KeyFree>;

std::string OfferedFingerprint(ssh_session session) {
  ssh_key raw = nullptr;
  if (ssh_get_server_publickey(session, &raw) != SSH_OK) {
    return {};
  }
  const KeyHandle key(raw);
  unsigned char* hash = nullptr;
  std::size_t hash_length = 0;
  if (ssh_get_publickey_hash(key.get(), SSH_PUBLICKEY_HASH_SHA256, &hash, &hash_length) != SSH_OK) {
    return {};
  }
  char* text = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, hash_length);
  ssh_clean_pubkey_hash(&hash);
  if (text == nullptr) {
    return {};
  }
  std::string fingerprint = text;
  ssh_string_free_char(text);
  return fingerprint;
}

std::optional<HostKeyRefusal> RefuseUnlessPinned(ssh_session session, Hop hop, const std::string& pinned) {
  std::string offered = OfferedFingerprint(session);
  if (!pinned.empty() && offered == pinned) {
    return std::nullopt;
  }
  return HostKeyRefusal{.hop = hop, .pinned = pinned, .offered = std::move(offered)};
}

void SetEndpoint(ssh_session session, const HostEndpoint& endpoint) {
  bool process_config = false;
  const unsigned int port = endpoint.port;
  ssh_options_set(session, SSH_OPTIONS_PROCESS_CONFIG, &process_config);
  ssh_options_set(session, SSH_OPTIONS_HOST, endpoint.address.c_str());
  ssh_options_set(session, SSH_OPTIONS_PORT, &port);
  ssh_options_set(session, SSH_OPTIONS_USER, endpoint.user.c_str());
}

void SetTimeout(ssh_session session, long seconds, long microseconds) {
  ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &seconds);
  ssh_options_set(session, SSH_OPTIONS_TIMEOUT_USEC, &microseconds);
}

class Deadline {
 public:
  explicit Deadline(std::chrono::milliseconds budget) : at_(std::chrono::steady_clock::now() + budget) {}

  [[nodiscard]] std::chrono::steady_clock::time_point at() const { return at_; }

  [[nodiscard]] bool Arm(ssh_session session) const {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(at_ - std::chrono::steady_clock::now());
    if (left < std::chrono::milliseconds(1)) {
      return false;
    }
    SetTimeout(session, 0, static_cast<long>(left.count()) * 1000);
    return true;
  }

 private:
  std::chrono::steady_clock::time_point at_;
};

constexpr std::string_view kTimedOut = "Timed out";

constexpr std::string_view kCancelled = "cancelled";

struct ConnectedSocket {
  util::UniqueFd fd;
  project::remote::StreamCancel::Registration on_cancel;
};

struct AddressesFree {
  void operator()(addrinfo* addresses) const { ::freeaddrinfo(addresses); }
};

bool AwaitConnected(int fd, std::chrono::steady_clock::time_point deadline, std::string* error) {
  pollfd watched{.fd = fd, .events = POLLOUT, .revents = 0};
  for (;;) {
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    const int ready = ::poll(&watched, 1, static_cast<int>(std::max<std::int64_t>(0, left.count())));
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    if (ready <= 0) {
      *error = "Timed out connecting";
      return false;
    }
    int socket_error = 0;
    socklen_t length = sizeof socket_error;
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &length) != 0 || socket_error != 0) {
      *error = std::strerror(socket_error != 0 ? socket_error : errno);
      return false;
    }
    return true;
  }
}

std::optional<ConnectedSocket> ConnectSocket(const HostEndpoint& endpoint,
                                             const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                             const Deadline& deadline, std::string* error) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  const std::string port = std::to_string(endpoint.port);
  if (const int failed = ::getaddrinfo(endpoint.address.c_str(), port.c_str(), &hints, &found); failed != 0) {
    *error = "Could not resolve " + endpoint.address + ": " + ::gai_strerror(failed);
    return std::nullopt;
  }
  const std::unique_ptr<addrinfo, AddressesFree> addresses(found);
  for (const addrinfo* address = addresses.get(); address != nullptr; address = address->ai_next) {
    ConnectedSocket connected{
        .fd = util::UniqueFd(::socket(address->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)),
        .on_cancel = {}};
    if (!connected.fd.IsValid()) {
      *error = std::strerror(errno);
      continue;
    }
    util::UniqueFd duplicate(::fcntl(connected.fd.Get(), F_DUPFD_CLOEXEC, 0));
    if (!duplicate.IsValid()) {
      *error = std::strerror(errno);
      continue;
    }
    connected.on_cancel = cancel->ShutDownOnCancel(std::move(duplicate));
    const bool started =
        ::connect(connected.fd.Get(), address->ai_addr, address->ai_addrlen) == 0 || errno == EINPROGRESS;
    if (!started) {
      *error = std::strerror(errno);
    }
    if (cancel->cancelled()) {
      *error = kCancelled;
      return std::nullopt;
    }
    if (started && AwaitConnected(connected.fd.Get(), deadline.at(), error)) {
      return connected;
    }
    if (cancel->cancelled()) {
      *error = kCancelled;
      return std::nullopt;
    }
  }
  return std::nullopt;
}

bool HandSocket(ssh_session session, ConnectedSocket& connected) {
  const socket_t fd = connected.fd.Get();
  if (ssh_options_set(session, SSH_OPTIONS_FD, &fd) != SSH_OK) {
    return false;
  }
  (void)connected.fd.Release();
  return true;
}

struct SessionFree {
  void operator()(ssh_session session) const {
    ssh_disconnect(session);
    ssh_free(session);
  }
};
using SessionHandle = std::unique_ptr<std::remove_pointer_t<ssh_session>, SessionFree>;

bool SendAll(int fd, const char* data, std::size_t size) {
  while (size > 0) {
    const ssize_t n = ::send(fd, data, size, MSG_NOSIGNAL);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return false;
    }
    data += n;
    size -= static_cast<std::size_t>(n);
  }
  return true;
}

struct ChannelPump {
  ssh_session session = nullptr;
  ssh_channel channel = nullptr;
  int local_fd = -1;
  util::UniqueFd wake;
  std::atomic<bool> stop{false};
  bool local_open = true;
  bool channel_closed = false;
  project::remote::StreamExit exit;
  std::string stderr_tail;
  ssh_channel_callbacks_struct callbacks{};
  std::thread thread;
};

int OnChannelData(ssh_session, ssh_channel, void* data, std::uint32_t length, int is_stderr, void* userdata) {
  auto* pump = static_cast<ChannelPump*>(userdata);
  const auto* bytes = static_cast<const char*>(data);
  if (is_stderr != 0) {
    pump->stderr_tail.append(bytes, length);
    if (pump->stderr_tail.size() > kStderrTailBytes) {
      pump->stderr_tail.erase(0, pump->stderr_tail.size() - kStderrTailBytes);
    }
    return static_cast<int>(length);
  }
  if (!SendAll(pump->local_fd, bytes, length)) {
    pump->stop = true;
  }
  return static_cast<int>(length);
}

void OnChannelEof(ssh_session, ssh_channel, void* userdata) {
  ::shutdown(static_cast<ChannelPump*>(userdata)->local_fd, SHUT_WR);
}

void OnChannelClose(ssh_session, ssh_channel, void* userdata) {
  static_cast<ChannelPump*>(userdata)->channel_closed = true;
}

void OnExitStatus(ssh_session, ssh_channel, int status, void* userdata) {
  auto* pump = static_cast<ChannelPump*>(userdata);
  pump->exit.known = true;
  pump->exit.code = static_cast<std::uint32_t>(status);
}

void OnExitSignal(ssh_session, ssh_channel, const char* signal, int, const char*, const char*, void* userdata) {
  auto* pump = static_cast<ChannelPump*>(userdata);
  pump->exit.known = true;
  pump->exit.signal = signal != nullptr ? signal : "";
}

int OnLocalReadable(socket_t fd, int, void* userdata) {
  auto* pump = static_cast<ChannelPump*>(userdata);
  char buffer[32768];
  const ssize_t n = ::read(fd, buffer, sizeof buffer);
  if (n > 0) {
    if (ssh_channel_write(pump->channel, buffer, static_cast<std::uint32_t>(n)) != n) {
      pump->stop = true;
    }
    return 0;
  }
  if (n < 0 && errno == EINTR) {
    return 0;
  }
  pump->local_open = false;
  ssh_channel_send_eof(pump->channel);
  return 0;
}

int OnWake(socket_t fd, int, void*) {
  std::uint64_t count = 0;
  (void)::read(fd, &count, sizeof count);
  return 0;
}

bool SessionEnded(ssh_session session) { return (ssh_get_status(session) & (SSH_CLOSED | SSH_CLOSED_ERROR)) != 0; }

void RunChannelPump(ChannelPump& pump) {
  ssh_event event = ssh_event_new();
  ssh_event_add_session(event, pump.session);
  ssh_event_add_fd(event, pump.local_fd, POLLIN, OnLocalReadable, &pump);
  ssh_event_add_fd(event, pump.wake.Get(), POLLIN, OnWake, &pump);
  bool watching_local = true;
  while (!pump.stop && !pump.channel_closed && !SessionEnded(pump.session)) {
    if (watching_local && !pump.local_open) {
      ssh_event_remove_fd(event, pump.local_fd);
      watching_local = false;
    }
    if (ssh_event_dopoll(event, -1) == SSH_ERROR) {
      break;
    }
  }
  if (watching_local) {
    ssh_event_remove_fd(event, pump.local_fd);
  }
  ssh_event_remove_fd(event, pump.wake.Get());
  ssh_event_remove_session(event, pump.session);
  ssh_event_free(event);
  ::shutdown(pump.local_fd, SHUT_RDWR);
}

[[nodiscard]] bool PreparePump(ChannelPump& pump, ssh_session session, ssh_channel channel, int local_fd) {
  pump.session = session;
  pump.channel = channel;
  pump.local_fd = local_fd;
  pump.wake = util::UniqueFd(::eventfd(0, EFD_CLOEXEC));
  if (!pump.wake.IsValid()) {
    return false;
  }
  pump.callbacks.userdata = &pump;
  pump.callbacks.channel_data_function = OnChannelData;
  pump.callbacks.channel_eof_function = OnChannelEof;
  pump.callbacks.channel_close_function = OnChannelClose;
  pump.callbacks.channel_exit_status_function = OnExitStatus;
  pump.callbacks.channel_exit_signal_function = OnExitSignal;
  ssh_callbacks_init(&pump.callbacks);
  ssh_set_channel_callbacks(channel, &pump.callbacks);
  SetTimeout(session, kStalledWriteSeconds, 0);
  return true;
}

void StopPump(ChannelPump& pump) {
  pump.stop = true;
  if (pump.wake.IsValid()) {
    const std::uint64_t one = 1;
    (void)::write(pump.wake.Get(), &one, sizeof one);
  }
  if (pump.local_fd >= 0) {
    ::shutdown(pump.local_fd, SHUT_RDWR);
  }
  if (pump.thread.joinable()) {
    pump.thread.join();
  }
  if (pump.channel != nullptr) {
    ssh_channel_free(pump.channel);
    pump.channel = nullptr;
  }
}

struct JumpHop {
  SessionHandle session;
  project::remote::StreamCancel::Registration on_cancel;
  util::UniqueFd local;
  ChannelPump pump;

  JumpHop() = default;
  JumpHop(const JumpHop&) = delete;
  JumpHop& operator=(const JumpHop&) = delete;
  ~JumpHop() { StopPump(pump); }
};

SshFailure Failure(SshStage stage, std::string message, std::optional<HostKeyRefusal> refusal = std::nullopt) {
  return SshFailure{.stage = stage, .message = std::move(message), .host_key = std::move(refusal)};
}

SshFailure Unreached(ssh_session session, const Deadline& deadline) {
  return Failure(SshStage::Connect, deadline.Arm(session) ? std::string(ssh_get_error(session)) : std::string(kTimedOut));
}

std::optional<SshFailure> Authenticate(ssh_session session, ssh_key key, const Deadline& deadline,
                                       std::string_view refused) {
  if (!deadline.Arm(session)) {
    return Failure(SshStage::Connect, std::string(kTimedOut));
  }
  switch (ssh_userauth_publickey(session, nullptr, key)) {
    case SSH_AUTH_SUCCESS:
      return std::nullopt;
    case SSH_AUTH_DENIED:
    case SSH_AUTH_PARTIAL:
      return Failure(SshStage::Authenticate, std::string(refused));
    default:
      return Unreached(session, deadline);
  }
}

std::optional<SshFailure> Handshake(ssh_session session, const Deadline& deadline) {
  if (!deadline.Arm(session) || ssh_connect(session) != SSH_OK) {
    return Unreached(session, deadline);
  }
  return std::nullopt;
}

std::optional<SshFailure> Dial(ssh_session session, const HostEndpoint& endpoint,
                               const std::shared_ptr<project::remote::StreamCancel>& cancel, const Deadline& deadline,
                               project::remote::StreamCancel::Registration& on_cancel) {
  SetEndpoint(session, endpoint);
  std::string error;
  std::optional<ConnectedSocket> connected = ConnectSocket(endpoint, cancel, deadline, &error);
  if (!connected.has_value()) {
    return Failure(SshStage::Connect, std::move(error));
  }
  if (!HandSocket(session, *connected)) {
    return Failure(SshStage::Connect, ssh_get_error(session));
  }
  on_cancel = std::move(connected->on_cancel);
  return Handshake(session, deadline);
}

struct OpenedHop {
  std::unique_ptr<JumpHop> hop;
  util::UniqueFd forwarded;
};

std::variant<OpenedHop, SshFailure> OpenJumpHop(const HostEndpoint& jump, const HostEndpoint& target, ssh_key key,
                                                const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                                const Deadline& deadline) {
  auto hop = std::make_unique<JumpHop>();
  hop->session.reset(ssh_new());
  if (!hop->session) {
    return Failure(SshStage::Connect, "Out of memory");
  }
  ssh_session session = hop->session.get();
  if (std::optional<SshFailure> failed = Dial(session, jump, cancel, deadline, hop->on_cancel)) {
    return std::move(*failed);
  }
  if (std::optional<HostKeyRefusal> refusal = RefuseUnlessPinned(session, Hop::Jump, jump.pinned_key)) {
    return Failure(SshStage::HostKey, "The jump host's key is not the pinned one", std::move(refusal));
  }
  if (std::optional<SshFailure> failed = Authenticate(session, key, deadline, "The jump host refused the key")) {
    return std::move(*failed);
  }
  ssh_channel channel = ssh_channel_new(session);
  if (channel == nullptr) {
    return Failure(SshStage::Connect, "Out of memory");
  }
  hop->pump.channel = channel;
  if (!deadline.Arm(session) ||
      ssh_channel_open_forward(channel, target.address.c_str(), target.port, "127.0.0.1", 0) != SSH_OK) {
    return Unreached(session, deadline);
  }
  int pair[2] = {-1, -1};
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
    return Failure(SshStage::Connect, "No socket pair for the jump host");
  }
  hop->local = util::UniqueFd(pair[0]);
  util::UniqueFd forwarded(pair[1]);
  if (!PreparePump(hop->pump, session, channel, hop->local.Get())) {
    return Failure(SshStage::Connect, "No wake descriptor for the jump host");
  }
  hop->pump.thread = std::thread(RunChannelPump, std::ref(hop->pump));
  return OpenedHop{.hop = std::move(hop), .forwarded = std::move(forwarded)};
}

}

struct SshStream::Parts {
  KeyHandle key;
  std::unique_ptr<JumpHop> jump;
  SessionHandle session;
  project::remote::StreamCancel::Registration on_cancel;
  util::UniqueFd local;
  util::UniqueFd kernel;
  ChannelPump pump;
  std::promise<project::remote::StreamExit> finished;
  std::shared_future<project::remote::StreamExit> exit_future = finished.get_future().share();

  Parts() = default;
  Parts(const Parts&) = delete;
  Parts& operator=(const Parts&) = delete;
  ~Parts() { StopPump(pump); }
};

SshStream::SshStream(std::unique_ptr<Parts> parts) : parts_(std::move(parts)) {}

SshStream::~SshStream() = default;

int SshStream::TakeFd() { return parts_->kernel.Release(); }

project::remote::StreamExit SshStream::WaitForExit(std::chrono::milliseconds wait) {
  if (parts_->exit_future.wait_for(wait) != std::future_status::ready) {
    return project::remote::StreamExit{};
  }
  return parts_->exit_future.get();
}

std::variant<std::unique_ptr<SshStream>, SshFailure> OpenExecStream(
    const Host& host, const SecretBytes& private_key, std::string_view command, std::chrono::milliseconds budget,
    const std::shared_ptr<project::remote::StreamCancel>& cancel) {
  const Deadline deadline(budget);
  ssh_key raw_key = nullptr;
  if (ssh_pki_import_privkey_base64(private_key.c_str(), nullptr, nullptr, nullptr, &raw_key) != SSH_OK) {
    return Failure(SshStage::Authenticate, "The key could not be read");
  }
  auto parts = std::make_unique<SshStream::Parts>();
  parts->key.reset(raw_key);
  if (host.jump.has_value()) {
    auto opened = OpenJumpHop(*host.jump, host.target, parts->key.get(), cancel, deadline);
    if (SshFailure* failure = std::get_if<SshFailure>(&opened)) {
      return std::move(*failure);
    }
    OpenedHop& hop = std::get<OpenedHop>(opened);
    parts->jump = std::move(hop.hop);
    parts->session.reset(ssh_new());
    const socket_t forwarded = hop.forwarded.Get();
    if (!parts->session || ssh_options_set(parts->session.get(), SSH_OPTIONS_FD, &forwarded) != SSH_OK) {
      return Failure(SshStage::Connect, "Out of memory");
    }
    (void)hop.forwarded.Release();
    SetEndpoint(parts->session.get(), host.target);
    if (std::optional<SshFailure> failed = Handshake(parts->session.get(), deadline)) {
      return std::move(*failed);
    }
  } else {
    parts->session.reset(ssh_new());
    if (!parts->session) {
      return Failure(SshStage::Connect, "Out of memory");
    }
    if (std::optional<SshFailure> failed = Dial(parts->session.get(), host.target, cancel, deadline, parts->on_cancel)) {
      return std::move(*failed);
    }
  }
  ssh_session session = parts->session.get();
  if (std::optional<HostKeyRefusal> refusal = RefuseUnlessPinned(session, Hop::Target, host.target.pinned_key)) {
    return Failure(SshStage::HostKey, "The host's key is not the pinned one", std::move(refusal));
  }
  if (std::optional<SshFailure> failed = Authenticate(session, parts->key.get(), deadline, "The host refused the key")) {
    return std::move(*failed);
  }
  ssh_channel channel = ssh_channel_new(session);
  if (channel == nullptr) {
    return Failure(SshStage::Exec, "Out of memory");
  }
  parts->pump.channel = channel;
  const std::string command_text(command);
  if (!deadline.Arm(session) || ssh_channel_open_session(channel) != SSH_OK ||
      ssh_channel_request_exec(channel, command_text.c_str()) != SSH_OK) {
    return Failure(SshStage::Exec, deadline.Arm(session) ? std::string(ssh_get_error(session)) : std::string(kTimedOut));
  }
  int pair[2] = {-1, -1};
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
    return Failure(SshStage::Exec, "No socket pair for the stream");
  }
  parts->local = util::UniqueFd(pair[0]);
  parts->kernel = util::UniqueFd(pair[1]);
  if (!PreparePump(parts->pump, session, channel, parts->local.Get())) {
    return Failure(SshStage::Exec, "No wake descriptor for the stream");
  }
  SshStream::Parts* running = parts.get();
  parts->pump.thread = std::thread([running] {
    RunChannelPump(running->pump);
    project::remote::StreamExit exit = running->pump.exit;
    exit.stderr_tail = std::move(running->pump.stderr_tail);
    running->finished.set_value(std::move(exit));
  });
  return std::make_unique<SshStream>(std::move(parts));
}

project::remote::StreamOpened OpenLinkStream(const Host& host, const SecretBytes& private_key, std::string_view command,
                                             const std::shared_ptr<project::remote::StreamCancel>& cancel) {
  auto opened = OpenExecStream(host, private_key, command, kOpenBudget, cancel);
  if (SshFailure* failure = std::get_if<SshFailure>(&opened)) {
    return project::remote::StreamRefusal{
        .lasting = failure->stage == SshStage::HostKey || failure->stage == SshStage::Authenticate,
        .message = std::move(failure->message)};
  }
  return std::unique_ptr<project::remote::RemoteStream>(std::move(std::get<std::unique_ptr<SshStream>>(opened)));
}

}
