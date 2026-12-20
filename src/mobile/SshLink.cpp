#include "mobile/SshLink.h"

#include <libssh/callbacks.h>
#include <libssh/libssh.h>

#include <atomic>
#include <cerrno>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace microide::mobile {

namespace {

constexpr long kConnectTimeoutSeconds = 15;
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
  const long timeout = kConnectTimeoutSeconds;
  ssh_options_set(session, SSH_OPTIONS_PROCESS_CONFIG, &process_config);
  ssh_options_set(session, SSH_OPTIONS_HOST, endpoint.address.c_str());
  ssh_options_set(session, SSH_OPTIONS_PORT, &port);
  ssh_options_set(session, SSH_OPTIONS_USER, endpoint.user.c_str());
  ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &timeout);
}

struct JumpContext {
  HostEndpoint jump;
  ssh_key key = nullptr;
  std::optional<HostKeyRefusal> refusal;
  bool authenticated = false;
  bool auth_refused = false;
};

int JumpBeforeConnection(ssh_session jump, void* userdata) {
  SetEndpoint(jump, static_cast<JumpContext*>(userdata)->jump);
  return 0;
}

int JumpVerify(ssh_session jump, void* userdata) {
  auto* context = static_cast<JumpContext*>(userdata);
  context->refusal = RefuseUnlessPinned(jump, Hop::Jump, context->jump.pinned_key);
  return context->refusal.has_value() ? -1 : 0;
}

int JumpAuthenticate(ssh_session jump, void* userdata) {
  auto* context = static_cast<JumpContext*>(userdata);
  context->authenticated = ssh_userauth_publickey(jump, nullptr, context->key) == SSH_AUTH_SUCCESS;
  context->auth_refused = !context->authenticated;
  return context->authenticated ? 0 : -1;
}

struct SessionFree {
  void operator()(ssh_session session) const {
    ssh_disconnect(session);
    ssh_free(session);
  }
};
using SessionHandle = std::unique_ptr<std::remove_pointer_t<ssh_session>, SessionFree>;

bool WriteAll(int fd, const char* data, std::size_t size) {
  while (size > 0) {
    const ssize_t n = ::write(fd, data, size);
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

}

struct SshStream::Parts {
  KeyHandle key;
  JumpContext jump_context;
  ssh_jump_callbacks_struct jump_callbacks{};
  SessionHandle session;
  ssh_channel channel = nullptr;
  int pump_fd = -1;
  int kernel_fd = -1;
  std::atomic<bool> stop{false};
  bool local_open = true;
  bool channel_closed = false;
  project::remote::StreamExit exit;
  std::string stderr_tail;
  std::promise<project::remote::StreamExit> finished;
  std::shared_future<project::remote::StreamExit> exit_future = finished.get_future().share();
  ssh_channel_callbacks_struct callbacks{};
  std::thread pump;

  ~Parts() {
    if (channel != nullptr) {
      ssh_channel_free(channel);
    }
    for (const int fd : {pump_fd, kernel_fd}) {
      if (fd >= 0) {
        ::close(fd);
      }
    }
  }
};

namespace {

int OnChannelData(ssh_session, ssh_channel, void* data, std::uint32_t length, int is_stderr, void* userdata) {
  auto* parts = static_cast<SshStream::Parts*>(userdata);
  const auto* bytes = static_cast<const char*>(data);
  if (is_stderr != 0) {
    parts->stderr_tail.append(bytes, length);
    if (parts->stderr_tail.size() > kStderrTailBytes) {
      parts->stderr_tail.erase(0, parts->stderr_tail.size() - kStderrTailBytes);
    }
    return static_cast<int>(length);
  }
  if (!WriteAll(parts->pump_fd, bytes, length)) {
    parts->stop = true;
  }
  return static_cast<int>(length);
}

void OnChannelEof(ssh_session, ssh_channel, void* userdata) {
  ::shutdown(static_cast<SshStream::Parts*>(userdata)->pump_fd, SHUT_WR);
}

void OnChannelClose(ssh_session, ssh_channel, void* userdata) {
  static_cast<SshStream::Parts*>(userdata)->channel_closed = true;
}

void OnExitStatus(ssh_session, ssh_channel, int status, void* userdata) {
  auto* parts = static_cast<SshStream::Parts*>(userdata);
  parts->exit.known = true;
  parts->exit.code = static_cast<std::uint32_t>(status);
}

void OnExitSignal(ssh_session, ssh_channel, const char* signal, int, const char*, const char*, void* userdata) {
  auto* parts = static_cast<SshStream::Parts*>(userdata);
  parts->exit.known = true;
  parts->exit.signal = signal != nullptr ? signal : "";
}

int OnLocalReadable(socket_t fd, int, void* userdata) {
  auto* parts = static_cast<SshStream::Parts*>(userdata);
  char buffer[32768];
  const ssize_t n = ::read(fd, buffer, sizeof buffer);
  if (n > 0) {
    if (ssh_channel_write(parts->channel, buffer, static_cast<std::uint32_t>(n)) != n) {
      parts->stop = true;
    }
    return 0;
  }
  if (n < 0 && errno == EINTR) {
    return 0;
  }
  parts->local_open = false;
  ssh_channel_send_eof(parts->channel);
  return 0;
}

void RunPump(SshStream::Parts* parts) {
  ssh_event event = ssh_event_new();
  ssh_event_add_session(event, parts->session.get());
  ssh_event_add_fd(event, parts->pump_fd, POLLIN, OnLocalReadable, parts);
  bool watching_local = true;
  while (!parts->stop && !parts->channel_closed) {
    if (watching_local && !parts->local_open) {
      ssh_event_remove_fd(event, parts->pump_fd);
      watching_local = false;
    }
    if (ssh_event_dopoll(event, 1000) == SSH_ERROR) {
      break;
    }
  }
  if (watching_local) {
    ssh_event_remove_fd(event, parts->pump_fd);
  }
  ssh_event_remove_session(event, parts->session.get());
  ssh_event_free(event);
  ::shutdown(parts->pump_fd, SHUT_RDWR);
  project::remote::StreamExit exit = parts->exit;
  exit.stderr_tail = std::move(parts->stderr_tail);
  parts->finished.set_value(std::move(exit));
}

SshFailure Failure(SshStage stage, std::string message, std::optional<HostKeyRefusal> refusal = std::nullopt) {
  return SshFailure{.stage = stage, .message = std::move(message), .host_key = std::move(refusal)};
}

}

SshStream::SshStream(std::unique_ptr<Parts> parts) : parts_(std::move(parts)) {}

SshStream::~SshStream() {
  parts_->stop = true;
  ::shutdown(parts_->pump_fd, SHUT_RDWR);
  if (parts_->pump.joinable()) {
    parts_->pump.join();
  }
}

int SshStream::TakeFd() { return std::exchange(parts_->kernel_fd, -1); }

project::remote::StreamExit SshStream::WaitForExit(std::chrono::milliseconds wait) {
  if (parts_->exit_future.wait_for(wait) != std::future_status::ready) {
    return project::remote::StreamExit{};
  }
  return parts_->exit_future.get();
}

std::variant<std::unique_ptr<SshStream>, SshFailure> OpenExecStream(const Host& host, const SecretBytes& private_key,
                                                                    std::string_view command) {
  ssh_key raw_key = nullptr;
  if (ssh_pki_import_privkey_base64(private_key.c_str(), nullptr, nullptr, nullptr, &raw_key) != SSH_OK) {
    return Failure(SshStage::Authenticate, "The key could not be read");
  }
  auto parts = std::make_unique<SshStream::Parts>();
  parts->key.reset(raw_key);
  parts->session.reset(ssh_new());
  if (!parts->session) {
    return Failure(SshStage::Connect, "Out of memory");
  }
  ssh_session session = parts->session.get();
  SetEndpoint(session, host.target);
  JumpContext& jump_context = parts->jump_context;
  if (host.jump.has_value()) {
    jump_context = JumpContext{.jump = *host.jump, .key = parts->key.get()};
    const std::string jump = host.jump->user + "@" + host.jump->address + ":" + std::to_string(host.jump->port);
    ssh_options_set(session, SSH_OPTIONS_PROXYJUMP, jump.c_str());
    parts->jump_callbacks.userdata = &jump_context;
    parts->jump_callbacks.before_connection = JumpBeforeConnection;
    parts->jump_callbacks.verify_knownhost = JumpVerify;
    parts->jump_callbacks.authenticate = JumpAuthenticate;
    ssh_options_set(session, SSH_OPTIONS_PROXYJUMP_CB_LIST_APPEND, &parts->jump_callbacks);
  }
  if (ssh_connect(session) != SSH_OK) {
    if (jump_context.refusal.has_value()) {
      return Failure(SshStage::HostKey, "The jump host's key is not the pinned one", jump_context.refusal);
    }
    if (jump_context.auth_refused) {
      return Failure(SshStage::Authenticate, "The jump host refused the key");
    }
    return Failure(SshStage::Connect, ssh_get_error(session));
  }
  if (std::optional<HostKeyRefusal> refusal = RefuseUnlessPinned(session, Hop::Target, host.target.pinned_key)) {
    return Failure(SshStage::HostKey, "The host's key is not the pinned one", std::move(refusal));
  }
  if (ssh_userauth_publickey(session, nullptr, parts->key.get()) != SSH_AUTH_SUCCESS) {
    return Failure(SshStage::Authenticate, "The host refused the key");
  }
  parts->channel = ssh_channel_new(session);
  const std::string command_text(command);
  if (parts->channel == nullptr || ssh_channel_open_session(parts->channel) != SSH_OK ||
      ssh_channel_request_exec(parts->channel, command_text.c_str()) != SSH_OK) {
    return Failure(SshStage::Exec, ssh_get_error(session));
  }
  int pair[2] = {-1, -1};
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
    return Failure(SshStage::Exec, "No socket pair for the stream");
  }
  parts->pump_fd = pair[0];
  parts->kernel_fd = pair[1];
  parts->callbacks.userdata = parts.get();
  parts->callbacks.channel_data_function = OnChannelData;
  parts->callbacks.channel_eof_function = OnChannelEof;
  parts->callbacks.channel_close_function = OnChannelClose;
  parts->callbacks.channel_exit_status_function = OnExitStatus;
  parts->callbacks.channel_exit_signal_function = OnExitSignal;
  ssh_callbacks_init(&parts->callbacks);
  ssh_set_channel_callbacks(parts->channel, &parts->callbacks);
  SshStream::Parts* running = parts.get();
  parts->pump = std::thread(RunPump, running);
  return std::make_unique<SshStream>(std::move(parts));
}

project::remote::StreamOpened OpenLinkStream(const Host& host, const SecretBytes& private_key,
                                             std::string_view command) {
  auto opened = OpenExecStream(host, private_key, command);
  if (SshFailure* failure = std::get_if<SshFailure>(&opened)) {
    return project::remote::StreamRefusal{
        .lasting = failure->stage == SshStage::HostKey || failure->stage == SshStage::Authenticate,
        .message = std::move(failure->message)};
  }
  return std::unique_ptr<project::remote::RemoteStream>(std::move(std::get<std::unique_ptr<SshStream>>(opened)));
}

}
