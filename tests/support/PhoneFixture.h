#pragma once

#include "TestSupport.h"
#include "RemoteStreamLinkTestSupport.h"

#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <pwd.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "mobile/MobileBridge.h"
#include "mobile/SecretBytes.h"
#include "platform/Subprocess.h"
#include "support/StoppedProcess.h"
#include "support/TestPaths.h"
#include "util/JsonValue.h"
#include "util/TextFileIO.h"

namespace microide::tests::phone {

namespace fs = std::filesystem;
using util::JsonValue;

struct Wrapper {
  bool locked = false;
  unsigned char mask = 0x5a;
};

inline int XorTransform(void* context, const unsigned char* input, std::size_t size, unsigned char** output,
                 std::size_t* output_size) {
  const Wrapper& wrapper = *static_cast<Wrapper*>(context);
  if (wrapper.locked) {
    return -1;
  }
  *output = static_cast<unsigned char*>(std::malloc(size == 0 ? 1 : size));
  for (std::size_t i = 0; i < size; ++i) {
    (*output)[i] = input[i] ^ wrapper.mask;
  }
  *output_size = size;
  return 0;
}

inline JsonValue Call(char* text) {
  std::optional<JsonValue> json = util::ParseJson(text != nullptr ? text : "");
  mi_free(text);
  Expect(json.has_value(), "the bridge answers JSON");
  return json.value_or(JsonValue());
}

class Cancel {
 public:
  Cancel() = default;
  ~Cancel() { mi_cancel_free(cancel_); }
  Cancel(const Cancel&) = delete;
  Cancel& operator=(const Cancel&) = delete;

  MiCancel* get() const { return cancel_; }
  void Now() const { mi_cancel(cancel_); }

 private:
  MiCancel* cancel_ = mi_cancel_new();
};

inline std::string Run(const std::vector<std::string>& argv) {
  const platform::SubprocessResult result = platform::RunSubprocess(argv);
  Expect(result.exit_code == 0, argv.front() + " ran: " + result.stderr_text);
  return result.stdout_text;
}

inline fs::path SshdBinary() {
  if (const char* configured = std::getenv("MICROIDE_TEST_SSHD"); configured != nullptr && *configured != '\0') {
    return configured;
  }
  const char* home = std::getenv("HOME");
  const fs::path unpacked = fs::path(home != nullptr ? home : "") / ".cache/microide-qa/sshd/root/usr/sbin/sshd";
  Expect(fs::exists(unpacked), "an sshd to test against: tools/qa/local-sshd.sh unpack, or set MICROIDE_TEST_SSHD");
  return unpacked;
}

inline std::uint16_t FreeLoopbackPort() {
  const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof address;
  Expect(::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0 &&
             ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) == 0,
         "a free loopback port");
  ::close(fd);
  return ntohs(address.sin_port);
}

class Sshd {
 public:
  Sshd(const fs::path& dir, const std::string& extra_config, std::vector<std::string> key_types = {"ed25519"})
      : dir_(dir), home_(dir / "home"), key_types_(std::move(key_types)) {
    fs::create_directories(home_);
    fs::permissions(dir_.parent_path(), fs::perms::owner_all, fs::perm_options::replace);
    fs::permissions(dir_, fs::perms::owner_all, fs::perm_options::replace);
    fs::permissions(home_, fs::perms::owner_all, fs::perm_options::replace);
    for (const std::string& type : key_types_) {
      const fs::path key = dir_ / ("host_" + type);
      Run({"ssh-keygen", "-q", "-t", type, "-N", "", "-f", key.string()});
      const std::string listed = Run({"ssh-keygen", "-lf", key.string() + ".pub"});
      const std::string public_key = util::ReadTextFile(key.string() + ".pub").value_or("");
      pins_.push_back(public_key.substr(0, public_key.find(' ')) + " " +
                      listed.substr(listed.find(' ') + 1, listed.find(' ', listed.find(' ') + 1) - listed.find(' ') - 1));
    }
    WriteFile(dir_ / "authorized_keys", "");
    for (int attempt = 0; attempt < kStartAttempts && pid_ < 0; ++attempt) {
      Start(extra_config);
    }
    Expect(pid_ > 0, [&] { return "the private sshd listens: " + util::ReadTextFile(dir_ / "sshd.log").value_or(""); });
  }
  ~Sshd() {
    ::kill(-pid_, SIGTERM);
    ::waitpid(pid_, nullptr, 0);
    (void)WaitUntil([this] { return ::kill(-pid_, 0) != 0 && errno == ESRCH; }, std::chrono::seconds(10));
  }
  Sshd(const Sshd&) = delete;
  Sshd& operator=(const Sshd&) = delete;

  std::uint16_t port() const { return port_; }
  const std::string& pin(std::size_t key = 0) const { return pins_.at(key); }
  const fs::path& home() const { return home_; }
  void Authorize(const std::string& block) const { WriteFile(dir_ / "authorized_keys", block); }
  fs::path InstalledServer() const { return home_ / ".local/share/microide/server/microide-server"; }
  std::size_t AcceptedLogins() const {
    const std::string log = util::ReadTextFile(dir_ / "sshd.log").value_or("");
    std::size_t count = 0;
    for (std::size_t at = log.find("Accepted publickey"); at != std::string::npos;
         at = log.find("Accepted publickey", at + 1)) {
      ++count;
    }
    return count;
  }
  [[nodiscard]] std::unique_ptr<StoppedProcess> Pause() const { return std::make_unique<StoppedProcess>(pid_); }
  void DropConnections() const {
    std::vector<std::pair<pid_t, pid_t>> parents;
    for (const fs::directory_entry& entry : fs::directory_iterator("/proc")) {
      const std::string name = entry.path().filename().string();
      if (name.find_first_not_of("0123456789") != std::string::npos) {
        continue;
      }
      std::ifstream stat(entry.path() / "stat");
      std::string line;
      std::getline(stat, line);
      const std::size_t after_name = line.rfind(')');
      int parent = 0;
      if (after_name != std::string::npos && std::sscanf(line.c_str() + after_name + 1, " %*c %d", &parent) == 1 &&
          line.find("(sshd") != std::string::npos) {
        parents.emplace_back(static_cast<pid_t>(std::atoi(name.c_str())), static_cast<pid_t>(parent));
      }
    }
    std::vector<pid_t> under = {pid_};
    for (std::size_t at = 0; at < under.size(); ++at) {
      for (const auto& [child, parent] : parents) {
        if (parent == under[at]) {
          under.push_back(child);
        }
      }
    }
    for (std::size_t at = 1; at < under.size(); ++at) {
      ::kill(under[at], SIGKILL);
    }
  }


 private:
  static constexpr int kStartAttempts = 3;

  void Start(const std::string& extra_config) {
    port_ = FreeLoopbackPort();
    const passwd* user = ::getpwuid(::getuid());
    std::string host_keys;
    for (const std::string& type : key_types_) {
      host_keys += "HostKey " + (dir_ / ("host_" + type)).string() + "\n";
    }
    WriteFile(dir_ / "sshd_config", "ListenAddress 127.0.0.1\nPort " + std::to_string(port_) + "\n" + host_keys +
                                       "AuthorizedKeysFile " +
                                       (dir_ / "authorized_keys").string() + "\nAllowUsers " + user->pw_name +
                                       "\nPasswordAuthentication no\nKbdInteractiveAuthentication no\n"
                                       "PubkeyAuthentication yes\nStrictModes no\nUsePAM no\nPidFile " +
                                       (dir_ / "sshd.pid").string() + "\nSetEnv HOME=" + home_.string() + "\n" +
                                       extra_config);
    const std::string sshd = SshdBinary().string();
    const std::string config = (dir_ / "sshd_config").string();
    const std::string log = (dir_ / "sshd.log").string();
    const pid_t child = ::fork();
    if (child == 0) {
      ::setpgid(0, 0);
      ::execl(sshd.c_str(), sshd.c_str(), "-D", "-f", config.c_str(), "-E", log.c_str(), static_cast<char*>(nullptr));
      ::_exit(127);
    }
    bool exited = false;
    const bool started = WaitUntil(
        [&] {
          exited = ::waitpid(child, nullptr, WNOHANG) == child;
          return exited || fs::exists(dir_ / "sshd.pid");
        },
        std::chrono::seconds(10));
    if (started && !exited) {
      pid_ = child;
      return;
    }
    if (!exited) {
      ::kill(-child, SIGTERM);
      ::waitpid(child, nullptr, 0);
    }
  }

  fs::path dir_;
  fs::path home_;
  std::uint16_t port_ = 0;
  std::vector<std::string> key_types_;
  std::vector<std::string> pins_;
  pid_t pid_ = -1;
};

class Fixture {
 public:
  explicit Fixture(std::vector<std::string> target_key_types = {"ed25519"})
      : target_(temp_.path() / "t", "AllowTcpForwarding no\n", std::move(target_key_types)),
        jump_(temp_.path() / "j", "") {
    for (const char* kind : {"terminal", "background"}) {
      const JsonValue made =
          Call(mi_keys_create(keys().c_str(), kind, (std::string("microide.") + kind).c_str(), XorTransform, &wrapper_));
      Expect(made["ok"].AsBool(), std::string("the ") + kind + " key is made: " + made["error"].AsString());
    }
    const JsonValue block = Call(mi_authorized_keys(keys().c_str(), "test phone"));
    Expect(block["ok"].AsBool(), "the authorized_keys block is made");
    target_.Authorize(block["block"].AsString());
    MakeOwnerOnlyDirectories(target_.home(),
                             target_.InstalledServer().parent_path().lexically_relative(target_.home()));
    fs::create_symlink(ServerBinary(), target_.InstalledServer());
  }
  ~Fixture() {
    platform::SubprocessOptions options;
    options.environment_overrides = {{"HOME", target_.home().string()},
                                     {"MICROIDE_SERVER_SOCKET_DIR", std::nullopt},
                                     {"MICROIDE_TERMINAL_HANDLE", std::nullopt}};
    (void)platform::RunSubprocess({ServerBinary(), "stop"}, options);
  }

  std::string keys() const { return (temp_.path() / "keys").string(); }
  std::string hosts() const { return (temp_.path() / "hosts").string(); }
  Wrapper& wrapper() { return wrapper_; }
  const Sshd& target() const { return target_; }
  const Sshd& jump() const { return jump_; }

  std::string AddHost(bool through_jump, std::uint16_t port = 0, std::uint16_t jump_port = 0) {
    const passwd* user = ::getpwuid(::getuid());
    util::JsonObject host{{"name", "test host"},
                          {"address", "127.0.0.1"},
                          {"port", static_cast<std::int64_t>(port != 0 ? port : target_.port())},
                          {"user", user->pw_name},
                          {"commands", util::JsonArray{}}};
    if (through_jump) {
      host["jump"] = util::JsonObject{
          {"address", "127.0.0.1"},
          {"port", static_cast<std::int64_t>(jump_port != 0 ? jump_port : jump_.port())},
          {"user", user->pw_name}};
    }
    const JsonValue added = Call(mi_hosts_put(hosts().c_str(), util::SerializeJson(host).c_str()));
    Expect(added["ok"].AsBool(), "the host is added: " + added["error"].AsString());
    const std::string id = added["id"].AsString();
    if (through_jump) {
      const JsonValue block = Call(mi_jump_authorized_keys(hosts().c_str(), keys().c_str(), id.c_str(), "test phone"));
      Expect(block["ok"].AsBool(), "the jump host's block is made: " + block["error"].AsString());
      jump_.Authorize(block["block"].AsString());
    }
    return id;
  }

  JsonValue Pin(const std::string& id, const char* hop, const std::string& fingerprint) {
    return Call(mi_hosts_pin(hosts().c_str(), id.c_str(), hop, fingerprint.c_str()));
  }

  JsonValue Check(const std::string& id, const char* kind = "terminal", const Cancel& cancel = Cancel()) {
    return Call(mi_key_check(hosts().c_str(), keys().c_str(), id.c_str(), kind, XorTransform, &wrapper_, cancel.get()));
  }

  mobile::SecretBytes UnwrappedKey(const char* kind) {
    std::string saved = util::ReadTextFile(fs::path(keys()) / (std::string(kind) + ".key")).value_or("");
    std::string wrapped = saved.substr(saved.find('\n') + 1);
    mobile::WipeBytes(saved.data(), saved.size());
    for (char& c : wrapped) {
      c = static_cast<char>(static_cast<unsigned char>(c) ^ wrapper_.mask);
    }
    mobile::SecretBytes key(wrapped);
    mobile::WipeBytes(wrapped.data(), wrapped.size());
    return key;
  }

 private:
  TemporaryDirectory temp_;
  Sshd target_;
  Sshd jump_;
  Wrapper wrapper_;
};

}
