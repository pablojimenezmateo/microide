#include "mobile/SshLink.h"

#include <libssh/callbacks.h>
#include <libssh/libssh.h>

#include <cerrno>
#include <chrono>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <netdb.h>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>

#include "mobile/SshChannelPump.h"
#include "util/CrashPoint.h"
#include "util/PosixFd.h"

namespace microide::mobile {

namespace {


struct KeyFree {
  void operator()(ssh_key key) const { ssh_key_free(key); }
};
using KeyHandle = std::unique_ptr<std::remove_pointer_t<ssh_key>, KeyFree>;

std::string Fingerprint(const KeyHandle& key) {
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
  HostKeyRefusal refusal{.hop = hop, .pinned = pinned};
  ssh_key raw = nullptr;
  if (ssh_get_server_publickey(session, &raw) == SSH_OK) {
    const KeyHandle key(raw);
    const char* named = ssh_key_type_to_char(ssh_key_type(key.get()));
    const std::string_view type = named != nullptr ? named : "";
    if (const std::string fingerprint = Fingerprint(key); !fingerprint.empty()) {
      refusal.offered = std::string(type) + " " + fingerprint;
    }
    if (const HostKeyType* known = FindHostKeyType(type)) {
      refusal.offered_file = std::string(known->public_file);
    }
  }
  if (!pinned.empty() && refusal.offered == pinned) {
    return std::nullopt;
  }
  return refusal;
}

void SetEndpoint(ssh_session session, const HostEndpoint& endpoint) {
  bool process_config = false;
  const unsigned int port = endpoint.port;
  ssh_options_set(session, SSH_OPTIONS_PROCESS_CONFIG, &process_config);
  ssh_options_set(session, SSH_OPTIONS_HOST, endpoint.address.c_str());
  ssh_options_set(session, SSH_OPTIONS_PORT, &port);
  ssh_options_set(session, SSH_OPTIONS_USER, endpoint.user.c_str());
  if (const HostKeyType* pinned = PinnedKeyType(endpoint.pinned_key)) {
    const std::string first = "^" + std::string(pinned->algorithms);
    ssh_options_set(session, SSH_OPTIONS_HOSTKEYS, first.c_str());
  }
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

bool OpenSocketPair(util::UniqueFd& near, util::UniqueFd& far) {
  int pair[2] = {-1, -1};
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
    return false;
  }
  near = util::UniqueFd(pair[0]);
  far = util::UniqueFd(pair[1]);
  return true;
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
  util::UniqueFd forwarded;
  if (!OpenSocketPair(hop->local, forwarded)) {
    return Failure(SshStage::Connect, "No socket pair for the jump host");
  }
  if (!PreparePump(hop->pump, session, channel, hop->local.Get())) {
    return Failure(SshStage::Connect, "No wake descriptor for the jump host");
  }
  util::CrashPoint("ssh.forward-opening");
  if (!deadline.Arm(session) ||
      ssh_channel_open_forward(channel, target.address.c_str(), target.port, "127.0.0.1", 0) != SSH_OK) {
    return Unreached(session, deadline);
  }
  StartPump(hop->pump);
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

namespace {

std::optional<SshFailure> ConnectTarget(SshStream::Parts& parts, const Host& host,
                                        const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                        const Deadline& deadline) {
  if (!host.jump.has_value()) {
    parts.session.reset(ssh_new());
    if (!parts.session) {
      return Failure(SshStage::Connect, "Out of memory");
    }
    return Dial(parts.session.get(), host.target, cancel, deadline, parts.on_cancel);
  }
  auto opened = OpenJumpHop(*host.jump, host.target, parts.key.get(), cancel, deadline);
  if (SshFailure* failure = std::get_if<SshFailure>(&opened)) {
    return std::move(*failure);
  }
  OpenedHop& hop = std::get<OpenedHop>(opened);
  parts.jump = std::move(hop.hop);
  parts.session.reset(ssh_new());
  const socket_t forwarded = hop.forwarded.Get();
  if (!parts.session || ssh_options_set(parts.session.get(), SSH_OPTIONS_FD, &forwarded) != SSH_OK) {
    return Failure(SshStage::Connect, "Out of memory");
  }
  (void)hop.forwarded.Release();
  SetEndpoint(parts.session.get(), host.target);
  return Handshake(parts.session.get(), deadline);
}

std::optional<SshFailure> StartExec(SshStream::Parts& parts, std::string_view command, const Deadline& deadline) {
  ssh_session session = parts.session.get();
  ssh_channel channel = ssh_channel_new(session);
  if (channel == nullptr) {
    return Failure(SshStage::Exec, "Out of memory");
  }
  parts.pump.channel = channel;
  if (!OpenSocketPair(parts.local, parts.kernel)) {
    return Failure(SshStage::Exec, "No socket pair for the stream");
  }
  if (!PreparePump(parts.pump, session, channel, parts.local.Get())) {
    return Failure(SshStage::Exec, "No wake descriptor for the stream");
  }
  const std::string command_text(command);
  const auto request_exec = [&] {
    util::CrashPoint("ssh.exec-requesting");
    return ssh_channel_request_exec(channel, command_text.c_str());
  };
  if (!deadline.Arm(session) || ssh_channel_open_session(channel) != SSH_OK || request_exec() != SSH_OK) {
    return Failure(SshStage::Exec, deadline.Arm(session) ? std::string(ssh_get_error(session)) : std::string(kTimedOut));
  }
  SshStream::Parts* running = &parts;
  StartPump(parts.pump, [running] {
    project::remote::StreamExit exit = running->pump.exit;
    exit.stderr_tail = std::move(running->pump.stderr_tail);
    running->finished.set_value(std::move(exit));
  });
  return std::nullopt;
}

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
  if (std::optional<SshFailure> failed = ConnectTarget(*parts, host, cancel, deadline)) {
    return std::move(*failed);
  }
  ssh_session session = parts->session.get();
  if (std::optional<HostKeyRefusal> refusal = RefuseUnlessPinned(session, Hop::Target, host.target.pinned_key)) {
    return Failure(SshStage::HostKey, "The host's key is not the pinned one", std::move(refusal));
  }
  if (std::optional<SshFailure> failed = Authenticate(session, parts->key.get(), deadline, "The host refused the key")) {
    return std::move(*failed);
  }
  if (std::optional<SshFailure> failed = StartExec(*parts, command, deadline)) {
    return std::move(*failed);
  }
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
