#include "TestSupport.h"

#include "platform/Subprocess.h"
#include "support/TestPaths.h"
#include "util/Parse.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <ctime>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>

#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace microide::tests {

void AddTest(std::vector<TestCase>& tests, std::string_view name, std::function<void()> run) {
  tests.push_back(TestCase{std::string(name), std::move(run)});
}

void Expect(bool condition, std::string_view message) {
  if (!condition) {
    throw std::runtime_error(std::string(message));
  }
}

namespace {

std::mutex g_skips_mutex;
std::vector<std::string> g_skips;

}

void SkipHere(std::string_view reason) {
  const std::lock_guard lock(g_skips_mutex);
  g_skips.emplace_back(reason);
}

std::optional<std::filesystem::path> DirectoryOnAnotherFilesystem(const std::filesystem::path& than) {
  struct stat here {};
  if (::stat(than.c_str(), &here) != 0) {
    return std::nullopt;
  }
  const char* runtime = std::getenv("XDG_RUNTIME_DIR");
  for (const std::filesystem::path& candidate :
       {std::filesystem::path("/dev/shm"), std::filesystem::path(runtime != nullptr ? runtime : "")}) {
    struct stat there {};
    if (!candidate.empty() && ::stat(candidate.c_str(), &there) == 0 && there.st_dev != here.st_dev &&
        ::access(candidate.c_str(), W_OK | X_OK) == 0) {
      return candidate;
    }
  }
  return std::nullopt;
}

std::vector<std::string> TakeSkips() {
  const std::lock_guard lock(g_skips_mutex);
  return std::exchange(g_skips, {});
}

namespace {

#if defined(MICROIDE_TEST_SANITIZER_BUILD)
#elif defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
#define MICROIDE_TEST_SANITIZER_BUILD 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
#define MICROIDE_TEST_SANITIZER_BUILD 1
#endif
#endif

#if defined(MICROIDE_TEST_SANITIZER_BUILD)
constexpr int kWaitTimeoutScale = 4;
#else
constexpr int kWaitTimeoutScale = 1;
#endif

}

bool IsSanitizerBuild() { return kWaitTimeoutScale != 1; }

bool IsThreadSanitizerBuild() {
#if defined(__SANITIZE_THREAD__)
  return true;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
  return true;
#else
  return false;
#endif
#else
  return false;
#endif
}

bool MachineIsOversubscribed() {
  double load = 0.0;
  const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
  return getloadavg(&load, 1) == 1 && load > threads;
}

namespace {

std::optional<std::uint64_t> CpuStallTotalMicros() {
  std::ifstream pressure("/proc/pressure/cpu");
  std::string line;
  while (std::getline(pressure, line)) {
    if (!line.starts_with("some ")) {
      continue;
    }
    const std::size_t at = line.find("total=");
    if (at == std::string::npos) {
      return std::nullopt;
    }
    return std::strtoull(line.c_str() + at + 6, nullptr, 10);
  }
  return std::nullopt;
}

constexpr double kStarvedFraction = 0.10;

}

TimingWindow::TimingWindow() : start_(std::chrono::steady_clock::now()) {
  if (const auto total = CpuStallTotalMicros(); total.has_value()) {
    start_stall_us_ = *total;
    stall_known_ = true;
  }
}

std::chrono::steady_clock::duration TimingWindow::Elapsed() const {
  return std::chrono::steady_clock::now() - start_;
}

double TimingWindow::StalledFraction() const {
  const auto total = CpuStallTotalMicros();
  const auto elapsed_us =
      std::chrono::duration_cast<std::chrono::microseconds>(Elapsed()).count();
  if (!stall_known_ || !total.has_value() || elapsed_us <= 0 || *total < start_stall_us_) {
    return 0.0;
  }
  return std::min(1.0, static_cast<double>(*total - start_stall_us_) / static_cast<double>(elapsed_us));
}

bool TimingWindow::Trustworthy() const {
  return !IsSanitizerBuild() && !MachineIsOversubscribed() && StalledFraction() < kStarvedFraction;
}

bool TimingWindow::Within(std::chrono::milliseconds budget) const {
  return Within(Elapsed(), budget);
}

bool TimingWindow::Within(std::chrono::steady_clock::duration measured,
                          std::chrono::milliseconds budget) const {
  const int starved = StalledFraction() < kStarvedFraction ? 1 : 4;
  return measured <= budget * kWaitTimeoutScale * starved;
}

std::string TimingWindow::Describe() const {
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Elapsed()).count();
  return "took " + std::to_string(ms) + " ms (" +
         std::to_string(static_cast<int>(StalledFraction() * 100.0)) + "% of it starved)";
}

namespace {

std::chrono::nanoseconds ThreadCpuTime() {
  timespec now{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
  return std::chrono::seconds(now.tv_sec) + std::chrono::nanoseconds(now.tv_nsec);
}

}

CpuTimingWindow::CpuTimingWindow() : start_(ThreadCpuTime()) {}

std::chrono::nanoseconds CpuTimingWindow::Elapsed() const {
  return ThreadCpuTime() - start_;
}

bool CpuTimingWindow::Within(std::chrono::nanoseconds measured, std::chrono::milliseconds budget) const {
  constexpr int kThreadSanitizerCpuScale = 15;
  return measured <= budget * (IsThreadSanitizerBuild() ? kThreadSanitizerCpuScale : kWaitTimeoutScale);
}

std::string CpuTimingWindow::Describe() const {
  return "used " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(Elapsed()).count()) +
         " ms of the thread's CPU";
}

namespace {

std::mutex g_awaited_mutex;
std::string g_awaited;

}

void SetAwaited(std::string_view what) {
  std::lock_guard lock(g_awaited_mutex);
  g_awaited = what;
}

void Await(const std::function<bool()>& met, std::string_view what) {
  SetAwaited(what);
  while (!met()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  SetAwaited({});
}

void Await(const std::function<bool()>& met, const std::function<std::string()>& describe) {
  constexpr int kPollsBetweenDescriptions = 200;
  for (int polls = 0; !met(); ++polls) {
    if (polls % kPollsBetweenDescriptions == 0) {
      SetAwaited(describe());
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  SetAwaited({});
}

std::string WhatTheTestAwaits() {
  std::lock_guard lock(g_awaited_mutex);
  return g_awaited;
}

bool WaitUntil(const std::function<bool()>& predicate,
               std::chrono::milliseconds timeout,
               std::chrono::milliseconds poll_interval,
               const std::function<void()>& pump) {
  const auto deadline = std::chrono::steady_clock::now() + timeout * kWaitTimeoutScale;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pump) {
      pump();
    }
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(poll_interval);
  }
  if (pump) {
    pump();
  }
  return predicate();
}

std::filesystem::path FixturePath(std::string_view relative_path) {
  return TestRoot() / "fixtures" / relative_path;
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    throw std::runtime_error("failed to read file: " + path.string());
  }

  std::ostringstream buffer;
  buffer << stream.rdbuf();
  return buffer.str();
}

bool Holds(const std::filesystem::path& path, std::string_view text) {
  std::error_code error;
  return std::filesystem::is_regular_file(path, error) && ReadFile(path) == text;
}

std::map<std::string, FileStamp> StampsOf(const std::filesystem::path& root, const std::vector<std::string>& files) {
  std::map<std::string, FileStamp> stamps;
  for (const std::string& file : files) {
    std::error_code error;
    const std::filesystem::file_time_type written = std::filesystem::last_write_time(root / file, error);
    const bool regular = std::filesystem::is_regular_file(root / file, error);
    stamps[file] = FileStamp{.bytes = regular ? ReadFile(root / file) : std::string(), .written = written};
  }
  return stamps;
}

std::map<std::string, FileStamp> StampsUnder(const std::filesystem::path& root) {
  std::vector<std::string> files;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
    files.push_back(entry.path().lexically_relative(root).generic_string());
  }
  return StampsOf(root, files);
}

void WriteFileLater(const std::filesystem::path& path, const std::string& content) {
  const std::filesystem::file_time_type before = std::filesystem::last_write_time(path);
  WriteFile(path, content);
  std::filesystem::last_write_time(path, before + std::chrono::seconds(1));
}

void WriteFile(const std::filesystem::path& path, const std::string& content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream stream(path, std::ios::binary);
  if (!stream) {
    throw std::runtime_error("failed to write file: " + path.string());
  }
  stream << content;
}

void CopyTree(const std::filesystem::path& source, const std::filesystem::path& destination) {
  const std::filesystem::path normalized_source = source.lexically_normal();
  const std::filesystem::path normalized_destination = destination.lexically_normal();
  std::filesystem::create_directories(normalized_destination);
  for (const auto& entry : std::filesystem::recursive_directory_iterator(normalized_source)) {
    const auto relative = entry.path().lexically_relative(normalized_source);
    const auto target = normalized_destination / relative;
    if (entry.is_directory()) {
      std::filesystem::create_directories(target);
      continue;
    }
    std::filesystem::create_directories(target.parent_path());
    WriteFile(target, ReadFile(entry.path()));
  }
}

bool SendAll(int fd, std::string_view data) {
  while (!data.empty()) {
    const ssize_t sent = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
    if (sent <= 0) {
      return false;
    }
    data.remove_prefix(static_cast<std::size_t>(sent));
  }
  return true;
}

std::string ShellEscape(std::string_view text) {
  std::string escaped;
  escaped.reserve(text.size() + 8);
  for (char c : text) {
    if (c == '\'') {
      escaped += "'\\''";
    } else {
      escaped.push_back(c);
    }
  }
  return escaped;
}

std::string EscapedRepoPath(const std::filesystem::path& repo_path) {
  std::string path = repo_path.lexically_normal().generic_string();
  std::replace(path.begin(), path.end(), '\\', '/');
  return ShellEscape(path);
}

int RunCommand(const std::string& command) {
  return std::system(command.c_str());
}

void RequireCommandSuccess(const std::string& command, std::string_view context) {
  if (RunCommand(command) != 0) {
    throw std::runtime_error(std::string(context) + ": command failed: " + command);
  }
}

int RunGitCommand(const std::filesystem::path& repo_path, const std::vector<std::string>& args) {
  platform::SubprocessOptions options;
  options.cwd = repo_path;
  options.capture_stdout = false;
  options.capture_stderr = false;

  std::vector<std::string> command;
  command.reserve(args.size() + 1);
  command.emplace_back("git");
  command.insert(command.end(), args.begin(), args.end());
  return platform::RunSubprocess(command, options).exit_code;
}

void RequireGitCommandSuccess(const std::filesystem::path& repo_path,
                              const std::vector<std::string>& args,
                              std::string_view context) {
  if (RunGitCommand(repo_path, args) != 0) {
    std::ostringstream command_text;
    command_text << "git";
    for (const auto& arg : args) {
      command_text << ' ' << arg;
    }
    throw std::runtime_error(std::string(context) + ": command failed: " + command_text.str());
  }
}

void InitializeGitRepo(const std::filesystem::path& repo_path) {
  std::filesystem::create_directories(repo_path);
  RequireGitCommandSuccess(repo_path, {"-c", "init.defaultBranch=main", "init", "."}, "git init");
  NameGitCommitter(repo_path);
}

void NameGitCommitter(const std::filesystem::path& repo_path) {
  RequireGitCommandSuccess(repo_path, {"config", "user.name", "Microide Tests"},
                           "git config user.name");
  RequireGitCommandSuccess(repo_path, {"config", "user.email", "microide-tests@example.com"},
                           "git config user.email");
}

void CommitAll(const std::filesystem::path& repo_path,
               std::string_view message,
               std::string_view context) {
  RequireGitCommandSuccess(repo_path, {"add", "."}, std::string(context) + " add");
  RequireGitCommandSuccess(repo_path, {"commit", "-m", std::string(message)},
                           std::string(context) + " commit");
}

void WritePluginInit(const std::filesystem::path& root, std::string_view directory_name,
                     std::string_view content) {
  WriteFile(root / directory_name / "init.lua", std::string(content));
}

namespace {

constexpr std::string_view kTemporaryPrefix = "microide-tests-";

void ReapOrphanedTemporaryDirectories(const std::filesystem::path& base) {
  const auto now = std::filesystem::file_time_type::clock::now();
  std::error_code walk;
  for (std::filesystem::directory_iterator it(base, walk), end; !walk && it != end; it.increment(walk)) {
    const std::string name = it->path().filename().string();
    if (name.rfind(kTemporaryPrefix, 0) != 0) {
      continue;
    }
    const std::string_view rest = std::string_view(name).substr(kTemporaryPrefix.size());
    bool orphaned = false;
    if (!rest.empty() && rest.front() == 'p') {
      const std::size_t dash = rest.find('-');
      const std::optional<int> pid = util::ParseInt(rest.substr(1, dash == std::string_view::npos ? rest.size() : dash - 1));
      orphaned = pid.has_value() && *pid > 0 && ::kill(static_cast<pid_t>(*pid), 0) != 0 && errno == ESRCH;
    } else {
      std::error_code ec;
      const auto written = std::filesystem::last_write_time(it->path(), ec);
      orphaned = !ec && now - written > std::chrono::hours(1);
    }
    if (orphaned) {
      std::error_code ec;
      std::filesystem::remove_all(it->path(), ec);
    }
  }
}

}

TemporaryDirectory::TemporaryDirectory() {
  static std::atomic<unsigned long long> counter{0};
  const auto base = std::filesystem::temp_directory_path();
  static std::once_flag reaped;
  std::call_once(reaped, [&base] { ReapOrphanedTemporaryDirectories(base); });
  const std::string owner = "p" + std::to_string(::getpid()) + "-";
  for (;;) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto id = counter.fetch_add(1, std::memory_order_relaxed);
    const auto candidate =
        base / (std::string(kTemporaryPrefix) + owner + std::to_string(stamp) + "-" + std::to_string(id));
    std::error_code error;
    if (std::filesystem::create_directories(candidate, error) && !error) {
      path_ = candidate;
      break;
    }
  }
}

TemporaryDirectory::~TemporaryDirectory() {
  std::error_code error;
  std::filesystem::remove_all(path_, error);
}

ScopedEnvVar::ScopedEnvVar(std::string name, std::string value) : name_(std::move(name)) {
  const char* previous = std::getenv(name_.c_str());
  if (previous != nullptr) {
    had_previous_ = true;
    previous_value_ = previous;
  }
  Set(value);
}

ScopedEnvVar::~ScopedEnvVar() {
  if (had_previous_) {
    Set(previous_value_);
    return;
  }
  unsetenv(name_.c_str());
}

void ScopedEnvVar::Set(const std::string& value) {
  setenv(name_.c_str(), value.c_str(), 1);
}

}
