#include "TestSupport.h"
#include "platform/RuntimePaths.h"
#include "RemoteServerTestSupport.h"

#include "platform/AsyncSubprocess.h"
#include "platform/ProcessLauncher.h"
#include "platform/Subprocess.h"
#include "project/remote/ReconnectPace.h"
#include "project/remote/RemoteFrame.h"
#include "project/remote/RemoteHostSession.h"
#include "project/remote/RemoteProcessLauncher.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerCommand.h"
#include "project/remote/RemoteServerPaths.h"
#include "terminal/TerminalSession.h"
#include "util/Parse.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"
#include "TerminalSessionTestAccess.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteTerminalChannel.h"
#include "support/HostTerminalList.h"
#include "support/LocalLauncherWrapper.h"
#include "support/TerminalScreenText.h"
#include "util/JsonValue.h"
#include "support/TestPaths.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string_view>
#include <system_error>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <csignal>
#include <sys/stat.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;
using remote::RemoteHostSession;
using State = RemoteHostSession::State;

void TestTheServerChainIsOneShellCommand() {
  const std::string chain =
      "c=\"$HOME/.local/share/microide/server/microide-server\"; "
      "[ -x \"$c\" ] || c=$(command -v microide-server) || exit 127; exec \"$c\"";
  Expect(remote::ServerChainCommand("attach") == "sh -c '" + chain + " attach'",
         "the attach runs the installed server, else the one on PATH, else exits 127");
  Expect(remote::ServerChainCommand("stop", "/run/user/7/s") ==
             "sh -c '" + chain + " stop --socket-dir \"$0\"' /run/user/7/s",
         "a socket directory travels as the script's $0, never inside the quoted script");
  Expect(remote::LastLine("starting\r\nmicroide-server: cannot start here\r\n\n") ==
             "microide-server: cannot start here",
         "the last line drops trailing line ends");
}

void TestHostTargetsAreValidatedBeforeAnythingRuns() {
  std::string error;
  const auto full = remote::ParseRemoteHostTarget(" dev@build-box.lan:2222 ", &error);
  Expect(full.has_value() && full->user == "dev" && full->host == "build-box.lan" &&
             full->port == 2222 && full->Display() == "dev@build-box.lan:2222",
         "user, host and port parse: " + error);
  const auto bare = remote::ParseRemoteHostTarget("box", &error);
  Expect(bare.has_value() && bare->user.empty() && bare->port == 0, "a bare host parses");
  for (const char* hostile : {"-oProxyCommand=evil", "box;rm -rf ~", "a b", "user@-host", "",
                              "box:0", "box:65536", "box:22x", "$(id)", "-l@box"}) {
    Expect(!remote::ParseRemoteHostTarget(hostile, &error).has_value(),
           std::string("refused before any process is spawned: ") + hostile);
  }
}

struct FakeHost : FakeSshHost {
  RemoteHostSession::Config Config(bool needs_auth = false) const {
    RemoteHostSession::Config config;
    config.target = *remote::ParseRemoteHostTarget("dev@fake-host", nullptr);
    config.ssh = SshArgv(needs_auth);
    config.control_dir = dir.scratch() / "c";
    config.server_binary = [](std::string_view) { return std::filesystem::path(ServerBinary()); };
    config.release = "test";
    config.min_backoff = std::chrono::milliseconds(50);
    config.auth_poll = std::chrono::milliseconds(20);
    return config;
  }
};

struct StateLog {
  std::mutex mutex;
  std::vector<State> states;
  std::string last_error;
  std::string reconnect_reason;

  RemoteHostSession::Listener Listener() {
    return [this](const RemoteHostSession::Status& status) {
      std::lock_guard lock(mutex);
      states.push_back(status.state);
      if (!status.error.empty()) {
        last_error = status.error;
      }
      if (status.state == State::Reconnecting) {
        reconnect_reason = status.error;
      }
    };
  }
  bool Saw(State state) {
    std::lock_guard lock(mutex);
    return std::find(states.begin(), states.end(), state) != states.end();
  }
  std::size_t Count() {
    std::lock_guard lock(mutex);
    return states.size();
  }
  bool TriedSince(std::size_t first) {
    std::lock_guard lock(mutex);
    return std::any_of(states.begin() + static_cast<std::ptrdiff_t>(first), states.end(),
                       [](State state) { return state != State::Offline; });
  }
  std::string Error() {
    std::lock_guard lock(mutex);
    return last_error;
  }
  std::string ReconnectReason() {
    std::lock_guard lock(mutex);
    return reconnect_reason;
  }
};

template <typename What>
void AwaitState(const RemoteHostSession& session, State state, What&& what) {
  Await([&] { return session.status().state == state; }, std::forward<What>(what));
}

void AwaitText(const terminal::TerminalSession& session, std::string_view needle, std::string_view what) {
  Await([&] { return ScreenText(session).find(needle) != std::string::npos; },
        [&] { return std::string(what) + ":\n" + ScreenText(session); });
}

void TestFirstConnectInstallsTheServerAndReachesReady() {
  FakeHost host;
  StateLog log;
  RemoteHostSession session(host.Config(), log.Listener());
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "the session is ready: " + log.Error(); });
  Expect(log.Saw(State::Installing), "it installed the server on the way");
  const std::filesystem::path installed = host.home / ".local/share/microide/server/microide-server";
  struct stat st{};
  Expect(::stat(installed.c_str(), &st) == 0 && (st.st_mode & 07777u) == 0700,
         "the server is installed 0700 at " + installed.string());
  Expect(std::filesystem::exists(host.dir.scratch() / "c"), "the control directory exists");

  const remote::RemoteProcessLauncher launcher(session.connection(), remote::RemotePathMap({}, {}),
                                               {.description = "fake-host"});
  terminal::TerminalSession terminal;
  Expect(terminal.Start(launcher, "/nowhere/local", {}, "sh"), "a host terminal opens");
  terminal.SendBytes("echo HOME-IS-$HOME\n");
  AwaitText(terminal, "HOME-IS-" + host.home.string(), "the shell runs on the host, in its home");
  terminal.Stop();
  session.Disconnect();
  AwaitState(session, State::Disconnected, "it disconnects");
}

void TestTheShownInstallCommandInstallsWhenPasted() {
  FakeHost host;
  StateLog log;
  RemoteHostSession::Config config = host.Config();
  config.install = false;
  const std::filesystem::path binary = host.dir.scratch() / "a-server";
  WriteFile(binary, "a server");
  config.server_binary = [binary](std::string_view) { return binary; };
  RemoteHostSession session(config, log.Listener());
  session.Connect();
  Await([&] { return log.Error().find("install it with: ") != std::string::npos; },
        "the session says how to install the server by hand");
  const std::string shown = session.InstallCommandText();
  Expect(log.Error().ends_with(shown), "it shows the command: " + log.Error());
  const std::string command = shown.substr(0, shown.rfind(" < "));
  const auto pasted = platform::RunSubprocess({"sh", "-c", command}, platform::SubprocessOptions{.stdin_text = "a server"});
  Expect(pasted.success(), "the command runs in the user's shell: " + pasted.stderr_text + "\n" + command);
  Expect(ReadFile(host.home / ".local/share/microide/server/microide-server") == "a server",
         "and puts the binary where the launch looks for it");
}

void TestTheClientsOwnServerVariablesDoNotReachTheHost() {
  FakeHost host;
  const std::filesystem::path decoy = host.dir.scratch() / "decoy";
  std::filesystem::create_directories(decoy);
  std::filesystem::permissions(decoy, std::filesystem::perms::owner_all);
  const ScopedEnvVar socket_dir("MICROIDE_SERVER_SOCKET_DIR", decoy.string());
  const ScopedEnvVar handle("MICROIDE_TERMINAL_HANDLE", "7");
  const ScopedEnvVar browser("BROWSER", (decoy / "microide-browser").string());
  StateLog log;
  RemoteHostSession session(host.Config(), log.Listener());
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "the session is ready: " + log.Error(); });
  Expect(!std::filesystem::exists(decoy / "server.sock"), "no server answers in the client's server directory");
  const std::filesystem::path own = host.home / ".local/state/microide/server";
  Expect(std::filesystem::exists(own / "server.sock"), "the host's own server answers in its home");

  const remote::RemoteProcessLauncher launcher(session.connection(), remote::RemotePathMap({}, {}),
                                               {.description = "fake-host"});
  terminal::TerminalSession terminal;
  Expect(terminal.Start(launcher, "/nowhere/local", {}, "sh"), "a host terminal opens");
  terminal.SendBytes("echo SERVER-IS-$MICROIDE_SERVER_SOCKET_DIR\n");
  AwaitText(terminal, "SERVER-IS-" + own.string(), "and its shell names the host's server");
  terminal.Stop();
  session.Disconnect();
  AwaitState(session, State::Disconnected, "it disconnects");
}

void TestTheServerInstallsUnderHomeWhereverTheSessionStarts() {
  FakeHost host;
  host.login_dir = host.dir.scratch() / "login";
  std::filesystem::create_directories(host.login_dir);
  StateLog log;
  RemoteHostSession session(host.Config(), log.Listener());
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "the session is ready: " + log.Error(); });
  Expect(std::filesystem::exists(host.home / ".local/share/microide/server/microide-server"),
         "the server is installed under $HOME, where the launch looks");
  Expect(!std::filesystem::exists(host.login_dir / ".local"), "and nothing lands in the login directory");
  session.Disconnect();
  AwaitState(session, State::Disconnected, "it disconnects");
}

void TestAnOlderServerGetsTheNewBinaryBesideIt() {
  FakeHost host;
  const std::filesystem::path installed = host.home / ".local/share/microide/server/microide-server";
  {
    StateLog log;
    RemoteHostSession::Config config = host.Config();
    config.release = "0.0.1";
    RemoteHostSession session(config, log.Listener());
    session.Connect();
    AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
    Expect(!session.update_installed(), "a newer server is left alone");
    session.Disconnect();
    AwaitState(session, State::Disconnected, "disconnects");
  }
  std::filesystem::remove(installed);
  {
    StateLog log;
    RemoteHostSession::Config config = host.Config();
    config.release = "999.0.0";
    RemoteHostSession session(config, log.Listener());
    session.Connect();
    AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
    Expect(session.update_installed(), "the older server is reported as having an update waiting");
    Expect(std::filesystem::exists(installed), "with this release's binary installed beside it");
    Expect(session.connection()->client() != nullptr, "while the old server keeps serving");
    session.Disconnect();
    AwaitState(session, State::Disconnected, "disconnects");
  }
}

void TestInstallPicksTheBinaryForTheHostsArchitecture() {
  {
    FakeHost host;
    StateLog log;
    std::mutex mutex;
    std::vector<std::string> asked;
    RemoteHostSession::Config config = host.Config();
    config.server_binary = [&](std::string_view arch) {
      std::lock_guard lock(mutex);
      asked.emplace_back(arch);
      return std::filesystem::path(ServerBinary());
    };
    RemoteHostSession session(config, log.Listener());
    session.Connect();
    AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
    std::lock_guard lock(mutex);
    Expect(!asked.empty() && asked.front() == platform::ThisMachineArchitecture(),
           "the binary was chosen for the host's own architecture (the fake host is this "
           "machine): " + (asked.empty() ? std::string("none") : asked.front()));
    session.Disconnect();
    AwaitState(session, State::Disconnected, "disconnects");
  }
  {
    FakeHost host;
    StateLog log;
    RemoteHostSession::Config config = host.Config();
    config.server_binary = [](std::string_view) { return std::filesystem::path(); };
    RemoteHostSession session(config, log.Listener());
    session.Connect();
    Await([&] { return !log.Error().empty(); },
          "an unpackaged architecture fails");
    Expect(log.Error().find("no microide-server for " + platform::ThisMachineArchitecture()) !=
               std::string::npos,
           "naming the architecture: " + log.Error());
    session.Disconnect();
  }
  Expect(platform::NormalizeArchitecture("arm64\n") == "aarch64" &&
             platform::NormalizeArchitecture("x86_64\n") == "x86_64",
         "uname -m output is normalized to the package's names");
}

void TestNeedsAuthWaitsForTheInteractiveMaster() {
  FakeHost host;
  StateLog log;
  RemoteHostSession session(host.Config(true), log.Listener());
  session.Connect();
  AwaitState(session, State::NeedsAuth, "the session asks for authentication");
  const std::vector<std::string> interactive = session.InteractiveMasterArgv();
  Expect(std::find(interactive.begin(), interactive.end(), "BatchMode=yes") == interactive.end(),
         "the terminal's ssh is not in batch mode, so it can prompt");
  Expect(platform::LocalProcessLauncher().Run(interactive, {}).success(),
         "the user authenticates in the terminal");
  AwaitState(session, State::Ready, [&] { return "and the session reaches Ready: " + log.Error(); });
}

void Touch(const std::filesystem::path& path) { std::ofstream{path}; }

class StuckMasterTimesOut final : public LocalLauncherWrapper {
 public:
  explicit StuckMasterTimesOut(std::filesystem::path control_dir) : control_dir_(std::move(control_dir)) {}

  platform::SubprocessResult Run(std::vector<std::string> argv, platform::SubprocessOptions options) const override {
    const bool asks_the_master = std::ranges::find(argv, "-O") != argv.end();
    const bool probes_the_link = argv.back() == "true";
    if ((asks_the_master && MasterIs(".hung")) || (probes_the_link && (MasterIs(".hung") || MasterIs(".dead")))) {
      return {.exit_code = -1, .timed_out = true};
    }
    return local().Run(std::move(argv), std::move(options));
  }

 private:
  bool MasterIs(std::string_view state) const {
    std::error_code absent;
    return std::ranges::any_of(std::filesystem::directory_iterator(control_dir_, absent),
                               [state](const auto& file) { return file.path().extension() == state; });
  }

  std::filesystem::path control_dir_;
};

RemoteHostSession::Config WithoutWaitingForAStuckMaster(RemoteHostSession::Config config) {
  config.launcher = std::make_shared<StuckMasterTimesOut>(config.control_dir);
  return config;
}

void TestAMasterWhoseLinkDiedIsReplaced() {
  FakeHost host;
  StateLog log;
  RemoteHostSession session(WithoutWaitingForAStuckMaster(host.Config()), log.Listener());
  const std::vector<std::string> master = session.InteractiveMasterArgv();
  Expect(std::find(master.begin(), master.end(), "ServerAliveInterval=15") != master.end(),
         "the master probes its link, so a dead one closes on its own");

  const std::filesystem::path control = session.control_path();
  std::filesystem::create_directories(control.parent_path());
  Touch(control);
  Touch(control.string() + ".dead");
  session.Connect();
  AwaitState(session, State::Ready,
         [&] { return "a stale master left by an earlier run is closed and a new one opened: " + log.Error(); });
  Expect(!std::filesystem::exists(control.string() + ".dead"), "the dead master is gone");

  Touch(control.string() + ".dead");
  const auto client = session.connection()->client();
  client->peer().Fail("the network behind the master went away");
  Await([&] { return log.Saw(State::Reconnecting); },
        "the session notices and reconnects");
  Expect(log.ReconnectReason() == "the network behind the master went away",
         "and says why the link was lost: " + log.ReconnectReason());
  AwaitState(session, State::Ready, [&] { return "through a new master: " + log.Error(); });
  Expect(session.connection()->client() != client &&
             !std::filesystem::exists(control.string() + ".dead"),
         "the reconnect replaced the master instead of hanging on it");
}

void TestAMasterThatBreaksAfterItsProbeIsReplaced() {
  FakeHost host;
  StateLog log;
  RemoteHostSession session(host.Config(), log.Listener());
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
  session.Disconnect();
  AwaitState(session, State::Disconnected, "disconnected on request");

  const std::string breaks = session.control_path().string() + ".breaks";
  Touch(breaks);
  session.Connect();
  Await([&] { return session.status().state == State::Ready || !log.Error().empty(); },
        "the reconnect ends");
  Expect(!std::filesystem::exists(breaks), "the master broke under the reconnect");
  Expect(session.status().state == State::Ready,
         "a reconnect the user asked for opens a new master instead of giving up: " + log.Error());
}

int FakeMasterPid(const std::filesystem::path& control) {
  return util::ParseInt(util::TrimAsciiWhitespaceView(util::ReadTextFile(control.string() + ".master-pid").value_or(std::string())))
      .value_or(0);
}


void TestAFrozenMasterTheSessionUsedIsEndedAndReplaced() {
  FakeHost host;
  StateLog log;
  RemoteHostSession session(WithoutWaitingForAStuckMaster(host.Config()), log.Listener());
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
  const std::filesystem::path control = session.control_path();
  const int frozen = FakeMasterPid(control);
  Expect(frozen > 0 && util::ReadTextFile(control.string() + ".pid") == std::to_string(frozen),
         "the session records the pid of the master it uses, beside its socket");

  Touch(control.string() + ".hung");
  const auto client = session.connection()->client();
  client->peer().Fail("the master froze");
  Await([&] { return log.Saw(State::Reconnecting); },
        "the session notices and reconnects");
  AwaitState(session, State::Ready, [&] { return "through a new master: " + log.Error(); });
  Expect(session.connection()->client() != client, "over a new connection");
  Await([&] { return ::kill(frozen, 0) != 0; }, "the frozen master is ended");
  Expect(FakeMasterPid(control) != frozen, "a new master holds the socket");
  Expect(!std::filesystem::exists(control.string() + ".strays"),
         "and no connection was opened beside the frozen one");
}

void TestAFrozenMasterTheSessionDidNotRecordIsLeftAlone() {
  FakeHost host;
  StateLog log;
  RemoteHostSession session(WithoutWaitingForAStuckMaster(host.Config()), log.Listener());
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
  const std::filesystem::path control = session.control_path();
  const int frozen = FakeMasterPid(control);
  std::filesystem::remove(control.string() + ".pid");

  Touch(control.string() + ".hung");
  session.connection()->client()->peer().Fail("the master froze");
  Await([&] { return log.Error().find("microide did not start it") != std::string::npos; },
        [&] { return "the session says which ssh process holds the socket: " + log.Error(); });
  Expect(::kill(frozen, 0) == 0, "and does not end a process it has no record of");
  Expect(!std::filesystem::exists(control.string() + ".strays"),
         "nor opens a connection beside it");
  ::kill(frozen, SIGKILL);
  Await([&] { return ::kill(frozen, 0) != 0; }, "the test ends the fake master it froze");
}

void TestLinkDeathReconnectsAndTerminalsResume() {
  FakeHost host;
  StateLog log;
  RemoteHostSession session(host.Config(), log.Listener());
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
  const remote::RemoteProcessLauncher launcher(session.connection(), remote::RemotePathMap({}, {}),
                                               {.description = "fake-host"});
  terminal::TerminalSession terminal;
  Expect(terminal.Start(launcher, {}, {}, "sh"), "a host terminal opens");
  terminal.SendBytes("echo before-$((2*3)); sleep 1; echo during-$((3*3))\n");
  AwaitText(terminal, "before-6", "output before the link dies");
  const auto client = session.connection()->client();
  client->peer().Fail("simulated link death");
  Await([&] { return log.Saw(State::Reconnecting); },
        "the session notices and reconnects");
  AwaitState(session, State::Ready, [&] { return "ready again: " + log.Error(); });
  Expect(session.connection()->client() != client, "over a new connection");
  AwaitText(terminal, "during-9", "the terminal resumed, with what it printed meanwhile");
  terminal.SendBytes("echo after-$((4*4))\n");
  AwaitText(terminal, "after-16", "and it takes input again");
  const std::string text = ScreenText(terminal);
  Expect(text.find("before-6") == text.rfind("before-6"), "nothing repeated:\n" + text);
  terminal.Stop();
}

void TestAConnectAskedForDuringTheFirstAttemptIsThatAttempt() {
  FakeHost host;
  StateLog log;
  const std::filesystem::path attempts = host.home / "attempts";
  const std::filesystem::path held = host.home / "held";
  WriteFile(held, "");
  RemoteHostSession::Config config = host.Config();
  config.ssh = {"sh", "-c",
                "case \"$*\" in *-fN*) echo tried >> \"$0/attempts\"; "
                "while [ -e \"$0/held\" ]; do sleep 0.01; done;; esac; exit 255",
                host.home.string()};
  RemoteHostSession session(config, log.Listener());
  session.Connect();
  Await([&] { return std::filesystem::exists(attempts); }, "ssh is started");
  session.Connect();
  std::filesystem::remove(held);
  Await([&] { return !log.Error().empty(); }, "the attempt fails");
  session.Disconnect("asked to stop");
  Await([&] { return session.status().message == "asked to stop"; }, "the session settles");
  Expect(ReadFile(attempts) == "tried\n", "one attempt, not a second for the same wish:\n" + ReadFile(attempts));
}

void TestReconnectPauses() {
  using namespace std::chrono_literals;
  remote::ReconnectPace pace(1s, 30s);
  remote::ReconnectPace::Clock::time_point now{};
  const auto lost_after = [&](std::chrono::seconds up) {
    pace.LinkUp(now);
    now += up;
    return pace.PauseAfterLoss(now);
  };
  Expect(lost_after(1s) == 0s, "a first loss is reconnected at once");
  Expect(lost_after(1s) == 1s && lost_after(1s) == 2s && lost_after(29s) == 4s,
         "links that do not last are waited for longer each time");
  for (int i = 0; i < 4; ++i) {
    (void)lost_after(1s);
  }
  Expect(lost_after(1s) == 30s, "up to the longest pause");
  Expect(lost_after(30s) == 0s, "a link that lasted starts over");
  Expect(lost_after(1s) == 1s, "and counts from there");
  pace.Restart();
  Expect(lost_after(1s) == 0s, "so does a reconnect the user asked for");
}

void TestALinkThatDiesAsSoonAsItIsUpIsNotReconnectedWithoutAPause() {
  FakeHost host;
  RemoteHostSession* live = nullptr;
  std::atomic<int> links{0};
  std::mutex mutex;
  std::vector<State> between_second_and_third;
  std::string shown_while_offline;
  RemoteHostSession session(host.Config(), [&](const RemoteHostSession::Status& status) {
    if (status.state == State::Ready) {
      if (links.fetch_add(1) < 2) {
        live->connection()->client()->peer().Fail("the server broke the protocol");
      }
      return;
    }
    if (links.load() == 2) {
      std::lock_guard lock(mutex);
      between_second_and_third.push_back(status.state);
      if (status.state == State::Offline && !status.error.empty()) {
        shown_while_offline = status.error;
      }
    }
  });
  live = &session;
  session.Connect();
  Await([&] { return links.load() == 3; }, "it keeps trying");
  std::lock_guard lock(mutex);
  Expect(std::ranges::count(between_second_and_third, State::Offline) > 0,
         "a second link lost at once is waited for, not replaced in a loop");
  Expect(shown_while_offline.find("the server broke the protocol") != std::string::npos,
         "and the wait says why it was lost: " + shown_while_offline);
}

void TestAReconnectAskedForWhileOfflineKeepsRetrying() {
  FakeHost host;
  StateLog log;
  const std::filesystem::path down = host.home / "down";
  RemoteHostSession::Config config = host.Config();
  config.ssh.insert(config.ssh.begin(), {"sh", "-c", "[ ! -e \"$0\" ] || exit 255; exec \"$@\"", down.string()});
  config.min_backoff = std::chrono::hours(1);
  config.max_backoff = std::chrono::hours(1);
  RemoteHostSession session(config, log.Listener());
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
  WriteFile(down, "");
  session.connection()->client()->peer().Fail("simulated link death");
  AwaitState(session, State::Offline, "the host cannot be reached");
  const std::size_t asked_at = log.Count();
  session.Connect();
  Await([&] { return log.TriedSince(asked_at) && session.status().state == State::Offline; },
        "the asked attempt fails too, and the session goes on waiting to try again");
}

void TestAnUploadCutShortKeepsTheServerThatWorks() {
  TemporaryDirectory home;
  const std::filesystem::path installed =
      home.path() / std::string(remote::ServerInstallDirectory()) / "microide-server";
  WriteFile(installed, "the server that works");
  const platform::SubprocessResult result = platform::RunSubprocess(
      {"sh", "-c", std::string(remote::ServerInstallScript()), std::string(remote::ServerInstallDirectory()), "100"},
      platform::SubprocessOptions{.stdin_text = "half of it",
                                  .environment_overrides = {{"HOME", home.path().string()}},
                                  .timeout_ms = 20000});
  Expect(!result.success() && result.stderr_text.find("cut short") != std::string::npos,
         "an upload that ends early is an error: " + result.stderr_text);
  Expect(ReadFile(installed) == "the server that works", "and leaves the installed server alone");
  Expect(std::distance(std::filesystem::directory_iterator(installed.parent_path()), {}) == 1,
         "with no staging file beside it");
}

void TestAReconnectRequestDoesNotHideALinkThatDied() {
  FakeHost host;
  RemoteHostSession* live = nullptr;
  std::atomic<bool> first_ready_taken{false};
  std::atomic<bool> first_link_failed{false};
  std::shared_ptr<remote::RemoteServerClient> first_client;
  RemoteHostSession session(host.Config(), [&](const RemoteHostSession::Status& status) {
    if (status.state != State::Ready || first_ready_taken.exchange(true)) {
      return;
    }
    first_client = live->connection()->client();
    first_client->peer().Fail("simulated link death");
    first_link_failed.store(true);
    live->Connect();
  });
  live = &session;
  session.Connect();
  Await([&] { return first_link_failed.load(); },
        "ready once");
  Await([&] {
    const auto client = session.connection()->client();
    return session.status().state == State::Ready && client != nullptr && client->connected();
  }, "a reconnect asked for as the link dies still leaves the session on a live connection");
  Expect(session.connection()->client() != first_client, "over a new connection");
}

void TestPortForwardsRideTheMasterAndSurviveANewOne() {
  FakeHost host;
  StateLog log;
  RemoteHostSession session(host.Config(), log.Listener());
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
  std::string error;
  const auto forward = session.ForwardPort(39217, &error);
  Expect(forward.has_value() && forward->host_port == 39217 && forward->local_port != 0,
         "the port is forwarded: " + error);
  const std::filesystem::path held = session.control_path().string() + ".forwards";
  const std::string spec = forward.has_value()
                               ? "127.0.0.1:" + std::to_string(forward->local_port) + ":localhost:39217"
                               : std::string();
  Expect(ReadFile(held) == spec + "\n", "the master holds it: '" + ReadFile(held) + "'");
  Expect(session.ForwardPort(39217, &error) == forward && ReadFile(held) == spec + "\n",
         "asking again answers the same address and adds no second listener");

  std::filesystem::remove(session.control_path());
  session.connection()->client()->peer().Fail("simulated link death");
  Await([&] { return log.Saw(State::Reconnecting); },
        "the session reconnects");
  AwaitState(session, State::Ready, [&] { return "ready again: " + log.Error(); });
  Expect(ReadFile(held) == spec + "\n", "the new master forwards it too: '" + ReadFile(held) + "'");

  session.Disconnect();
  AwaitState(session, State::Disconnected, "disconnected");
  Expect(ReadFile(held).empty(), "no listener while disconnected: '" + ReadFile(held) + "'");
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "ready once more: " + log.Error(); });
  Expect(ReadFile(held) == spec + "\n", "and forwarded again: '" + ReadFile(held) + "'");

  const std::filesystem::path refuses = session.control_path().string() + ".refuses-cancel";
  WriteFile(refuses, "");
  Expect(!session.CancelForward(39217, &error) && session.forwards().size() == 1 && ReadFile(held) == spec + "\n",
         "a cancel the master refuses is a failure, and the port stays listed as the open one it is");
  std::filesystem::remove(refuses);
  Expect(session.CancelForward(39217, &error), "cancel: " + error);
  Expect(ReadFile(held).empty() && session.forwards().empty(), "and it is gone from both");
  Expect(!session.CancelForward(39217, &error), "a port that is not forwarded is refused");
}

void TestPortForwardsAreTheHosts() {
  FakeHost host;
  StateLog log_a;
  StateLog log_b;
  RemoteHostSession::Config config = host.Config();
  config.forwards = std::make_shared<remote::HostPortForwards>();
  RemoteHostSession a(config, log_a.Listener());
  RemoteHostSession b(config, log_b.Listener());
  a.Connect();
  AwaitState(a, State::Ready, [&] { return "a is ready: " + log_a.Error(); });
  b.Connect();
  AwaitState(b, State::Ready, [&] { return "b is ready: " + log_b.Error(); });
  std::string error;
  const auto forward = a.ForwardPort(39219, &error);
  Expect(forward.has_value(), "a forwards the port: " + error);
  Expect(b.forwards().size() == 1 && b.ForwardPort(39219, &error) == forward,
         "b knows it: the same address, no second listener");
  const std::filesystem::path held = a.control_path().string() + ".forwards";
  const std::string spec = forward.has_value()
                               ? "127.0.0.1:" + std::to_string(forward->local_port) + ":localhost:39219\n"
                               : std::string();
  a.Disconnect();
  AwaitState(a, State::Disconnected, "a disconnects");
  Expect(ReadFile(held) == spec, "b still holds the host, so the port stays up: '" + ReadFile(held) + "'");
  b.Disconnect();
  AwaitState(b, State::Disconnected, "b disconnects");
  Expect(ReadFile(held).empty(), "the last one closes it: '" + ReadFile(held) + "'");
  Expect(a.forwards().size() == 1, "and the list is kept for the next connection");
}

void TestSshConfigHostsFollowsIncludesAndSkipsPatterns() {
  TemporaryDirectory temp;
  const std::filesystem::path ssh = temp.path() / ".ssh";
  WriteFile(ssh / "config",
            "# personal\n"
            "Host worky build-box\n"
            "  HostName 10.0.0.7\n"
            "Host *.internal !bastion gw?\n"
            "  User me\n"
            "Include config.d/*\n"
            "include=\"~/.ssh/extra\"\n"
            "Host worky\n"
            "Host -oProxyCommand=x\n");
  WriteFile(ssh / "config.d" / "b-work", "Host db\nHost cache\n");
  WriteFile(ssh / "config.d" / "a-home", "Host nas\n");
  WriteFile(ssh / "extra", "Host  =  pi\n");
  const std::vector<std::string> hosts = remote::SshConfigHosts(ssh / "config", ssh);
  const std::vector<std::string> expected = {"worky", "build-box", "nas", "db", "cache", "pi"};
  std::string got;
  for (const std::string& host : hosts) {
    got += host + " ";
  }
  Expect(hosts == expected, "aliases in file order, includes in name order, no patterns, no "
                            "duplicates, nothing ssh would read as an option: " + got);
  Expect(remote::SshConfigHosts(ssh / "missing", ssh).empty(), "no config, no hosts");
}

void TestHostProcessSurvivesAReconnectAndEndsOnDisconnect() {
  FakeHost host;
  StateLog log;
  RemoteHostSession session(host.Config(), log.Listener());
  session.Connect();
  AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
  const remote::RemoteProcessLauncher launcher(session.connection(), remote::RemotePathMap({}, {}),
                                               {.description = "fake-host"});
  platform::AsyncSubprocess process;
  Expect(launcher.StartAsync(process, {"cat"}, {}, {}), "a host process starts");
  const auto read_line = [&](std::string_view expected) {
    std::string got;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (got.find(expected) == std::string::npos && std::chrono::steady_clock::now() < deadline) {
      if (auto chunk = process.Read(4096, 100)) {
        got += *chunk;
      }
    }
    return got.find(expected) != std::string::npos;
  };
  Expect(process.Write("one\n") && read_line("one"), "it echoes before the drop");
  session.connection()->client()->peer().Fail("simulated link death");
  Await([&] { return log.Saw(State::Reconnecting); },
        "the link is down");
  Expect(process.Write("two\n"), "the consumer can still write during the outage");
  AwaitState(session, State::Ready, [&] { return "ready again: " + log.Error(); });
  Expect(read_line("two"), "what was written during the outage reached the same process");
  Expect(process.IsRunning(), "the host process survived the reconnect");
  session.Disconnect();
  Await([&] { return !process.IsRunning(); },
        "a Disconnect ends it");
}

constexpr remote::ClientTeardownLimits kWaitsForTheHost{
    .flush = {.stall = std::chrono::minutes(10), .total = std::chrono::minutes(10)}};
constexpr int kMoreAcksThanTheLinkHolds = 40000;

struct SessionWithAQueuedClose {
  FakeHost host;
  StateLog log;
  std::unique_ptr<RemoteHostSession> session;
  terminal::TerminalSession terminal;
  std::uint64_t handle = 0;

  explicit SessionWithAQueuedClose(int acks_before_the_close) {
    host.GateRequests();
    RemoteHostSession::Config config = host.Config();
    config.teardown = kWaitsForTheHost;
    config.heartbeat.interval_ms = std::chrono::milliseconds(kWaitsForTheHost.flush.total).count();
    session = std::make_unique<RemoteHostSession>(std::move(config), log.Listener());
    session->Connect();
    AwaitState(*session, State::Ready, [&] { return "ready: " + log.Error(); });
    const auto client = session->connection()->client();
    TerminalSessionTestAccess::Reset(terminal, 24, 80);
    const auto channel = remote::RemoteTerminalChannel::Open(
        client, terminal::HostTerminalSource::OpenRequest{.shell = {"sh"}}, terminal,
        [](const std::filesystem::path& path) { return path; });
    Expect(channel != nullptr, "a host terminal opens");
    TerminalSessionTestAccess::EnterHostMode(terminal, channel);
    Await([&] { return channel->handle() != 0; },
          "it is answered");
    handle = channel->handle();

    host.HoldRequests();
    util::JsonObject ack;
    ack["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
    ack["bytes"] = util::JsonValue(static_cast<std::int64_t>(0));
    const util::JsonValue params(std::move(ack));
    for (int i = 0; i < acks_before_the_close; ++i) {
      client->peer().Notify(remote::method::kTermAck, params);
    }
    channel->Leave(terminal::HostLeave::End);
    TerminalSessionTestAccess::EnterHostMode(terminal, nullptr);
  }

  void ExpectTheCloseIsStillQueued() const {
    Expect(session->connection()->client()->peer().unwritten() > 0,
           "the host reads nothing, so the close of the terminal is still queued");
  }

  enum class Close { Arrived, Lost };
  Close CloseOnceTheHostSeesTheClientGo() const {
    Close result = Close::Lost;
    Await([&] {
      const auto rows = HostTerminals(host);
      const remote::ServerTerminal* row = Listed(rows, handle);
      result = row == nullptr ? Close::Arrived : Close::Lost;
      return row == nullptr || row->clients == 0;
    }, "the host sees the client go");
    return result;
  }
};

void TestASessionThatEndsSendsWhatWasQueuedFirst() {
  SessionWithAQueuedClose queued(kMoreAcksThanTheLinkHolds);
  queued.ExpectTheCloseIsStillQueued();
  std::atomic<bool> ending{false};
  std::thread quit([&] {
    ending = true;
    queued.session.reset();
  });
  Await([&] { return ending.load(); },
        "the session ends, as at a quit");
  queued.host.ReleaseRequests();
  quit.join();
  Expect(queued.CloseOnceTheHostSeesTheClientGo() == SessionWithAQueuedClose::Close::Arrived,
         "the terminal closed before the session ended is closed on the host");
}

void TestASessionThatEndsWaitsForItsCommandToCarryWhatItTook() {
  SessionWithAQueuedClose queued(0);
  auto client = queued.session->connection()->client();
  std::thread end([&] { queued.session.reset(); });
  Await([&] { return client->peer().closed(); },
        "the client gave its command everything and dropped the link");
  client.reset();
  queued.host.ReleaseRequests();
  end.join();
  Expect(queued.CloseOnceTheHostSeesTheClientGo() == SessionWithAQueuedClose::Close::Arrived,
         "the close the command still held when the link was dropped reaches the host");
}

void TestASessionToldToEndSendsWhatWasQueuedWithoutBeingDestroyed() {
  SessionWithAQueuedClose queued(kMoreAcksThanTheLinkHolds);
  queued.ExpectTheCloseIsStillQueued();
  const auto client = queued.session->connection()->client();
  std::atomic<bool> ending{false};
  std::thread quit([&] {
    ending = true;
    queued.session->EndBy(std::chrono::steady_clock::now() + std::chrono::hours(1));
  });
  Await([&] { return ending.load(); }, "the session is told to end, as at a quit that destroys nothing");
  queued.host.ReleaseRequests();
  quit.join();
  Expect(client->peer().closed(), "its link has ended once the call returns");
  Expect(queued.CloseOnceTheHostSeesTheClientGo() == SessionWithAQueuedClose::Close::Arrived,
         "the terminal closed before the quit is closed on the host");
}

void TestASessionThatEndsAtAQuitGivesUpOnItsCommandWhenTheQuitDoes() {
  SessionWithAQueuedClose queued(0);
  queued.session->EndBy(std::chrono::steady_clock::now());
  queued.session.reset();
  Expect(queued.CloseOnceTheHostSeesTheClientGo() == SessionWithAQueuedClose::Close::Lost,
         "a command that carried nothing until the quit's deadline is ended with what it held");
}

void TestASessionThatEndsAtAQuitGivesUpWhenTheQuitDoes() {
  SessionWithAQueuedClose queued(kMoreAcksThanTheLinkHolds);
  queued.ExpectTheCloseIsStillQueued();
  queued.session->EndBy(std::chrono::steady_clock::now());
  queued.session.reset();
  Expect(queued.CloseOnceTheHostSeesTheClientGo() == SessionWithAQueuedClose::Close::Lost,
         "a link that carried nothing until the quit's deadline leaves the terminal on the host, with no client");
}

void TestABrokenServerCommandFailsFastWithAReason() {
  FakeHost host;
  StateLog log;
  RemoteHostSession::Config config = host.Config();
  config.server_command = "no-such-microide-server";
  RemoteHostSession session(config, log.Listener());
  const auto started = std::chrono::steady_clock::now();
  session.Connect();
  Await([&] { return !log.Error().empty(); },
        "the attempt reports an error");
  Expect(std::chrono::steady_clock::now() - started < std::chrono::seconds(5),
         "promptly: the server's exit is the answer, not a timeout");
  Expect(session.status().state == State::Disconnected, "and ends Disconnected");
  Expect(!log.Saw(State::Installing), "a configured server command is never overwritten by install");
  Expect(log.Error().find("remote.server_command") != std::string::npos,
         "the error names the setting to fix: " + log.Error());
}

void TestAServerThatRefusesTheHelloIsNotWaitedForToExit() {
  FakeHost host;
  StateLog log;
  std::string refusal;
  Expect(remote::AppendFrame(refusal, remote::FrameType::Response, remote::Lane::Interactive, 1,
                             R"({"error":{"code":-32000,"message":"too tired"}})"),
         "the refusal is a frame");
  WriteFile(host.home / "refusal", refusal);
  const std::filesystem::path server = host.home / "refuses";
  WriteFile(server, "#!/bin/sh\ncat \"" + (host.home / "refusal").string() + "\"\nexec cat > /dev/null\n");
  std::filesystem::permissions(server, std::filesystem::perms::owner_all);
  RemoteHostSession::Config config = host.Config();
  config.server_command = server.string();
  RemoteHostSession session(config, log.Listener());
  const auto started = std::chrono::steady_clock::now();
  session.Connect();
  Await([&] { return !log.Error().empty(); }, "the attempt reports an error");
  Expect(std::chrono::steady_clock::now() - started < std::chrono::seconds(5),
         "at once: the answer is the reason, and the server stays until it is hung up on");
  Expect(log.Error() == "too tired", "in the server's words: " + log.Error());
}

void TestSocketDirAndBackfillBoundReachTheServer() {
  FakeHost host;
  StateLog log;
  const std::filesystem::path socket_dir = host.dir.scratch() / "s";
  RemoteHostSession::Config config = host.Config();
  config.server_socket_dir = socket_dir.string();
  config.backfill_inflight_bytes = 200 * 1024;
  config.max_manifest_files = 123'456;
  {
    RemoteHostSession session(config, log.Listener());
    session.Connect();
    AwaitState(session, State::Ready, [&] { return "ready: " + log.Error(); });
    Expect(std::filesystem::exists(remote::ServerSocketPath(socket_dir)),
           "the server bound its socket in the configured directory");
    const auto client = session.connection()->client();
    Expect(client->hello().settings.backfill_inflight_bytes == 200 * 1024,
           "the server echoes the bound it applied");
    Expect(client->peer().bulk_window() == 200 * 1024, "and the client pins the same window");
    Expect(client->hello().settings.max_manifest_files == 123'456,
           "remote.max_manifest_files travels in the hello and the server echoes the cap it applied");
    session.Disconnect();
  }
  (void)platform::RunSubprocess({ServerBinary(), "stop", "--socket-dir", socket_dir.string()},
                                platform::SubprocessOptions{.timeout_ms = 10000});

  StateLog bad_log;
  config.server_socket_dir = "/tmp/x; rm -rf ~";
  RemoteHostSession refused(config, bad_log.Listener());
  refused.Connect();
  Await([&] { return !bad_log.Error().empty(); },
        "an unsafe socket directory is refused");
  Expect(bad_log.Error().find("remote.server_socket_dir") != std::string::npos,
         "naming the setting: " + bad_log.Error());
}

void TestConcurrentInstallsOnOneHostAllSucceed() {
  TemporaryDirectory home;
  const std::string binary(64 * 1024, 'b');
  std::vector<std::thread> installs;
  std::atomic<int> failures{0};
  std::mutex errors_mutex;
  std::string errors;
  for (int i = 0; i < 8; ++i) {
    installs.emplace_back([&] {
      const platform::SubprocessResult result = platform::RunSubprocess(
          {"sh", "-c", std::string(remote::ServerInstallScript()), std::string(remote::ServerInstallDirectory()),
           std::to_string(binary.size())},
          platform::SubprocessOptions{.stdin_text = binary,
                                      .environment_overrides = {{"HOME", home.path().string()}},
                                      .timeout_ms = 20000});
      if (!result.success()) {
        ++failures;
        std::lock_guard lock(errors_mutex);
        errors += result.stderr_text;
      }
    });
  }
  for (std::thread& install : installs) {
    install.join();
  }
  Expect(failures == 0, "every concurrent install succeeds: " + errors);
  const std::filesystem::path dir = home.path() / std::string(remote::ServerInstallDirectory());
  Expect(ReadFile(dir / "microide-server") == binary, "the installed binary is whole");
  Expect((std::filesystem::status(dir / "microide-server").permissions() & std::filesystem::perms::owner_exec) !=
             std::filesystem::perms::none,
         "and executable");
  std::size_t entries = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    (void)entry;
    ++entries;
  }
  Expect(entries == 1, "no staging file is left behind: " + std::to_string(entries) + " entries");
}

}

void RegisterRemoteHostSessionTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteHostSession/AReconnectAskedForWhileOfflineKeepsRetrying",
          TestAReconnectAskedForWhileOfflineKeepsRetrying);
  AddTest(tests, "RemoteHostSession/AnUploadCutShortKeepsTheServerThatWorks",
          TestAnUploadCutShortKeepsTheServerThatWorks);
  AddTest(tests, "RemoteServerCommand/TheServerChainIsOneShellCommand", TestTheServerChainIsOneShellCommand);
  AddTest(tests, "RemoteHostSession/TheShownInstallCommandInstallsWhenPasted",
          TestTheShownInstallCommandInstallsWhenPasted);
  AddTest(tests, "RemoteHostSession/ConcurrentInstallsOnOneHostAllSucceed",
          TestConcurrentInstallsOnOneHostAllSucceed);
  AddTest(tests, "RemoteHostSession/HostTargetsAreValidatedBeforeAnythingRuns",
          TestHostTargetsAreValidatedBeforeAnythingRuns);
  AddTest(tests, "RemoteHostSession/SshConfigHostsFollowsIncludesAndSkipsPatterns",
          TestSshConfigHostsFollowsIncludesAndSkipsPatterns);
  AddTest(tests, "RemoteHostSession/AMasterThatBreaksAfterItsProbeIsReplaced",
          TestAMasterThatBreaksAfterItsProbeIsReplaced);
  AddTest(tests, "RemoteHostSession/SocketDirAndBackfillBoundReachTheServer",
          TestSocketDirAndBackfillBoundReachTheServer);
  AddTest(tests, "RemoteHostSession/InstallPicksTheBinaryForTheHostsArchitecture",
          TestInstallPicksTheBinaryForTheHostsArchitecture);
  AddTest(tests, "RemoteHostSession/AnOlderServerGetsTheNewBinaryBesideIt",
          TestAnOlderServerGetsTheNewBinaryBesideIt);
  AddTest(tests, "RemoteHostSession/TheServerInstallsUnderHomeWhereverTheSessionStarts",
          TestTheServerInstallsUnderHomeWhereverTheSessionStarts);
  AddTest(tests, "RemoteHostSession/FirstConnectInstallsTheServerAndReachesReady",
          TestFirstConnectInstallsTheServerAndReachesReady);
  AddTest(tests, "RemoteHostSession/TheClientsOwnServerVariablesDoNotReachTheHost",
          TestTheClientsOwnServerVariablesDoNotReachTheHost);
  AddTest(tests, "RemoteHostSession/NeedsAuthWaitsForTheInteractiveMaster",
          TestNeedsAuthWaitsForTheInteractiveMaster);
  AddTest(tests, "RemoteHostSession/AMasterWhoseLinkDiedIsReplaced",
          TestAMasterWhoseLinkDiedIsReplaced);
  AddTest(tests, "RemoteHostSession/AFrozenMasterTheSessionUsedIsEndedAndReplaced",
          TestAFrozenMasterTheSessionUsedIsEndedAndReplaced);
  AddTest(tests, "RemoteHostSession/AFrozenMasterTheSessionDidNotRecordIsLeftAlone",
          TestAFrozenMasterTheSessionDidNotRecordIsLeftAlone);
  AddTest(tests, "RemoteHostSession/LinkDeathReconnectsAndTerminalsResume",
          TestLinkDeathReconnectsAndTerminalsResume);
  AddTest(tests, "RemoteHostSession/AConnectAskedForDuringTheFirstAttemptIsThatAttempt",
          TestAConnectAskedForDuringTheFirstAttemptIsThatAttempt);
  AddTest(tests, "RemoteHostSession/ReconnectPauses", TestReconnectPauses);
  AddTest(tests, "RemoteHostSession/AServerThatRefusesTheHelloIsNotWaitedForToExit",
          TestAServerThatRefusesTheHelloIsNotWaitedForToExit);
  AddTest(tests, "RemoteHostSession/ALinkThatDiesAsSoonAsItIsUpIsNotReconnectedWithoutAPause",
          TestALinkThatDiesAsSoonAsItIsUpIsNotReconnectedWithoutAPause);
  AddTest(tests, "RemoteHostSession/AReconnectRequestDoesNotHideALinkThatDied",
          TestAReconnectRequestDoesNotHideALinkThatDied);
  AddTest(tests, "RemoteHostSession/HostProcessSurvivesAReconnectAndEndsOnDisconnect",
          TestHostProcessSurvivesAReconnectAndEndsOnDisconnect);
  AddTest(tests, "RemoteHostSession/PortForwardsRideTheMasterAndSurviveANewOne",
          TestPortForwardsRideTheMasterAndSurviveANewOne);
  AddTest(tests, "RemoteHostSession/PortForwardsAreTheHosts", TestPortForwardsAreTheHosts);
  AddTest(tests, "RemoteHostSession/ASessionThatEndsSendsWhatWasQueuedFirst",
          TestASessionThatEndsSendsWhatWasQueuedFirst);
  AddTest(tests, "RemoteHostSession/ASessionThatEndsWaitsForItsCommandToCarryWhatItTook",
          TestASessionThatEndsWaitsForItsCommandToCarryWhatItTook);
  AddTest(tests, "RemoteHostSession/ASessionToldToEndSendsWhatWasQueuedWithoutBeingDestroyed",
          TestASessionToldToEndSendsWhatWasQueuedWithoutBeingDestroyed);
  AddTest(tests, "RemoteHostSession/ASessionThatEndsAtAQuitGivesUpOnItsCommandWhenTheQuitDoes",
          TestASessionThatEndsAtAQuitGivesUpOnItsCommandWhenTheQuitDoes);
  AddTest(tests, "RemoteHostSession/ASessionThatEndsAtAQuitGivesUpWhenTheQuitDoes",
          TestASessionThatEndsAtAQuitGivesUpWhenTheQuitDoes);
  AddTest(tests, "RemoteHostSession/ABrokenServerCommandFailsFastWithAReason",
          TestABrokenServerCommandFailsFastWithAReason);
}

}
