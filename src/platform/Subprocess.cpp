#include "platform/Subprocess.h"

#include "platform/ChildSignals.h"
#include "platform/OpenFileLimit.h"
#include "platform/PidFd.h"
#include "platform/RunCancellation.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <thread>

#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"

#include <array>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "util/Log.h"
#include "util/PosixFd.h"
#include "util/PosixPipe.h"
#include "util/ScopeExit.h"
#include "util/ThreadName.h"

extern "C" char** environ;

namespace microide::platform {

namespace {

bool IsValidEnvironmentName(const std::string& name) {
  return !name.empty() && name.find('=') == std::string::npos &&
         name.find('\0') == std::string::npos;
}

using util::ScopeExit;
using util::SetNonBlocking;
using util::UniqueFd;

bool OpenPipe(bool enabled, std::array<UniqueFd, 2>* pipe_fds) {
  if (pipe_fds == nullptr) {
    return false;
  }
  (*pipe_fds)[0].Reset();
  (*pipe_fds)[1].Reset();
  if (!enabled) {
    return true;
  }

  int raw_pipe[2] = {-1, -1};
  if (!microide::util::MakeCloexecPipe(raw_pipe)) {
    return false;
  }
  (*pipe_fds)[0].Reset(raw_pipe[0]);
  (*pipe_fds)[1].Reset(raw_pipe[1]);
  return true;
}

bool DrainReadyPipe(UniqueFd* fd, std::string* output, std::size_t max_bytes) {
  if (fd == nullptr || !fd->IsValid() || output == nullptr) {
    return false;
  }

  std::array<char, 4096> buffer{};
  while (true) {
    if (output->size() >= max_bytes) {
      return true;
    }
    const ssize_t bytes_read = read(fd->Get(), buffer.data(), buffer.size());
    if (bytes_read > 0) {
      const std::size_t room = max_bytes - output->size();
      const std::size_t take = std::min(room, static_cast<std::size_t>(bytes_read));
      output->append(buffer.data(), take);
      if (take < static_cast<std::size_t>(bytes_read)) {
        return true;
      }
      continue;
    }
    if (bytes_read == 0) {
      fd->Reset();
      return false;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      return false;
    }
    fd->Reset();
    return false;
  }
}

enum class RunEnd { Finished, TimedOut, Truncated, Cancelled };

bool Cancelled(const RunCancellation* cancellation) {
  return cancellation != nullptr && cancellation->cancelled();
}

pollfd CancellationPoll(RunCancellation* cancellation) {
  return {.fd = cancellation != nullptr ? cancellation->ReadableOnceCancelled() : -1, .events = POLLIN, .revents = 0};
}

RunEnd PumpChildIo(UniqueFd* stdin_fd,
                 const std::string& stdin_text,
                 UniqueFd* stdout_fd,
                 std::string* stdout_text,
                 UniqueFd* stderr_fd,
                 std::string* stderr_text,
                 int timeout_ms,
                 RunCancellation* cancellation) {
  using Clock = std::chrono::steady_clock;
  const bool bounded = timeout_ms > 0;
  const Clock::time_point deadline =
      bounded ? Clock::now() + std::chrono::milliseconds(timeout_ms) : Clock::time_point{};
  if (stdin_fd != nullptr && stdin_fd->IsValid()) {
    SetNonBlocking(stdin_fd->Get());
    if (stdin_text.empty()) {
      stdin_fd->Reset();
    }
  }
  if (stdout_fd != nullptr && stdout_fd->IsValid()) {
    SetNonBlocking(stdout_fd->Get());
  }
  if (stderr_fd != nullptr && stderr_fd->IsValid()) {
    SetNonBlocking(stderr_fd->Get());
  }

  std::size_t stdin_offset = 0;
  while (true) {
    std::array<pollfd, 4> poll_fds{};
    nfds_t count = 0;
    int stdout_index = -1;
    int stderr_index = -1;
    int stdin_index = -1;

    if (stdout_fd != nullptr && stdout_fd->IsValid()) {
      stdout_index = static_cast<int>(count);
      poll_fds[count++] = pollfd{.fd = stdout_fd->Get(), .events = POLLIN | POLLHUP, .revents = 0};
    }
    if (stderr_fd != nullptr && stderr_fd->IsValid()) {
      stderr_index = static_cast<int>(count);
      poll_fds[count++] = pollfd{.fd = stderr_fd->Get(), .events = POLLIN | POLLHUP, .revents = 0};
    }
    if (stdin_fd != nullptr && stdin_fd->IsValid()) {
      stdin_index = static_cast<int>(count);
      poll_fds[count++] = pollfd{.fd = stdin_fd->Get(), .events = POLLOUT, .revents = 0};
    }

    if (count == 0) {
      break;
    }
    poll_fds[count++] = CancellationPoll(cancellation);
    if (Cancelled(cancellation)) {
      return RunEnd::Cancelled;
    }

    int poll_timeout = -1;
    if (bounded) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
          deadline - Clock::now());
      if (remaining.count() <= 0) {
        return RunEnd::TimedOut;
      }
      poll_timeout = static_cast<int>(remaining.count());
    }

    const int poll_result = poll(poll_fds.data(), count, poll_timeout);
    if (poll_result < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (poll_result == 0) {
      return RunEnd::TimedOut;
    }

    if (stdout_index >= 0 &&
        (poll_fds[stdout_index].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
      if (DrainReadyPipe(stdout_fd, stdout_text, kMaxSubprocessCaptureBytes)) {
        return RunEnd::Truncated;
      }
    }
    if (stderr_index >= 0 &&
        (poll_fds[stderr_index].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
      if (DrainReadyPipe(stderr_fd, stderr_text, kMaxSubprocessCaptureBytes)) {
        return RunEnd::Truncated;
      }
    }
    if (stdin_index >= 0 &&
        (poll_fds[stdin_index].revents & (POLLOUT | POLLERR | POLLHUP)) != 0) {
      const ssize_t written =
          write(stdin_fd->Get(), stdin_text.data() + stdin_offset, stdin_text.size() - stdin_offset);
      if (written > 0) {
        stdin_offset += static_cast<std::size_t>(written);
        if (stdin_offset >= stdin_text.size()) {
          stdin_fd->Reset();
        }
      } else if (written < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
      } else {
        stdin_fd->Reset();
      }
    }
  }
  return RunEnd::Finished;
}

void RecordSpawnPhaseNs(const char* phase, std::chrono::steady_clock::time_point start) {
  if (!util::PerformanceTrace::SummaryEnabled()) {
    return;
  }
  const auto elapsed = std::chrono::steady_clock::now() - start;
  char label[48];
  std::snprintf(label, sizeof(label), "platform::RunSubprocess::%s", phase);
  util::PerformanceTrace::RecordSampleNs(
      label,
      static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()));
}

void BuildChildEnvironment(const std::vector<SubprocessEnvironmentOverride>& overrides,
                           std::vector<std::string>& storage, std::vector<char*>& pointers) {
  storage.clear();
  for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
    storage.emplace_back(*entry);
  }
  for (const auto& override_entry : overrides) {
    if (!IsValidEnvironmentName(override_entry.name)) {
      continue;
    }
    const std::string prefix = override_entry.name + "=";
    storage.erase(std::remove_if(storage.begin(), storage.end(),
                                 [&](const std::string& env_entry) {
                                   return env_entry.size() >= prefix.size() &&
                                          env_entry.compare(0, prefix.size(), prefix) == 0;
                                 }),
                  storage.end());
    if (override_entry.value.has_value()) {
      storage.push_back(prefix + *override_entry.value);
    }
  }
  pointers.clear();
  pointers.reserve(storage.size() + 1);
  for (std::string& env_entry : storage) {
    pointers.push_back(env_entry.data());
  }
  pointers.push_back(nullptr);
}

std::string SearchPathIn(const std::vector<std::string>& environment) {
  constexpr std::string_view kName = "PATH=";
  for (const std::string& entry : environment) {
    if (entry.starts_with(kName)) {
      return entry.substr(kName.size());
    }
  }
  return {};
}

int ReapChild(pid_t pid) {
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  return status;
}

SubprocessResult RunSubprocessUninstrumented(const std::vector<std::string>& argv,
                                             const SubprocessOptions& options) {
  SubprocessResult result;
  if (argv.empty()) {
    return result;
  }
  if (Cancelled(options.cancellation)) {
    result.cancelled = true;
    return result;
  }

  std::array<UniqueFd, 2> stdout_pipe;
  std::array<UniqueFd, 2> stderr_pipe;
  std::array<UniqueFd, 2> stdin_pipe;

  constexpr bool needs_stdin = true;
  if (!OpenPipe(options.capture_stdout, &stdout_pipe) ||
      !OpenPipe(options.capture_stderr, &stderr_pipe) || !OpenPipe(needs_stdin, &stdin_pipe)) {
    return result;
  }

  const bool has_env_overrides = !options.environment_overrides.empty();
  std::vector<std::string> child_env_storage;
  std::vector<char*> child_envp;
  if (has_env_overrides) {
    BuildChildEnvironment(options.environment_overrides, child_env_storage, child_envp);
  }
  std::vector<char*> raw_argv = RawArguments(argv);
  const std::string cwd_string = options.cwd.empty() ? std::string() : options.cwd.string();
  const std::string program =
      has_env_overrides ? ResolveExecutable(argv.front(), child_env_storage, cwd_string) : argv.front();

  const auto fork_start = std::chrono::steady_clock::now();
  const pid_t pid = StartChildSharingMemory([&] {
    if (options.capture_stdout) {
      dup2(stdout_pipe[1].Get(), STDOUT_FILENO);
    }
    if (options.capture_stderr) {
      dup2(stderr_pipe[1].Get(), STDERR_FILENO);
    } else if (options.silence_stderr) {
      const UniqueFd devnull(open("/dev/null", O_WRONLY | O_CLOEXEC));
      if (devnull.IsValid()) {
        dup2(devnull.Get(), STDERR_FILENO);
      }
    }
    dup2(stdin_pipe[0].Get(), STDIN_FILENO);
    if (!cwd_string.empty() && chdir(cwd_string.c_str()) != 0) {
      _exit(127);
    }
    RestoreDefaultSignalsInChild();
    RestoreInheritedOpenFileLimitInChild();
    ApplyChildSandbox(options.sandbox);
    if (!has_env_overrides) {
      execvp(raw_argv[0], raw_argv.data());
    } else if (program.find('/') != std::string::npos) {
      execvpe(program.c_str(), raw_argv.data(), child_envp.data());
    } else {
      errno = ENOENT;
    }
    _exit(errno == ENOENT ? 127 : 126);
  });
  if (pid < 0) {
    return result;
  }

  RecordSpawnPhaseNs("Fork", fork_start);

  stdout_pipe[1].Reset();
  stderr_pipe[1].Reset();
  stdin_pipe[0].Reset();

  const auto wait_start = std::chrono::steady_clock::now();
  RunEnd end =
      PumpChildIo(&stdin_pipe[1], options.stdin_text,
                  options.capture_stdout ? &stdout_pipe[0] : nullptr, &result.stdout_text,
                  options.capture_stderr ? &stderr_pipe[0] : nullptr, &result.stderr_text,
                  options.timeout_ms, options.cancellation);
  RecordSpawnPhaseNs("Pump", wait_start);
  const auto reap_start = std::chrono::steady_clock::now();
  const ScopeExit reap_scope([&reap_start]() { RecordSpawnPhaseNs("Reap", reap_start); });

  stdin_pipe[1].Reset();
  stdout_pipe[0].Reset();
  stderr_pipe[0].Reset();

  if (end == RunEnd::Finished && (options.timeout_ms > 0 || options.cancellation != nullptr)) {
    const auto deadline = options.timeout_ms > 0 ? wait_start + std::chrono::milliseconds(options.timeout_ms)
                                                 : std::chrono::steady_clock::time_point::max();
    const auto reap_finished = [&](int probe_status) {
      if (WIFEXITED(probe_status)) {
        result.exit_code = WEXITSTATUS(probe_status);
      } else if (WIFSIGNALED(probe_status)) {
        result.exit_code = 128 + WTERMSIG(probe_status);
      }
    };
    UniqueFd child_pidfd(OpenPidFd(pid));
    while (true) {
      int probe_status = 0;
      const pid_t probed = waitpid(pid, &probe_status, WNOHANG);
      if (probed == pid) {
        reap_finished(probe_status);
        return result;
      }
      if (probed < 0 && errno != EINTR) {
        result.exit_code = -1;
        return result;
      }
      if (Cancelled(options.cancellation)) {
        end = RunEnd::Cancelled;
        break;
      }
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        end = RunEnd::TimedOut;
        break;
      }
      const auto remaining_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    deadline - now)
                                    .count();
      if (child_pidfd.IsValid()) {
        std::array<pollfd, 2> waits{pollfd{.fd = child_pidfd.Get(), .events = POLLIN, .revents = 0},
                                    CancellationPoll(options.cancellation)};
        poll(waits.data(), waits.size(), static_cast<int>(std::min<long long>(remaining_ms + 1, 1000)));
        continue;
      }
      poll(nullptr, 0, 1);
    }
  }

  if (end != RunEnd::Finished) {
    result.timed_out = end == RunEnd::TimedOut;
    result.truncated = end == RunEnd::Truncated;
    result.cancelled = end == RunEnd::Cancelled;
    kill(pid, SIGKILL);
  }

  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      result.exit_code = -1;
      return result;
    }
  }

  if (WIFEXITED(status)) {
    result.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.exit_code = 128 + WTERMSIG(status);
  }
  return result;
}

}

std::string ResolveExecutable(const std::string& name, const std::vector<std::string>& environment,
                              const std::string& cwd) {
  if (name.find('/') != std::string::npos) {
    return name;
  }
  const std::string search_path = SearchPathIn(environment);
  const std::string_view directories =
      search_path.empty() ? std::string_view("/usr/local/bin:/usr/bin:/bin") : std::string_view(search_path);
  std::size_t start = 0;
  while (start <= directories.size()) {
    const std::size_t end = std::min(directories.find(':', start), directories.size());
    std::string directory(directories.substr(start, end - start));
    if (directory.empty()) {
      directory = ".";
    }
    std::string candidate = directory + "/" + name;
    if (!candidate.starts_with('/') && cwd.starts_with('/')) {
      candidate = cwd + "/" + candidate;
    }
    struct stat status {};
    if (stat(candidate.c_str(), &status) == 0 && S_ISREG(status.st_mode) && access(candidate.c_str(), X_OK) == 0) {
      return candidate;
    }
    start = end + 1;
  }
  return name;
}

SubprocessResult RunSubprocess(const std::vector<std::string>& argv,
                               const SubprocessOptions& options) {
  util::PerformanceTrace::ScopeLabel label("platform::RunSubprocess");
  if (!argv.empty()) {
    std::string_view program = argv.front();
    const std::size_t slash = program.find_last_of('/');
    if (slash != std::string_view::npos) {
      program.remove_prefix(slash + 1);
    }
    label.Field("program", program);
    bool skip_next_value = false;
    for (std::size_t i = 1; i < argv.size(); ++i) {
      const std::string_view argument = argv[i];
      if (skip_next_value) {
        skip_next_value = false;
        continue;
      }
      if (!argument.empty() && argument.front() == '-') {
        skip_next_value = argument == "-C" || argument == "-c";
        continue;
      }
      constexpr std::size_t kMaxSubcommandLength = 24;
      const bool looks_like_subcommand =
          !argument.empty() && argument.size() <= kMaxSubcommandLength &&
          std::all_of(argument.begin(), argument.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
          });
      if (looks_like_subcommand) {
        label.Field("sub", argument);
      }
      break;
    }
  }
  util::PerformanceTrace::Scope scope(label.View());

  const auto start = std::chrono::steady_clock::now();
  SubprocessResult result = RunSubprocessUninstrumented(argv, options);
  const auto elapsed = std::chrono::steady_clock::now() - start;

  util::AddPerformanceCounter(util::PerfCounterId::SubprocessSpawns);
  util::AddPerformanceCounter(
      util::PerfCounterId::SubprocessWaitMs,
      static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
  util::AddPerformanceCounter(util::PerfCounterId::SubprocessOutputBytes,
                              result.stdout_text.size() + result.stderr_text.size());
  if (result.timed_out) {
    util::AddPerformanceCounter(util::PerfCounterId::SubprocessTimeouts);
  }
  return result;
}

std::vector<char*> RawArguments(const std::vector<std::string>& argv) {
  std::vector<char*> raw;
  raw.reserve(argv.size() + 1);
  for (const std::string& word : argv) {
    raw.push_back(const_cast<char*>(word.c_str()));
  }
  raw.push_back(nullptr);
  return raw;
}

int StartDetachedProcess(const std::vector<std::string>& argv) {
  if (argv.empty()) {
    return EINVAL;
  }
  const UniqueFd devnull(open("/dev/null", O_RDWR | O_CLOEXEC));
  if (!devnull.IsValid()) {
    return errno;
  }
  int exec_error_pipe[2] = {-1, -1};
  if (!util::MakeCloexecPipe(exec_error_pipe)) {
    return errno;
  }
  const UniqueFd exec_error_reader(exec_error_pipe[0]);
  UniqueFd exec_error_writer(exec_error_pipe[1]);
  std::vector<char*> raw_argv = RawArguments(argv);
  const pid_t pid = StartChildSharingMemory([&] {
    setsid();
    for (const int stream : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
      dup2(devnull.Get(), stream);
    }
    RestoreDefaultSignalsInChild();
    RestoreInheritedOpenFileLimitInChild();
    execvp(raw_argv[0], raw_argv.data());
    const int failure = errno;
    (void)!write(exec_error_writer.Get(), &failure, sizeof(failure));
  });
  if (pid < 0) {
    return errno;
  }
  exec_error_writer.Reset();
  int exec_error = 0;
  ssize_t reported = 0;
  do {
    reported = read(exec_error_reader.Get(), &exec_error, sizeof(exec_error));
  } while (reported < 0 && errno == EINTR);
  if (reported == static_cast<ssize_t>(sizeof(exec_error))) {
    (void)ReapChild(pid);
    return exec_error;
  }
  std::thread([pid, program = argv.front()]() {
    util::NameCurrentThread("child-reap");
    if (const int status = ReapChild(pid); WIFEXITED(status) && WEXITSTATUS(status) != 0) {
      util::Log(program + " exited with " + std::to_string(WEXITSTATUS(status)));
    }
  }).detach();
  return 0;
}

}
