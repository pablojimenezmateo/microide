#include "server/ProcessTable.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <utility>

#include "platform/ChildSignals.h"
#include "platform/OpenFileLimit.h"
#include "project/remote/RemoteFrameTransport.h"
#include "project/remote/RemoteProtocol.h"
#include "util/Log.h"
#include "util/PosixFd.h"
#include "util/PosixPipe.h"
#include "util/WakePipe.h"
#include "util/ThreadName.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/syscall.h>
#include "util/InvokeIfSet.h"

extern char** environ;

namespace microide::server {
namespace {

namespace remote = project::remote;

constexpr std::size_t kMaxArgs = 4096;
constexpr std::size_t kMaxArgvBytes = 1024 * 1024;
constexpr std::size_t kMaxEnv = 256;
constexpr std::size_t kReadBytes = 64 * 1024;

#if defined(SYS_pidfd_open)
int OpenPidFd(int pid) {
  return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
}
#else
int OpenPidFd(int) {
  return -1;
}
#endif

constexpr auto kKillGrace = std::chrono::seconds(2);

bool ValidEnvName(std::string_view name) {
  if (name.empty() || name.size() > 256 || (std::isdigit(static_cast<unsigned char>(name[0])) != 0)) {
    return false;
  }
  return std::all_of(name.begin(), name.end(), [](char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
  });
}

using util::SetNonBlocking;

std::string ResolveExecutable(
    const std::string& name,
    const std::vector<std::pair<std::string, std::optional<std::string>>>& env,
    const std::string& cwd) {
  const auto in_child_directory = [&cwd](const std::string& path) {
    return path.starts_with('/') || !cwd.starts_with('/') ? path : cwd + "/" + path;
  };
  if (name.find('/') != std::string::npos) {
    return name;
  }
  std::string path_value;
  for (const auto& [key, value] : env) {
    if (key == "PATH" && value.has_value()) {
      path_value = *value;
    }
  }
  if (path_value.empty()) {
    if (const char* path = std::getenv("PATH"); path != nullptr) {
      path_value = path;
    } else {
      path_value = "/usr/local/bin:/usr/bin:/bin";
    }
  }
  std::size_t start = 0;
  while (start <= path_value.size()) {
    const std::size_t end = std::min(path_value.find(':', start), path_value.size());
    std::string dir = path_value.substr(start, end - start);
    if (dir.empty()) {
      dir = ".";
    }
    const std::string candidate = in_child_directory(dir + "/" + name);
    struct stat st{};
    if (::stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
        ::access(candidate.c_str(), X_OK) == 0) {
      return candidate;
    }
    start = end + 1;
  }
  return name;
}

}

ProcessTable::ProcessTable(Sink sink, Limits limits) : sink_(std::move(sink)), limits_(limits) {
  wake_.Open();
  thread_ = std::thread([this]() {
    util::NameCurrentThread("srv-processes");
    Run();
  });
}

ProcessTable::~ProcessTable() {
  stop_.store(true, std::memory_order_release);
  wake_.Wake();
  if (thread_.joinable()) {
    thread_.join();
  }
  std::lock_guard lock(mutex_);
  for (auto& [handle, process] : processes_) {
    (void)handle;
    if (!process->exited && process->pid > 0) {
      ::kill(-process->pid, SIGKILL);
      ::waitpid(process->pid, nullptr, 0);
    }
    for (int fd : {process->in.fd, process->out.fd, process->err.fd, process->pid_fd}) {
      if (fd >= 0) {
        ::close(fd);
      }
    }
  }
}

std::optional<ProcessTable::SpawnRequest> ProcessTable::ParseSpawn(const util::JsonValue& params,
                                                                   std::string* error) {
  if (!params.IsObject()) {
    *error = "proc/spawn params must be an object";
    return std::nullopt;
  }
  SpawnRequest request;
  const util::JsonValue& argv = params["argv"];
  if (!argv.IsArray() || argv.AsArray().empty() || argv.AsArray().size() > kMaxArgs) {
    *error = "argv must be a non-empty array of at most 4096 strings";
    return std::nullopt;
  }
  std::size_t bytes = 0;
  for (const util::JsonValue& arg : argv.AsArray()) {
    if (!arg.IsString() || arg.AsString().find('\0') != std::string::npos) {
      *error = "every argv element must be a string without NUL bytes";
      return std::nullopt;
    }
    bytes += arg.AsString().size();
    request.argv.push_back(arg.AsString());
  }
  if (bytes > kMaxArgvBytes || request.argv.front().empty()) {
    *error = "argv is too large, or argv[0] is empty";
    return std::nullopt;
  }
  const util::JsonValue& cwd = params["cwd"];
  if (!cwd.IsNull()) {
    if (!cwd.IsString() || cwd.AsString().empty() || cwd.AsString().front() != '/' ||
        cwd.AsString().find('\0') != std::string::npos) {
      *error = "cwd must be an absolute host path";
      return std::nullopt;
    }
    request.cwd = cwd.AsString();
  }
  const util::JsonValue& env = params["env"];
  if (!env.IsNull()) {
    if (!env.IsObject() || env.AsObject().size() > kMaxEnv) {
      *error = "env must be an object of at most 256 entries";
      return std::nullopt;
    }
    for (const auto& entry : env.AsObject()) {
      if (!ValidEnvName(entry.key) || !(entry.value.IsString() || entry.value.IsNull()) ||
          entry.value.AsString().find('\0') != std::string::npos) {
        *error = "env entries must be NAME: string (set) or NAME: null (unset)";
        return std::nullopt;
      }
      request.env.emplace_back(entry.key, entry.value.IsNull()
                                              ? std::nullopt
                                              : std::optional<std::string>(entry.value.AsString()));
    }
  }
  request.keep_on_detach = params["keep_on_detach"].AsBool(false);
  return request;
}

ProcessTable::SpawnResult ProcessTable::Spawn(std::uint64_t connection, SpawnRequest request) {
  {
    std::lock_guard lock(mutex_);
    if (processes_.size() >= limits_.max_processes) {
      return SpawnResult{.error = "too many processes on this server"};
    }
  }
  const std::string executable = ResolveExecutable(request.argv.front(), request.env, request.cwd);
  std::vector<char*> argv;
  for (std::string& arg : request.argv) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);
  std::vector<std::string> env_storage;
  for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
    const std::string_view text(*entry);
    const std::string_view name = text.substr(0, text.find('='));
    const bool overridden = std::any_of(request.env.begin(), request.env.end(),
                                        [&](const auto& kv) { return kv.first == name; });
    if (!overridden) {
      env_storage.emplace_back(text);
    }
  }
  for (const auto& [key, value] : request.env) {
    if (value.has_value()) {
      env_storage.push_back(key + "=" + *value);
    }
  }
  std::vector<char*> envp;
  for (std::string& entry : env_storage) {
    envp.push_back(entry.data());
  }
  envp.push_back(nullptr);

  int in_pipe[2] = {-1, -1};
  int out_pipe[2] = {-1, -1};
  int err_pipe[2] = {-1, -1};
  if (!util::MakeCloexecPipe(in_pipe) || !util::MakeCloexecPipe(out_pipe) ||
      !util::MakeCloexecPipe(err_pipe)) {
    for (int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]}) {
      if (fd >= 0) {
        ::close(fd);
      }
    }
    return SpawnResult{.error = std::string("pipe: ") + std::strerror(errno)};
  }
  const char* cwd = request.cwd.empty() ? nullptr : request.cwd.c_str();
  const pid_t pid = platform::ForkWithSignalsBlocked();
  if (pid == 0) {
    ::setpgid(0, 0);
    ::dup2(in_pipe[0], 0);
    ::dup2(out_pipe[1], 1);
    ::dup2(err_pipe[1], 2);
    platform::RestoreDefaultSignalsInChild();
    platform::RestoreInheritedOpenFileLimitInChild();
    if (cwd != nullptr && ::chdir(cwd) != 0) {
      ::_exit(127);
    }
    ::execve(executable.c_str(), argv.data(), envp.data());
    ::_exit(errno == ENOENT ? 127 : 126);
  }
  if (pid > 0) {
    ::setpgid(pid, pid);
  }
  ::close(in_pipe[0]);
  ::close(out_pipe[1]);
  ::close(err_pipe[1]);
  if (pid < 0) {
    ::close(in_pipe[1]);
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);
    return SpawnResult{.error = std::string("fork: ") + std::strerror(errno)};
  }
  SetNonBlocking(in_pipe[1]);
  SetNonBlocking(out_pipe[0]);
  SetNonBlocking(err_pipe[0]);
  auto process = std::make_unique<Process>();
  process->pid = pid;
  process->in.fd = in_pipe[1];
  process->out.fd = out_pipe[0];
  process->err.fd = err_pipe[0];
  process->keep_on_detach = request.keep_on_detach;
  process->connection = connection;
  process->git_mutation = project::remote::IsGitMutation(request.argv);
  process->cwd = request.cwd;
  process->root = std::move(request.root);
  const std::size_t listed = std::min(request.argv.size(), kListedArgs);
  process->argv.reserve(listed);
  for (std::size_t i = 0; i < listed; ++i) {
    process->argv.push_back(request.argv[i].substr(0, kListedArgBytes));
  }
  process->pid_fd = OpenPidFd(pid);
  std::uint64_t handle = 0;
  {
    std::lock_guard lock(mutex_);
    handle = next_handle_++;
    process->handle = handle;
    processes_.emplace(handle, std::move(process));
  }
  wake_.Wake();
  return SpawnResult{.handle = handle, .pid = pid};
}

void ProcessTable::Stream::Close() {
  if (fd >= 0) {
    ::close(fd);
    fd = -1;
  }
}

void ProcessTable::Terminate(Process& process) {
  if (!process.exited && !process.kill_at.has_value()) {
    ::kill(-process.pid, SIGTERM);
    process.kill_at = std::chrono::steady_clock::now() + kKillGrace;
  }
}

void ProcessTable::WriteInput(Process& process) {
  Stream& in = process.in;
  while (in.fd >= 0 && in.held() > 0) {
    const std::string_view held = in.Held();
    const ssize_t n = ::write(in.fd, held.data(), held.size());
    if (n > 0) {
      in.ReleaseUpTo(in.base + static_cast<std::uint64_t>(n));
    } else if (n < 0 && errno == EAGAIN) {
      return;
    } else if (n == 0 || errno != EINTR) {
      in.Close();
    }
  }
  if (in.eof) {
    in.Close();
  }
}

bool ProcessTable::WriteStdin(std::uint64_t handle, std::string_view bytes) {
  bool taken = true;
  {
    std::lock_guard lock(mutex_);
    const auto it = processes_.find(handle);
    if (it == processes_.end() || it->second->in.fd < 0 || it->second->in.eof) {
      return false;
    }
    Process& process = *it->second;
    if (process.in.held() + bytes.size() > limits_.input_bytes) {
      util::Log("process table: a program does not read its input; ending it");
      Terminate(process);
      taken = false;
    } else {
      process.in.pending.append(bytes);
      WriteInput(process);
      if (process.in.fd < 0 || process.in.held() == 0) {
        return process.in.fd >= 0;
      }
    }
  }
  wake_.Wake();
  return taken;
}

bool ProcessTable::CloseStdin(std::uint64_t handle) {
  std::lock_guard lock(mutex_);
  const auto it = processes_.find(handle);
  if (it == processes_.end() || it->second->in.fd < 0) {
    return false;
  }
  it->second->in.eof = true;
  WriteInput(*it->second);
  return true;
}

bool ProcessTable::Signal(std::uint64_t handle, int signal) {
  std::lock_guard lock(mutex_);
  const auto it = processes_.find(handle);
  if (it == processes_.end() || it->second->exited) {
    return false;
  }
  return ::kill(-it->second->pid, signal) == 0;
}

bool ProcessTable::End(std::uint64_t handle) {
  {
    std::lock_guard lock(mutex_);
    const auto it = processes_.find(handle);
    if (it == processes_.end()) {
      return false;
    }
    Process& process = *it->second;
    process.keep_on_detach = false;
    process.detached_at.reset();
    Terminate(process);
  }
  wake_.Wake();
  return true;
}

void ProcessTable::Ack(std::uint64_t handle, std::uint64_t stdout_offset,
                       std::uint64_t stderr_offset) {
  {
    std::lock_guard lock(mutex_);
    const auto it = processes_.find(handle);
    if (it == processes_.end()) {
      return;
    }
    for (auto [stream, offset] : {std::pair{&it->second->out, stdout_offset},
                                  std::pair{&it->second->err, stderr_offset}}) {
      const std::uint64_t acked = std::min(offset, stream->sent);
      if (acked > stream->base) {
        stream->ReleaseUpTo(acked);
      }
    }
  }
  wake_.Wake();
}

bool ProcessTable::Attach(std::uint64_t connection, std::uint64_t handle,
                          std::uint64_t stdout_offset, std::uint64_t stderr_offset,
                          std::string* error) {
  {
    std::lock_guard lock(mutex_);
    const auto it = processes_.find(handle);
    if (it == processes_.end()) {
      *error = "no process with that handle";
      return false;
    }
    Process& process = *it->second;
    for (auto [stream, offset] : {std::pair{&process.out, stdout_offset},
                                  std::pair{&process.err, stderr_offset}}) {
      if (offset < stream->base || offset > stream->total()) {
        *error = "offset outside the output this server still holds";
        return false;
      }
    }
    for (auto [stream, offset] : {std::pair{&process.out, stdout_offset},
                                  std::pair{&process.err, stderr_offset}}) {
      stream->ReleaseUpTo(offset);
      stream->sent = offset;
    }
    process.connection = connection;
    process.detached_at.reset();
    process.exit_sent = false;
  }
  wake_.Wake();
  return true;
}

void ProcessTable::Release(std::uint64_t handle) {
  std::lock_guard lock(mutex_);
  const auto it = processes_.find(handle);
  if (it == processes_.end() || !it->second->exited) {
    return;
  }
  for (Stream* stream : {&it->second->in, &it->second->out, &it->second->err}) {
    stream->Close();
  }
  processes_.erase(it);
}

void ProcessTable::Detach(std::uint64_t connection) {
  {
    std::lock_guard lock(mutex_);
    for (auto& [handle, process] : processes_) {
      (void)handle;
      if (process->connection != connection) {
        continue;
      }
      process->connection = 0;
      process->detached_at = std::chrono::steady_clock::now();
      process->out.sent = process->out.base;
      process->err.sent = process->err.base;
      if (!process->keep_on_detach) {
        Terminate(*process);
      }
    }
  }
  wake_.Wake();
}

std::size_t ProcessTable::LiveCount() const {
  std::lock_guard lock(mutex_);
  return static_cast<std::size_t>(std::count_if(processes_.begin(), processes_.end(),
                                                [](const auto& p) { return !p.second->exited; }));
}

std::vector<ProcessTable::Listing> ProcessTable::List() const {
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard lock(mutex_);
  std::vector<Listing> list;
  list.reserve(processes_.size());
  for (const auto& [handle, process] : processes_) {
    std::optional<std::chrono::milliseconds> detached_for;
    if (process->connection == 0 && process->detached_at.has_value()) {
      detached_for = std::chrono::duration_cast<std::chrono::milliseconds>(now - *process->detached_at);
    }
    list.push_back(Listing{.handle = handle,
                           .root = process->root,
                           .argv = process->argv,
                           .pid = process->pid,
                           .cwd = process->cwd,
                           .kept = process->keep_on_detach,
                           .detached_for = detached_for,
                           .exited = process->exited,
                           .buffered_bytes = process->out.held() + process->err.held()});
  }
  return list;
}

void ProcessTable::Stream::ReleaseUpTo(std::uint64_t offset) {
  released += static_cast<std::size_t>(offset - base);
  base = offset;
  if (released == pending.size()) {
    pending.clear();
    released = 0;
  } else if (released > pending.size() / 2) {
    pending.erase(0, released);
    released = 0;
  }
}

bool ProcessTable::Readable(const Stream& stream) const {
  return stream.fd >= 0 && !stream.eof && stream.held() < limits_.retention_bytes;
}

void ProcessTable::Pump(Process& process, std::vector<Outgoing>& outgoing) {
  if (process.connection == 0) {
    return;
  }
  for (auto [stream, type] : {std::pair{&process.out, remote::FrameType::ProcStdout},
                              std::pair{&process.err, remote::FrameType::ProcStderr}}) {
    while (stream->sent < stream->total() &&
           stream->sent - stream->base < limits_.credit_bytes) {
      const std::size_t room = limits_.credit_bytes - static_cast<std::size_t>(stream->sent - stream->base);
      const std::size_t length = std::min({remote::RemoteFrameTransport::kMaxBulkChunkBytes, room,
                                           static_cast<std::size_t>(stream->total() - stream->sent)});
      Outgoing frame;
      frame.connection = process.connection;
      frame.type = type;
      frame.handle = process.handle;
      frame.bytes = std::string(stream->Held().substr(static_cast<std::size_t>(stream->sent - stream->base), length));
      outgoing.push_back(std::move(frame));
      stream->sent += length;
    }
  }
  const bool drained = process.out.sent == process.out.total() &&
                       process.err.sent == process.err.total();
  if (process.exited && !process.exit_sent && drained &&
      ((process.out.eof || process.out.fd < 0) && (process.err.eof || process.err.fd < 0))) {
    util::JsonObject params;
    params["handle"] = util::JsonValue(static_cast<std::int64_t>(process.handle));
    if (process.exit_signal != 0) {
      params["signal"] = util::JsonValue(static_cast<std::int64_t>(process.exit_signal));
    } else {
      params["code"] = util::JsonValue(static_cast<std::int64_t>(process.exit_code));
    }
    params["stdout_total"] = util::JsonValue(static_cast<std::int64_t>(process.out.total()));
    params["stderr_total"] = util::JsonValue(static_cast<std::int64_t>(process.err.total()));
    Outgoing exit;
    exit.connection = process.connection;
    exit.is_exit = true;
    if (process.git_mutation) {
      exit.git_cwd = process.cwd;
    }
    exit.handle = process.handle;
    exit.params = util::JsonValue(std::move(params));
    outgoing.push_back(std::move(exit));
    process.exit_sent = true;
  }
}

void ProcessTable::Flush(std::vector<Outgoing>& outgoing) {
  for (Outgoing& item : outgoing) {
    if (item.is_exit) {
      if (item.git_cwd.has_value() && sink_.git_exited) {
        util::JsonObject params = item.params.AsObject();
        params["git_generation"] =
            util::JsonValue(static_cast<std::int64_t>(sink_.git_exited(*item.git_cwd)));
        item.params = util::JsonValue(std::move(params));
      }
      util::InvokeIfSet(sink_.notify, item.connection, "proc/exit", item.handle, item.params);
    } else util::InvokeIfSet(sink_.content, item.connection, item.type, item.handle, item.bytes);
  }
  outgoing.clear();
}

void ProcessTable::Reap() {
  for (auto& [handle, process] : processes_) {
    (void)handle;
    if (process->exited) {
      continue;
    }
    int status = 0;
    const pid_t done = ::waitpid(process->pid, &status, WNOHANG);
    if (done != process->pid) {
      continue;
    }
    process->exited = true;
    if (process->pid_fd >= 0) {
      ::close(process->pid_fd);
      process->pid_fd = -1;
    }
    if (WIFSIGNALED(status)) {
      process->exit_signal = WTERMSIG(status);
    } else {
      process->exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
    process->in.Close();
    for (Stream* stream : {&process->out, &process->err}) {
      int left = 0;
      if (stream->fd >= 0 && ::ioctl(stream->fd, FIONREAD, &left) == 0) {
        stream->left_at_exit = stream->total() + static_cast<std::uint64_t>(left);
      }
    }
  }
}

void ProcessTable::ReadOutput(Stream& stream) {
  char buffer[kReadBytes];
  const ssize_t n = ::read(stream.fd, buffer, sizeof(buffer));
  if (n > 0) {
    stream.pending.append(buffer, static_cast<std::size_t>(n));
  } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
    stream.Close();
    stream.eof = true;
  }
}

std::optional<std::chrono::steady_clock::time_point> ProcessTable::CloseDrainedOutput(
    Process& process, std::chrono::steady_clock::time_point now, std::chrono::milliseconds grace) {
  if (!process.exited_at.has_value()) {
    process.exited_at = now;
  }
  const auto drained_by = *process.exited_at + grace;
  bool open = false;
  for (Stream* stream : {&process.out, &process.err}) {
    if (stream->fd < 0) {
      continue;
    }
    if (now < drained_by) {
      open = true;
    } else if (stream->total() >= stream->left_at_exit) {
      stream->Close();
      stream->eof = true;
    }
  }
  return open ? std::optional(drained_by) : std::nullopt;
}

void ProcessTable::Run() {
  std::vector<Outgoing> outgoing;
  std::vector<pollfd> fds;
  std::vector<std::pair<std::uint64_t, Stream Process::*>> owners;
  while (!stop_.load(std::memory_order_acquire)) {
    fds.clear();
    owners.clear();
    fds.push_back(pollfd{wake_.read_fd(), POLLIN, 0});
    std::size_t exit_fds = 0;
    bool any_unwatched = false;
    std::optional<std::chrono::steady_clock::time_point> next_kill;
    std::optional<std::chrono::steady_clock::time_point> next_drain;
    {
      std::lock_guard lock(mutex_);
      Reap();
      const auto now = std::chrono::steady_clock::now();
      for (auto it = processes_.begin(); it != processes_.end();) {
        Process& process = *it->second;
        if (process.keep_on_detach && process.connection == 0 && process.detached_at.has_value()) {
          const auto expires = *process.detached_at + limits_.keep_grace;
          if (now >= expires) {
            process.keep_on_detach = false;
            process.detached_at.reset();
            Terminate(process);
          } else if (!next_kill.has_value() || expires < *next_kill) {
            next_kill = expires;
          }
        }
        if (!process.exited && process.kill_at.has_value() && now >= *process.kill_at) {
          ::kill(-process.pid, SIGKILL);
          process.kill_at.reset();
        }
        if (!process.exited) {
          if (process.pid_fd >= 0) {
            fds.insert(fds.begin() + 1 + static_cast<std::ptrdiff_t>(exit_fds), pollfd{process.pid_fd, POLLIN, 0});
            ++exit_fds;
          } else {
            any_unwatched = true;
          }
          if (process.kill_at.has_value() && (!next_kill.has_value() || *process.kill_at < *next_kill)) {
            next_kill = process.kill_at;
          }
        }
        if (process.exited) {
          const auto drained_by = CloseDrainedOutput(process, now, limits_.exit_drain_grace);
          if (drained_by.has_value() && (!next_drain.has_value() || *drained_by < *next_drain)) {
            next_drain = drained_by;
          }
        }
        Pump(process, outgoing);
        if (process.exited && process.connection == 0 && !process.keep_on_detach) {
          for (Stream* stream : {&process.in, &process.out, &process.err}) {
            stream->Close();
          }
          it = processes_.erase(it);
          continue;
        }
        for (Stream Process::* stream : {&Process::out, &Process::err}) {
          if (Readable(process.*stream)) {
            fds.push_back(pollfd{(process.*stream).fd, POLLIN, 0});
            owners.emplace_back(process.handle, stream);
          }
        }
        if (process.in.fd >= 0 && process.in.held() > 0) {
          fds.push_back(pollfd{process.in.fd, POLLOUT, 0});
          owners.emplace_back(process.handle, &Process::in);
        }
        ++it;
      }
    }
    Flush(outgoing);
    int timeout_ms = any_unwatched ? 50 : -1;
    for (const auto& deadline : {next_kill, next_drain}) {
      if (!deadline.has_value()) {
        continue;
      }
      const auto until = std::chrono::duration_cast<std::chrono::milliseconds>(
                             *deadline - std::chrono::steady_clock::now())
                             .count();
      const int deadline_ms = static_cast<int>(std::clamp<std::int64_t>(until + 1, 0, 60'000));
      timeout_ms = timeout_ms < 0 ? deadline_ms : std::min(timeout_ms, deadline_ms);
    }
    if (::poll(fds.data(), fds.size(), timeout_ms) < 0 && errno != EINTR) {
      util::Log("process table: poll failed");
      return;
    }
    if ((fds[0].revents & POLLIN) != 0) {
      wake_.Drain();
    }
    std::lock_guard lock(mutex_);
    for (std::size_t i = 1 + exit_fds; i < fds.size(); ++i) {
      if ((fds[i].revents & (POLLIN | POLLOUT | POLLHUP | POLLERR)) == 0) {
        continue;
      }
      const auto& owner = owners[i - 1 - exit_fds];
      const auto it = processes_.find(owner.first);
      if (it == processes_.end()) {
        continue;
      }
      if (owner.second == &Process::in) {
        WriteInput(*it->second);
      } else {
        ReadOutput((*it->second).*owner.second);
      }
    }
  }
}

}
