#include "TestSupport.h"
#include "RemoteStreamLinkTestSupport.h"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <functional>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <variant>
#include <utility>
#include <vector>

#include "mobile/AuthorizedKeys.h"
#include "mobile/HostLookup.h"
#include "mobile/HostsRecord.h"
#include "mobile/HostsStore.h"
#include "mobile/LinkTerminalHost.h"
#include "mobile/MobileBridge.h"
#include "mobile/SocketDial.h"
#include "mobile/MobileLink.h"
#include "mobile/SecretBytes.h"
#include "mobile/SshLink.h"
#include "project/remote/RemoteStreamLink.h"
#include "platform/Subprocess.h"
#include "platform/UnixSocket.h"
#include "project/remote/RemotePathMap.h"
#include "project/remote/RemoteProcessLauncher.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerPaths.h"
#include "terminal/TerminalHostMode.h"
#include "terminal/TerminalSession.h"
#include "util/CrashPoint.h"
#include "util/JsonValue.h"
#include "util/PosixFd.h"
#include "util/TextFileIO.h"
#include "support/PhoneFixture.h"
#include "support/PhoneScreenModel.h"
#include "support/TerminalScreenText.h"

namespace microide::tests {

namespace {

using namespace phone;

void TestANewHostIsRefusedWithItsFingerprintShown() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  const JsonValue check = fixture.Check(id);
  Expect(check["outcome"].AsString() == "host-key-refused", "an unpinned host is refused: " + check["message"].AsString());
  Expect(check["host_key"]["hop"].AsString() == "target" && check["host_key"]["pinned"].AsString().empty() &&
             check["host_key"]["offered"].AsString() == fixture.target().pin(),
         "with the key's type and the fingerprint ssh-keygen shows for it: " + check["host_key"]["offered"].AsString());
  Expect(check["host_key"]["offered_file"].AsString() == "/etc/ssh/ssh_host_ed25519_key.pub",
         "and the file that holds that type of key on the host: " + check["host_key"]["offered_file"].AsString());
}

void TestAHostPinnedOnItsSecondKeyTypeIsOfferedThatTypeFirst() {
  Fixture fixture({"ed25519", "ecdsa"});
  const std::string id = fixture.AddHost(false);
  const JsonValue first = fixture.Check(id);
  Expect(first["host_key"]["offered"].AsString() == fixture.target().pin(0),
         "unpinned, the host's default key type is offered: " + first["host_key"]["offered"].AsString());
  Expect(fixture.Pin(id, "target", fixture.target().pin(1))["ok"].AsBool(), "the user pins the host's other key");
  const JsonValue check = fixture.Check(id);
  Expect(check["ready"].AsBool(),
         "the link asks for the pinned type first, so a host with more than one key type is not reported as "
         "changed: " + check["message"].AsString() + " " + util::SerializeJson(check["host_key"]));
}

void TestAPinnedHostAnswersHelloWithTheTerminalKey() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the user accepts the key");
  const JsonValue check = fixture.Check(id);
  Expect(check["ready"].AsBool(), "the terminal key reaches the server: " + check["message"].AsString() + " " +
                                      check["exit"]["stderr"].AsString());
  Expect(check["protocol"].AsInt() > 0 && check["release"].AsString() == MICROIDE_VERSION,
         "and the hello names the protocol and the release");
  Expect(check.HasKey("host_key") && check["host_key"].IsNull(), "and says outright that no host key was refused");
  Expect(check["exit"]["known"].AsBool() && check["exit"]["code"].AsInt(-1) == 0,
         "and the attach exits cleanly once the check closes it");
}

void TestAChangedHostKeyIsRefusedWithBothFingerprints() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  const std::string old_key = "ssh-ed25519 SHA256:aOfqPT+mHMrfDcG/ifwVW4NY3L6hOeUICZ8Y7LRpxms";
  Expect(fixture.Pin(id, "target", old_key)["ok"].AsBool(), "a key is pinned");
  const JsonValue check = fixture.Check(id);
  Expect(check["outcome"].AsString() == "host-key-refused" && check["host_key"]["pinned"].AsString() == old_key &&
             check["host_key"]["offered"].AsString() == fixture.target().pin(),
         "a host whose key changed is refused, naming the pinned key and the offered one");
  Expect(!fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(),
         "and the new key cannot be pinned over the old one");
  const std::string log = util::ReadTextFile(fixture.target().home().parent_path() / "sshd.log").value_or("");
  Expect(log.find("Accepted publickey") == std::string::npos, "nothing was authenticated to the changed host:\n" + log);
}

void TestAHostBehindAJumpHostAnswersHello() {
  Fixture fixture;
  const std::string id = fixture.AddHost(true);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  const JsonValue unpinned_jump = fixture.Check(id);
  Expect(unpinned_jump["outcome"].AsString() == "host-key-refused" &&
             unpinned_jump["host_key"]["hop"].AsString() == "jump" &&
             unpinned_jump["host_key"]["offered"].AsString() == fixture.jump().pin(),
         "an unpinned jump host is refused first, with its own fingerprint");
  Expect(fixture.Pin(id, "jump", fixture.jump().pin())["ok"].AsBool(), "the jump host's key is pinned");
  const JsonValue check = fixture.Check(id);
  Expect(check["ready"].AsBool(), "the host behind the jump host answers hello: " + check["message"].AsString());
  const std::string jump_log = util::ReadTextFile(fixture.jump().home().parent_path() / "sshd.log").value_or("");
  Expect(jump_log.find("Accepted publickey") != std::string::npos, "the link went through the jump host");
}

std::string OutputOf(const mobile::Host& host, const mobile::SecretBytes& key, std::string_view command) {
  auto opened = mobile::OpenExecStream(host, key, command, mobile::kOpenBudget,
                                       std::make_shared<project::remote::StreamCancel>());
  Expect(std::holds_alternative<std::unique_ptr<mobile::SshStream>>(opened), "the key logs in");
  if (!std::holds_alternative<std::unique_ptr<mobile::SshStream>>(opened)) {
    return {};
  }
  auto& stream = std::get<std::unique_ptr<mobile::SshStream>>(opened);
  const int fd = stream->TakeFd();
  ::shutdown(fd, SHUT_WR);
  std::string output;
  char buffer[4096];
  for (ssize_t n; (n = ::read(fd, buffer, sizeof buffer)) > 0;) {
    output.append(buffer, static_cast<std::size_t>(n));
  }
  ::close(fd);
  (void)stream->WaitForExit(std::chrono::seconds(10));
  return output;
}

struct LoopbackListener {
  util::UniqueFd fd{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
  sockaddr_in address{};
  std::uint16_t port = 0;

  explicit LoopbackListener(int backlog) {
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof address;
    Expect(::bind(fd.Get(), reinterpret_cast<sockaddr*>(&address), sizeof address) == 0 &&
               ::listen(fd.Get(), backlog) == 0 &&
               ::getsockname(fd.Get(), reinterpret_cast<sockaddr*>(&address), &length) == 0,
           "a loopback listener");
    port = ntohs(address.sin_port);
  }
};

class ListenerThread {
 public:
  std::uint16_t port() const { return listener_.port; }

 protected:
  ListenerThread() {
    int wake[2] = {-1, -1};
    Expect(::pipe2(wake, O_CLOEXEC) == 0, "a pipe that ends the listener's thread");
    wake_read_ = util::UniqueFd(wake[0]);
    wake_write_ = util::UniqueFd(wake[1]);
  }
  ~ListenerThread() = default;
  ListenerThread(const ListenerThread&) = delete;
  ListenerThread& operator=(const ListenerThread&) = delete;

  void Start(std::function<void()> run) { thread_ = std::thread(std::move(run)); }
  void Stop() {
    (void)::write(wake_write_.Get(), "x", 1);
    thread_.join();
  }
  bool Waits(int fd, std::chrono::milliseconds within) const {
    pollfd watched[2] = {{.fd = fd, .events = POLLIN, .revents = 0},
                         {.fd = wake_read_.Get(), .events = POLLIN, .revents = 0}};
    return ::poll(watched, 2, static_cast<int>(within.count())) > 0 && watched[1].revents == 0;
  }
  util::UniqueFd Accepted() const {
    return Waits(listener_.fd.Get(), std::chrono::milliseconds(-1))
               ? util::UniqueFd(::accept4(listener_.fd.Get(), nullptr, nullptr, SOCK_CLOEXEC))
               : util::UniqueFd();
  }

  LoopbackListener listener_{1};
  util::UniqueFd wake_read_;
  util::UniqueFd wake_write_;

 private:
  std::thread thread_;
};

class LatencyProxy : public ListenerThread {
 public:
  LatencyProxy(std::uint16_t target, std::chrono::milliseconds delay) : delay_(delay) {
    Start([this, target] { Run(target); });
  }
  ~LatencyProxy() { Stop(); }

  void DeliverTogether(std::size_t bytes) const { together_ = bytes; }

 private:
  void Run(std::uint16_t target) {
    const util::UniqueFd client = Accepted();
    const util::UniqueFd server(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(target);
    if (!client.IsValid() ||
        ::connect(server.Get(), reinterpret_cast<sockaddr*>(&address), sizeof address) != 0) {
      return;
    }
    char buffer[65536];
    std::string to_client;
    for (;;) {
      pollfd watched[3] = {{.fd = client.Get(), .events = POLLIN, .revents = 0},
                           {.fd = server.Get(), .events = POLLIN, .revents = 0},
                           {.fd = wake_read_.Get(), .events = POLLIN, .revents = 0}};
      if (::poll(watched, 3, -1) <= 0 || watched[2].revents != 0) {
        return;
      }
      for (const auto& [from, to, slow] : {std::tuple{&watched[0], server.Get(), false},
                                           std::tuple{&watched[1], client.Get(), true}}) {
        if (from->revents == 0) {
          continue;
        }
        const ssize_t n = ::read(from->fd, buffer, sizeof buffer);
        if (n <= 0) {
          return;
        }
        std::string passing(buffer, static_cast<std::size_t>(n));
        if (slow) {
          to_client += passing;
          if (to_client.size() < together_.load()) {
            continue;
          }
          together_ = 0;
          passing = std::exchange(to_client, {});
        }
        if ((slow && Waits(wake_read_.Get(), delay_)) || !SendAll(to, passing)) {
          return;
        }
      }
    }
  }

  std::chrono::milliseconds delay_;
  mutable std::atomic<std::size_t> together_{0};
};

class TargetThatOnlyGreets : public ListenerThread {
 public:
  explicit TargetThatOnlyGreets(std::string greeting) {
    Start([this, greeting = std::move(greeting)] { Run(greeting); });
  }
  ~TargetThatOnlyGreets() { Stop(); }

  std::string heard() const {
    const std::lock_guard lock(mutex_);
    return heard_;
  }

 private:
  void Run(const std::string& greeting) {
    const util::UniqueFd client = Accepted();
    if (!client.IsValid() || !SendAll(client.Get(), greeting)) {
      return;
    }
    char buffer[4096];
    while (Waits(client.Get(), std::chrono::milliseconds(-1))) {
      const ssize_t n = ::read(client.Get(), buffer, sizeof buffer);
      if (n <= 0) {
        return;
      }
      const std::lock_guard lock(mutex_);
      heard_.append(buffer, static_cast<std::size_t>(n));
    }
  }

  mutable std::mutex mutex_;
  std::string heard_;
};

struct DeliveredTogether {
  const LatencyProxy* proxy = nullptr;
  std::string_view from_site;
  std::size_t bytes = 0;
};

DeliveredTogether g_delivered_together;

int HoldWhatTheServerSendsNext(const char* site, std::string_view) {
  if (g_delivered_together.from_site == site) {
    g_delivered_together.proxy->DeliverTogether(g_delivered_together.bytes);
  }
  return 0;
}

class RepliesArriveTogether {
 public:
  RepliesArriveTogether(const LatencyProxy& proxy, std::string_view from_site, std::size_t bytes) {
    g_delivered_together = {.proxy = &proxy, .from_site = from_site, .bytes = bytes};
    util::SetCrashPointHook(&HoldWhatTheServerSendsNext);
  }
  ~RepliesArriveTogether() {
    util::SetCrashPointHook(nullptr);
    g_delivered_together = {};
  }
  RepliesArriveTogether(const RepliesArriveTogether&) = delete;
  RepliesArriveTogether& operator=(const RepliesArriveTogether&) = delete;
};

platform::SubprocessResult SshToJump(const Fixture& fixture, const fs::path& key_file,
                                     const std::vector<std::string>& arguments, std::string input = {}) {
  const passwd* user = ::getpwuid(::getuid());
  std::vector<std::string> argv = {"ssh", "-F", "/dev/null", "-o", "BatchMode=yes", "-o", "IdentitiesOnly=yes",
                                   "-o", "IdentityAgent=none", "-o", "StrictHostKeyChecking=no", "-o",
                                   "UserKnownHostsFile=/dev/null", "-o", "LogLevel=ERROR", "-i", key_file.string(),
                                   "-p", std::to_string(fixture.jump().port()),
                                   std::string(user->pw_name) + "@127.0.0.1"};
  argv.insert(argv.end(), arguments.begin(), arguments.end());
  platform::SubprocessOptions options;
  options.stdin_text = std::move(input);
  options.timeout_ms = 15000;
  options.environment_overrides = {{"HOME", key_file.parent_path().string()}, {"SSH_AUTH_SOCK", std::nullopt}};
  return platform::RunSubprocess(argv, options);
}

void TestTheJumpHostOnlyForwardsToItsHost() {
  Fixture fixture;
  const std::string id = fixture.AddHost(true);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool() &&
             fixture.Pin(id, "jump", fixture.jump().pin())["ok"].AsBool(),
         "both hops are pinned");
  const JsonValue terminal = fixture.Check(id, "terminal");
  Expect(terminal["ready"].AsBool(), "the terminal key reaches the host through the jump: " + terminal["message"].AsString());
  const JsonValue background = fixture.Check(id, "background");
  Expect(background["ready"].AsBool(),
         "the background key reaches the host's server through the jump: " + background["outcome"].AsString());

  TemporaryDirectory home;
  fs::permissions(home.path(), fs::perms::owner_all, fs::perm_options::replace);
  const std::string target = "127.0.0.1:" + std::to_string(fixture.target().port());
  for (const char* kind : {"terminal", "background"}) {
    const fs::path key_file = home.path() / kind;
    WriteFile(key_file, std::string(fixture.UnwrappedKey(kind).view()));
    fs::permissions(key_file, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace);
    const std::string name(kind);
    Expect(SshToJump(fixture, key_file, {"-W", target}).stdout_text.starts_with("SSH-2.0-"),
           "the " + name + " key may forward to the host: its sshd answers through the jump");
    const platform::SubprocessResult command = SshToJump(fixture, key_file, {"echo", "reached"});
    Expect(command.stdout_text.find("reached") == std::string::npos && command.exit_code != 0,
           "the " + name + " key runs no command on the jump: " + command.stdout_text);
    const platform::SubprocessResult shell = SshToJump(fixture, key_file, {"-tt"}, "echo reached\nexit\n");
    Expect(shell.stdout_text.find("reached") == std::string::npos,
           "the " + name + " key opens no shell on the jump: " + shell.stdout_text);
    const fs::path jump_log = fixture.jump().home().parent_path() / "sshd.log";
    for (const auto& [host, port] : {std::pair<std::string, std::uint16_t>{"127.0.0.1", fixture.jump().port()},
                                     std::pair<std::string, std::uint16_t>{"localhost", fixture.target().port()}}) {
      const std::string elsewhere = host + ":" + std::to_string(port);
      const platform::SubprocessResult forward = SshToJump(fixture, key_file, {"-W", elsewhere});
      const std::string denial =
          "to connect to host " + host + " port " + std::to_string(port) + ", but the request was denied";
      Expect(forward.exit_code != 0 && forward.stdout_text.find("SSH-2.0-") == std::string::npos &&
                 util::ReadTextFile(jump_log).value_or("").find(denial) != std::string::npos,
             "the " + name + " key may not forward to " + elsewhere + ": the jump's sshd denies it");
    }
  }
}

void TestTheBackgroundKeyRunsOnlyTheForcedCommand() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  std::string error;
  const std::optional<mobile::HostsList> list = mobile::LoadHosts(fixture.hosts(), &error);
  const mobile::Host& host = list->hosts.front();
  Expect(OutputOf(host, fixture.UnwrappedKey("terminal"), "echo unrestricted") == "unrestricted\n",
         "the terminal key runs the command the phone asks for");
  Expect(OutputOf(host, fixture.UnwrappedKey("background"), "echo unrestricted").find("unrestricted") ==
             std::string::npos,
         "the background key does not: the host runs its forced command instead");
  const JsonValue check = fixture.Check(id, "background");
  Expect(check["ready"].AsBool(),
         "a background key check reaches the server through the forced attach: " + check["outcome"].AsString() + " " +
             check["exit"]["stderr"].AsString());
}

void TestAKeyCheckReportsTheScopeTheHostEnforces() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  const JsonValue keys = Call(mi_keys_list(fixture.keys().c_str()));
  fixture.target().Authorize(mobile::AuthorizedKeysBlock(keys["background"]["public_key"].AsString(),
                                                         keys["terminal"]["public_key"].AsString(), "swapped"));
  const JsonValue background = fixture.Check(id, "background");
  Expect(background["outcome"].AsString() == "wrong-scope" && !background["ready"].AsBool() &&
             background["message"].AsString().find("does not limit the background key") != std::string::npos,
         "a background key whose line lacks the limit is not ready: " + background["outcome"].AsString() + " " +
             background["message"].AsString());
  const JsonValue terminal = fixture.Check(id, "terminal");
  Expect(terminal["outcome"].AsString() == "wrong-scope" && !terminal["ready"].AsBool() &&
             terminal["message"].AsString().find("limits the terminal key to notes") != std::string::npos,
         "nor is a terminal key that carries the background key's line: " + terminal["outcome"].AsString() + " " +
             terminal["message"].AsString());
}

void TestANewUnlockWindowRewrapsTheSameKey() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  const std::string private_key(fixture.UnwrappedKey("terminal").view());
  Wrapper next{.locked = true, .mask = 0x33};
  const std::string keys = fixture.keys();
  const std::string saved = util::ReadTextFile(fs::path(keys) / "terminal.key").value_or("");
  Expect(!Call(mi_keys_rewrap(keys.c_str(), "terminal", XorTransform, &fixture.wrapper(), "microide.terminal.60",
                           XorTransform, &next))["ok"]
              .AsBool() &&
             util::ReadTextFile(fs::path(keys) / "terminal.key").value_or("") == saved,
         "a keystore that refuses the new wrap leaves the key as it was");
  next.locked = false;
  const JsonValue rewrapped =
      Call(mi_keys_rewrap(keys.c_str(), "terminal", XorTransform, &fixture.wrapper(), "microide.terminal.60",
                          XorTransform, &next));
  Expect(rewrapped["ok"].AsBool(), "the key is wrapped again: " + rewrapped["error"].AsString());
  const JsonValue listed = Call(mi_keys_list(keys.c_str()));
  Expect(listed["terminal"]["keystore_key"].AsString() == "microide.terminal.60" &&
             listed["background"]["keystore_key"].AsString() == "microide.background",
         "the key file names the keystore key that now wraps it, in the same write");
  fixture.wrapper().mask = next.mask;
  Expect(std::string(fixture.UnwrappedKey("terminal").view()) == private_key,
         "under the new keystore key it is the same private key");
  Expect(fixture.Check(id)["ready"].AsBool(), "and it still reaches the server");
}

void TestAForgottenKeyIsNotMadeUntilItIsMadeAgain() {
  Fixture fixture;
  const std::string keys = fixture.keys();
  const std::string before = Call(mi_keys_list(keys.c_str()))["terminal"]["public_key"].AsString();
  const JsonValue forgotten = Call(mi_keys_forget(keys.c_str(), "terminal"));
  Expect(forgotten["ok"].AsBool(), "the key is forgotten: " + forgotten["error"].AsString());
  const JsonValue listed = Call(mi_keys_list(keys.c_str()));
  Expect(listed["terminal"].IsNull() && !listed["background"].IsNull(), "it alone counts as not made");
  Expect(!Call(mi_authorized_keys(keys.c_str(), "test phone"))["ok"].AsBool(),
         "and no host is told to let its public half in");
  Expect(Call(mi_keys_forget(keys.c_str(), "terminal"))["ok"].AsBool(), "a key that is not there is forgotten already");
  Expect(!Call(mi_keys_forget(keys.c_str(), "../terminal"))["ok"].AsBool(), "only the two kinds are keys");
  Expect(Call(mi_keys_create(keys.c_str(), "terminal", "microide.terminal", XorTransform, &fixture.wrapper()))["ok"].AsBool(),
         "it is made again");
  const std::string after = Call(mi_keys_list(keys.c_str()))["terminal"]["public_key"].AsString();
  Expect(!after.empty() && after != before, "as a new key");
}

void TestAKeyTheHostDoesNotKnowIsRefused() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  fixture.target().Authorize("");
  const JsonValue check = fixture.Check(id);
  Expect(check["outcome"].AsString() == "key-refused", "a key the host does not list is refused: " +
                                                          check["outcome"].AsString());
  const std::string unreachable = fixture.AddHost(false, FreeLoopbackPort());
  Expect(fixture.Check(unreachable)["outcome"].AsString() == "unreachable", "a port nothing listens on is unreachable");
}

void TestAHostWithNoServerIsReportedAsSuch() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  fs::remove(fixture.target().InstalledServer());
  const JsonValue check = fixture.Check(id);
  Expect(check["outcome"].AsString() == "no-server" && check["exit"]["code"].AsInt() == 127,
         "a host without microide-server is reported as having none: " + check["outcome"].AsString());
  Expect(check["message"].AsString().find("from microide on a PC") != std::string::npos,
         "with what to do: " + check["message"].AsString());
}

void TestAServerThatCannotStartSaysWhy() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  fs::remove(fixture.target().InstalledServer());
  WriteFile(fixture.target().InstalledServer(), "#!/bin/sh\necho 'starting' >&2\necho 'microide-server: cannot start here' >&2\nexit 1\n");
  fs::permissions(fixture.target().InstalledServer(), fs::perms::owner_all, fs::perm_options::replace);
  const JsonValue check = fixture.Check(id);
  Expect(check["outcome"].AsString() == "failed" && check["message"].AsString() == "microide-server: cannot start here",
         "the check shows the last thing the server said: " + check["message"].AsString());
}

void TestWhatAServerSaysWhileItsStartIsConfirmedIsNotLost() {
  Fixture fixture;
  const LatencyProxy proxy(fixture.target().port(), std::chrono::milliseconds(0));
  const std::string id = fixture.AddHost(false, proxy.port());
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  fs::remove(fixture.target().InstalledServer());
  const std::string reason = "microide-server: cannot start here " + std::string(1500, '0');
  WriteFile(fixture.target().InstalledServer(),
            "#!/bin/sh\nprintf 'microide-server: cannot start here %01500d\\n' 0 >&2\nexit 1\n");
  fs::permissions(fixture.target().InstalledServer(), fs::perms::owner_all, fs::perm_options::replace);
  const RepliesArriveTogether together(proxy, "ssh.exec-requesting", 1000);
  const JsonValue check = fixture.Check(id);
  Expect(check["outcome"].AsString() == "failed" && check["message"].AsString() == reason,
         "what the server said arrives with the answer that it started, and the check still shows it: " +
             check["message"].AsString());
}

mobile::Host SavedHost(const Fixture& fixture, const std::string& id);

void TestWhatATargetSaysWhileTheForwardIsConfirmedIsNotLost() {
  Fixture fixture;
  const std::string start_of_a_long_packet = std::string("\0\0\x75\x30", 4) + std::string(1500, 'x');
  const TargetThatOnlyGreets target("SSH-2.0-greets\r\n" + start_of_a_long_packet);
  const LatencyProxy jump(fixture.jump().port(), std::chrono::milliseconds(0));
  const std::string id = fixture.AddHost(true, target.port(), jump.port());
  Expect(fixture.Pin(id, "jump", fixture.jump().pin())["ok"].AsBool(), "the jump host's key is pinned");
  const mobile::SecretBytes key = fixture.UnwrappedKey("terminal");
  const auto cancel = std::make_shared<project::remote::StreamCancel>();
  const RepliesArriveTogether together(jump, "ssh.forward-opening", 1000);
  std::thread opener([&] { (void)mobile::OpenExecStream(SavedHost(fixture, id), key, "true", mobile::kOpenBudget, cancel); });
  const auto key_exchange_began = [&] {
    const std::string heard = target.heard();
    const std::size_t own_line = heard.find("\r\n");
    return own_line != std::string::npos && heard.size() > own_line + 2;
  };
  Await(key_exchange_began,
        "the target's greeting arrives with the answer that the forward is open, and the phone goes on to the key exchange");
  cancel->Cancel();
  opener.join();
}

mobile::Host SavedHost(const Fixture& fixture, const std::string& id) {
  std::string error;
  const std::optional<mobile::HostsList> list = mobile::LoadHosts(fixture.hosts(), &error);
  const mobile::Host* host = list.has_value() ? mobile::FindHost(*list, id) : nullptr;
  Expect(host != nullptr, "the host is saved: " + error);
  return host != nullptr ? *host : mobile::Host{};
}

void TestAForcedCommandReachesTheHostsShellAsItIsWritten() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  const JsonValue keys = Call(mi_keys_list(fixture.keys().c_str()));
  const std::string command = R"(printf '%s' 'a\b "c" d')";
  fixture.target().Authorize("restrict,command=" + mobile::QuotedOption(command) + " " +
                             keys["terminal"]["public_key"].AsString() + "\n");
  const std::string ran = OutputOf(SavedHost(fixture, id), fixture.UnwrappedKey("terminal"), "ignored");
  Expect(ran == R"(a\b "c" d)", "sshd hands the shell the command with its backslash and its quotes as written: " + ran);
}

project::remote::RemoteStreamLink::Config LinkTo(const Fixture& fixture, const std::string& id,
                                                 const mobile::SecretBytes& key) {
  return project::remote::RemoteStreamLink::Config{
      .opener = [&fixture, id, &key](std::string_view command,
                                     const std::shared_ptr<project::remote::StreamCancel>& cancel) {
        return mobile::OpenLinkStream(SavedHost(fixture, id), key, command, cancel);
      },
      .hello = project::remote::MobileHello(MICROIDE_VERSION),
      .min_backoff = std::chrono::milliseconds(50),
      .max_backoff = std::chrono::milliseconds(200)};
}

void TestTheLinkReattachesItsTerminalsAfterTheConnectionDrops() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  const mobile::SecretBytes key = fixture.UnwrappedKey("terminal");
  LinkStateLog log;
  project::remote::RemoteStreamLink link(LinkTo(fixture, id, key), log.Listener());
  const auto terminals = std::make_shared<ReattachLog>();
  link.connection()->Track(terminals, link.connection()->client());
  link.Connect();
  AwaitLinkState(log, LinkState::Ready, [&] { return "the link reaches the server:\n" + log.Describe(); });
  Expect(terminals->clients().size() == 1 && Answers(terminals->clients().front()), "and its client answers");
  fixture.target().DropConnections();
  Await([&] { return terminals->clients().size() == 2; },
        [&] { return "the link opens again after the connection drops:\n" + log.Describe(); });
  const auto clients = terminals->clients();
  Expect(clients[1] != nullptr && clients[1] != clients[0] && Answers(clients[1]),
         "and its terminals are given the new client, which answers");
  Expect(log.Count(LinkState::Reconnecting) == 1 && fixture.target().AcceptedLogins() == 2,
         [&] { return "through a second login, saying it was reconnecting:\n" + log.Describe(); });
  Expect(log.Message(log.States().size() - 2) == "the peer closed the connection",
         [&] { return "as soon as the connection closed, not once the heartbeat gave up:\n" + log.Describe(); });
}

void TestTheLinkStopsAtAChangedHostKeyUntilAskedAgain() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  const std::string old_key = "ssh-ed25519 SHA256:aOfqPT+mHMrfDcG/ifwVW4NY3L6hOeUICZ8Y7LRpxms";
  Expect(fixture.Pin(id, "target", old_key)["ok"].AsBool(), "a key is pinned");
  const mobile::SecretBytes key = fixture.UnwrappedKey("terminal");
  LinkStateLog log;
  project::remote::RemoteStreamLink::Config retries_at_once = LinkTo(fixture, id, key);
  retries_at_once.min_backoff = retries_at_once.max_backoff = std::chrono::milliseconds(0);
  project::remote::RemoteStreamLink link(std::move(retries_at_once), log.Listener());
  link.Connect();
  AwaitLinkState(log, LinkState::Refused, [&] { return "a changed host key stops the link:\n" + log.Describe(); });
  Expect(link.status().message == "The host's key is not the pinned one", "saying why: " + link.status().message);
  Expect(link.status().retry_in == std::chrono::milliseconds{} && fixture.target().AcceptedLogins() == 0,
         "without planning to try again and without logging in");
  Expect(Call(mi_hosts_forget_key(fixture.hosts().c_str(), id.c_str(), "target"))["ok"].AsBool() &&
             fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(),
         "the user forgets the old key and trusts the new one");
  link.Connect();
  AwaitLinkState(log, LinkState::Ready, [&] { return "asked again, the link is ready:\n" + log.Describe(); });
  Expect(log.Count(LinkState::Connecting) == 2,
         [&] { return "it tried once for each time it was asked:\n" + log.Describe(); });
}

class BridgeLink {
 public:
  explicit BridgeLink(Fixture& fixture, const std::string& id) {
    opened_ = Call(mi_link_open(fixture.hosts().c_str(), fixture.keys().c_str(), id.c_str(), XorTransform,
                                &fixture.wrapper(), &link_));
  }
  ~BridgeLink() { mi_link_close(link_); }
  void Close() { mi_link_close(std::exchange(link_, nullptr)); }
  BridgeLink(const BridgeLink&) = delete;
  BridgeLink& operator=(const BridgeLink&) = delete;

  const JsonValue& opened() const { return opened_; }
  MiLink* get() const { return link_; }
  const std::vector<std::string>& seen() const { return seen_; }

  JsonValue AwaitState(std::string_view state) {
    JsonValue status;
    Await([&] {
      while (Woken(std::chrono::milliseconds(0))) {
        status = Call(mi_link_status(link_));
        seen_.push_back(status["state"].AsString() + ": " + status["message"].AsString());
        if (status["state"].AsString() == state) {
          return true;
        }
      }
      return false;
    }, [&] { return "the link to be " + std::string(state) + ", after:\n" + Describe(); });
    return status;
  }

  bool Woken(std::chrono::milliseconds within) const {
    pollfd wake{.fd = mi_link_wake_fd(link_), .events = POLLIN, .revents = 0};
    return ::poll(&wake, 1, static_cast<int>(within.count())) == 1;
  }

  std::string Describe() const {
    std::string text;
    for (const std::string& line : seen_) {
      text += "  " + line + "\n";
    }
    return text;
  }

 private:
  MiLink* link_ = nullptr;
  JsonValue opened_;
  std::vector<std::string> seen_;
};

void TestTheBridgeLinkWakesTheAppWithEachState() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  fixture.wrapper().locked = true;
  {
    BridgeLink locked(fixture, id);
    Expect(!locked.opened()["ok"].AsBool() && locked.opened()["error"].AsString() == "The key is locked" &&
               locked.get() == nullptr,
           "a locked terminal key opens no link");
  }
  fixture.wrapper().locked = false;
  BridgeLink link(fixture, id);
  Expect(link.opened()["ok"].AsBool(), "an unlocked terminal key opens the link: " + link.opened()["error"].AsString());
  (void)link.AwaitState("ready");
  int late_wakes = 0;
  while (late_wakes < 2 && link.Woken(std::chrono::milliseconds(500))) {
    ++late_wakes;
    (void)Call(mi_link_status(link.get()));
  }
  Expect(late_wakes < 2, "and then it stays quiet, once the wake for ready itself is read: nothing to poll");
  const JsonValue listed = Call(mi_link_terminals(link.get(), Cancel().get()));
  Expect(listed["ok"].AsBool() && listed["terminals"].IsArray() && listed["terminals"].AsArray().empty() &&
             listed["complete"].AsBool(),
         "the ready link lists the host's terminals, none yet: " + util::SerializeJson(listed));
  fixture.wrapper().locked = true;
  fixture.target().DropConnections();
  const JsonValue lost = link.AwaitState("reconnecting");
  Expect(lost["message"].AsString() == "the peer closed the connection",
         [&] { return "a drop is reported with why:\n" + link.Describe(); });
  (void)link.AwaitState("ready");
  mi_link_stop(link.get());
  (void)link.AwaitState("stopped");
  fs::remove(fixture.target().InstalledServer());
  mi_link_connect(link.get());
  const JsonValue missing = link.AwaitState("no-server");
  Expect(missing["message"].AsString().find("from microide on a PC") != std::string::npos,
         [&] { return "a host without the server says what to do:\n" + link.Describe(); });
  Expect(Call(mi_hosts_remove(fixture.hosts().c_str(), id.c_str()))["ok"].AsBool(), "the host is removed");
  mi_link_connect(link.get());
  Expect(link.AwaitState("refused")["message"].AsString() == "No such host",
         [&] { return "the next attempt reads the saved host again:\n" + link.Describe(); });
}

class PhoneTerminal {
 public:
  explicit PhoneTerminal(MiTerminal* terminal) : terminal_(terminal) {}

  MiTerminal* get() const { return terminal_.get(); }

  std::string Screen() {
    phone::FrameInto(get(), model_);
    return model_.ScreenText();
  }

  void AwaitShown(std::string_view text) {
    Await([&] { return Screen().find(text) != std::string::npos; },
          [&] { return "the phone to show '" + std::string(text) + "':\n" + Screen(); });
  }

 private:
  phone::Terminal terminal_;
  phone::Model model_;
};

class DesktopShell {
 public:
  explicit DesktopShell(const Fixture& fixture)
      : client_(project::remote::RemoteServerClient::Create()),
        host_(client_, project::remote::RemotePathMap("/", "/"), {}) {
    const int fd = platform::ConnectUnixSocket(project::remote::ServerSocketPath(
        project::remote::DefaultServerSocketDir(fixture.target().home())));
    std::string error;
    Expect(fd >= 0 && client_->ConnectFds(fd, fd, project::remote::HelloRequest{.release = "test", .root = "/"}, &error),
           "a desktop reaches the server the phone started: " + error);
    session.Resize(10, 40);
    Expect(session.StartArgv(host_, "/", {}, {"sh"}), "the desktop opens a shell on the host");
    Await([&] { return session.host_identity().handle != 0; },
          "the host answers the open");
  }

 private:
  std::shared_ptr<project::remote::RemoteServerClient> client_;
  project::remote::RemoteProcessLauncher host_;

 public:
  terminal::TerminalSession session;
};

void TestThePhoneAttachesToAHostTerminalTakesItsSizeAndTypesIntoIt() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  BridgeLink link(fixture, id);
  (void)link.AwaitState("ready");

  DesktopShell shell(fixture);
  terminal::TerminalSession& desktop = shell.session;

  const JsonValue listed = Call(mi_link_terminals(link.get(), Cancel().get()));
  Expect(listed["ok"].AsBool() && listed["terminals"].AsArray().size() == 1,
         "the phone lists the desktop's terminal: " + util::SerializeJson(listed));
  const std::int64_t handle = listed["terminals"][0]["handle"].AsInt();
  Expect(handle == static_cast<std::int64_t>(desktop.host_identity().handle), "under the desktop's handle");
  Expect(mi_terminal_attach(link.get(), 0, 30, 100) == nullptr, "no handle, no terminal");

  PhoneTerminal phone(mi_terminal_attach(link.get(), handle, 30, 100));
  Expect(phone.get() != nullptr, "the phone attaches to it");
  Await([&] { return desktop.rows() == 30 && desktop.columns() == 100; },
        "attaching claims the size: the desktop mirrors the phone's larger pane before anyone types");
  mi_terminal_commit_text(phone.get(), "echo phone-$((6*7)); stty size\n");
  Await([&] { return ScreenText(desktop).find("phone-42") != std::string::npos; },
        [&] { return "what the phone types runs in the desktop's shell:\n" + ScreenText(desktop); });
  phone.AwaitShown("30 100");
  desktop.LeaveHost(terminal::HostLeave::Detach);
  phone = PhoneTerminal(nullptr);
  const JsonValue after = Call(mi_link_terminals(link.get(), Cancel().get()));
  Expect(after["ok"].AsBool() && after["terminals"].AsArray().size() == 1 &&
             after["terminals"][0]["handle"].AsInt() == handle && !after["terminals"][0]["exited"].AsBool(),
         "the phone leaves a terminal it attached to: closing its view, the last one, detaches and the shell "
         "keeps running: " + util::SerializeJson(after));
}

std::size_t Occurrences(const std::string& text, std::string_view needle) {
  std::size_t count = 0;
  for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
    ++count;
  }
  return count;
}

struct LinkedPhone {
  explicit LinkedPhone(Fixture& fixture)
      : id(fixture.AddHost(false)),
        pinned(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool()),
        link(fixture, id),
        ready(link.AwaitState("ready")),
        shell(fixture) {
    Expect(pinned, "the host's key is pinned");
  }
  ~LinkedPhone() {
    shell.session.LeaveHost(terminal::HostLeave::Detach);
  }
  LinkedPhone(const LinkedPhone&) = delete;
  LinkedPhone& operator=(const LinkedPhone&) = delete;

  std::string id;
  bool pinned;
  BridgeLink link;
  JsonValue ready;
  DesktopShell shell;
};

struct AttachedPhone : LinkedPhone {
  explicit AttachedPhone(Fixture& fixture)
      : LinkedPhone(fixture),
        terminal(mi_terminal_attach(link.get(), static_cast<long long>(shell.session.host_identity().handle), 30, 100)) {
    Expect(terminal.get() != nullptr, "the phone attaches to the desktop's shell");
  }

  PhoneTerminal terminal;
};

class ShellGate {
 public:
  explicit ShellGate(fs::path path) : path_(std::move(path)) {
    Expect(::mkfifo(path_.c_str(), 0600) == 0, "a fifo the shell waits at");
  }
  std::string WaitCommand() const { return "read go < '" + path_.string() + "'"; }
  void Open() const {
    util::UniqueFd gate;
    Await([&] {
      gate = util::UniqueFd(::open(path_.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC));
      return gate.IsValid();
    }, "the shell to wait at the gate");
    Expect(::write(gate.Get(), "go\n", 3) == 3, "the gate opens");
  }

 private:
  fs::path path_;
};

void TestALongDropReattachesWithTheOutputInBetweenAndDropsWhatWasTyped() {
  Fixture fixture;
  TemporaryDirectory dir;
  const ShellGate gate(dir.path() / "gate");
  const fs::path printed = dir.path() / "printed";
  LinkedPhone linked(fixture);
  const mobile::LinkTerminalHost host(linked.link.get()->link->connection());
  phone::WatchedScreen phone(30, 100);
  Expect(phone.screen.Open(host, {.attach = terminal::ListedTerminal{linked.shell.session.host_identity()}}),
         "the phone attaches to the desktop's shell");
  const auto host_status = [&] { return phone.screen.session().host_status(); };
  const auto shown = [&] { return phone.model.ScreenText(); };

  phone.screen.CommitText("echo tick-$((0+1)); " + gate.WaitCommand() +
                          "; for i in 2 3 4 5 6 7 8; do echo tick-$i; done; echo loop-$((6*7)); : > '" +
                          printed.string() + "'\n");
  phone.AwaitShown("tick-1\n");
  auto paused = fixture.target().Pause();
  fixture.target().DropConnections();
  Await([&] { return host_status().link_down; },
        "the terminal knows of the drop");
  phone.screen.CommitText("echo early-$((1+2))\n");
  gate.Open();
  Await([&] { return fs::exists(printed); }, "the shell prints the rest during the drop");
  Await([&] { return host_status().detached; },
        "the drop outlasts the grace");
  phone.screen.CommitText("echo late-$((2+2))\n");
  phone.Frame();
  Expect(shown().find("tick-2\n") == std::string::npos, "none of it can have arrived yet");
  paused.reset();
  phone.AwaitShown("loop-42\n");
  phone.screen.CommitText("echo after-$((4+4))\n");
  phone.AwaitShown("after-8\n");
  const std::string text = shown();
  for (int tick = 1; tick <= 8; ++tick) {
    Expect(Occurrences(text, "tick-" + std::to_string(tick) + "\n") == 1,
           "each line printed during the drop arrives once, tick-" + std::to_string(tick) + ":\n" + text);
  }
  Expect(text.find("early-3") == std::string::npos && text.find("late-4") == std::string::npos,
         "nothing typed during a drop longer than the grace runs, early or late:\n" + text);
  Expect(text.find("was unreachable for ") != std::string::npos &&
             text.find("what you typed meanwhile was not sent]") != std::string::npos,
         "and a line at the drop's end says so:\n" + text);
  phone.screen.Detach();
}

void TestClosingATerminalOnThePhoneEndsItForTheDesktopToo() {
  Fixture fixture;
  AttachedPhone phone(fixture);
  mi_terminal_commit_text(phone.terminal.get(), "echo ready-$((1+1))\n");
  phone.terminal.AwaitShown("ready-2");
  auto paused = fixture.target().Pause();
  fixture.target().DropConnections();
  (void)phone.link.AwaitState("reconnecting");
  Expect(mi_terminal_end(phone.terminal.get()) == 0, "a terminal is not ended while its host cannot be told");
  paused.reset();
  (void)phone.link.AwaitState("ready");
  mi_terminal_commit_text(phone.terminal.get(), "echo alive-$((2+2))\n");
  phone.terminal.AwaitShown("alive-4");
  Expect(mi_terminal_end(phone.terminal.get()) == 1, "with the link back it ends");
  Await([&] { return !phone.shell.session.running(); },
        [&] { return "the phone's close ends the shell the desktop's tab shows:\n" + ScreenText(phone.shell.session); });
  const JsonValue listed = Call(mi_link_terminals(phone.link.get(), Cancel().get()));
  const auto& rows = listed["terminals"].AsArray();
  Expect(listed["ok"].AsBool() && rows.size() == 1 && rows[0]["exited"].AsBool(),
         "the host lists it as ended while the desktop is still attached: " + util::SerializeJson(listed));
}

void TestThePhoneStartsATerminalInAFolderOrAtHome() {
  Fixture fixture;
  AttachedPhone phone(fixture);
  const JsonValue folders = Call(mi_link_folders(phone.link.get(), Cancel().get()));
  Expect(folders["ok"].AsBool() && folders["roots"].AsArray().size() == 1 && folders["roots"][0].AsString() == "/",
         "the phone lists the folder the desktop has open: " + util::SerializeJson(folders));
  Expect(mi_terminal_start(phone.link.get(), "usr", "", 24, 200) == nullptr, "a relative folder is refused");
  for (const std::string& folder : {std::string("/usr"), std::string()}) {
    PhoneTerminal started(
        mi_terminal_start(phone.link.get(), folder.c_str(), "echo at-$PWD-$((6*7)); sleep 600", 24, 200));
    Expect(started.get() != nullptr, "the phone starts a terminal");
    const std::string where = folder.empty() ? fixture.target().home().string() : folder;
    started.AwaitShown("at-" + where + "-42");
    const JsonValue listed = Call(mi_link_terminals(phone.link.get(), Cancel().get()));
    const auto& rows = listed["terminals"].AsArray();
    Expect(std::count_if(rows.begin(), rows.end(), [&](const JsonValue& row) { return row["root"].AsString() == folder; }) == 1,
           "and it is listed under the folder it was started in, or under none for home: " + util::SerializeJson(listed));
    Expect(mi_terminal_end(started.get()) == 1, "it ends");
  }
}

void TestABlipSendsWhatWasTypedOnceOrSaysItWasNotSent() {
  Fixture fixture;
  AttachedPhone phone(fixture);
  mi_terminal_commit_text(phone.terminal.get(), "echo ready-$((1+1))\n");
  phone.terminal.AwaitShown("ready-2");
  fixture.target().DropConnections();
  (void)phone.link.AwaitState("reconnecting");
  mi_terminal_commit_text(phone.terminal.get(), "echo blip-$((2*3))\n");
  (void)phone.link.AwaitState("ready");
  mi_terminal_commit_text(phone.terminal.get(), "echo after-$((4+4))\n");
  phone.terminal.AwaitShown("after-8");
  const std::string text = phone.terminal.Screen();
  const bool held_through = text.find("unreachable") == std::string::npos;
  Expect(Occurrences(text, "blip-6\n") == (held_through ? 1U : 0U),
         std::string(held_through ? "a drop inside the grace sends what was typed, once"
                                  : "a drop past the grace sends nothing typed in it, and says so") +
             ":\n" + text);
}

void TestABridgeLinkToAnUnreachableHostSaysWhenItTriesAgain() {
  Fixture fixture;
  const std::string id = fixture.AddHost(false, FreeLoopbackPort());
  BridgeLink link(fixture, id);
  const JsonValue offline = link.AwaitState("offline");
  Expect(!offline["message"].AsString().empty() && offline["retry_in_ms"].AsInt() == 1000,
         [&] { return "an unreachable host is offline, with why and when it tries again:\n" + link.Describe(); });
}

std::set<std::string> Threads() {
  std::set<std::string> threads;
  for (const fs::directory_entry& entry : fs::directory_iterator("/proc/self/task")) {
    threads.insert(entry.path().filename().string());
  }
  return threads;
}

void TestAnOpenThatRunsOutOfTimeLeavesNothingRunning() {
  Fixture fixture;
  const LatencyProxy slow_jump(fixture.jump().port(), std::chrono::milliseconds(80));
  const std::string id = fixture.AddHost(true, 0, slow_jump.port());
  Expect(fixture.Pin(id, "jump", fixture.jump().pin())["ok"].AsBool() &&
             fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(),
         "both keys are pinned");
  const mobile::SecretBytes key = fixture.UnwrappedKey("terminal");
  const std::set<std::string> before = Threads();
  const auto started = std::chrono::steady_clock::now();
  auto opened = mobile::OpenExecStream(SavedHost(fixture, id), key, "true", std::chrono::milliseconds(200),
                                       std::make_shared<project::remote::StreamCancel>());
  const auto took = std::chrono::steady_clock::now() - started;
  Expect(std::holds_alternative<mobile::SshFailure>(opened), "a jump slower than the whole budget fails the open");
  Expect(took < std::chrono::seconds(1), "within the budget: " + Millis(took));
  Await([&] { return std::ranges::includes(before, Threads()); },
        "no thread of the attempt is left");
}

std::unique_ptr<mobile::SshStream> OpenPinnedStream(Fixture& fixture, const std::string& id, bool through_jump,
                                                    std::string_view command) {
  Expect((!through_jump || fixture.Pin(id, "jump", fixture.jump().pin())["ok"].AsBool()) &&
             fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(),
         "the keys are pinned");
  const mobile::SecretBytes key = fixture.UnwrappedKey("terminal");
  auto opened = mobile::OpenExecStream(SavedHost(fixture, id), key, command, mobile::kOpenBudget,
                                       std::make_shared<project::remote::StreamCancel>());
  Expect(std::holds_alternative<std::unique_ptr<mobile::SshStream>>(opened), "the stream opens");
  if (!std::holds_alternative<std::unique_ptr<mobile::SshStream>>(opened)) {
    return nullptr;
  }
  return std::move(std::get<std::unique_ptr<mobile::SshStream>>(opened));
}

std::string Route(bool through_jump) { return through_jump ? "through a jump host: " : "directly: "; }

void TestAStreamEndsWhenItsJumpHostDies() {
  Fixture fixture;
  auto jump = std::make_unique<LatencyProxy>(fixture.jump().port(), std::chrono::milliseconds(0));
  const std::string id = fixture.AddHost(true, 0, jump->port());
  const std::unique_ptr<mobile::SshStream> stream = OpenPinnedStream(fixture, id, true, "cat");
  if (stream == nullptr) {
    return;
  }
  const util::UniqueFd fd(stream->TakeFd());
  char echoed = 0;
  Expect(SendAll(fd.Get(), "x") && ::read(fd.Get(), &echoed, 1) == 1 && echoed == 'x', "the stream echoes");
  const auto cut = std::chrono::steady_clock::now();
  jump.reset();
  pollfd watched{.fd = fd.Get(), .events = POLLIN, .revents = 0};
  const bool ended = ::poll(&watched, 1, 5000) == 1 && ::read(fd.Get(), &echoed, 1) == 0;
  const project::remote::StreamExit exit = stream->WaitForExit(std::chrono::seconds(5));
  const auto took = std::chrono::steady_clock::now() - cut;
  Expect(ended && took < std::chrono::seconds(2), "the stream ends when its jump host dies: " + Millis(took));
  Expect(!exit.known, "with no exit status: the host's session ended in error");
}

class DefaultBrokenPipeSignal {
 public:
  DefaultBrokenPipeSignal() {
    struct sigaction fatal {};
    fatal.sa_handler = SIG_DFL;
    ::sigaction(SIGPIPE, &fatal, &saved_);
  }
  ~DefaultBrokenPipeSignal() { ::sigaction(SIGPIPE, &saved_, nullptr); }
  DefaultBrokenPipeSignal(const DefaultBrokenPipeSignal&) = delete;
  DefaultBrokenPipeSignal& operator=(const DefaultBrokenPipeSignal&) = delete;

 private:
  struct sigaction saved_ {};
};

void TestAStreamWhoseReaderLeavesEndsWithoutASignal() {
  const DefaultBrokenPipeSignal fatal;
  for (const bool through_jump : {false, true}) {
    Fixture fixture;
    const std::string id = fixture.AddHost(through_jump);
    std::unique_ptr<mobile::SshStream> stream = OpenPinnedStream(fixture, id, through_jump, "yes");
    if (stream == nullptr) {
      return;
    }
    {
      const util::UniqueFd reader(stream->TakeFd());
      char flowing[4096];
      Expect(::read(reader.Get(), flowing, sizeof flowing) > 0, Route(through_jump) + "the output flows");
    }
    const auto left = std::chrono::steady_clock::now();
    (void)stream->WaitForExit(std::chrono::seconds(5));
    const auto took = std::chrono::steady_clock::now() - left;
    Expect(took < std::chrono::seconds(2), Route(through_jump) + "the stream ends when its reader leaves: " + Millis(took));
    stream.reset();
  }
}

bool StopsMoving(const std::function<std::size_t()>& bytes) {
  std::size_t last = 0;
  int unchanged = 0;
  return WaitUntil(
      [&] {
        const std::size_t now = bytes();
        unchanged = now > 0 && now == last ? unchanged + 1 : 0;
        last = now;
        return unchanged == 2;
      },
      std::chrono::seconds(10), std::chrono::milliseconds(200));
}

void TestDestroyingAStreamNobodyReadsReturns() {
  for (const bool through_jump : {false, true}) {
    Fixture fixture;
    const std::string id = fixture.AddHost(through_jump);
    std::unique_ptr<mobile::SshStream> stream = OpenPinnedStream(fixture, id, through_jump, "yes");
    if (stream == nullptr) {
      return;
    }
    std::optional<util::UniqueFd> reader(std::in_place, stream->TakeFd());
    Expect(StopsMoving([&] {
             int queued = 0;
             return ::ioctl(reader->Get(), FIONREAD, &queued) == 0 ? static_cast<std::size_t>(queued) : 0;
           }),
           [&] { return Route(through_jump) + "the output fills the pair nobody reads"; });
    std::atomic<bool> destroyed = false;
    std::thread destroyer([&] {
      stream.reset();
      destroyed = true;
    });
    Await([&] { return destroyed.load(); },
          Route(through_jump) + "destroying a stream returns while its output still waits for a reader");
    destroyer.join();
  }
}

void TestDestroyingAStreamWhoseHostDoesNotReadReturns() {
  for (const bool through_jump : {false, true}) {
    Fixture fixture;
    const std::string id = fixture.AddHost(through_jump);
    std::unique_ptr<mobile::SshStream> stream = OpenPinnedStream(fixture, id, through_jump, "sleep 30");
    if (stream == nullptr) {
      return;
    }
    std::optional<util::UniqueFd> writer(std::in_place, stream->TakeFd());
    ::fcntl(writer->Get(), F_SETFL, ::fcntl(writer->Get(), F_GETFL) | O_NONBLOCK);
    const std::string block(32768, 'x');
    std::size_t taken = 0;
    Expect(StopsMoving([&] {
             for (ssize_t n = 0; (n = ::send(writer->Get(), block.data(), block.size(), MSG_NOSIGNAL)) > 0;) {
               taken += static_cast<std::size_t>(n);
             }
             return taken;
           }),
           [&] { return Route(through_jump) + "the host that does not read stops taking: " + std::to_string(taken); });
    const auto left = std::chrono::steady_clock::now();
    stream.reset();
    const auto took = std::chrono::steady_clock::now() - left;
    Expect(took < std::chrono::seconds(2),
           Route(through_jump) + "destroying a stream whose host does not read returns within 2 s: " + Millis(took));
  }
}

class BlackHole {
 public:
  enum class Kind : std::uint8_t { DropsConnects, NeverSpeaks };

  explicit BlackHole(Kind kind) : listener_(kind == Kind::DropsConnects ? 0 : 8) {
    if (kind == Kind::DropsConnects) {
      filler_ = util::UniqueFd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
      Expect(::connect(filler_.Get(), reinterpret_cast<const sockaddr*>(&listener_.address), sizeof listener_.address) == 0,
             "its accept queue is full, so every later connect is dropped");
    }
  }

  std::uint16_t port() const { return listener_.port; }
  const sockaddr_in& address() const { return listener_.address; }

 private:
  LoopbackListener listener_;
  util::UniqueFd filler_;
};

addrinfo AddressOf(const sockaddr_in& address, const addrinfo* next) {
  addrinfo info{};
  info.ai_family = AF_INET;
  info.ai_socktype = SOCK_STREAM;
  info.ai_addrlen = sizeof address;
  info.ai_addr = const_cast<sockaddr*>(reinterpret_cast<const sockaddr*>(&address));
  info.ai_next = const_cast<addrinfo*>(next);
  return info;
}

void TestAHostIsReachedOnItsSecondAddressWhenTheFirstNeverAnswers() {
  const BlackHole drops(BlackHole::Kind::DropsConnects);
  const LoopbackListener answers(8);
  const addrinfo second = AddressOf(answers.address, nullptr);
  const addrinfo first = AddressOf(drops.address(), &second);
  const auto cancel = std::make_shared<project::remote::StreamCancel>();
  std::string error;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  const std::optional<mobile::DialedSocket> dialed = mobile::DialFirstReachable(&first, cancel, deadline, &error);
  Expect(dialed.has_value() && std::chrono::steady_clock::now() < deadline,
         "the address that answers is reached with time left to greet it: " + error);
  sockaddr_in peer{};
  socklen_t length = sizeof peer;
  Expect(::getpeername(dialed->fd.Get(), reinterpret_cast<sockaddr*>(&peer), &length) == 0 &&
             ntohs(peer.sin_port) == answers.port,
         "and it is the socket handed over");
  cancel->Cancel();
  char byte = 0;
  Expect(::recv(dialed->fd.Get(), &byte, 1, 0) == 0, "which a cancel still ends");
}

void TestADialThatReachesNoAddressSaysWhy() {
  const std::uint16_t closed = FreeLoopbackPort();
  sockaddr_in refused{};
  refused.sin_family = AF_INET;
  refused.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  refused.sin_port = htons(closed);
  const BlackHole drops(BlackHole::Kind::DropsConnects);
  const addrinfo second = AddressOf(refused, nullptr);
  const addrinfo first = AddressOf(refused, &second);
  const auto cancel = std::make_shared<project::remote::StreamCancel>();
  std::string error;
  Expect(!mobile::DialFirstReachable(&first, cancel, std::chrono::steady_clock::now() + std::chrono::seconds(20), &error)
              .has_value() &&
             error == "Connection refused",
         "addresses that refuse fail at once with the reason: " + error);
  const addrinfo hole = AddressOf(drops.address(), nullptr);
  std::thread canceller([&] { cancel->Cancel(); });
  const bool reached =
      mobile::DialFirstReachable(&hole, cancel, std::chrono::steady_clock::now() + std::chrono::seconds(20), &error)
          .has_value();
  canceller.join();
  Expect(!reached && error == mobile::kCancelled, "a cancel ends a dial that hangs: " + error);
  Expect(!mobile::DialFirstReachable(&hole, std::make_shared<project::remote::StreamCancel>(),
                                     std::chrono::steady_clock::now(), &error)
              .has_value() &&
             error == "Timed out connecting",
         "a dial out of time says so: " + error);
}

class HeldNames {
 public:
  mobile::HostLookup::Resolver Resolver() {
    return [this](const std::string& address, const std::string& service) {
      std::unique_lock lock(mutex_);
      asked_.push_back(address);
      released_.wait(lock, [this] { return is_released_; });
      addrinfo* found = nullptr;
      if (address != "desk" || ::getaddrinfo("127.0.0.1", service.c_str(), nullptr, &found) != 0) {
        return mobile::HostAddresses{.first = nullptr, .problem = "no such name"};
      }
      return mobile::HostAddresses{.first = std::unique_ptr<addrinfo, mobile::AddressesFree>(found), .problem = {}};
    };
  }

  [[nodiscard]] std::size_t asked() const {
    const std::lock_guard lock(mutex_);
    return asked_.size();
  }

  void Release() {
    {
      const std::lock_guard lock(mutex_);
      is_released_ = true;
    }
    released_.notify_all();
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable released_;
  std::vector<std::string> asked_;
  bool is_released_ = false;
};

struct Dial {
  bool reached = false;
  std::string error;
};

Dial DialNow(mobile::HostLookup& lookup, const std::string& address, std::uint16_t port,
             std::chrono::steady_clock::time_point deadline,
             const std::shared_ptr<project::remote::StreamCancel>& cancel =
                 std::make_shared<project::remote::StreamCancel>()) {
  Dial dial;
  dial.reached = mobile::DialHost(lookup, address, port, cancel, deadline, &dial.error).has_value();
  return dial;
}

struct HangingDial {
  HangingDial(mobile::HostLookup& lookup, std::chrono::steady_clock::time_point deadline)
      : dial(std::async(std::launch::async,
                        [this, &lookup, deadline] {
                          Dial ended = DialNow(lookup, "desk", 1, deadline, cancel);
                          has_ended = true;
                          return ended;
                        })) {}

  Dial Cancelled() {
    cancel->Cancel();
    Await([this] { return has_ended.load(); }, "a cancel ends the attempt while its lookup hangs");
    return dial.get();
  }

  std::shared_ptr<project::remote::StreamCancel> cancel = std::make_shared<project::remote::StreamCancel>();
  std::atomic<bool> has_ended = false;
  std::future<Dial> dial;
};

void TestAnAttemptLeavesALookupThatHangs() {
  const auto far = std::chrono::steady_clock::now() + std::chrono::hours(1);
  HeldNames names;
  {
    mobile::HostLookup lookup(names.Resolver());
    HangingDial left(lookup, far);
    Await([&] { return names.asked() == 1; }, "the name is looked up");
    const Dial cancelled = left.Cancelled();
    Expect(!cancelled.reached && cancelled.error == mobile::kCancelled, "a cancel says so: " + cancelled.error);
    const Dial late = DialNow(lookup, "desk", 1, std::chrono::steady_clock::now());
    Expect(!late.reached && late.error == "Timed out looking up desk", "and so does a spent budget: " + late.error);
    names.Release();
  }
  Expect(names.asked() >= 1, "the lookup ends by itself after its attempt is gone");
}

void TestLookupsThatHangDoNotPileUp() {
  const auto far = std::chrono::steady_clock::now() + std::chrono::hours(1);
  const LoopbackListener listener(8);
  HeldNames names;
  mobile::HostLookup lookup(names.Resolver(), 2);
  {
    HangingDial first(lookup, far);
    HangingDial second(lookup, far);
    Await([&] { return names.asked() == 2; }, "two names are looked up at once");
    Expect(!DialNow(lookup, "desk", listener.port, std::chrono::steady_clock::now()).reached,
           "a third waits for a place until its budget ends");
    const Dial numeric = DialNow(lookup, "127.0.0.1", listener.port, far);
    Expect(numeric.reached, "an address that is a number needs no place: " + numeric.error);
    (void)first.Cancelled();
    (void)second.Cancelled();
  }
  names.Release();
  const Dial found = DialNow(lookup, "desk", listener.port, far);
  Expect(found.reached, "a name is found once a place is free: " + found.error);
  Expect(names.asked() == 3, "a lookup nobody waits for any more is not begun: " + std::to_string(names.asked()));
  const Dial unknown = DialNow(lookup, "nowhere", listener.port, far);
  Expect(unknown.error == "Could not resolve nowhere: no such name", "an unknown name says so: " + unknown.error);
}

constexpr std::chrono::milliseconds kIntoTheHang{500};

void ExpectALinkEndsAnAttemptTheHostNeverAnswers(Fixture& fixture, const std::string& id, const std::string& hole) {
  {
    BridgeLink link(fixture, id);
    (void)link.AwaitState("connecting");
    Expect(!link.Woken(kIntoTheHang), [&] { return hole + ": and hangs:\n" + link.Describe(); });
    const auto stopped_at = std::chrono::steady_clock::now();
    mi_link_stop(link.get());
    const JsonValue stopped = link.AwaitState("stopped");
    const auto took = std::chrono::steady_clock::now() - stopped_at;
    Expect(stopped["state"].AsString() == "stopped" && took < kCancelBound,
           [&] { return hole + ": Stop ends the attempt at once, not after a timeout: " + Millis(took) + "\n" +
                        link.Describe(); });
    Expect(link.seen().size() == 2, [&] { return hole + ": with no failure reported:\n" + link.Describe(); });
  }
  std::optional<BridgeLink> link(std::in_place, fixture, id);
  (void)link->AwaitState("connecting");
  Expect(!link->Woken(kIntoTheHang), hole + ": and hangs");
  const auto closed_at = std::chrono::steady_clock::now();
  link.reset();
  const auto took = std::chrono::steady_clock::now() - closed_at;
  Expect(took < kCancelBound, hole + ": closing the link returns at once: " + Millis(took));
}

void TestALinkEndsAnAttemptAHostNeverAnswers() {
  Fixture fixture;
  const BlackHole drops(BlackHole::Kind::DropsConnects);
  ExpectALinkEndsAnAttemptTheHostNeverAnswers(fixture, fixture.AddHost(false, drops.port()), "dropped connects");
  const BlackHole silent(BlackHole::Kind::NeverSpeaks);
  ExpectALinkEndsAnAttemptTheHostNeverAnswers(fixture, fixture.AddHost(false, silent.port()), "a silent host");
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  fs::remove(fixture.target().InstalledServer());
  WriteFile(fixture.target().InstalledServer(), "#!/bin/sh\nexec cat >/dev/null\n");
  fs::permissions(fixture.target().InstalledServer(), fs::perms::owner_all, fs::perm_options::replace);
  ExpectALinkEndsAnAttemptTheHostNeverAnswers(fixture, id, "a server that never answers hello");
}

void TestAnOpenThatIsCancelledSaysSo() {
  Fixture fixture;
  const TargetThatOnlyGreets silent("SSH-2.0-OpenSSH_9.6\r\n");
  const std::string id = fixture.AddHost(false, silent.port());
  const mobile::SecretBytes key = fixture.UnwrappedKey("terminal");
  const auto cancel = std::make_shared<project::remote::StreamCancel>();
  std::thread canceller([&] {
    Await([&] { return !silent.heard().empty(); }, "the open reaches the host");
    cancel->Cancel();
  });
  auto opened = mobile::OpenExecStream(SavedHost(fixture, id), key, "true", mobile::kOpenBudget, cancel);
  canceller.join();
  const mobile::SshFailure* failure = std::get_if<mobile::SshFailure>(&opened);
  Expect(failure != nullptr && failure->message == mobile::kCancelled,
         "an open ended by a cancel in the key exchange says it was cancelled, not that the socket failed: " +
             (failure != nullptr ? failure->message : std::string("opened")));
}

void TestALinkEndsAnAttemptAHostBehindAJumpNeverAnswers() {
  Fixture fixture;
  for (const BlackHole::Kind kind : {BlackHole::Kind::DropsConnects, BlackHole::Kind::NeverSpeaks}) {
    const BlackHole hole(kind);
    const std::string id = fixture.AddHost(true, hole.port());
    Expect(fixture.Pin(id, "jump", fixture.jump().pin())["ok"].AsBool(), "the jump host's key is pinned");
    const char* what =
        kind == BlackHole::Kind::DropsConnects ? "dropped connects behind a jump" : "a silent host behind a jump";
    ExpectALinkEndsAnAttemptTheHostNeverAnswers(fixture, id, what);
  }
}

std::atomic<bool> g_host_was_asked{false};
std::atomic<pthread_t> g_asking_thread{};

int NoteTheHostWasAsked(const char* site, std::string_view) {
  if (std::string_view(site) == "link.asked") {
    g_asking_thread = ::pthread_self();
    g_host_was_asked = true;
  }
  return 0;
}

class HostAskedWatch {
 public:
  HostAskedWatch() {
    g_host_was_asked = false;
    util::SetCrashPointHook(&NoteTheHostWasAsked);
  }
  ~HostAskedWatch() { util::SetCrashPointHook(nullptr); }
  HostAskedWatch(const HostAskedWatch&) = delete;
  HostAskedWatch& operator=(const HostAskedWatch&) = delete;

  void AwaitAsked(std::string_view what) const {
    Await([] { return g_host_was_asked.load(); }, what);
  }
};

constexpr std::size_t kNeverDelivered = std::size_t{1} << 40;

struct PhoneOfAHostThatStopsAnswering {
  explicit PhoneOfAHostThatStopsAnswering(Fixture& fixture)
      : proxy(fixture.target().port(), std::chrono::milliseconds(0)),
        id(fixture.AddHost(false, proxy.port())),
        pinned(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool()),
        link(fixture, id) {
    Expect(pinned, "the host's key is pinned");
    (void)link.AwaitState("ready");
    proxy.DeliverTogether(kNeverDelivered);
  }

  LatencyProxy proxy;
  std::string id;
  bool pinned;
  BridgeLink link;
};

struct Answered {
  bool in_time = false;
  JsonValue answer;
};

Answered AnswerWithin(std::future<JsonValue>& asked, std::chrono::milliseconds bound) {
  const auto since = std::chrono::steady_clock::now();
  JsonValue answer = asked.get();
  return Answered{.in_time = std::chrono::steady_clock::now() - since < bound, .answer = std::move(answer)};
}

void ExpectLeavingEndsAQuestionTheHostDoesNotAnswer(Fixture& fixture, const std::string& what,
                                                    char* (*ask)(MiLink*, MiCancel*)) {
  PhoneOfAHostThatStopsAnswering phone(fixture);
  const HostAskedWatch asked;
  const Cancel cancel;
  std::future<JsonValue> asking =
      std::async(std::launch::async, [&] { return Call(ask(phone.link.get(), cancel.get())); });
  asked.AwaitAsked(what + ": the host is asked");
  cancel.Now();
  const Answered answered = AnswerWithin(asking, kCancelBound);
  Expect(answered.in_time && !answered.answer["ok"].AsBool() && answered.answer["error"].AsString() == "cancelled",
         what + ": leaving ends the question at once, saying it was cancelled: " + util::SerializeJson(answered.answer));
}

void TestLeavingEndsAQuestionAHostDoesNotAnswer() {
  Fixture fixture;
  ExpectLeavingEndsAQuestionTheHostDoesNotAnswer(fixture, "the terminal list", &mi_link_terminals);
  ExpectLeavingEndsAQuestionTheHostDoesNotAnswer(fixture, "the folder list", &mi_link_folders);
}

std::atomic<int> g_signals_handled{0};

class HandledSignal {
 public:
  HandledSignal() {
    g_signals_handled = 0;
    struct sigaction handled {};
    handled.sa_handler = [](int) { ++g_signals_handled; };
    ::sigaction(SIGUSR1, &handled, &saved_);
  }
  ~HandledSignal() { ::sigaction(SIGUSR1, &saved_, nullptr); }
  HandledSignal(const HandledSignal&) = delete;
  HandledSignal& operator=(const HandledSignal&) = delete;

  void Interrupt(pthread_t thread, int times) const {
    for (int sent = 1; sent <= times; ++sent) {
      Expect(::pthread_kill(thread, SIGUSR1) == 0, "the thread is signalled");
      Await([sent] { return g_signals_handled.load() >= sent; }, "the thread handles the signal and still runs");
    }
  }

 private:
  struct sigaction saved_ {};
};

void TestASignalDoesNotEndAQuestion() {
  Fixture fixture;
  PhoneOfAHostThatStopsAnswering phone(fixture);
  const HostAskedWatch asked;
  const HandledSignal signal;
  const Cancel cancel;
  std::future<JsonValue> asking =
      std::async(std::launch::async, [&] { return Call(mi_link_terminals(phone.link.get(), cancel.get())); });
  asked.AwaitAsked("the host is asked for its terminals");
  signal.Interrupt(g_asking_thread, 20);
  cancel.Now();
  const JsonValue answer = asking.get();
  Expect(answer["error"].AsString() == "cancelled",
         "the question still waits after a signal: " + util::SerializeJson(answer));
}

void TestALinkClosedWhileItIsAskedAnswersTheQuestion() {
  Fixture fixture;
  PhoneOfAHostThatStopsAnswering phone(fixture);
  const HostAskedWatch asked;
  const Cancel cancel;
  std::future<JsonValue> asking =
      std::async(std::launch::async, [&] { return Call(mi_link_terminals(phone.link.get(), cancel.get())); });
  asked.AwaitAsked("the host is asked for its terminals");
  const auto closed_at = std::chrono::steady_clock::now();
  phone.link.Close();
  const auto took = std::chrono::steady_clock::now() - closed_at;
  Expect(took < kCancelBound, "closing the link does not wait for the answer: " + Millis(took));
  const Answered answered = AnswerWithin(asking, kCancelBound);
  Expect(answered.in_time && !answered.answer["ok"].AsBool() && !answered.answer["error"].AsString().empty(),
         "and the question in flight is answered with why: " + util::SerializeJson(answered.answer));
}

void ExpectLeavingEndsAKeyCheck(Fixture& fixture, const std::string& id, const std::string& what,
                                const std::function<bool()>& reached) {
  const Cancel cancel;
  std::future<JsonValue> checking =
      std::async(std::launch::async, [&] { return fixture.Check(id, "terminal", cancel); });
  Await(reached, what + ": the check reaches the host");
  cancel.Now();
  const Answered answered = AnswerWithin(checking, kCancelBound);
  Expect(answered.in_time && answered.answer["outcome"].AsString() == "failed" &&
             answered.answer["message"].AsString() == "cancelled",
         what + ": leaving ends the check at once, saying it was cancelled: " + util::SerializeJson(answered.answer));
}

void TestLeavingEndsAKeyCheckAHostDoesNotAnswer() {
  Fixture fixture;
  const TargetThatOnlyGreets silent("SSH-2.0-OpenSSH_9.6\r\n");
  ExpectLeavingEndsAKeyCheck(fixture, fixture.AddHost(false, silent.port()), "a host that greets and says no more",
                             [&] { return !silent.heard().empty(); });
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  fs::remove(fixture.target().InstalledServer());
  WriteFile(fixture.target().InstalledServer(), "#!/bin/sh\nexec cat >/dev/null\n");
  fs::permissions(fixture.target().InstalledServer(), fs::perms::owner_all, fs::perm_options::replace);
  ExpectLeavingEndsAKeyCheck(fixture, id, "a server that never answers hello",
                             [&] { return fixture.target().AcceptedLogins() == 1; });
}

void TestTheSavedKeyIsOnlyEverTheWrappedOne() {
  Fixture fixture;
  for (const char* kind : {"terminal", "background"}) {
    const std::string saved = util::ReadTextFile(fs::path(fixture.keys()) / (std::string(kind) + ".key")).value_or("");
    Expect(!saved.empty() && saved.find("PRIVATE KEY") == std::string::npos,
           std::string("the ") + kind + " key file holds only what the keystore wrapped");
    Expect(fixture.UnwrappedKey(kind).view().find("BEGIN OPENSSH PRIVATE KEY") != std::string_view::npos,
           "which unwraps to the private key");
  }
  const std::string id = fixture.AddHost(false);
  Expect(fixture.Pin(id, "target", fixture.target().pin())["ok"].AsBool(), "the host's key is pinned");
  fixture.wrapper().locked = true;
  const JsonValue locked = fixture.Check(id);
  Expect(!locked["ok"].AsBool() && locked["error"].AsString() == "The key is locked",
         "a key the keystore will not unwrap (the unlock window has passed) opens no link");
  const JsonValue keys = Call(mi_keys_list(fixture.keys().c_str()));
  Expect(keys["terminal"]["public_key"].AsString().starts_with("ssh-ed25519 ") &&
             keys["terminal"]["keystore_key"].AsString() == "microide.terminal",
         "the public halves and the keystore key names are readable");
}

}

void RegisterMobileSshTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MobileSsh/ANewHostIsRefusedWithItsFingerprintShown", TestANewHostIsRefusedWithItsFingerprintShown);
  AddTest(tests, "MobileSsh/AHostPinnedOnItsSecondKeyTypeIsOfferedThatTypeFirst",
          TestAHostPinnedOnItsSecondKeyTypeIsOfferedThatTypeFirst);
  AddTest(tests, "MobileSsh/APinnedHostAnswersHelloWithTheTerminalKey", TestAPinnedHostAnswersHelloWithTheTerminalKey);
  AddTest(tests, "MobileSsh/AChangedHostKeyIsRefusedWithBothFingerprints",
          TestAChangedHostKeyIsRefusedWithBothFingerprints);
  AddTest(tests, "MobileSsh/AHostBehindAJumpHostAnswersHello", TestAHostBehindAJumpHostAnswersHello);
  AddTest(tests, "MobileSsh/TheJumpHostOnlyForwardsToItsHost", TestTheJumpHostOnlyForwardsToItsHost);
  AddTest(tests, "MobileSsh/AnOpenThatRunsOutOfTimeLeavesNothingRunning", TestAnOpenThatRunsOutOfTimeLeavesNothingRunning);
  AddTest(tests, "MobileSsh/AStreamEndsWhenItsJumpHostDies", TestAStreamEndsWhenItsJumpHostDies);
  AddTest(tests, "MobileSsh/AStreamWhoseReaderLeavesEndsWithoutASignal", TestAStreamWhoseReaderLeavesEndsWithoutASignal);
  AddTest(tests, "MobileSsh/DestroyingAStreamNobodyReadsReturns", TestDestroyingAStreamNobodyReadsReturns);
  AddTest(tests, "MobileSsh/DestroyingAStreamWhoseHostDoesNotReadReturns",
          TestDestroyingAStreamWhoseHostDoesNotReadReturns);
  AddTest(tests, "MobileSsh/TheBackgroundKeyRunsOnlyTheForcedCommand", TestTheBackgroundKeyRunsOnlyTheForcedCommand);
  AddTest(tests, "MobileSsh/AKeyCheckReportsTheScopeTheHostEnforces", TestAKeyCheckReportsTheScopeTheHostEnforces);
  AddTest(tests, "MobileSsh/AForgottenKeyIsNotMadeUntilItIsMadeAgain", TestAForgottenKeyIsNotMadeUntilItIsMadeAgain);
  AddTest(tests, "MobileSsh/ANewUnlockWindowRewrapsTheSameKey", TestANewUnlockWindowRewrapsTheSameKey);
  AddTest(tests, "MobileSsh/AKeyTheHostDoesNotKnowIsRefused", TestAKeyTheHostDoesNotKnowIsRefused);
  AddTest(tests, "MobileSsh/AHostWithNoServerIsReportedAsSuch", TestAHostWithNoServerIsReportedAsSuch);
  AddTest(tests, "MobileSsh/AServerThatCannotStartSaysWhy", TestAServerThatCannotStartSaysWhy);
  AddTest(tests, "MobileSsh/WhatAServerSaysWhileItsStartIsConfirmedIsNotLost",
          TestWhatAServerSaysWhileItsStartIsConfirmedIsNotLost);
  AddTest(tests, "MobileSsh/WhatATargetSaysWhileTheForwardIsConfirmedIsNotLost",
          TestWhatATargetSaysWhileTheForwardIsConfirmedIsNotLost);
  AddTest(tests, "MobileSsh/AnAttemptLeavesALookupThatHangs", TestAnAttemptLeavesALookupThatHangs);
  AddTest(tests, "MobileSsh/LookupsThatHangDoNotPileUp", TestLookupsThatHangDoNotPileUp);
  AddTest(tests, "MobileSsh/LeavingEndsAQuestionAHostDoesNotAnswer", TestLeavingEndsAQuestionAHostDoesNotAnswer);
  AddTest(tests, "MobileSsh/ASignalDoesNotEndAQuestion", TestASignalDoesNotEndAQuestion);
  AddTest(tests, "MobileSsh/ALinkClosedWhileItIsAskedAnswersTheQuestion",
          TestALinkClosedWhileItIsAskedAnswersTheQuestion);
  AddTest(tests, "MobileSsh/LeavingEndsAKeyCheckAHostDoesNotAnswer", TestLeavingEndsAKeyCheckAHostDoesNotAnswer);
  AddTest(tests, "MobileSsh/AForcedCommandReachesTheHostsShellAsItIsWritten",
          TestAForcedCommandReachesTheHostsShellAsItIsWritten);
  AddTest(tests, "MobileSsh/AnOpenThatIsCancelledSaysSo", TestAnOpenThatIsCancelledSaysSo);
  AddTest(tests, "MobileSsh/TheSavedKeyIsOnlyEverTheWrappedOne", TestTheSavedKeyIsOnlyEverTheWrappedOne);
  AddTest(tests, "MobileSsh/TheLinkReattachesItsTerminalsAfterTheConnectionDrops",
          TestTheLinkReattachesItsTerminalsAfterTheConnectionDrops);
  AddTest(tests, "MobileSsh/TheLinkStopsAtAChangedHostKeyUntilAskedAgain",
          TestTheLinkStopsAtAChangedHostKeyUntilAskedAgain);
  AddTest(tests, "MobileSsh/TheBridgeLinkWakesTheAppWithEachState", TestTheBridgeLinkWakesTheAppWithEachState);
  AddTest(tests, "MobileSsh/ALongDropReattachesWithTheOutputInBetweenAndDropsWhatWasTyped",
          TestALongDropReattachesWithTheOutputInBetweenAndDropsWhatWasTyped);
  AddTest(tests, "MobileSsh/ABlipSendsWhatWasTypedOnceOrSaysItWasNotSent", TestABlipSendsWhatWasTypedOnceOrSaysItWasNotSent);
  AddTest(tests, "MobileSsh/ThePhoneStartsATerminalInAFolderOrAtHome", TestThePhoneStartsATerminalInAFolderOrAtHome);
  AddTest(tests, "MobileSsh/ClosingATerminalOnThePhoneEndsItForTheDesktopToo",
          TestClosingATerminalOnThePhoneEndsItForTheDesktopToo);
  AddTest(tests, "MobileSsh/ThePhoneAttachesToAHostTerminalTakesItsSizeAndTypesIntoIt",
          TestThePhoneAttachesToAHostTerminalTakesItsSizeAndTypesIntoIt);
  AddTest(tests, "MobileSsh/AHostIsReachedOnItsSecondAddressWhenTheFirstNeverAnswers",
          TestAHostIsReachedOnItsSecondAddressWhenTheFirstNeverAnswers);
  AddTest(tests, "MobileSsh/ADialThatReachesNoAddressSaysWhy", TestADialThatReachesNoAddressSaysWhy);
  AddTest(tests, "MobileSsh/ALinkEndsAnAttemptAHostNeverAnswers", TestALinkEndsAnAttemptAHostNeverAnswers);
  AddTest(tests, "MobileSsh/ALinkEndsAnAttemptAHostBehindAJumpNeverAnswers",
          TestALinkEndsAnAttemptAHostBehindAJumpNeverAnswers);
  AddTest(tests, "MobileSsh/ABridgeLinkToAnUnreachableHostSaysWhenItTriesAgain",
          TestABridgeLinkToAnUnreachableHostSaysWhenItTriesAgain);
}

}
