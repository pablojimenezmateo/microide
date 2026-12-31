#include "TestSupport.h"
#include "RemoteServerTestSupport.h"
#include "support/SocketPair.h"

#include "platform/AsyncSubprocess.h"
#include "platform/Subprocess.h"
#include "platform/UnixSocket.h"
#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteFrame.h"
#include "project/remote/RemotePeer.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "server/ServerLogLine.h"
#include "project/remote/RemoteServerPaths.h"
#include "project/remote/RemoteWorkspace.h"
#include "server/GitStatusSampler.h"
#include "server/ListeningPorts.h"
#include "server/ProcessTable.h"
#include "support/TestPaths.h"
#include "util/JsonValue.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <condition_variable>
#include <map>
#include <regex>
#include <set>
#include <ctime>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/inet_diag.h>
#include <linux/netlink.h>
#include <linux/sock_diag.h>
#include <netinet/tcp.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;

class ShortTempDir {
 public:
  ShortTempDir() {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "mis.XXXXXX").string();
    std::vector<char> buffer(pattern.begin(), pattern.end());
    buffer.push_back('\0');
    Expect(::mkdtemp(buffer.data()) != nullptr, "mkdtemp");
    path_ = buffer.data();
  }
  ~ShortTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

platform::SubprocessResult RunServer(const std::vector<std::string>& args) {
  std::vector<std::string> argv = {ServerBinary()};
  argv.insert(argv.end(), args.begin(), args.end());
  return platform::RunSubprocess(argv, platform::SubprocessOptions{.timeout_ms = 20000});
}

unsigned Mode(const std::filesystem::path& path) {
  struct stat st{};
  ::lstat(path.c_str(), &st);
  return st.st_mode & 07777u;
}

void TestSocketDirIsCreatedPrivateAndBadModesAreRefused() {
  ShortTempDir temp;
  const std::filesystem::path dir = temp.path() / "a" / "server";
  std::string error;
  Expect(remote::EnsureServerSocketDir(dir, &error), "a missing directory is created: " + error);
  Expect(Mode(dir) == 0700 && Mode(dir.parent_path()) == 0700, "created mode 0700");

  const std::filesystem::path loose = temp.path() / "loose";
  std::filesystem::create_directory(loose);
  ::chmod(loose.c_str(), 0770);
  Expect(!remote::EnsureServerSocketDir(loose, &error), "a 0770 directory is refused");
  Expect(error.find("0770") != std::string::npos && error.find("0700") != std::string::npos &&
             error.find(loose.string()) != std::string::npos,
         "the refusal names the directory, its mode and the expected one: " + error);
  Expect(Mode(loose) == 0770, "and leaves it as it was");
}

void TestSymlinkedComponentIsRefusedByName() {
  ShortTempDir temp;
  std::filesystem::create_directory(temp.path() / "real");
  std::filesystem::create_directory_symlink(temp.path() / "real", temp.path() / "link");
  std::string error;
  Expect(!remote::EnsureServerSocketDir(temp.path() / "link" / "server", &error),
         "a path through a symlink is refused");
  Expect(error.find((temp.path() / "link").string()) != std::string::npos &&
             error.find("symlink") != std::string::npos,
         "naming the symlinked component: " + error);
  Expect(!remote::EnsureServerSocketDir(temp.path() / std::string(120, 'x'), &error) &&
             error.find("AF_UNIX") != std::string::npos,
         "a socket path over the AF_UNIX limit is refused up front");
}

void TestAttachEndsWithWhyTheServerDidNotStart() {
  ShortTempDir temp;
  const std::filesystem::path dir = temp.path() / std::string(120, 'x');
  const auto attached = RunServer({"attach", "--socket-dir", dir.string()});
  std::string_view said = attached.stderr_text;
  while (!said.empty() && said.back() == '\n') {
    said.remove_suffix(1);
  }
  const std::string_view last = said.substr(said.rfind('\n') == std::string_view::npos ? 0 : said.rfind('\n') + 1);
  Expect(!attached.success() && last.find("AF_UNIX limit") != std::string_view::npos,
         "the last line, the one a client shows, says why: '" + std::string(said) + "'");
}

void TestSessionSurvivalReadsLogindAndLinger() {
  TemporaryDirectory root;
  WriteFile(root.path() / "etc/systemd/logind.conf", "[Login]\n#KillUserProcesses=yes\nKillUserProcesses=no\n");
  Expect(!remote::ReadSessionSurvival(root.path(), "alice").kill_user_processes, "main file: no");
  WriteFile(root.path() / "etc/systemd/logind.conf.d/50-kill.conf", "[Login]\nKillUserProcesses = yes\n");
  WriteFile(root.path() / "etc/systemd/logind.conf.d/10-early.conf", "[Login]\nKillUserProcesses=no\n");
  Expect(remote::ReadSessionSurvival(root.path(), "alice").kill_user_processes,
         "the last drop-in in lexical order wins");
  WriteFile(root.path() / "etc/systemd/logind.conf.d/90-other.conf", "[Other]\nKillUserProcesses=no\n");
  Expect(remote::ReadSessionSurvival(root.path(), "alice").kill_user_processes,
         "a key outside [Login] does not count");
  Expect(!remote::ReadSessionSurvival(root.path(), "alice").linger, "no linger file");
  WriteFile(root.path() / "var/lib/systemd/linger/alice", "");
  Expect(remote::ReadSessionSurvival(root.path(), "alice").linger, "linger file present");
  Expect(!remote::ReadSessionSurvival(root.path(), "../alice").linger, "a user name is not a path");
}

struct Client {
  remote::RemotePeer peer;
  bool Connect(const std::filesystem::path& socket_dir) {
    const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(socket_dir));
    return fd >= 0 && peer.Start(fd, fd, {});
  }
  std::optional<util::JsonValue> Ask(std::string_view method, const util::JsonValue& params,
                                     std::optional<remote::RemotePeer::RpcError>* error = nullptr) {
    std::mutex mutex;
    std::optional<util::JsonValue> answer;
    std::optional<remote::RemotePeer::RpcError> rpc_error;
    std::atomic<bool> done{false};
    peer.Request(method, params, remote::Lane::Interactive,
                 [&](std::optional<util::JsonValue> result,
                     std::optional<remote::RemotePeer::RpcError> e) {
                   std::lock_guard lock(mutex);
                   answer = std::move(result);
                   rpc_error = std::move(e);
                   done = true;
                 });
    Expect(WaitUntil([&]() { return done.load(); }, std::chrono::seconds(10)), "answered");
    std::lock_guard lock(mutex);
    if (error != nullptr) {
      *error = rpc_error;
    }
    return answer;
  }
};

util::JsonValue Hello(std::string_view root, std::int64_t protocol = remote::kProtocolVersion,
                      std::int64_t min_protocol = remote::kMinProtocolVersion) {
  return remote::ToJson(remote::HelloRequest{
      .protocol = protocol, .min_protocol = min_protocol, .release = "test", .root = std::string(root)});
}

void TestConcurrentCallersCreateTheSocketDirTogether() {
  for (int round = 0; round < 20; ++round) {
    ShortTempDir temp;
    const std::filesystem::path dir = temp.path() / "a" / "b" / "s";
    std::atomic<int> ok{0};
    std::vector<std::thread> callers;
    for (int i = 0; i < 8; ++i) {
      callers.emplace_back([&] {
        std::string error;
        if (remote::EnsureServerSocketDir(dir, &error)) {
          ++ok;
        }
      });
    }
    for (std::thread& caller : callers) {
      caller.join();
    }
    Expect(ok.load() == 8, "round " + std::to_string(round) + ": every caller succeeds: " +
                               std::to_string(ok.load()) + "/8");
    Expect(Mode(dir) == 0700u, "and the directory is 0700");
  }
}

int DaemonsFor(const std::filesystem::path& dir) {
  int count = 0;
  std::error_code ec;
  for (std::filesystem::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec)) {
    const std::string pid = it->path().filename().string();
    if (pid.empty() || pid.find_first_not_of("0123456789") != std::string::npos) {
      continue;
    }
    const std::string argv = server_fixture_detail::ReadProcFile(it->path() / "cmdline");
    const std::string stat = server_fixture_detail::ReadProcFile(it->path() / "stat");
    const std::size_t close_paren = stat.rfind(')');
    const bool zombie = close_paren != std::string::npos && close_paren + 2 < stat.size() &&
                        stat[close_paren + 2] == 'Z';
    if (!zombie && argv.find(std::string("start") + '\0') != std::string::npos &&
        argv.find(dir.string() + '\0') != std::string::npos) {
      ++count;
    }
  }
  return count;
}

void TestTheFixtureSweepEndsWhatAHostTerminalRan() {
  ShortTempDir temp;
  const std::filesystem::path home = temp.path() / "h";
  std::filesystem::create_directories(home);
  platform::AsyncSubprocess program;
  Expect(program.Start({"env", "HOME=" + home.string(), "sleep", "60"}), "a program starts on the host");
  const std::filesystem::path cmdline = "/proc/" + std::to_string(program.pid()) + "/cmdline";
  Expect(WaitUntil([&] { return server_fixture_detail::ReadProcFile(cmdline).starts_with("sleep"); },
                   std::chrono::seconds(5), std::chrono::milliseconds(5)),
         "it runs, naming nothing of the fixture");
  server_fixture_detail::KillProcessesUnder(temp.path());
  Expect(WaitUntil([&] { return !program.IsRunning(); }, std::chrono::seconds(5), std::chrono::milliseconds(10)),
         "the sweep ends it");
}

void TestConcurrentStartsLeaveOneDaemon() {
  ShortTempDir temp;
  const std::filesystem::path dir = temp.path() / "s";
  std::vector<std::thread> starters;
  std::atomic<int> succeeded{0};
  std::mutex failures_mutex;
  std::string failures;
  for (int i = 0; i < 6; ++i) {
    starters.emplace_back([&] {
      const platform::SubprocessResult result =
          RunServer({"start", "--on-demand", "--socket-dir", dir.string(), "--idle-timeout-ms", "60000"});
      if (result.success()) {
        ++succeeded;
      } else {
        std::lock_guard lock(failures_mutex);
        failures += " [" + result.stdout_text + result.stderr_text + "]";
      }
    });
  }
  for (std::thread& starter : starters) {
    starter.join();
  }
  Expect(succeeded.load() == 6, "every start answers: " + std::to_string(succeeded.load()) + failures);
  int daemons = DaemonsFor(dir);
  for (int i = 0; i < 100 && daemons > 1; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    daemons = DaemonsFor(dir);
  }
  Expect(daemons == 1, "one daemon serves the directory: " + std::to_string(daemons));
  Expect(RunServer({"stop", "--socket-dir", dir.string()}).success(), "and it stops");
}

void TestStartedServerServesWorkspacesAndDoesNotHoldStdio() {
  ShortTempDir temp;
  const std::filesystem::path dir = temp.path() / "s";
  const auto started = RunServer({"start", "--socket-dir", dir.string(), "--idle-timeout-ms", "50"});
  Expect(started.success() && !started.timed_out,
         "start returns, with its stdout at EOF: " + started.stdout_text + started.stderr_text);
  Expect(started.stdout_text.find("started") != std::string::npos, "and says where");

  Client a;
  Client b;
  Expect(a.Connect(dir) && b.Connect(dir), "two clients connect");
  std::optional<remote::RemotePeer::RpcError> error;
  const auto reply = a.Ask(remote::method::kServerHello, Hello("/srv/one"), &error);
  std::string why;
  const auto hello = reply.has_value() ? remote::HelloReplyFromJson(*reply, &why) : std::nullopt;
  Expect(hello.has_value() && hello->daemon_epoch.size() == 32, "a valid hello reply: " + why);
  Expect(b.Ask(remote::method::kServerHello, Hello("/srv/two")).has_value(), "second hello");

  const auto status = RunServer({"status", "--socket-dir", dir.string()});
  Expect(status.success() && status.stdout_text.find("/srv/one") != std::string::npos &&
             status.stdout_text.find("/srv/two") != std::string::npos,
         "status lists both workspaces: " + status.stdout_text);

  Client old;
  Expect(old.Connect(dir), "an old client connects");
  (void)old.Ask(remote::method::kServerHello, Hello("", 99, 99), &error);
  Expect(error.has_value() && error->code == remote::kErrorIncompatible &&
             error->message.find("test") != std::string::npos,
         "an incompatible hello is refused naming both releases");

  a.peer.Stop();
  b.peer.Stop();
  old.peer.Stop();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  Expect(::access(remote::ServerSocketPath(dir).c_str(), F_OK) == 0,
         "a hand-started server never idles out");
  const auto stopped = RunServer({"stop", "--socket-dir", dir.string()});
  Expect(stopped.success(), "stop: exit " + std::to_string(stopped.exit_code) + " " +
                                stopped.stdout_text + stopped.stderr_text);
  Expect(WaitUntil([&]() { return ::access(remote::ServerSocketPath(dir).c_str(), F_OK) != 0; },
                   std::chrono::seconds(10)),
         "stop removes the socket");
}

void TestTheNotesRootAndAProjectAtItsPathAreNotOneTree() {
  ShortTempDir temp;
  const ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  const std::filesystem::path notes = temp.path() / "data" / "microide" / "notes";
  std::filesystem::create_directories(notes);
  const std::filesystem::path dir = temp.path() / "s";
  const auto started = RunServer({"start", "--socket-dir", dir.string(), "--idle-timeout-ms", "50"});
  Expect(started.success(), "the server starts: " + started.stdout_text + started.stderr_text);
  Client project;
  Client hub;
  Expect(project.Connect(dir) && hub.Connect(dir), "two clients connect");
  Expect(project.Ask(remote::method::kServerHello, Hello(std::filesystem::canonical(notes).string())).has_value(),
         "the notes folder opens as a project");
  std::optional<remote::RemotePeer::RpcError> error;
  const auto refused = hub.Ask(remote::method::kServerHello,
                               remote::ToJson(remote::HelloRequest{.release = "test", .named_root = "notes"}), &error);
  Expect(!refused.has_value() && error.has_value() && error->code == remote::kErrorPathRefused &&
             error->message.find("as a project and as the notes folder") != std::string::npos,
         "then the same folder is not served as the notes root through the project's tree, which would list "
         "it with the project's rules: " +
             (error.has_value() ? error->message : std::string("accepted")));
  project.peer.Stop();
  hub.peer.Stop();
  const auto stopped = RunServer({"stop", "--socket-dir", dir.string()});
  Expect(stopped.success(), "stop: " + stopped.stdout_text + stopped.stderr_text);
}

void TestAttachStartsOnDemandAndTheServerIdlesOut() {
  ShortTempDir temp;
  const std::filesystem::path dir = temp.path() / "s";
  platform::AsyncSubprocess attach;
  Expect(attach.Start({ServerBinary(), "attach", "--socket-dir", dir.string(), "--idle-timeout-ms", "100"}),
         "attach starts");
  std::string request;
  remote::AppendFrame(request, remote::FrameType::Request, remote::Lane::Interactive, 1,
                      util::SerializeJson(util::JsonValue(util::JsonObject{
                          {"method", util::JsonValue(std::string(remote::method::kServerHello))},
                          {"params", Hello("/srv/attached")}})));
  Expect(attach.Write(request), "the hello goes out over attach's stdin");
  remote::FrameDecoder decoder;
  std::optional<remote::Frame> reply;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!reply.has_value() && std::chrono::steady_clock::now() < deadline) {
    const auto bytes = attach.Read(65536, 200);
    if (!bytes.has_value()) {
      break;
    }
    decoder.Feed(*bytes);
    reply = decoder.Next();
  }
  Expect(reply.has_value() && reply->type == remote::FrameType::Response && reply->id == 1,
         "the reply comes back through the relay");
  Expect(util::ParseJson(reply->payload)->HasKey("result"), "and it is a result");
  Expect(RunServer({"status", "--socket-dir", dir.string()}).stdout_text.find("/srv/attached") !=
             std::string::npos,
         "the on-demand server lists the attached workspace");

  attach.CloseStdin();
  Expect(WaitUntil([&]() { return !attach.IsRunning(); }, std::chrono::seconds(10)),
         "attach exits when its client is done");
  Expect(WaitUntil([&]() { return ::access(remote::ServerSocketPath(dir).c_str(), F_OK) != 0; },
                   std::chrono::seconds(10)),
         "the on-demand server idles out and removes its socket");
}

bool PipeTakesNoMore(int read_end) {
  const int write_end =
      ::open(("/proc/self/fd/" + std::to_string(read_end)).c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  Expect(write_end >= 0, "the pipe's other end opens");
  pollfd room{write_end, POLLOUT, 0};
  const int ready = ::poll(&room, 1, 0);
  ::close(write_end);
  return ready == 0;
}

void TestAttachDeliversWhatAClientThatStoppedReadingSaid() {
  ShortTempDir temp;
  const std::filesystem::path dir = temp.path() / "s";
  std::filesystem::create_directories(dir);
  std::filesystem::permissions(dir, std::filesystem::perms::owner_all);
  std::string error;
  const int listener = platform::ListenUnixSocket(remote::ServerSocketPath(dir), &error);
  Expect(listener >= 0, "a stand-in for the server listens: " + error);
  platform::AsyncSubprocess attach;
  Expect(attach.Start({ServerBinary(), "attach", "--socket-dir", dir.string()}), "attach starts");
  int server = -1;
  Expect(WaitUntil([&] { return (server = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK)) >= 0; },
                   std::chrono::seconds(20)),
         "and connects");

  const std::string output(64 * 1024, 'o');
  const auto keep_sending = [&] {
    while (::send(server, output.data(), output.size(), MSG_NOSIGNAL) > 0) {
    }
  };
  const std::string uneven(3000, 'u');
  Expect(::send(server, uneven.data(), uneven.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(uneven.size()),
         "the server starts with a piece that fills no whole page");
  Await(
      [&] {
        int unread = 0;
        return ::ioctl(attach.stdout_fd(), FIONREAD, &unread) == 0 && unread == static_cast<int>(uneven.size());
      },
      "attach passes that piece on by itself");
  Await(
      [&] {
        keep_sending();
        return PipeTakesNoMore(attach.stdout_fd());
      },
      "the server sends more than the client, which reads nothing, has room for");

  Expect(attach.Write("close it"), "the client says its last words");
  attach.CloseStdin();
  std::string heard;
  bool ended = false;
  Expect(WaitUntil(
             [&] {
               keep_sending();
               char buffer[256];
               const ssize_t n = ::recv(server, buffer, sizeof(buffer), 0);
               if (n > 0) {
                 heard.append(buffer, static_cast<std::size_t>(n));
               }
               ended = ended || n == 0;
               return ended;
             },
             std::chrono::seconds(20)),
         "the server hears that the client is done");
  Expect(heard == "close it", "after what it said last: '" + heard + "'");
  ::close(server);
  ::close(listener);
}

void TestAnOnDemandServerWaitsForItsFirstClient() {
  ShortTempDir temp;
  const std::filesystem::path dir = temp.path() / "s";
  const auto started =
      RunServer({"start", "--on-demand", "--socket-dir", dir.string(), "--idle-timeout-ms", "50"});
  Expect(started.success(), "start --on-demand: exit " + std::to_string(started.exit_code) + " " +
                                started.stderr_text);
  std::this_thread::sleep_for(std::chrono::milliseconds(1000));
  Expect(::access(remote::ServerSocketPath(dir).c_str(), F_OK) == 0,
         "with no client yet, the on-demand server is still there for it");
  {
    platform::AsyncSubprocess attach;
    Expect(attach.Start({ServerBinary(), "attach", "--socket-dir", dir.string(), "--idle-timeout-ms", "50"}),
           "the client attaches");
    std::string request;
    remote::AppendFrame(request, remote::FrameType::Request, remote::Lane::Interactive, 1,
                        util::SerializeJson(util::JsonValue(util::JsonObject{
                            {"method", util::JsonValue(std::string(remote::method::kServerHello))},
                            {"params", Hello("/srv/first")}})));
    Expect(attach.Write(request), "it says hello");
    remote::FrameDecoder decoder;
    std::optional<remote::Frame> reply;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!reply.has_value() && std::chrono::steady_clock::now() < deadline) {
      const auto bytes = attach.Read(65536, 200);
      if (!bytes.has_value()) {
        break;
      }
      decoder.Feed(*bytes);
      reply = decoder.Next();
    }
    Expect(reply.has_value(), "and is answered");
    attach.CloseStdin();
    Expect(WaitUntil([&]() { return !attach.IsRunning(); }, std::chrono::seconds(10)), "and goes");
  }
  Expect(WaitUntil([&]() { return ::access(remote::ServerSocketPath(dir).c_str(), F_OK) != 0; },
                   std::chrono::seconds(10)),
         "once its client has come and gone, it idles out on its timeout");
}

void TestPollingStatusDoesNotKeepAnOnDemandServerAlive() {
  ShortTempDir temp;
  const std::filesystem::path dir = temp.path() / "s";
  {
    platform::AsyncSubprocess attach;
    Expect(attach.Start({ServerBinary(), "attach", "--socket-dir", dir.string(), "--idle-timeout-ms", "400"}),
           "attach starts an on-demand server");
    Expect(WaitUntil([&]() { return ::access(remote::ServerSocketPath(dir).c_str(), F_OK) == 0; },
                     std::chrono::seconds(10)),
           "its socket appears");
    attach.CloseStdin();
    Expect(WaitUntil([&]() { return !attach.IsRunning(); }, std::chrono::seconds(10)), "attach goes");
  }
  bool gone = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!gone && std::chrono::steady_clock::now() < deadline) {
    (void)RunServer({"status", "--json", "--socket-dir", dir.string()});
    gone = ::access(remote::ServerSocketPath(dir).c_str(), F_OK) != 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  Expect(gone, "polled with status every 100 ms, the on-demand server still idles out");
}

void TestEveryServerLogLineStartsWithItsLocalTime() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path path = dir.path() / "server.log";
  Expect(WaitUntil(
             [&] {
               std::error_code error;
               return std::filesystem::file_size(path, error) > 0 && !error;
             },
             std::chrono::seconds(10)),
         "the server writes its log");
  std::ifstream log(path);
  const std::regex stamped(R"(^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2} .+)");
  std::size_t lines = 0;
  for (std::string line; std::getline(log, line);) {
    ++lines;
    Expect(std::regex_match(line, stamped), "a log line starts with the local date and time: '" + line + "'");
  }
  Expect(lines > 0, "starting the server logs at least where it listens");
  const std::time_t noon = 1'765'800'000;
  std::tm local{};
  localtime_r(&noon, &local);
  char expected[32];
  std::strftime(expected, sizeof(expected), "%Y-%m-%d %H:%M:%S", &local);
  Expect(server::TimestampedLogLine("the peer stopped reading", noon) ==
             std::string(expected) + " the peer stopped reading\n",
         "the stamp is the local time to the second, then the message, then a newline");
}

void TestWorkspaceStateIsKeptForTheNextClient() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  const std::filesystem::path other_root = dir.scratch() / "other";
  std::filesystem::create_directories(root);
  std::filesystem::create_directories(other_root);
  const auto connect = [&](const std::filesystem::path& workspace_root) {
    auto client = remote::RemoteServerClient::Create();
    const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
    std::string error;
    Expect(fd >= 0 && client->ConnectFds(fd, fd,
                                         remote::HelloRequest{.release = "test", .root = workspace_root.string()},
                                         &error),
           "connects: " + error);
    return client;
  };
  const auto put = [](remote::RemoteWorkspace& workspace, std::string key, std::string text) {
    std::promise<std::string> answered;
    workspace.PutState(std::move(key), std::move(text), [&](std::string why) { answered.set_value(std::move(why)); });
    return answered.get_future().get();
  };
  const auto get = [](remote::RemoteWorkspace& workspace, std::string key) {
    std::promise<std::pair<std::optional<std::string>, std::string>> answered;
    workspace.GetState(std::move(key), [&](std::optional<std::string> text, std::string why) {
      answered.set_value({std::move(text), std::move(why)});
    });
    return answered.get_future().get();
  };

  auto first_client = connect(root);
  const auto& capabilities = first_client->hello().capabilities;
  Expect(std::find(capabilities.begin(), capabilities.end(), remote::method::kStateCapability) != capabilities.end(),
         "the server lists the capability");
  {
    remote::RemoteWorkspace first(std::make_shared<remote::RemoteConnection>(first_client));
    Expect(!get(first, "session").first.has_value() && get(first, "session").second.empty(),
           "nothing kept yet is not an error");
    const std::string left = put(first, "session", R"({"files": ["a.cpp"]})");
    Expect(left.empty(), "a text is kept: " + left);
    Expect(get(first, "session").first == std::optional<std::string>(R"({"files": ["a.cpp"]})"),
           "and read back as it was left");
    Expect(put(first, "session", "replaced").empty() &&
               get(first, "session").first == std::optional<std::string>("replaced"),
           "a later one replaces it");
    for (const char* odd : {"../escape", "a/b", "", "UPPER", "with space"}) {
      Expect(!put(first, odd, "x").empty() && !get(first, odd).second.empty(),
             std::string("a key that is not [a-z0-9-] is refused: ") + odd);
    }
    Expect(!put(first, "big", std::string(remote::method::kMaxWorkspaceStateBytes + 1, 'x')).empty() &&
               !get(first, "big").first.has_value(),
           "a text past the cap is refused and not kept");
  }
  first_client.reset();

  auto second_client = connect(root);
  remote::RemoteWorkspace second(std::make_shared<remote::RemoteConnection>(second_client));
  Expect(get(second, "session").first == std::optional<std::string>("replaced"),
         "the next client reads what the last one left");
  auto other_client = connect(other_root);
  remote::RemoteWorkspace other(std::make_shared<remote::RemoteConnection>(other_client));
  Expect(!get(other, "session").first.has_value(), "another workspace has none of it");

  std::size_t kept = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(dir.path() / "workspace-state")) {
    if (entry.is_regular_file()) {
      ++kept;
      Expect(entry.path().filename() == "session" &&
                 (entry.status().permissions() & std::filesystem::perms::all) ==
                     (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write),
             "kept beside the socket, readable by its owner only: " + entry.path().string());
    }
  }
  Expect(kept == 1 && !std::filesystem::exists(dir.path() / "escape") &&
             !std::filesystem::exists(dir.scratch() / "escape"),
         "one file, and nothing escaped: " + std::to_string(kept));
}

void TestUploadPutsAFileOnTheHostPrivately() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "project";
  std::filesystem::create_directories(root);
  auto client = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
  std::string error;
  Expect(fd >= 0 && client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test", .root = root.string()}, &error),
         "connects: " + error);
  const auto& capabilities = client->hello().capabilities;
  Expect(std::find(capabilities.begin(), capabilities.end(), remote::method::kUploadCapability) != capabilities.end(),
         "the server lists the capability");
  remote::RemoteWorkspace workspace(std::make_shared<remote::RemoteConnection>(client));
  const auto upload = [&](std::string name, std::string_view bytes) {
    std::promise<std::pair<std::optional<std::string>, std::string>> answered;
    workspace.UploadFile(std::move(name), bytes, [&](std::optional<std::string> path, std::string why) {
      answered.set_value({std::move(path), std::move(why)});
    });
    return answered.get_future().get();
  };
  const std::string png(200 * 1024, '\x89');
  const auto [first, first_error] = upload("Screen shot.png", png);
  Expect(first.has_value(), "uploaded: " + first_error);
  const std::filesystem::path path(first.value_or(""));
  Expect(path.filename() == "Screen shot.png" && ReadFile(path) == png, "under its own name, byte for byte");
  Expect(path.parent_path().parent_path() == dir.path() / "uploads", "in the server's private uploads directory");
  Expect((std::filesystem::status(path).permissions() & std::filesystem::perms::all) ==
             (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write),
         "readable by its owner only");
  const auto [second, second_error] = upload("Screen shot.png", "other");
  Expect(second.has_value() && *second != *first && ReadFile(path) == png,
         "a second upload of the name does not overwrite the first: " + second_error);
  for (const char* odd : {"../escape", "a/b", "..", ""}) {
    const auto [refused, why] = upload(odd, "x");
    Expect(!refused.has_value() && !why.empty(), std::string("a name that is not a file name is refused: ") + odd);
  }
  Expect(!std::filesystem::exists(dir.path() / "escape") && !std::filesystem::exists(dir.scratch() / "escape"),
         "and nothing escaped");
  const std::string long_name = std::string(226, 'n') + ".png";
  const auto [long_ok, long_error] = upload(long_name, "x");
  Expect(long_ok.has_value() && std::filesystem::path(*long_ok).filename() == long_name,
         "a 230-byte name is taken: " + long_error);
  const auto [too_long, too_long_why] = upload(std::string(300, 'n'), "x");
  Expect(!too_long.has_value() && too_long_why.find("255") != std::string::npos,
         "a name past NAME_MAX is refused for its length: " + too_long_why);
}

void TestEphemeralPortRangeIsTheHosts() {
  using project::remote::PortRange;
  Expect(server::ParsePortRange("32768\t60999\n") == PortRange{.low = 32768, .high = 60999}, "the default");
  Expect(server::ParsePortRange("1024 65535") == PortRange{.low = 1024, .high = 65535}, "spaces, a wide range");
  for (const char* odd : {"", "32768", "abc def", "60999\t32768", "0\t10", "1\t70000"}) {
    Expect(!server::ParsePortRange(odd).has_value(), std::string("not a range: '") + odd + "'");
  }
  std::ifstream proc("/proc/sys/net/ipv4/ip_local_port_range");
  std::string text((std::istreambuf_iterator<char>(proc)), std::istreambuf_iterator<char>());
  if (!text.empty()) {
    Expect(server::EphemeralPortRange() == server::ParsePortRange(text), "this host's range is read: " + text);
  }
}

void TestListeningPortsParseProcNetTcp() {
  const std::string tcp =
      "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n"
      "   0: 0100007F:0BB8 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 1 1\n"
      "   1: 00000000:1F90 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 2 1\n"
      "   2: 0100007F:1F91 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1001        0 3 1\n"
      "   3: 0100007F:1F92 0100007F:D431 01 00000000:00000000 00:00000000 00000000  1000        0 4 1\n"
      "   4: 0A00000A:1F93 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 5 1\n"
      "   5: garbage\n";
  Expect((server::ParseListeningSockets(tcp, 1000) ==
          std::vector<server::Listener>{{.port = 3000, .inode = 1}, {.port = 8080, .inode = 2}}),
         "loopback and wildcard listeners of this user only, with their inodes");
  const std::string tcp6 =
      "  sl  local_address                         remote_address                        st ...\n"
      "   0: 00000000000000000000000001000000:1538 00000000000000000000000000000000:0000 0A "
      "00000000:00000000 00:00000000 00000000  1000        0 6 1\n"
      "   1: 00000000000000000000000000000000:2328 00000000000000000000000000000000:0000 0A "
      "00000000:00000000 00:00000000 00000000  1000        0 7 1\n"
      "   2: 0000000000000000FFFF00000100007F:2329 00000000000000000000000000000000:0000 0A "
      "00000000:00000000 00:00000000 00000000  1000        0 8 1\n"
      "   3: B80D0120000000000000000001000000:232A 00000000000000000000000000000000:0000 0A "
      "00000000:00000000 00:00000000 00000000  1000        0 9 1\n";
  const std::vector<server::Listener> v6 = server::ParseListeningSockets(tcp6, 1000);
  Expect((server::PortsOf(v6) == std::vector<std::uint16_t>{5432, 9000, 9001}),
         "::1, :: and ::ffff:127.0.0.1, not a global address");
}

class SockDiagReply {
 public:
  SockDiagReply& Listener(int family, const std::vector<std::uint8_t>& address, std::uint16_t port,
                          std::uint32_t uid, std::uint8_t state = TCP_LISTEN) {
    inet_diag_msg message{};
    message.idiag_inode = 100u + port;
    message.idiag_family = static_cast<std::uint8_t>(family);
    message.idiag_state = state;
    message.idiag_uid = uid;
    message.id.idiag_sport = htons(port);
    std::memcpy(message.id.idiag_src, address.data(), address.size());
    Append(SOCK_DIAG_BY_FAMILY, &message, sizeof(message));
    return *this;
  }
  SockDiagReply& Done() {
    const int status = 0;
    Append(NLMSG_DONE, &status, sizeof(status));
    return *this;
  }
  SockDiagReply& Error(int code) {
    nlmsgerr error{};
    error.error = code;
    Append(NLMSG_ERROR, &error, sizeof(error));
    return *this;
  }
  std::span<const std::uint8_t> bytes() const { return bytes_; }

 private:
  void Append(std::uint16_t type, const void* payload, std::size_t size) {
    nlmsghdr header{};
    header.nlmsg_len = static_cast<std::uint32_t>(NLMSG_LENGTH(size));
    header.nlmsg_type = type;
    header.nlmsg_flags = NLM_F_MULTI;
    const std::size_t at = bytes_.size();
    bytes_.resize(at + NLMSG_SPACE(size));
    std::memcpy(bytes_.data() + at, &header, sizeof(header));
    std::memcpy(bytes_.data() + at + NLMSG_HDRLEN, payload, size);
  }
  std::vector<std::uint8_t> bytes_;
};

void TestListeningPortsParseSockDiag() {
  const std::vector<std::uint8_t> v4_loopback{127, 0, 0, 1}, v4_any{0, 0, 0, 0}, v4_lan{10, 0, 0, 10};
  std::vector<std::uint8_t> v6_loopback(16, 0), v6_any(16, 0), v6_mapped(16, 0), v6_global(16, 0);
  v6_loopback[15] = 1;
  v6_mapped[10] = v6_mapped[11] = 0xFF;
  v6_mapped[12] = 127;
  v6_mapped[15] = 1;
  v6_global[0] = 0x20;
  v6_global[1] = 0x01;
  v6_global[15] = 1;
  SockDiagReply reply;
  reply.Listener(AF_INET, v4_loopback, 3000, 1000)
      .Listener(AF_INET, v4_any, 8080, 1000)
      .Listener(AF_INET, v4_loopback, 8081, 1001)
      .Listener(AF_INET, v4_loopback, 8082, 1000, TCP_ESTABLISHED)
      .Listener(AF_INET, v4_lan, 8083, 1000)
      .Listener(AF_INET6, v6_loopback, 5432, 1000)
      .Listener(AF_INET6, v6_any, 9000, 1000)
      .Listener(AF_INET6, v6_mapped, 9001, 1000)
      .Listener(AF_INET6, v6_global, 9002, 1000)
      .Done();
  std::vector<server::Listener> listeners;
  Expect(server::ParseSockDiagListeners(reply.bytes(), 1000, listeners) == server::SockDiagDump::Complete,
         "a reply with NLMSG_DONE ends the dump");
  std::sort(listeners.begin(), listeners.end());
  Expect((server::PortsOf(listeners) == std::vector<std::uint16_t>{3000, 5432, 8080, 9000, 9001}),
         "loopback, wildcard and v4-mapped loopback listeners of this user only");
  Expect(listeners.front().inode == 3100u, "each with the socket's inode");

  SockDiagReply partial;
  partial.Listener(AF_INET, v4_loopback, 3000, 1000);
  listeners.clear();
  Expect(server::ParseSockDiagListeners(partial.bytes(), 1000, listeners) == server::SockDiagDump::Continues &&
             server::PortsOf(listeners) == std::vector<std::uint16_t>{3000},
         "a reply without NLMSG_DONE asks for the next read, keeping what it held");

  SockDiagReply truncated;
  truncated.Listener(AF_INET, v4_loopback, 3000, 1000).Listener(AF_INET, v4_any, 8080, 1000);
  listeners.clear();
  const std::span<const std::uint8_t> whole = truncated.bytes();
  Expect(server::ParseSockDiagListeners(whole.first(whole.size() - 4), 1000, listeners) ==
                 server::SockDiagDump::Failed &&
             server::PortsOf(listeners) == std::vector<std::uint16_t>{3000},
         "a truncated message fails the dump without reading past the buffer");

  SockDiagReply refused;
  refused.Error(-ENOENT);
  Expect(server::ParseSockDiagListeners(refused.bytes(), 1000, listeners) == server::SockDiagDump::Failed,
         "a kernel without socket diagnostics fails the dump, so that /proc is read instead");
}

void TestListeningPortsSourcesAgreeOnTheLiveHost() {
  const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  Expect(listener >= 0, "a TCP socket");
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof(address);
  Expect(::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
             ::listen(listener, 1) == 0 &&
             ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) == 0,
         "listening on 127.0.0.1:0");
  const std::uint16_t port = ntohs(address.sin_port);
  struct stat st{};
  Expect(::fstat(listener, &st) == 0, "the listener's inode");
  const server::Listener mine{.port = port, .inode = static_cast<std::uint64_t>(st.st_ino)};
  const auto has_listener = [&](const std::vector<server::Listener>& listeners) {
    return std::find(listeners.begin(), listeners.end(), mine) != listeners.end();
  };
  const auto has = [&](const std::vector<std::uint16_t>& ports) {
    return std::find(ports.begin(), ports.end(), port) != ports.end();
  };
  const std::optional<std::vector<server::Listener>> from_proc = server::ListeningSocketsFromProc();
  Expect(from_proc.has_value() && has_listener(*from_proc),
         "/proc/net/tcp lists the test's listener with its inode");
  if (const std::optional<std::vector<server::Listener>> from_diag = server::ListeningSocketsFromSockDiag()) {
    Expect(has_listener(*from_diag), "sock_diag lists the test's listener with its inode");
    bool agreed = false;
    for (int attempt = 0; attempt < 5 && !agreed; ++attempt) {
      agreed = server::ListeningSocketsFromSockDiag() == server::ListeningSocketsFromProc();
    }
    Expect(agreed, "sock_diag and /proc/net/tcp name the same sockets");
  }
  Expect(has(server::ListeningPorts()), "ListeningPorts lists the test's listener");
  ::close(listener);
}

long ThreadSwitches(const std::string& name) {
  for (const auto& task : std::filesystem::directory_iterator("/proc/self/task")) {
    std::ifstream comm(task.path() / "comm");
    std::string line;
    if (!std::getline(comm, line) || line != name) {
      continue;
    }
    std::ifstream status(task.path() / "status");
    long switches = 0;
    while (std::getline(status, line)) {
      if (line.find("ctxt_switches:") != std::string::npos) {
        switches += std::stol(line.substr(line.find(':') + 1));
      }
    }
    return switches;
  }
  return -1;
}

void TestAProcessTableWithNothingRunningSleeps() {
  std::mutex mutex;
  std::condition_variable exited;
  int exits = 0;
  server::ProcessTable table(server::ProcessTable::Sink{
      .content = [](std::uint64_t, remote::FrameType, std::uint64_t, std::string_view) {},
      .notify =
          [&](std::uint64_t, std::string_view method, std::uint64_t, const util::JsonValue&) {
            if (method == "proc/exit") {
              std::lock_guard lock(mutex);
              ++exits;
              exited.notify_all();
            }
          },
      .git_exited = [](const std::string&) { return std::uint64_t{0}; },
  });
  for (int i = 0; i < 3; ++i) {
    const server::ProcessTable::SpawnResult spawned =
        table.Spawn(1, server::ProcessTable::SpawnRequest{.argv = {"true"}, .cwd = "/"});
    Expect(spawned.handle != 0, "spawned: " + spawned.error);
    std::unique_lock lock(mutex);
    Expect(exited.wait_for(lock, std::chrono::seconds(10), [&] { return exits == i + 1; }), "it exits");
    lock.unlock();
    table.Release(spawned.handle);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const long before = ThreadSwitches("srv-processes");
  Expect(before >= 0, "the table's loop names its thread");
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  const long woke = ThreadSwitches("srv-processes") - before;
  Expect(woke <= 1, "an idle table does not poll: woke " + std::to_string(woke) + " times in 1.5 s");
}

class CollectedProcess {
 public:
  server::ProcessTable::Sink Sink() {
    return server::ProcessTable::Sink{
        .content =
            [this](std::uint64_t, remote::FrameType type, std::uint64_t, std::string_view bytes) {
              if (type == remote::FrameType::ProcStdout) {
                std::lock_guard lock(mutex_);
                output_.append(bytes);
                changed_.notify_all();
              }
            },
        .notify =
            [this](std::uint64_t, std::string_view method, std::uint64_t, const util::JsonValue& params) {
              if (method == "proc/exit") {
                std::lock_guard lock(mutex_);
                exit_ = params;
                changed_.notify_all();
              }
            },
        .git_exited = [](const std::string&) { return std::uint64_t{0}; },
    };
  }

  bool WaitForExit(server::ProcessTable& table, std::uint64_t handle) {
    std::unique_lock lock(mutex_);
    std::size_t acked = 0;
    while (changed_.wait_for(lock, std::chrono::seconds(30), [&] { return exit_ || output_.size() > acked; })) {
      if (exit_) {
        return true;
      }
      acked = output_.size();
      lock.unlock();
      table.Ack(handle, acked, 0);
      lock.lock();
    }
    return false;
  }

  std::string output() const {
    std::lock_guard lock(mutex_);
    return output_;
  }
  util::JsonValue exit() const {
    std::lock_guard lock(mutex_);
    return exit_.value_or(util::JsonValue());
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::string output_;
  std::optional<util::JsonValue> exit_;
};

std::string DistinctBytes(std::size_t size) {
  std::string text;
  while (text.size() < size) {
    text += std::to_string(text.size()) + "\n";
  }
  return text;
}

void TestAProgramThatAnswersAsItReadsGetsAllItsInput() {
  CollectedProcess collected;
  server::ProcessTable table(collected.Sink());
  const std::string input = DistinctBytes(2u * 1024 * 1024);
  const auto spawned = table.Spawn(1, server::ProcessTable::SpawnRequest{.argv = {"cat"}, .cwd = "/"});
  Expect(table.WriteStdin(1, spawned.handle, input), "the input is taken");
  Expect(table.CloseStdin(1, spawned.handle), "and its end");
  Expect(collected.WaitForExit(table, spawned.handle), "the program reaches the end of its input");
  Expect(collected.output() == input,
         [&] { return "all of it came back, not " + std::to_string(collected.output().size()) + " bytes"; });
}

void TestTheHostSaysHowMuchInputItTook() {
  CollectedProcess collected;
  server::ProcessTable table(collected.Sink());
  const auto spawned =
      table.Spawn(1, server::ProcessTable::SpawnRequest{.argv = {"cat"}, .cwd = "/", .keep_on_detach = true});
  Expect(table.WriteStdin(1, spawned.handle, "one "), "the input is taken");
  Expect(!table.StdinToConfirm(1, spawned.handle).has_value(), "a few bytes are not confirmed one by one");
  Expect(table.WriteStdin(1, spawned.handle, std::string(64 * 1024, 'x')) &&
             table.StdinToConfirm(1, spawned.handle) == 4u + 64u * 1024,
         "a lot of them is");
  table.Detach(1);
  std::string error;
  Expect(table.Attach(2, spawned.handle, 0, 0, &error) == 4u + 64u * 1024,
         "the next link hears how far the last one got: " + error);
  Expect(!table.WriteStdin(1, spawned.handle, "late") && !table.CloseStdin(1, spawned.handle),
         "what the old link still carries is not taken a second time");
  Expect(table.WriteStdin(2, spawned.handle, "two") && table.CloseStdin(2, spawned.handle), "the new one goes on");
  Expect(collected.WaitForExit(table, spawned.handle), "the program ends");
}

void TestInputWaitsForAProgramThatIsNotReading() {
  CollectedProcess collected;
  server::ProcessTable table(collected.Sink());
  const std::string input = DistinctBytes(1024 * 1024);
  const auto spawned = table.Spawn(
      1, server::ProcessTable::SpawnRequest{.argv = {"sh", "-c", "kill -STOP $$; exec cat"}, .cwd = "/"});
  Expect(table.WriteStdin(1, spawned.handle, input), "the input is taken while nobody reads");
  Expect(table.CloseStdin(1, spawned.handle), "and its end");
  Expect(WaitUntil([&] { return !table.Signal(spawned.handle, SIGCONT) || !collected.output().empty(); },
                   std::chrono::seconds(30), std::chrono::milliseconds(5)),
         "the program goes on");
  Expect(collected.WaitForExit(table, spawned.handle), "it reaches the end");
  Expect(collected.output() == input, "with nothing lost");
}

void TestAProgramThatNeverReadsItsInputIsEndedNotCutShort() {
  CollectedProcess collected;
  server::ProcessTable table(collected.Sink(), server::ProcessTable::Limits{.input_bytes = 256 * 1024});
  const auto spawned = table.Spawn(1, server::ProcessTable::SpawnRequest{.argv = {"sleep", "600"}, .cwd = "/"});
  Expect(!table.WriteStdin(1, spawned.handle, std::string(1024 * 1024, 'x')), "more than the host holds is refused");
  Expect(collected.WaitForExit(table, spawned.handle), "and the program does not go on with a hole in its input");
  Expect(collected.exit()["signal"].AsInt(0) == SIGTERM, "the client sees that it was ended");
}

void TestWhatAProgramLeftInItsPipeIsStillDelivered() {
  CollectedProcess collected;
  constexpr std::size_t kHeld = 4096;
  server::ProcessTable table(
      collected.Sink(),
      server::ProcessTable::Limits{.credit_bytes = kHeld, .retention_bytes = kHeld, .exit_drain_grace = {}});
  const auto spawned = table.Spawn(
      1, server::ProcessTable::SpawnRequest{
             .argv = {"sh", "-c", "head -c 4096 /dev/zero; read line; printf 'the last words'"}, .cwd = "/"});
  Expect(WaitUntil([&] { return table.List().front().buffered_bytes == kHeld; }, std::chrono::seconds(30),
                   std::chrono::milliseconds(5)),
         "the host holds as much as it may");
  Expect(table.WriteStdin(1, spawned.handle, "\n"), "the program goes on");
  Expect(WaitUntil([&] { return table.List().front().exited; }, std::chrono::seconds(30),
                   std::chrono::milliseconds(5)),
         "the program ends while its client has acked nothing");
  Expect(collected.WaitForExit(table, spawned.handle), "the client reads on");
  Expect(collected.output().ends_with("the last words"), "and gets what was left in the pipe");
}

void TestAProcessTableReleasesAckedOutputInLinearTime() {
  constexpr std::uint64_t kOutputBytes = 64u * 1024 * 1024;
  std::mutex mutex;
  std::condition_variable arrived;
  std::uint64_t received = 0;
  server::ProcessTable table(
      server::ProcessTable::Sink{
          .content =
              [&](std::uint64_t, remote::FrameType type, std::uint64_t, std::string_view bytes) {
                if (type == remote::FrameType::ProcStdout) {
                  std::lock_guard lock(mutex);
                  received += bytes.size();
                  arrived.notify_all();
                }
              },
          .notify = [](std::uint64_t, std::string_view, std::uint64_t, const util::JsonValue&) {},
          .git_exited = [](const std::string&) { return std::uint64_t{0}; },
      },
      server::ProcessTable::Limits{.credit_bytes = 64 * 1024, .retention_bytes = 128u * 1024 * 1024});
  const server::ProcessTable::SpawnResult spawned = table.Spawn(
      1, server::ProcessTable::SpawnRequest{
             .argv = {"head", "-c", std::to_string(kOutputBytes), "/dev/zero"}, .cwd = "/"});
  Expect(spawned.handle != 0, "spawned: " + spawned.error);
  const auto buffered = [&table]() {
    const std::vector<server::ProcessTable::Listing> listed = table.List();
    return listed.empty() ? std::uint64_t{0} : static_cast<std::uint64_t>(listed.front().buffered_bytes);
  };
  Expect(WaitUntil([&]() { return buffered() == kOutputBytes; }, std::chrono::seconds(30),
                   std::chrono::milliseconds(5)),
         [&] { return "the whole output waits on the host for acks: " + std::to_string(buffered()); });
  const TimingWindow timing;
  std::uint64_t acked = 0;
  std::unique_lock lock(mutex);
  while (acked < kOutputBytes) {
    if (!arrived.wait_for(lock, std::chrono::seconds(30), [&] { return received > acked; })) {
      break;
    }
    acked = received;
    lock.unlock();
    table.Ack(spawned.handle, acked, 0);
    lock.lock();
  }
  lock.unlock();
  const auto elapsed = timing.Elapsed();
  Expect(acked == kOutputBytes, "every byte arrives: " + std::to_string(acked));
  Expect(timing.Within(elapsed, std::chrono::milliseconds(1000)),
         "64 MB acked 64 KB at a time is released in one pass, not one shift of the rest per ack: " +
             timing.Describe());
  table.Release(spawned.handle);
}

void TestTheGitSamplerSleepsUntilTheRepositoryMoves() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  std::filesystem::create_directories(root);
  std::mutex mutex;
  std::condition_variable moved;
  int changes = 0;
  server::GitStatusSampler sampler(root, std::chrono::hours(1), [&] {
    std::lock_guard lock(mutex);
    ++changes;
    moved.notify_all();
  });
  const auto count = [&] {
    std::lock_guard lock(mutex);
    return changes;
  };
  const auto expect_past = [&](int seen, const std::string& what) {
    std::unique_lock lock(mutex);
    Expect(moved.wait_for(lock, std::chrono::seconds(5), [&] { return changes > seen; }), what);
  };
  const auto git = [&](std::vector<std::string> args, const std::string& what) {
    for (const char* config : {"user.email=t@t", "user.name=t", "commit.gpgsign=false"}) {
      args.insert(args.begin(), config);
      args.insert(args.begin(), "-c");
    }
    RequireGitCommandSuccess(root, args, what);
  };

  int seen = count();
  git({"init", "-q", "-b", "main"}, "init");
  git({"commit", "-q", "--allow-empty", "-m", "one"}, "first commit");
  expect_past(seen, "a repository created under the root is noticed");
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  const long before = ThreadSwitches("srv-git");
  Expect(before >= 0, "the sampler names its thread");
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  const long woke = ThreadSwitches("srv-git") - before;
  Expect(woke <= 1, "an unmoving repository is not polled: woke " + std::to_string(woke) + " times in 1.5 s");
  seen = count();
  WriteFile(root / ".git/info/exclude", "*.log\n");
  expect_past(seen, "an edit to the repository's own ignore rules is noticed");
  seen = count();
  git({"commit", "-q", "--allow-empty", "-m", "two"}, "second commit");
  expect_past(seen, "a commit is noticed");
  seen = count();
  git({"checkout", "-q", "-b", "feature/nested"}, "checkout a nested branch");
  expect_past(seen, "a checkout is noticed");
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  seen = count();
  git({"commit", "-q", "--allow-empty", "-m", "three"}, "commit on the new branch");
  expect_past(seen, "a commit on the branch checked out since is noticed");

  seen = count();
  git({"checkout", "-q", "--orphan", "later/orphan"}, "an orphan branch");
  expect_past(seen, "the orphan checkout is noticed");
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  seen = count();
  git({"update-ref", "refs/heads/later/orphan", "main"}, "the orphan's ref written from outside");
  expect_past(seen, "a ref created in a directory that did not exist is noticed");
}

void TestAConnectionThatDiesEarlyReportsWhatTheHostSaid() {
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(!client->ConnectCommand({"sh", "-c", "echo 'microide-server: the socket directory is unsafe' >&2; exit 3"},
                                 remote::HelloRequest{.release = "test", .root = "/"}, &error),
         "a command that exits before the hello does not connect");
  Expect(error.find("the socket directory is unsafe") != std::string::npos,
         "the error carries what the command printed: " + error);
  TemporaryDirectory root;
  auto good = remote::RemoteServerClient::Create();
  Expect(good->ConnectCommand({ServerBinary(), "serve-stdio"},
                              remote::HelloRequest{.release = "test", .root = root.path().string()}, &error),
         "a real server still connects: " + error);
}

void TestPortsSubscribePushesANewListener() {
  TemporaryDirectory root;
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                                remote::HelloRequest{.release = "test", .root = root.path().string()}, &error),
         "connects: " + error);
  std::mutex mutex;
  std::vector<std::uint16_t> pushed;
  std::map<std::uint16_t, std::string> pushed_roots;
  const auto now = client->SubscribePorts(
      [&](const remote::RemoteServerClient::HostPorts& ports) {
        std::lock_guard lock(mutex);
        pushed = ports.ports;
        pushed_roots = ports.roots;
      },
      &error);
  Expect(now.has_value(), "subscribed: " + error);
  const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof(address);
  Expect(fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
             ::listen(fd, 1) == 0 &&
             ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) == 0,
         "a listener on the host's loopback");
  const std::uint16_t port = ntohs(address.sin_port);
  Expect(std::find(now->ports.begin(), now->ports.end(), port) == now->ports.end(),
         "not listening when subscribed");
  Expect(WaitUntil(
             [&] {
               std::lock_guard lock(mutex);
               return std::find(pushed.begin(), pushed.end(), port) != pushed.end();
             },
             std::chrono::seconds(20), std::chrono::milliseconds(20)),
         "the new listener is pushed");
  {
    std::lock_guard lock(mutex);
    Expect(!pushed_roots.contains(port), "a listener no microide process holds is nobody's project's");
  }
  ::close(fd);

  const remote::RemoteServerClient::Spawned listener = client->Spawn(
      {"python3", "-c",
       "import socket,time\ns=socket.socket()\ns.bind(('127.0.0.1',0))\ns.listen()\ntime.sleep(60)"},
      root.path(), {}, false, {});
  Expect(listener.handle != 0, "the listener spawns: " + listener.error);
  std::string owned_root;
  const bool owned_pushed = WaitUntil(
      [&] {
        std::lock_guard lock(mutex);
        for (const auto& [owned, owner] : pushed_roots) {
          if (owned != port) {
            owned_root = owner;
            return true;
          }
        }
        return false;
      },
      std::chrono::seconds(20), std::chrono::milliseconds(20));
  std::string last_push;
  {
    std::lock_guard lock(mutex);
    last_push = " (the test's own listener was on " + std::to_string(port) + "; last push: ports";
    for (const std::uint16_t listening : pushed) {
      last_push += " " + std::to_string(listening);
    }
    last_push += "; owners";
    for (const auto& [owned, owner] : pushed_roots) {
      last_push += " " + std::to_string(owned) + "=" + owner;
    }
    last_push += "; spawned pid " + std::to_string(listener.pid) + ")";
  }
  Expect(owned_pushed, "the spawned process's port is pushed with an owner" + last_push);
  Expect(owned_root == root.path().string(), "its owner is the spawning workspace: " + owned_root);
  client->Signal(listener.handle, "KILL");
}

void TestASecondSubscriberDoesNotTakeAPortFromTheFirst() {
  ShortTempDir temp;
  const ScopedEnvVar no_sample_comes("MICROIDE_SERVER_SAMPLE_INTERVAL_MS", "86400000");
  const std::filesystem::path dir = temp.path() / "s";
  const auto started = RunServer({"start", "--socket-dir", dir.string(), "--idle-timeout-ms", "50"});
  Expect(started.success(), "the server starts: " + started.stdout_text + started.stderr_text);
  std::mutex mutex;
  std::set<std::int64_t> pushed;
  Client first;
  Client second;
  first.peer.OnNotification(remote::method::kPortsListening, [&](std::uint64_t, const util::JsonValue& params) {
    std::lock_guard lock(mutex);
    for (const util::JsonValue& port : params["ports"].AsArray()) {
      pushed.insert(port.AsInt(0));
    }
  });
  Expect(first.Connect(dir) && second.Connect(dir), "two clients connect");
  for (Client* client : {&first, &second}) {
    Expect(client->Ask(remote::method::kServerHello, Hello(temp.path().string())).has_value(), "hello");
  }
  const util::JsonValue nothing{util::JsonObject{}};
  Expect(first.Ask(remote::method::kPortsSubscribe, nothing).has_value(), "the first subscribes");
  const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof(address);
  Expect(fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
             ::listen(fd, 1) == 0 && ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) == 0,
         "a program listens on the host between two samples");
  Expect(second.Ask(remote::method::kPortsSubscribe, nothing).has_value(), "the second subscribes, and is told of it");
  Expect(first.Ask(remote::method::kServerStatus, nothing).has_value(), "the first hears all sent to it before this");
  {
    std::lock_guard lock(mutex);
    Expect(pushed.contains(ntohs(address.sin_port)),
           "the listing taken for the second subscriber tells the first of the port, or no later sample would");
  }
  ::close(fd);
  first.peer.Stop();
  second.peer.Stop();
  const auto stopped = RunServer({"stop", "--socket-dir", dir.string()});
  Expect(stopped.success(), "stop: " + stopped.stdout_text + stopped.stderr_text);
}

void TestAPortTakenOverBetweenSamplesGetsItsOwner() {
  TemporaryDirectory root;
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                                remote::HelloRequest{.release = "test", .root = root.path().string()}, &error),
         "connects: " + error);
  std::mutex mutex;
  std::vector<std::uint16_t> pushed;
  std::map<std::uint16_t, std::string> pushed_roots;
  const auto now = client->SubscribePorts(
      [&](const remote::RemoteServerClient::HostPorts& ports) {
        std::lock_guard lock(mutex);
        pushed = ports.ports;
        pushed_roots = ports.roots;
      },
      &error);
  Expect(now.has_value(), "subscribed: " + error);
  const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof(address);
  Expect(fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
             ::listen(fd, 1) == 0 &&
             ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) == 0,
         "a listener of the test's own on the host's loopback");
  const std::uint16_t port = ntohs(address.sin_port);
  Expect(WaitUntil(
             [&] {
               std::lock_guard lock(mutex);
               return std::find(pushed.begin(), pushed.end(), port) != pushed.end();
             },
             std::chrono::seconds(20), std::chrono::milliseconds(5)),
         "the listener is pushed");
  {
    std::lock_guard lock(mutex);
    Expect(!pushed_roots.contains(port), "and is nobody's project's");
  }
  ::close(fd);
  const remote::RemoteServerClient::Spawned listener = client->Spawn(
      {"python3", "-c",
       "import socket,time\ns=socket.socket()\ns.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)\n"
       "s.bind(('127.0.0.1'," + std::to_string(port) + "))\ns.listen()\ntime.sleep(60)"},
      root.path(), {}, false, {});
  Expect(listener.handle != 0, "the workspace's listener spawns: " + listener.error);
  std::string seen;
  const bool owned = WaitUntil(
      [&] {
        std::lock_guard lock(mutex);
        const auto owner = pushed_roots.find(port);
        seen = owner != pushed_roots.end() ? owner->second : std::string("nobody");
        return owner != pushed_roots.end() && owner->second == root.path().string();
      },
      std::chrono::seconds(20), std::chrono::milliseconds(20));
  Expect(owned, "the port the workspace's process took over is pushed as that workspace's, got " + seen);
  client->Signal(listener.handle, "KILL");
}

}

void TestAClientReleasedOnItsOwnThreadIsDestroyedElsewhere() {
  TemporaryDirectory root;
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  Expect(client->ConnectCommand({ServerBinary(), "serve-stdio"},
                                remote::HelloRequest{.release = "test", .root = root.path().string()}, &error),
         "connects: " + error);
  const std::weak_ptr<remote::RemoteServerClient> weak = client;
  std::atomic<bool> answered{false};
  std::atomic<bool> released_on_io_thread{false};
  Expect(client->peer().Request(remote::method::kLinkPing, util::JsonValue(util::JsonObject{}),
                                remote::Lane::Interactive,
                                [keep = client, &answered, &released_on_io_thread](
                                    std::optional<util::JsonValue>, std::optional<remote::RemotePeer::RpcError>) {
                                  released_on_io_thread = keep->peer().OnIoThread();
                                  answered = true;
                                }) != 0,
         "the request is sent");
  client.reset();
  Expect(WaitUntil([&] { return answered.load(); }, std::chrono::seconds(10)), "the ping is answered");
  Expect(released_on_io_thread.load(), "the handler ran on the client's I/O thread");
  Expect(WaitUntil([&] { return weak.expired(); }, std::chrono::seconds(10)),
         "the client went with the handler, without terminating the process");
}

void TestAServerThatRefusesTheHelloMarksTheClientIncompatible() {
  ShortServerDir dir;
  StartServer(dir);
  auto client = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
  Expect(fd >= 0, "connects to the server");
  std::string error;
  Expect(!client->ConnectFds(fd, fd,
                             remote::HelloRequest{.protocol = 99, .min_protocol = 99, .release = "9.9.9"},
                             &error),
         "a server outside the client's protocol range refuses the hello");
  Expect(client->incompatible(),
         "its refusal marks the client incompatible, so the session installs a matching server: " + error);
  Expect(error.find("refused this microide 9.9.9 (protocol 99)") != std::string::npos,
         "and the message speaks from the client's side: " + error);
}

util::JsonValue MobileHelloTo(std::string_view root, std::int64_t protocol, std::int64_t min_protocol) {
  remote::HelloRequest hello = remote::MobileHello("0.9.0");
  hello.protocol = protocol;
  hello.min_protocol = min_protocol;
  hello.root = std::string(root);
  return remote::ToJson(hello);
}

void TestADesktopFromBeforeTheProfileIsToldItIsTooOld() {
  ShortServerDir dir;
  StartServer(dir);
  const util::JsonValue current = remote::ToJson(remote::HelloRequest{
      .protocol = remote::kFirstProfileProtocol - 1,
      .min_protocol = remote::kFirstProfileProtocol - 1,
      .release = "3.0.0",
      .root = "/srv/old"});
  util::JsonObject as_released;
  for (const std::string_view key : {"protocol", "min_protocol", "release", "root", "settings"}) {
    as_released[std::string(key)] = current[key];
  }
  Client current_desktop;
  Expect(current_desktop.Connect(dir.path()), "a current desktop connects");
  std::string why;
  const auto reply = current_desktop.Ask(remote::method::kServerHello, Hello(""));
  const auto server = reply.has_value() ? remote::HelloReplyFromJson(*reply, &why) : std::nullopt;
  Expect(server.has_value(), "the server answers a current desktop: " + why);
  Client old;
  Expect(old.Connect(dir.path()), "a desktop of the last release connects");
  std::optional<remote::RemotePeer::RpcError> error;
  (void)old.Ask(remote::method::kServerHello, util::JsonValue(std::move(as_released)), &error);
  const std::string reads = "this microide 3.0.0 (protocol " + std::to_string(remote::kFirstProfileProtocol - 1) +
                            ") is too old for the host's microide-server " + server->release + " (protocol " +
                            std::to_string(remote::kProtocolVersion) + ")";
  Expect(error.has_value() && error->code == remote::kErrorIncompatible && error->message == reads, [&] {
    return "a hello from before the profile field is refused for its protocol, in the sentence its desktop "
           "reads (\"" + reads + "\"): " + (error ? error->message : std::string("no error"));
  });
}

void TestAPhoneOutsideTheWindowIsAnsweredAndGivenNothing() {
  ShortServerDir dir;
  StartServer(dir);
  Client never_said_hello;
  Expect(never_said_hello.Connect(dir.path()), "a client that never says hello connects");
  std::optional<remote::RemotePeer::RpcError> unhelloed;
  (void)never_said_hello.Ask(remote::method::kTreeManifest, util::JsonValue(util::JsonObject{}), &unhelloed);
  Expect(unhelloed.has_value() && unhelloed->code == remote::kErrorInvalidParams &&
             unhelloed->message == "no workspace: send server/hello with a root",
         "a connection without a workspace is refused the manifest");
  const util::JsonValue clock(util::JsonObject{{"clock", util::JsonValue(std::int64_t{1})}});
  Expect(never_said_hello.Ask(remote::method::kLinkPing, clock) == clock,
         "link/ping is served before any hello: the heartbeat starts with the link, and may beat the hello");

  const struct {
    std::string_view why;
    std::int64_t protocol;
    std::int64_t min_protocol;
  } outside[] = {
      {"an app below the server's mobile minimum", remote::kMinMobileClientProtocol - 1, 1},
      {"an app whose minimum is above the server", remote::kProtocolVersion + 1, remote::kProtocolVersion + 1},
  };
  for (const auto& phone : outside) {
    Client client;
    Expect(client.Connect(dir.path()), "the phone connects");
    std::optional<remote::RemotePeer::RpcError> error;
    const auto reply = client.Ask(remote::method::kServerHello,
                                  MobileHelloTo("/srv/outside", phone.protocol, phone.min_protocol), &error);
    std::string why;
    const auto hello = reply.has_value() ? remote::HelloReplyFromJson(*reply, &why) : std::nullopt;
    Expect(!error.has_value() && hello.has_value() && hello->protocol == remote::kProtocolVersion &&
               hello->min_protocol == remote::kMinMobileClientProtocol && !hello->release.empty() &&
               hello->capabilities.empty(),
           [&] {
             return std::string(phone.why) + " is answered with the server's release, protocol and mobile " +
                    "minimum, so the phone judges: " + (error ? error->message : why);
           });
    std::optional<remote::RemotePeer::RpcError> manifest;
    (void)client.Ask(remote::method::kTreeManifest, util::JsonValue(util::JsonObject{}), &manifest);
    Expect(manifest.has_value() && manifest->code == unhelloed->code && manifest->message == unhelloed->message,
           [&] {
             return std::string(phone.why) + " gets no root: the manifest is refused as without a hello: " +
                    (manifest ? manifest->message : std::string("served"));
           });
  }

  Client inside;
  Expect(inside.Connect(dir.path()), "a phone inside the window connects");
  const auto reply = inside.Ask(remote::method::kServerHello,
                                MobileHelloTo("/srv/inside", remote::kProtocolVersion,
                                              remote::kMinServerProtocolForMobile));
  std::string why;
  const auto hello = reply.has_value() ? remote::HelloReplyFromJson(*reply, &why) : std::nullopt;
  Expect(hello.has_value() && hello->min_protocol == remote::kMinMobileClientProtocol &&
             !hello->capabilities.empty(),
         "a phone inside the window is served, told the mobile minimum: " + why);
  const auto status = never_said_hello.Ask(remote::method::kServerStatus, util::JsonValue(util::JsonObject{}));
  const std::string listed = status.has_value() ? util::SerializeJson(*status) : std::string();
  Expect(listed.find("/srv/inside") != std::string::npos && listed.find("/srv/outside") == std::string::npos,
         "and only its root is registered: " + listed);

  Client unknown;
  Expect(unknown.Connect(dir.path()), "a client of an unknown profile connects");
  std::optional<remote::RemotePeer::RpcError> refused;
  (void)unknown.Ask(remote::method::kServerHello,
                    *util::ParseJson(R"({"protocol":7,"min_protocol":7,"release":"x","profile":"tablet"})"),
                    &refused);
  Expect(refused.has_value() && refused->code == remote::kErrorInvalidParams &&
             refused->message == "profile must be desktop or mobile",
         "an unknown profile is refused as invalid");
}

void TestAPhoneSaysWhichSideIsTooOld() {
  ShortServerDir dir;
  StartServer(dir);
  const auto attach = [&](std::int64_t protocol, std::int64_t min_protocol, std::string* error) {
    auto client = remote::RemoteServerClient::Create();
    const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
    Expect(fd >= 0, "connects to the server");
    remote::HelloRequest hello = remote::MobileHello("0.9.0");
    hello.protocol = protocol;
    hello.min_protocol = min_protocol;
    return !client->ConnectFds(fd, fd, hello, error) && client->incompatible();
  };
  Client probe;
  Expect(probe.Connect(dir.path()), "a desktop client connects");
  const auto reply = probe.Ask(remote::method::kServerHello, Hello(""));
  std::string error;
  const auto served = reply.has_value() ? remote::HelloReplyFromJson(*reply, &error) : std::nullopt;
  Expect(served.has_value() && !served->release.empty(), "the server names its release: " + error);
  const std::string server = "the host's microide-server " + served->release + " (protocol " +
                             std::to_string(remote::kProtocolVersion) + ")";
  error.clear();
  Expect(attach(remote::kMinMobileClientProtocol - 1, 1, &error) &&
             error == "this app 0.9.0 (protocol " + std::to_string(remote::kMinMobileClientProtocol - 1) +
                          ") is too old for " + server + ": update the app",
         "an app below the server's window says it is the one to update: " + error);
  error.clear();
  Expect(attach(remote::kProtocolVersion + 1, remote::kProtocolVersion + 1, &error) &&
             error == server + " is too old for this app 0.9.0 (protocol " +
                          std::to_string(remote::kProtocolVersion + 1) +
                          "): open the host once from microide on a PC to update it",
         "a server below the app's window says the PC updates it: " + error);
}

void TestAPhoneRefusedWithoutAReplySaysOnlyWhatIsKnown() {
  SocketPair pair = MakeSocketPair();
  remote::RemotePeer old_server;
  old_server.OnRequest(remote::method::kServerHello, [&](std::uint64_t id, const util::JsonValue&) {
    old_server.ReplyError(id, remote::kErrorIncompatible, "this microide 1.0 (protocol 1) is too old");
  });
  const int server_end = pair.far.Release();
  Expect(old_server.Start(server_end, server_end, {}), "the old server starts");
  auto client = remote::RemoteServerClient::Create();
  std::string error;
  const int client_end = pair.near.Release();
  Expect(!client->ConnectFds(client_end, client_end, remote::MobileHello("3.1.0"), &error) && client->incompatible(),
         "a server from before the window refuses the phone's hello");
  Expect(error == "the host's microide-server refused this app 3.1.0 (protocol " +
                      std::to_string(remote::kProtocolVersion) +
                      "): update the app and microide on the PC to the same release",
         "and the phone says what it knows, in its own words: " + error);
  old_server.Stop();
}

void TestAKeptProgramThatEndedWhileNobodyWatchedStillCounts() {
  CollectedProcess collected;
  server::ProcessTable table(collected.Sink());
  const auto spawned = table.Spawn(
      1, server::ProcessTable::SpawnRequest{.argv = {"true"}, .cwd = "/", .keep_on_detach = true});
  table.Detach(1);
  Await([&] {
    const auto listed = table.List();
    return listed.size() == 1 && listed.front().exited;
  }, "the program to end with nobody attached");
  Expect(table.LiveCount() == 1, "its result is still to be fetched, so the server has a reason to stay");
  table.Release(spawned.handle);
  Await([&] { return table.LiveCount() == 0; }, "the released program to be forgotten");
}

void RegisterRemoteServerTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteServer/AKeptProgramThatEndedWhileNobodyWatchedStillCounts",
          TestAKeptProgramThatEndedWhileNobodyWatchedStillCounts);
  AddTest(tests, "RemoteServer/ADesktopFromBeforeTheProfileIsToldItIsTooOld",
          TestADesktopFromBeforeTheProfileIsToldItIsTooOld);
  AddTest(tests, "RemoteServer/TheNotesRootAndAProjectAtItsPathAreNotOneTree",
          TestTheNotesRootAndAProjectAtItsPathAreNotOneTree);
  AddTest(tests, "RemoteServer/AServerThatRefusesTheHelloMarksTheClientIncompatible",
          TestAServerThatRefusesTheHelloMarksTheClientIncompatible);
  AddTest(tests, "RemoteServer/APhoneOutsideTheWindowIsAnsweredAndGivenNothing",
          TestAPhoneOutsideTheWindowIsAnsweredAndGivenNothing);
  AddTest(tests, "RemoteServer/APhoneSaysWhichSideIsTooOld", TestAPhoneSaysWhichSideIsTooOld);
  AddTest(tests, "RemoteServer/APhoneRefusedWithoutAReplySaysOnlyWhatIsKnown",
          TestAPhoneRefusedWithoutAReplySaysOnlyWhatIsKnown);
  AddTest(tests, "RemoteServer/AConnectionThatDiesEarlyReportsWhatTheHostSaid",
          TestAConnectionThatDiesEarlyReportsWhatTheHostSaid);
  AddTest(tests, "RemoteServer/SocketDirIsCreatedPrivateAndBadModesAreRefused",
          TestSocketDirIsCreatedPrivateAndBadModesAreRefused);
  AddTest(tests, "RemoteServer/SymlinkedComponentIsRefusedByName",
          TestSymlinkedComponentIsRefusedByName);
  AddTest(tests, "RemoteServer/AttachEndsWithWhyTheServerDidNotStart", TestAttachEndsWithWhyTheServerDidNotStart);
  AddTest(tests, "RemoteServer/SessionSurvivalReadsLogindAndLinger",
          TestSessionSurvivalReadsLogindAndLinger);
  AddTest(tests, "RemoteServer/StartedServerServesWorkspacesAndDoesNotHoldStdio",
          TestStartedServerServesWorkspacesAndDoesNotHoldStdio);
  AddTest(tests, "RemoteServer/PollingStatusDoesNotKeepAnOnDemandServerAlive",
          TestPollingStatusDoesNotKeepAnOnDemandServerAlive);
  AddTest(tests, "RemoteServer/AnOnDemandServerWaitsForItsFirstClient", TestAnOnDemandServerWaitsForItsFirstClient);
  AddTest(tests, "RemoteServer/AttachDeliversWhatAClientThatStoppedReadingSaid",
          TestAttachDeliversWhatAClientThatStoppedReadingSaid);
  AddTest(tests, "RemoteServer/AttachStartsOnDemandAndTheServerIdlesOut",
          TestAttachStartsOnDemandAndTheServerIdlesOut);
  AddTest(tests, "RemoteServer/EphemeralPortRangeIsTheHosts", TestEphemeralPortRangeIsTheHosts);
  AddTest(tests, "RemoteServer/UploadPutsAFileOnTheHostPrivately", TestUploadPutsAFileOnTheHostPrivately);
  AddTest(tests, "RemoteServer/WorkspaceStateIsKeptForTheNextClient", TestWorkspaceStateIsKeptForTheNextClient);
  AddTest(tests, "RemoteServer/ListeningPortsParseProcNetTcp", TestListeningPortsParseProcNetTcp);
  AddTest(tests, "RemoteServer/ListeningPortsParseSockDiag", TestListeningPortsParseSockDiag);
  AddTest(tests, "RemoteServer/ConcurrentStartsLeaveOneDaemon", TestConcurrentStartsLeaveOneDaemon);
  AddTest(tests, "RemoteServer/TheFixtureSweepEndsWhatAHostTerminalRan", TestTheFixtureSweepEndsWhatAHostTerminalRan);
  AddTest(tests, "RemoteServer/ConcurrentCallersCreateTheSocketDirTogether",
          TestConcurrentCallersCreateTheSocketDirTogether);
  AddTest(tests, "RemoteServer/AProcessTableWithNothingRunningSleeps", TestAProcessTableWithNothingRunningSleeps);
  AddTest(tests, "RemoteServer/AProgramThatAnswersAsItReadsGetsAllItsInput",
          TestAProgramThatAnswersAsItReadsGetsAllItsInput);
  AddTest(tests, "RemoteServer/TheHostSaysHowMuchInputItTook", TestTheHostSaysHowMuchInputItTook);
  AddTest(tests, "RemoteServer/InputWaitsForAProgramThatIsNotReading", TestInputWaitsForAProgramThatIsNotReading);
  AddTest(tests, "RemoteServer/AProgramThatNeverReadsItsInputIsEndedNotCutShort",
          TestAProgramThatNeverReadsItsInputIsEndedNotCutShort);
  AddTest(tests, "RemoteServer/WhatAProgramLeftInItsPipeIsStillDelivered",
          TestWhatAProgramLeftInItsPipeIsStillDelivered);
  AddTest(tests, "RemoteServer/AProcessTableReleasesAckedOutputInLinearTime",
          TestAProcessTableReleasesAckedOutputInLinearTime);
  AddTest(tests, "RemoteServer/TheGitSamplerSleepsUntilTheRepositoryMoves",
          TestTheGitSamplerSleepsUntilTheRepositoryMoves);
  AddTest(tests, "RemoteServer/ListeningPortsSourcesAgreeOnTheLiveHost",
          TestListeningPortsSourcesAgreeOnTheLiveHost);
  AddTest(tests, "RemoteServer/ASecondSubscriberDoesNotTakeAPortFromTheFirst",
          TestASecondSubscriberDoesNotTakeAPortFromTheFirst);
  AddTest(tests, "RemoteServer/PortsSubscribePushesANewListener", TestPortsSubscribePushesANewListener);
  AddTest(tests, "RemoteServer/EveryServerLogLineStartsWithItsLocalTime", TestEveryServerLogLineStartsWithItsLocalTime);
  AddTest(tests, "RemoteServer/APortTakenOverBetweenSamplesGetsItsOwner",
          TestAPortTakenOverBetweenSamplesGetsItsOwner);
  AddTest(tests, "RemoteServer/AClientReleasedOnItsOwnThreadIsDestroyedElsewhere",
          TestAClientReleasedOnItsOwnThreadIsDestroyedElsewhere);
}

}
