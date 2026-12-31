#pragma once

#include <chrono>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "platform/ProcessLauncher.h"
#include "project/remote/LinkHeartbeat.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteConnection.h"
#include "project/remote/ReconnectPace.h"
#include "project/remote/RemoteServerClient.h"

namespace microide::project::remote {


struct RemoteHostTarget {
  std::string user;
  std::string host;
  int port = 0;

  std::string Display() const;
};
std::optional<RemoteHostTarget> ParseRemoteHostTarget(std::string_view text, std::string* error);

std::vector<std::string> SshConfigHosts(const std::filesystem::path& config_file,
                                        const std::filesystem::path& ssh_directory);

class HostPortForwards {
 public:
  struct PortForward {
    std::uint16_t host_port = 0;
    std::uint16_t local_port = 0;
    friend bool operator==(const PortForward&, const PortForward&) = default;
  };

  std::vector<PortForward> list() const;
  bool empty() const;
  std::optional<PortForward> Find(std::uint16_t host_port) const;
  void Add(PortForward forward);
  std::optional<PortForward> Remove(std::uint16_t host_port);
  void Hold(const void* session);
  bool Release(const void* session);

 private:
  mutable std::mutex mutex_;
  std::vector<PortForward> forwards_;
  std::vector<const void*> holders_;
};

class RemoteHostSession {
 public:
  enum class State : std::uint8_t {
    Disconnected,
    Connecting,
    NeedsAuth,
    StartingServer,
    Installing,
    Ready,
    Reconnecting,
    Offline,
  };
  static std::string_view StateName(State state);

  struct Config {
    RemoteHostTarget target;
    std::vector<std::string> ssh = {"ssh"};
    std::shared_ptr<const platform::ProcessLauncher> launcher = platform::SharedLocalProcessLauncher();
    std::filesystem::path control_dir;
    std::string server_command;
    std::string server_socket_dir;
    std::int64_t backfill_inflight_bytes = 0;
    std::int64_t max_manifest_files = 0;
    bool install = true;
    bool retry_failed_connect = false;
    std::function<std::filesystem::path(std::string_view arch)> server_binary;
    std::string release;
    std::string workspace_root;
    std::string named_root;
    std::chrono::milliseconds min_backoff{1000};
    std::chrono::milliseconds max_backoff{30000};
    std::chrono::milliseconds auth_poll{500};
    std::chrono::milliseconds auth_timeout{5 * 60 * 1000};
    std::chrono::milliseconds master_probe_timeout{15000};
    std::chrono::milliseconds master_check_timeout{10000};
    std::chrono::milliseconds master_start_timeout{30000};
    LinkHeartbeat::Config heartbeat;
    ClientTeardownLimits teardown;
    std::shared_ptr<HostPortForwards> forwards;
  };

  struct Status {
    State state = State::Disconnected;
    std::string message;
    std::string error;
    bool install_failed = false;
    std::optional<NamedRoot> named_root;
  };
  using Listener = std::function<void(const Status&)>;

  RemoteHostSession(Config config, Listener listener);
  ~RemoteHostSession();
  RemoteHostSession(const RemoteHostSession&) = delete;
  RemoteHostSession& operator=(const RemoteHostSession&) = delete;

  void Connect();
  void Disconnect(std::string reason = {});
  void EndBy(std::chrono::steady_clock::time_point give_up_at);
  std::optional<std::chrono::steady_clock::time_point> ends_by() const { return give_up_at_; }
  Status status() const;
  const Config& config() const { return config_; }
  const std::shared_ptr<RemoteConnection>& connection() const { return connection_; }

  std::filesystem::path control_path() const;
  std::vector<std::string> InteractiveMasterArgv() const;
  std::string SshCommandText() const;
  std::string InstallCommandText() const;
  std::string LingerCommandText() const;
  bool StopServer(std::string* error);
  bool update_installed() const { return update_installed_.load(); }

  using PortForward = HostPortForwards::PortForward;
  std::optional<PortForward> ForwardPort(std::uint16_t host_port, std::string* error);
  bool CancelForward(std::uint16_t host_port, std::string* error);
  std::vector<PortForward> forwards() const;

 private:
  enum class Wake : std::uint8_t { None, Connect, Disconnect, LinkDied, Stop };

  void Run();
  bool Attempt(bool reconnecting);
  bool BringUp(bool reconnecting);
  bool AttemptServesConnect() const;
  enum class MasterCheck : std::uint8_t { Answered, Absent, Hung };
  MasterCheck CheckMaster();
  bool MasterAlive() { return CheckMaster() == MasterCheck::Answered; }
  bool EndHungMaster();
  bool MasterResponds();
  void CloseMaster();
  bool EnsureMaster(bool reconnecting);
  bool BringUpMaster(bool reconnecting);
  std::shared_ptr<RemoteServerClient> StartServer(bool* not_installed, bool* incompatible,
                                                  std::string* error);
  bool Install(std::string* error);
  std::string HostArchitecture();
  void Report(State state, std::string message, std::string error = {}, bool install_failed = false);
  bool WaitFor(std::chrono::milliseconds delay);

  std::vector<std::string> SshArgv(bool batch) const;
  std::vector<std::string> MasterArgv(bool batch) const;
  std::vector<std::string> RemoteArgv(std::string command) const;
  std::string AttachCommand() const;
  bool ForwardControl(std::string_view verb, const PortForward& forward, std::string* error);
  void ReapplyForwards();
  std::string ServerCommand(std::string_view verb) const;
  std::string InstallCommand(std::optional<std::uintmax_t> binary_bytes) const;

  struct LinkSignal {
    std::mutex mutex;
    RemoteHostSession* session = nullptr;
  };
  void LinkDied(std::string_view reason);
  bool LinkAlive() const;
  void ReconnectUntilReady();
  void RetryUntilReady(std::chrono::milliseconds delay);

  bool retry_interrupted_ = false;
  Config config_;
  ReconnectPace pace_{config_.min_backoff, config_.max_backoff};
  Listener listener_;
  std::atomic_bool update_installed_{false};
  std::string host_architecture_;
  std::shared_ptr<LinkSignal> link_signal_ = std::make_shared<LinkSignal>();
  std::shared_ptr<RemoteConnection> connection_ = std::make_shared<RemoteConnection>();

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  Wake pending_ = Wake::None;
  bool attempting_ = false;
  std::string disconnect_reason_;
  std::optional<std::chrono::steady_clock::time_point> give_up_at_;
  std::string link_loss_reason_;
  Status status_;
  std::optional<NamedRoot> named_root_;
  std::thread thread_;
};

}
