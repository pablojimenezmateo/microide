#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "platform/OpenFileLimit.h"
#include "platform/UnixSocket.h"
#include "project/remote/RemotePeer.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerPaths.h"
#include "project/remote/ServerStatusText.h"
#include "server/RemoteServer.h"
#include "server/ServerLogLine.h"
#include "terminal/TerminalHostWire.h"
#include "util/CoverageProfile.h"
#include "util/JsonFormat.h"
#include "util/JsonValue.h"
#include "util/Log.h"
#include "util/Parse.h"
#include "util/PerformanceTrace.h"
#include "util/PosixFd.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"

#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef MICROIDE_VERSION
#define MICROIDE_VERSION "dev"
#endif

namespace {

namespace remote = microide::project::remote;

struct Options {
  std::string command;
  std::filesystem::path socket_dir;
  bool on_demand = false;
  std::chrono::milliseconds idle_timeout{10 * 60 * 1000};
  std::chrono::milliseconds keep_grace{30 * 60 * 1000};
  bool json = false;
  remote::LinkScope scope = remote::LinkScope::Full;
};

int Usage() {
  std::cerr << "usage: microide-server <start|stop|status|attach|serve-stdio> "
               "[--socket-dir DIR] [--on-demand] [--idle-timeout-ms N] [--keep-grace-ms N] [--json]\n"
               "       microide-server attach --scope background [--socket-dir DIR]\n";
  return 2;
}

std::filesystem::path HomeDirectory() {
  if (const char* home = std::getenv("HOME"); home != nullptr && *home == '/') {
    return home;
  }
  return {};
}

std::string UserName() {
  if (const char* user = std::getenv("USER"); user != nullptr) {
    return user;
  }
  return {};
}

std::chrono::milliseconds SampleInterval() {
  const char* text = std::getenv("MICROIDE_SERVER_SAMPLE_INTERVAL_MS");
  const auto ms = text != nullptr ? microide::util::ParseInt64(text) : std::nullopt;
  return ms.has_value() && *ms > 0 ? std::chrono::milliseconds(*ms)
                                   : microide::server::RemoteServer::Config{}.sample_interval;
}

std::optional<Options> ParseOptions(int argc, char** argv) {
  if (argc < 2) {
    return std::nullopt;
  }
  Options options;
  options.command = argv[1];
  for (int i = 2; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--socket-dir" && i + 1 < argc) {
      options.socket_dir = argv[++i];
    } else if (arg == "--on-demand") {
      options.on_demand = true;
    } else if (arg == "--json") {
      options.json = true;
    } else if (arg == "--scope" && i + 1 < argc && options.command == "attach" &&
               argv[i + 1] == remote::kBackgroundScopeName) {
      options.scope = remote::LinkScope::Background;
      ++i;
    } else if (arg == "--idle-timeout-ms" && i + 1 < argc) {
      const auto ms = microide::util::ParseInt64(argv[++i]);
      if (!ms.has_value() || *ms < 0) {
        return std::nullopt;
      }
      options.idle_timeout = std::chrono::milliseconds(*ms);
    } else if (arg == "--keep-grace-ms" && i + 1 < argc) {
      const auto ms = microide::util::ParseInt64(argv[++i]);
      if (!ms.has_value() || *ms < 0) {
        return std::nullopt;
      }
      options.keep_grace = std::chrono::milliseconds(*ms);
    } else {
      return std::nullopt;
    }
  }
  if (options.socket_dir.empty()) {
    if (const char* override_dir = std::getenv("MICROIDE_SERVER_SOCKET_DIR");
        override_dir != nullptr && *override_dir != '\0') {
      options.socket_dir = override_dir;
    } else if (const auto home = HomeDirectory(); !home.empty()) {
      options.socket_dir = remote::DefaultServerSocketDir(home);
    }
  }
  return options;
}

void InstallLogFile(const std::filesystem::path& path) {
  constexpr off_t kMaxLogBytes = 1024 * 1024;
  microide::util::SetLogSink([path](std::string_view message) {
    struct stat st{};
    if (::stat(path.c_str(), &st) == 0 && st.st_size > kMaxLogBytes) {
      std::filesystem::path old = path;
      old += ".1";
      ::rename(path.c_str(), old.c_str());
    }
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) {
      return;
    }
    const std::string line = microide::server::TimestampedLogLine(message, std::time(nullptr));
    const ssize_t written = ::write(fd, line.data(), line.size());
    (void)written;
    ::close(fd);
  });
}

bool Connectable(const std::filesystem::path& socket) {
  const int fd = microide::platform::ConnectUnixSocket(socket);
  if (fd < 0) {
    return false;
  }
  ::close(fd);
  return true;
}

int Start(const Options& options) {
  std::string error;
  if (!remote::EnsureServerSocketDir(options.socket_dir, &error)) {
    std::cerr << "microide-server: " << error << '\n';
    return 1;
  }
  const std::filesystem::path socket = remote::ServerSocketPath(options.socket_dir);
  if (Connectable(socket)) {
    std::cout << "microide-server already running at " << socket.string() << '\n';
    return 0;
  }
  const pid_t child = ::fork();
  if (child < 0) {
    std::cerr << "microide-server: fork failed: " << std::strerror(errno) << '\n';
    return 1;
  }
  if (child == 0) {
    ::setsid();
    if (::fork() != 0) {
      ::_exit(0);
    }
    const int null_fd = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    if (null_fd >= 0) {
      ::dup2(null_fd, 0);
      ::dup2(null_fd, 1);
      ::dup2(null_fd, 2);
      ::close(null_fd);
    }
    ::umask(077);
    if (::chdir("/") != 0) {
      ::_exit(1);
    }
    ::signal(SIGPIPE, SIG_IGN);
    InstallLogFile(remote::ServerLogPath(options.socket_dir));
    const microide::util::UniqueFd lock(
        ::open((options.socket_dir / "server.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600));
    bool locked = false;
    for (int attempt = 0; lock.IsValid() && attempt < 500 && !locked; ++attempt) {
      locked = ::flock(lock.Get(), LOCK_EX | LOCK_NB) == 0;
      if (!locked) {
        if (Connectable(socket)) {
          ::_exit(0);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
    if (!locked) {
      microide::util::Log(lock.IsValid() ? "another daemon holds the server lock and does not answer"
                                         : "cannot open the server lock: " + std::string(std::strerror(errno)));
      ::_exit(1);
    }
    if (Connectable(socket)) {
      ::_exit(0);
    }
    std::string listen_error;
    const int listen_fd = microide::platform::ListenUnixSocket(socket, &listen_error);
    if (listen_fd < 0) {
      microide::util::Log("cannot listen: " + listen_error);
      ::_exit(1);
    }
    int code = 0;
    {
      microide::server::RemoteServer server(microide::server::RemoteServer::Config{
          .socket_path = socket,
          .release = MICROIDE_VERSION,
          .on_demand = options.on_demand,
          .idle_timeout = options.idle_timeout,
          .keep_grace = options.keep_grace,
          .sample_interval = SampleInterval(),
          .session_survival = remote::ReadSessionSurvival("/", UserName()),
      });
      code = server.RunListener(listen_fd);
    }
    (void)microide::util::FlushCoverageProfile();
    ::_exit(code);
  }
  int status = 0;
  ::waitpid(child, &status, 0);
  for (int attempt = 0; attempt < 500; ++attempt) {
    if (Connectable(socket)) {
      std::cout << "microide-server started at " << socket.string() << '\n';
      return 0;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::cerr << "microide-server: the server did not come up; see "
            << remote::ServerLogPath(options.socket_dir).string() << '\n';
  return 1;
}

constexpr std::chrono::seconds kAnswerWait{10};

std::optional<microide::util::JsonValue> AskOver(int fd, bool owns_fd, std::string_view method, std::string* error,
                                                 const microide::util::JsonValue& params,
                                                 std::chrono::seconds limit) {
  remote::RemotePeer peer;
  if (!peer.Start(fd, fd, {.transport = {.owns_fds = owns_fd}})) {
    *error = "could not talk to the server";
    return std::nullopt;
  }
  std::mutex mutex;
  std::condition_variable done;
  std::optional<microide::util::JsonValue> answer;
  bool finished = false;
  const std::uint64_t id = peer.Request(method, params, remote::Lane::Interactive,
               [&](std::optional<microide::util::JsonValue> result,
                   std::optional<remote::RemotePeer::RpcError> rpc_error) {
                 std::lock_guard lock(mutex);
                 if (finished) {
                   return;
                 }
                 if (rpc_error.has_value()) {
                   *error = rpc_error->message;
                 }
                 answer = std::move(result);
                 finished = true;
                 done.notify_all();
               });
  std::unique_lock lock(mutex);
  if (id == 0) {
    *error = "the server went away";
  } else if (limit.count() == 0) {
    done.wait(lock, [&]() { return finished; });
  } else if (!done.wait_for(lock, limit, [&]() { return finished; })) {
    *error = "the server did not answer";
  }
  finished = true;
  lock.unlock();
  peer.Stop();
  return answer;
}

std::optional<microide::util::JsonValue> Ask(const Options& options, std::string_view method,
                                             std::string* error,
                                             microide::util::JsonValue params = microide::util::JsonValue(nullptr),
                                             std::chrono::seconds limit = kAnswerWait) {
  const std::filesystem::path socket = remote::ServerSocketPath(options.socket_dir);
  const int fd = microide::platform::ConnectUnixSocket(socket);
  if (fd < 0) {
    *error = "no microide-server is running at " + socket.string();
    return std::nullopt;
  }
  return AskOver(fd, true, method, error, params, limit);
}

bool LimitToBackground(int fd) {
  std::string error;
  const microide::util::JsonValue scope(
      microide::util::JsonObject{{"scope", microide::util::JsonValue(std::string(remote::kBackgroundScopeName))}});
  if (AskOver(fd, false, remote::method::kLinkScope, &error, scope, kAnswerWait).has_value()) {
    return true;
  }
  std::cerr << "microide-server: the running server did not limit the link to the background scope: " << error << '\n';
  return false;
}

int Status(const Options& options) {
  std::string error;
  if (options.json) {
    const auto status = Ask(options, remote::method::kServerStatus, &error);
    if (!status.has_value()) {
      std::cerr << "microide-server: " << error << '\n';
      return 1;
    }
    const auto formatted = microide::util::FormatJson(microide::util::SerializeJson(*status), "  ");
    std::cout << (formatted.ok ? formatted.text : microide::util::SerializeJson(*status)) << '\n';
    return 0;
  }
  microide::util::JsonObject params;
  params["activity"] = microide::util::JsonValue(true);
  const microide::util::JsonValue ask(std::move(params));
  if (!Ask(options, remote::method::kServerStatus, &error, ask).has_value()) {
    std::cerr << "microide-server: " << error << '\n';
    return 1;
  }
  std::this_thread::sleep_for(std::chrono::seconds(1));
  const auto status = Ask(options, remote::method::kServerStatus, &error, ask);
  if (!status.has_value()) {
    std::cerr << "microide-server: " << error << '\n';
    return 1;
  }
  std::cout << remote::FormatServerStatusTable(remote::ServerStatusFromJson(*status));
  return 0;
}

int Stop(const Options& options) {
  std::string error;
  if (!Ask(options, remote::method::kServerShutdown, &error).has_value()) {
    std::cerr << "microide-server: " << error << '\n';
    return 1;
  }
  std::cout << "microide-server stopped\n";
  return 0;
}

class RelayFlow {
 public:
  RelayFlow(int from, int to) : from_(from), to_(to) {}

  bool ended() const { return !source_open_ && !Holding(); }

  void AddTo(pollfd& source, pollfd& sink) const {
    source.fd = from_;
    source.events = static_cast<short>(source.events | (source_open_ && !Holding() ? POLLIN : 0));
    sink.fd = to_;
    sink.events = static_cast<short>(sink.events | (Holding() ? POLLOUT : 0));
  }

  void Move() {
    if (source_open_ && !Holding()) {
      Take();
    }
    if (Holding()) {
      Give();
    }
  }

 private:
  bool Holding() const { return given_ < held_; }

  static bool MustWait() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }

  void Take() {
    const ssize_t n = ::read(from_, buffer_.data(), buffer_.size());
    if (n > 0) {
      held_ = sink_open_ ? static_cast<std::size_t>(n) : 0;
      given_ = 0;
    } else if (n == 0 || !MustWait()) {
      source_open_ = false;
    }
  }

  void Give() {
    const ssize_t n = ::write(to_, buffer_.data() + given_, held_ - given_);
    if (n > 0) {
      given_ += static_cast<std::size_t>(n);
    } else if (n == 0 || !MustWait()) {
      sink_open_ = false;
      given_ = held_;
    }
  }

  int from_;
  int to_;
  std::array<char, 64 * 1024> buffer_{};
  std::size_t held_ = 0;
  std::size_t given_ = 0;
  bool source_open_ = true;
  bool sink_open_ = true;
};

int Relay(int socket_fd) {
  for (const int fd : {0, 1, socket_fd}) {
    if (!microide::util::SetNonBlocking(fd)) {
      return 1;
    }
  }
  RelayFlow to_server(0, socket_fd);
  RelayFlow to_client(socket_fd, 1);
  bool client_done = false;
  while (!to_client.ended()) {
    pollfd input{-1, 0, 0};
    pollfd output{-1, 0, 0};
    pollfd server{-1, 0, 0};
    to_server.AddTo(input, server);
    to_client.AddTo(server, output);
    std::array<pollfd, 3> waits = {input, output, server};
    for (pollfd& wait : waits) {
      if (wait.events == 0) {
        wait.fd = -1;
      }
    }
    if (::poll(waits.data(), waits.size(), -1) < 0 && errno != EINTR) {
      return 1;
    }
    to_server.Move();
    to_client.Move();
    if (to_server.ended() && !client_done) {
      client_done = true;
      ::shutdown(socket_fd, SHUT_WR);
    }
  }
  return 0;
}

int Attach(const Options& options, const char* self) {
  const std::filesystem::path socket = remote::ServerSocketPath(options.socket_dir);
  int fd = microide::platform::ConnectUnixSocket(socket);
  if (fd < 0) {
    const pid_t child = ::fork();
    if (child == 0) {
      const int null_fd = ::open("/dev/null", O_RDWR | O_CLOEXEC);
      if (null_fd >= 0) {
        ::dup2(null_fd, 1);
        ::close(null_fd);
      }
      const std::string idle = std::to_string(options.idle_timeout.count());
      const std::string keep = std::to_string(options.keep_grace.count());
      const std::string dir = options.socket_dir.string();
      ::execl(self, self, "start", "--on-demand", "--socket-dir", dir.c_str(), "--idle-timeout-ms",
              idle.c_str(), "--keep-grace-ms", keep.c_str(), static_cast<char*>(nullptr));
      ::_exit(127);
    }
    if (child < 0) {
      std::cerr << "microide-server: could not start the server: fork failed: " << std::strerror(errno) << '\n';
      return 1;
    }
    int status = 0;
    if (::waitpid(child, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) == 127) {
      std::cerr << "microide-server: could not start the server: its start command did not finish\n";
      return 1;
    }
    if (WEXITSTATUS(status) != 0) {
      return 1;
    }
    fd = microide::platform::ConnectUnixSocket(socket);
    if (fd < 0) {
      std::cerr << "microide-server: started, but cannot connect to " << socket.string() << '\n';
      return 1;
    }
  }
  if (options.scope == remote::LinkScope::Background && !LimitToBackground(fd)) {
    ::close(fd);
    return 1;
  }
  const int result = Relay(fd);
  ::close(fd);
  return result;
}

int ServeStdio() {
  microide::util::SetLogSink([](std::string_view) {});
  microide::server::RemoteServer server(microide::server::RemoteServer::Config{
      .release = MICROIDE_VERSION,
      .sample_interval = SampleInterval(),
      .session_survival = remote::ReadSessionSurvival("/", UserName()),
  });
  return server.ServeOne(0, 1);
}

}

static int OpenUrl(std::string_view url) {
  const char* handle_text = std::getenv("MICROIDE_TERMINAL_HANDLE");
  const std::optional<std::int64_t> handle =
      handle_text != nullptr ? microide::util::ParseInt64(handle_text) : std::nullopt;
  if (!handle.has_value() || *handle <= 0) {
    std::cerr << "microide-server: not in a microide terminal; cannot open " << url << '\n';
    return 1;
  }
  Options options;
  if (const char* dir = std::getenv("MICROIDE_SERVER_SOCKET_DIR"); dir != nullptr && *dir != '\0') {
    options.socket_dir = dir;
  } else if (const auto home = HomeDirectory(); !home.empty()) {
    options.socket_dir = remote::DefaultServerSocketDir(home);
  }
  microide::util::JsonObject params;
  params["handle"] = microide::util::JsonValue(*handle);
  params["url"] = microide::util::JsonValue(std::string(url));
  std::string error;
  const auto answer = Ask(options, remote::method::kTermOpenUrl, &error,
                          microide::util::JsonValue(std::move(params)));
  if (!answer.has_value() || !(*answer)["delivered"].AsBool()) {
    std::cerr << "microide-server: no editor is attached to this terminal to open " << url
              << (error.empty() ? std::string() : ": " + error) << '\n';
    return 1;
  }
  return 0;
}

[[noreturn]] static void RunTerminalEditor(char** arguments) {
  for (const char* variable : {"VISUAL", "EDITOR"}) {
    if (const char* value = std::getenv(variable);
        value != nullptr && std::filesystem::path(value).filename() == remote::kEditorHelperName) {
      ::unsetenv(variable);
    }
  }
  for (const char* editor : {"sensible-editor", "editor", "vi", "nano"}) {
    arguments[0] = const_cast<char*>(editor);
    ::execvp(editor, arguments);
  }
  std::cerr << "microide-edit: no editor is attached to this terminal, and it has no editor of its own\n";
  ::_exit(127);
}

static int EditFile(char** arguments) {
  std::int64_t line = 0;
  const char* file = nullptr;
  bool options_ended = false;
  for (char** argument = arguments + 1; *argument != nullptr; ++argument) {
    const std::string_view text(*argument);
    if (!options_ended && text.size() > 1 && text.front() == '+') {
      line = microide::util::ParseInt64(text.substr(1)).value_or(0);
    } else if (!options_ended && (text == "--wait" || text == "-w")) {
    } else if (!options_ended && text == "--") {
      options_ended = true;
    } else if (file == nullptr && (options_ended || text.empty() || text.front() != '-')) {
      file = *argument;
    } else {
      RunTerminalEditor(arguments);
    }
  }
  const char* handle_text = std::getenv("MICROIDE_TERMINAL_HANDLE");
  const std::optional<std::int64_t> handle =
      handle_text != nullptr ? microide::util::ParseInt64(handle_text) : std::nullopt;
  if (file == nullptr || !handle.has_value() || *handle <= 0) {
    RunTerminalEditor(arguments);
  }
  std::error_code status_error;
  const std::filesystem::path path = std::filesystem::absolute(file, status_error).lexically_normal();
  const std::filesystem::file_status status = std::filesystem::status(path, status_error);
  const bool exists = std::filesystem::exists(status);
  std::string original;
  if (exists) {
    std::error_code size_error;
    std::optional<std::string> read;
    if (std::filesystem::is_regular_file(status) &&
        std::filesystem::file_size(path, size_error) <= microide::terminal::kMaxHostEditBytes && !size_error) {
      read = microide::util::ReadTextFile(path);
    }
    if (!read.has_value() || read->size() > microide::terminal::kMaxHostEditBytes || !microide::util::IsValidUtf8(*read)) {
      RunTerminalEditor(arguments);
    }
    original = std::move(*read);
  }
  Options options;
  if (const char* dir = std::getenv("MICROIDE_SERVER_SOCKET_DIR"); dir != nullptr && *dir != '\0') {
    options.socket_dir = dir;
  } else if (const auto home = HomeDirectory(); !home.empty()) {
    options.socket_dir = remote::DefaultServerSocketDir(home);
  }
  microide::util::JsonObject params;
  params["handle"] = microide::util::JsonValue(*handle);
  params["path"] = microide::util::JsonValue(path.string());
  params["line"] = microide::util::JsonValue(std::max<std::int64_t>(line, 0));
  params["text"] = microide::util::JsonValue(original);
  std::string error;
  const auto answer = Ask(options, remote::method::kTermEdit, &error,
                          microide::util::JsonValue(std::move(params)), std::chrono::seconds(0));
  if (!answer.has_value()) {
    std::cerr << "microide-edit: " << path.string() << " was not edited: "
              << (error.empty() ? std::string("the server went away") : error) << '\n';
    return 1;
  }
  if (!(*answer)["delivered"].AsBool()) {
    RunTerminalEditor(arguments);
  }
  const microide::util::JsonValue& text = (*answer)["text"];
  if (!text.IsString() || (exists && text.AsString() == original) || (!exists && text.AsString().empty())) {
    return 0;
  }
  const microide::util::UniqueFd out(::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666));
  const std::string& bytes = text.AsString();
  std::size_t written = 0;
  while (out.IsValid() && written < bytes.size()) {
    const ssize_t count = ::write(out.Get(), bytes.data() + written, bytes.size() - written);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      break;
    }
    written += static_cast<std::size_t>(count);
  }
  if (!out.IsValid() || written != bytes.size()) {
    std::cerr << "microide-edit: cannot write " << path.string() << ": " << std::strerror(errno) << '\n';
    return 1;
  }
  return 0;
}

int main(int argc, char** argv) {
  microide::util::PerformanceTrace::StartOnMainThread();
  microide::util::EnsureStandardDescriptorsOpen();
  microide::platform::RaiseOpenFileLimit();
  ::signal(SIGPIPE, SIG_IGN);
  if (argc >= 1 && std::filesystem::path(argv[0]).filename() == remote::kBrowserHelperName) {
    return argc == 2 ? OpenUrl(argv[1]) : (std::cerr << "usage: microide-browser URL\n", 2);
  }
  if (argc == 3 && std::string_view(argv[1]) == "open-url") {
    return OpenUrl(argv[2]);
  }
  if (argc >= 1 && std::filesystem::path(argv[0]).filename() == remote::kEditorHelperName) {
    return EditFile(argv);
  }
  if (argc >= 2 && std::string_view(argv[1]) == "edit") {
    return EditFile(argv + 1);
  }
  const std::optional<Options> options = ParseOptions(argc, argv);
  if (!options.has_value()) {
    return Usage();
  }
  if (options->command == "serve-stdio") {
    return ServeStdio();
  }
  if (options->socket_dir.empty()) {
    std::cerr << "microide-server: no socket directory ($HOME unset; pass --socket-dir)\n";
    return 1;
  }
  if (options->command == "start") {
    return Start(*options);
  }
  if (options->command == "stop") {
    return Stop(*options);
  }
  if (options->command == "status") {
    return Status(*options);
  }
  if (options->command == "attach") {
    return Attach(*options, "/proc/self/exe");
  }
  return Usage();
}
