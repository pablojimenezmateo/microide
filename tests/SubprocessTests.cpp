#include "TestSupport.h"

#include "platform/AsyncSubprocess.h"
#include "platform/ChildSignals.h"
#include "platform/CrashDiagnostics.h"
#include "platform/HostPlatform.h"
#include "platform/OpenFileLimit.h"
#include "platform/RunCancellation.h"
#include "platform/Subprocess.h"
#include "platform/SubprocessSandbox.h"
#include "util/CoverageProfile.h"
#include "util/CrashPoint.h"
#include "util/CrashPointControl.h"
#include "util/PosixFd.h"
#include "support/ScopedOpenFileLimit.h"

#include <algorithm>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <string_view>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace microide::tests {
namespace {

using microide::platform::RunSubprocess;
using microide::platform::SubprocessEnvironmentOverride;
using microide::platform::SubprocessOptions;

void TestAllowUserToolchainsGrantsPerUserInstallsOnly() {
  platform::SubprocessSandbox sandbox;
  const std::filesystem::path home = "/home/qa";
  platform::AllowUserToolchains(
      sandbox,
      "/home/qa/.dotnet/tools:/usr/bin:/home/qa/.nvm/versions/node/v20/bin:/home/qa/.local/bin:"
      "relative/bin:/home/qa:/home/qa/../other/bin:/home/qa/.cargo/bin",
      home);
  const auto has = [&](const char* path) {
    return std::find(sandbox.read_roots.begin(), sandbox.read_roots.end(), std::filesystem::path(path)) !=
           sandbox.read_roots.end();
  };
  Expect(has("/home/qa/.dotnet/tools"), "a PATH directory under HOME is readable/executable");
  Expect(has("/home/qa/.nvm/versions/node/v20/bin") && has("/home/qa/.nvm/versions/node/v20"),
         "and a bin directory's install prefix");
  Expect(has("/home/qa/.local/bin") && !has("/home/qa/.local"), "~/.local/bin, but not ~/.local's data");
  Expect(has("/home/qa/.dotnet") && has("/home/qa/.nuget") && has("/home/qa/.cargo"),
         "the toolchain roots runtimes read from");
  Expect(!has("/home/qa") && !has("/usr/bin") && !has("/home/other/bin") && !has("relative/bin"),
         "never HOME itself, a system or relative directory, or one outside HOME");
  Expect(sandbox.write_roots.empty(), "and read/execute only");
}

void TestSubprocessCapturesStdoutAndStdin() {
  const auto result = RunSubprocess({"cat"}, SubprocessOptions{
                                                 .cwd = {},
                                                 .stdin_text = "stdin payload\n",
                                                 .environment_overrides = {},
                                                 .capture_stdout = true,
                                                 .capture_stderr = true,
                                                 .silence_stderr = false,
                                             });
  Expect(result.exit_code == 0, "subprocess cat fixture should exit successfully");
  Expect(result.stdout_text == "stdin payload\n",
         "subprocess execution should capture stdout from stdin-driven commands");
  Expect(result.stderr_text.empty(),
         "subprocess execution should keep stderr empty when nothing is written");
}

void TestSubprocessCapturesStderrAndCwd() {
  TemporaryDirectory temp_dir;
  const std::vector<std::string> cwd_command{"pwd"};
  const auto pwd_result = RunSubprocess(cwd_command, SubprocessOptions{
                                                         .cwd = temp_dir.path(),
                                                         .stdin_text = {},
                                                         .environment_overrides = {},
                                                         .capture_stdout = true,
                                                         .capture_stderr = true,
                                                         .silence_stderr = false,
                                                     });
  Expect(pwd_result.exit_code == 0, "subprocess pwd fixture should exit successfully");
  const std::string expected_cwd = temp_dir.path().lexically_normal().string();
  const std::string cwd_message =
      "subprocess execution should honor the requested working directory; expected '" +
      expected_cwd + "' in '" + pwd_result.stdout_text + "'";
  Expect(pwd_result.stdout_text.find(expected_cwd) != std::string::npos, cwd_message);

  const auto stderr_result = RunSubprocess({"git", "definitely-not-a-command"});
  Expect(stderr_result.exit_code != 0,
         "stderr subprocess fixture should fail for an invalid git subcommand");
  Expect(!stderr_result.stderr_text.empty(),
         "subprocess execution should capture stderr output");

  const auto silent_result = RunSubprocess({"git", "definitely-not-a-command"},
                                           SubprocessOptions{
                                               .cwd = {},
                                               .stdin_text = {},
                                               .environment_overrides = {},
                                               .capture_stdout = true,
                                               .capture_stderr = false,
                                               .silence_stderr = true,
                                           });
  Expect(silent_result.exit_code != 0,
         "silenced stderr subprocess fixture should still preserve the command exit code");
  Expect(silent_result.stderr_text.empty(),
         "silenced subprocess execution should discard stderr output");
}

class ScopedStdinRedirect {
 public:
  explicit ScopedStdinRedirect(const std::filesystem::path& path) {
    saved_stdin_ = dup(STDIN_FILENO);
    Expect(saved_stdin_ >= 0, "stdin redirect fixture should duplicate the current stdin");

    redirected_fd_ = open(path.c_str(), O_RDONLY);
    Expect(redirected_fd_ >= 0, "stdin redirect fixture should open the redirected stdin file");
    Expect(dup2(redirected_fd_, STDIN_FILENO) >= 0,
           "stdin redirect fixture should replace the process stdin");
  }

  ~ScopedStdinRedirect() {
    if (saved_stdin_ >= 0) {
      (void)dup2(saved_stdin_, STDIN_FILENO);
      close(saved_stdin_);
    }
    if (redirected_fd_ >= 0) {
      close(redirected_fd_);
    }
  }

  ScopedStdinRedirect(const ScopedStdinRedirect&) = delete;
  ScopedStdinRedirect& operator=(const ScopedStdinRedirect&) = delete;

 private:
  int saved_stdin_ = -1;
  int redirected_fd_ = -1;
};

void TestSubprocessAppliesEnvironmentOverrides() {
  ScopedEnvVar scoped_env("MICROIDE_SUBPROCESS_TEST_ENV", "outer");

  const auto override_result = RunSubprocess(
      {"sh", "-c", "printf '%s' \"$MICROIDE_SUBPROCESS_TEST_ENV\""},
      SubprocessOptions{
          .cwd = {},
          .stdin_text = {},
          .environment_overrides =
              {
                  SubprocessEnvironmentOverride{
                      .name = "MICROIDE_SUBPROCESS_TEST_ENV",
                      .value = std::string("inner"),
                  },
              },
          .capture_stdout = true,
          .capture_stderr = true,
          .silence_stderr = false,
      });
  Expect(override_result.exit_code == 0,
         "subprocess env override fixture should exit successfully");
  Expect(override_result.stdout_text == "inner",
         "subprocess execution should override inherited environment variables");

  const auto unset_result = RunSubprocess(
      {"sh", "-c",
       "if [ -n \"${MICROIDE_SUBPROCESS_TEST_ENV+x}\" ]; then printf set; else printf unset; fi"},
      SubprocessOptions{
          .cwd = {},
          .stdin_text = {},
          .environment_overrides =
              {
                  SubprocessEnvironmentOverride{
                      .name = "MICROIDE_SUBPROCESS_TEST_ENV",
                      .value = std::nullopt,
                  },
              },
          .capture_stdout = true,
          .capture_stderr = true,
          .silence_stderr = false,
      });
  Expect(unset_result.exit_code == 0,
         "subprocess env unset fixture should exit successfully");
  Expect(unset_result.stdout_text == "unset",
         "subprocess execution should allow removing inherited environment variables");

  const auto passthrough_result = RunSubprocess(
      {"sh", "-c", "printf '%s' \"$MICROIDE_SUBPROCESS_TEST_ENV\""},
      SubprocessOptions{
          .cwd = {},
          .stdin_text = {},
          .environment_overrides =
              {
                  SubprocessEnvironmentOverride{
                      .name = "MICROIDE_SUBPROCESS_UNRELATED",
                      .value = std::string("x"),
                  },
              },
          .capture_stdout = true,
          .capture_stderr = true,
          .silence_stderr = false,
      });
  Expect(passthrough_result.exit_code == 0,
         "subprocess passthrough fixture should exit successfully");
  Expect(passthrough_result.stdout_text == "outer",
         "an inherited env var must survive a rebuild triggered by an unrelated override");
}

void TestSubprocessWithoutExplicitStdinDoesNotInheritParentStdin() {
  TemporaryDirectory temp_dir;
  const auto redirected_stdin = temp_dir.path() / "ambient-stdin.txt";
  WriteFile(redirected_stdin, "ambient stdin should not leak\n");

  ScopedStdinRedirect redirect(redirected_stdin);
  const auto result = RunSubprocess(
      {"python3", "-c", "import sys; sys.stdout.write(sys.stdin.read())"},
      SubprocessOptions{
          .cwd = {},
          .stdin_text = {},
          .environment_overrides = {},
          .capture_stdout = true,
          .capture_stderr = true,
          .silence_stderr = false,
      });

  Expect(result.exit_code == 0,
         "stdin inheritance regression fixture should exit successfully");
  Expect(result.stdout_text.empty(),
         "subprocesses without explicit stdin should receive EOF instead of inheriting parent stdin");
  Expect(result.stderr_text.empty(),
         "stdin inheritance regression fixture should not emit stderr");
}

void TestAsyncSubprocessMovedFromAccessorsDoNotCrash() {
  microide::platform::AsyncSubprocess process;
  Expect(process.Start({"cat"}), "moved-from fixture should start a process");
  microide::platform::AsyncSubprocess moved(std::move(process));
  Expect(process.pid() == -1, "moved-from pid() should return -1, not crash");
  Expect(!process.exit_code().has_value(),
         "moved-from exit_code() should return nullopt, not crash");
  Expect(process.stdout_fd() == -1, "moved-from stdout_fd() should return -1, not crash");
  Expect(moved.pid() > 0, "the moved-to object retains a valid pid");
  moved.Shutdown();
}

void TestAsyncSubprocessKeepsWhatAnExitedChildSaidLast() {
  platform::AsyncSubprocess process;
  Expect(process.Start({"sh", "-c", "printf 'last words'"}), "the child starts");
  Expect(WaitUntil([&]() { return !process.IsRunning(); }, std::chrono::seconds(30)), "the child exits");
  Expect(process.Read(64, 0) == std::string("last words"), "asking whether it runs loses nothing it said");
  Expect(!process.Read(64, 0).has_value(), "and then its output ends");
}

void TestAsyncSubprocessFinishLetsTheChildReadWhatWasWrittenLast() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path out = temp_dir.path() / "got";
  microide::platform::AsyncSubprocess process;
  Expect(process.Start({"sh", "-c", "sleep 0.3; cat > '" + out.string() + "'"}), "the child starts");
  Expect(process.Write("the last frame\n"), "the write lands in the pipe");
  process.FinishBy(std::chrono::steady_clock::now() + std::chrono::seconds(5), 2000);
  Expect(!process.IsRunning(), "and the child is gone");
  std::ifstream in(out);
  const std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  Expect(got == "the last frame\n", "what was written last was read: '" + got + "'");

  microide::platform::AsyncSubprocess stuck;
  Expect(stuck.Start({"sh", "-c", "trap '' HUP; exec sleep 30"}), "the stuck child starts");
  const auto start = std::chrono::steady_clock::now();
  stuck.FinishBy(std::chrono::steady_clock::now() + std::chrono::milliseconds(100), 2000);
  Expect(!stuck.IsRunning(), "a child that ignores EOF is ended");
  Expect(std::chrono::steady_clock::now() - start < std::chrono::seconds(5), "within the bounds");
}

void TestAsyncSubprocessReadTimeoutDoesNotBlockConcurrentWrite() {
  microide::platform::AsyncSubprocess process;
  Expect(process.Start({"cat"}),
         "async subprocess concurrency fixture should start a cat process");

  std::atomic<bool> stop_reader{false};
  std::atomic<bool> reader_running{false};
  std::mutex reader_output_mutex;
  std::string reader_output;
  std::thread reader([&]() {
    while (!stop_reader.load(std::memory_order_acquire)) {
      reader_running.store(true, std::memory_order_release);
      const auto chunk = process.Read(4096, 50);
      if (!chunk.has_value()) {
        return;
      }
      if (!chunk->empty()) {
        std::lock_guard<std::mutex> lock(reader_output_mutex);
        reader_output += *chunk;
      }
    }
  });

  const auto reader_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!reader_running.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < reader_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  Expect(reader_running.load(std::memory_order_acquire),
         "async subprocess concurrency fixture should start its background reader");
  const auto start = std::chrono::steady_clock::now();
  const TimingWindow start_timing;
  Expect(process.Write("ping\n"),
         "async subprocess concurrency fixture should accept stdin while reads are pending");
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);

  stop_reader.store(true, std::memory_order_release);
  if (reader.joinable()) {
    reader.join();
  }

  std::string echoed;
  {
    std::lock_guard<std::mutex> lock(reader_output_mutex);
    echoed = reader_output;
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() <= deadline) {
    const auto chunk = process.Read(4096, 50);
    if (!chunk.has_value()) {
      break;
    }
    if (chunk->empty()) {
      continue;
    }
    echoed += *chunk;
    if (echoed.find("ping\n") != std::string::npos) {
      break;
    }
  }
  process.Shutdown(0);

  Expect(start_timing.Within(elapsed, std::chrono::milliseconds(500)),
         "async subprocess writes should not stall behind read timeouts on another thread");
  Expect(echoed.find("ping\n") != std::string::npos,
         "async subprocess concurrency fixture should echo the written payload");
}

void TestIgnoreBrokenPipeSignalPreventsCrash() {
  microide::platform::IgnoreBrokenPipeSignal();
  int fds[2] = {-1, -1};
  Expect(::pipe(fds) == 0, "pipe() should succeed");
  ::close(fds[0]);
  errno = 0;
  const char byte = 'x';
  const ssize_t written = ::write(fds[1], &byte, 1);
  const int saved_errno = errno;
  ::close(fds[1]);
  Expect(written == -1, "write to a broken pipe should fail");
  Expect(saved_errno == EPIPE, "write to a broken pipe should report EPIPE, not crash");
}

constexpr const char* kSigpipeProbe =
    "( yes 2>/dev/null; echo yes-exit=$? >&2 ) | head -c 1 >/dev/null";

void TestSubprocessChildGetsDefaultSigpipe() {
  microide::platform::IgnoreBrokenPipeSignal();
  const auto result = RunSubprocess({"sh", "-c", kSigpipeProbe},
                                    SubprocessOptions{
                                        .cwd = {},
                                        .stdin_text = {},
                                        .environment_overrides = {},
                                        .capture_stdout = true,
                                        .capture_stderr = true,
                                        .silence_stderr = false,
                                    });
  Expect(result.stderr_text.find("yes-exit=141") != std::string::npos,
         "a synchronous child must see SIGPIPE at its default disposition, got: " +
             result.stderr_text);
}

void TestAsyncSubprocessChildGetsDefaultSigpipe() {
  microide::platform::IgnoreBrokenPipeSignal();
  microide::platform::AsyncSubprocess process;
  Expect(process.Start({"sh", "-c", "exec 3>&1; ( yes 2>/dev/null; echo yes-exit=$? >&3 ) | "
                                    "head -c 1 >/dev/null; echo done"}),
         "async subprocess SIGPIPE probe should start");
  std::string output;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto chunk = process.Read(4096, 50);
    if (!chunk.has_value()) {
      break;
    }
    output += *chunk;
    if (output.find("done") != std::string::npos) {
      break;
    }
  }
  process.Shutdown(500);
  Expect(output.find("yes-exit=141") != std::string::npos,
         "an async child must see SIGPIPE at its default disposition, got: " + output);
}

#if MICROIDE_HAS_BACKTRACE && !MICROIDE_SANITIZER_OWNS_SIGNALS
template <typename Body>
std::string StderrOfForkedChild(Body body, int* status) {
  int fds[2] = {-1, -1};
  if (::pipe2(fds, O_CLOEXEC) != 0) {
    return {};
  }
  const pid_t child = ::fork();
  if (child == 0) {
    ::dup2(fds[1], STDERR_FILENO);
    body();
    ::_exit(0);
  }
  ::close(fds[1]);
  std::string output;
  char buffer[4096];
  for (;;) {
    const ssize_t got = ::read(fds[0], buffer, sizeof(buffer));
    if (got < 0 && errno == EINTR) {
      continue;
    }
    if (got <= 0) {
      break;
    }
    output.append(buffer, static_cast<std::size_t>(got));
  }
  ::close(fds[0]);
  ::waitpid(child, status, 0);
  return output;
}

std::size_t CountOf(std::string_view text, std::string_view needle) {
  std::size_t count = 0;
  for (std::size_t at = text.find(needle); at != std::string_view::npos;
       at = text.find(needle, at + needle.size())) {
    ++count;
  }
  return count;
}

void TestCrashBacktraceIsPrintedAndTheSignalStillKills() {
  void* warm[1];
  (void)::backtrace(warm, 1);
  int status = 0;
  const std::string output = StderrOfForkedChild(
      [] {
        microide::platform::InstallCrashBacktraceHandler();
        std::abort();
      },
      &status);
  Expect(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT,
         "the process still dies of SIGABRT after its backtrace");
  Expect(output.find("microide crash: signal 6 (SIGABRT) on thread ") != std::string::npos,
         "the crash is announced with its signal, got: " + output);
  Expect(output.find("microide crash: end of backtrace") != std::string::npos,
         "the backtrace is closed, got: " + output);
  Expect(CountOf(output, "[0x") >= 3, "the backtrace has frames, got: " + output);
}

void TestStallWatchdogReportsABusyTurnAndNotAnIdleWait() {
  void* warm[1];
  (void)::backtrace(warm, 1);
  int status = 0;
  const std::string output = StderrOfForkedChild(
      [] {
        ::setenv("MICROIDE_TRACE_STALL_MS", "40", 1);
        if (!microide::platform::StartStallWatchdogFromEnvironment()) {
          ::_exit(3);
        }
        microide::platform::NoteMainLoopTurn();
        {
          const microide::platform::MainLoopIdleScope idle;
          std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        microide::platform::NoteMainLoopTurn();
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
        volatile unsigned long spin = 0;
        while (std::chrono::steady_clock::now() < until) {
          spin = spin + 1;
        }
        microide::platform::NoteMainLoopTurn();
      },
      &status);
  Expect(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the watchdog starts and the child ends cleanly");
  Expect(CountOf(output, "microide stall: the main loop has not turned for ") == 1,
         "exactly the busy turn is reported, not the idle wait, got: " + output);
  Expect(output.find("the main thread is at:") != std::string::npos && CountOf(output, "[0x") >= 2,
         "the main thread's stack is printed, got: " + output);
  Expect(output.find("microide stall: ended after ") != std::string::npos,
         "the turn's end says how long it took, got: " + output);
}
#endif

void TestCoverageProfileFlushMatchesTheBuild() {
  Expect(microide::util::FlushCoverageProfile() == microide::util::CoverageProfileInstrumented(),
         "the flush writes exactly when the build carries the coverage runtime");
}

void TestCrashPointControlCountsPassesAndFiresItsRule() {
  using microide::util::CrashPoint;
  using microide::util::CrashPointControl;
  CrashPointControl::Install();
  CrashPoint("test.site-a", "/state/projects/p/session");
  CrashPoint("test.site-a", "/state/projects/p/.session.microide-staging.41.7");
  CrashPoint("test.site-a", "/state/projects/p/session.bak");
  CrashPoint("test.site-b", "/state/recents");
  const CrashPointControl::Snapshot counted = CrashPointControl::Read();
  const auto site = [&counted](std::string_view name) -> const CrashPointControl::SitePasses* {
    for (const CrashPointControl::SitePasses& entry : counted.sites) {
      if (entry.site == name) {
        return &entry;
      }
    }
    return nullptr;
  };
  const CrashPointControl::SitePasses* a = site("test.site-a");
  Expect(counted.installed && a != nullptr && a->passes >= 3, "passes are counted by site");
  const auto has_file = [](const CrashPointControl::SitePasses* entry, std::string_view file) {
    return entry != nullptr &&
           std::any_of(entry->files.begin(), entry->files.end(),
                       [&](const auto& pair) { return pair.first == file; });
  };
  Expect(has_file(a, "session") && has_file(a, "session.bak") && has_file(a, "session (staging)"),
         "a record, its backup and its staging temporary are counted apart");

  std::string error;
  Expect(!CrashPointControl::Arm("explode:test.site-a", &error) && !error.empty(),
         "an unknown action is refused with a reason");
  Expect(!CrashPointControl::Arm("kill:test.site-a#0", &error), "a kill needs a pass to fire at");
  Expect(!CrashPointControl::Arm("kill:", &error), "a rule names a site");

  Expect(CrashPointControl::Arm("delay=120:test.site-a@session#2", &error), "a delay rule arms: " + error);
  const auto timed = [](const char* where, std::string_view detail) {
    const auto began = std::chrono::steady_clock::now();
    CrashPoint(where, detail);
    return std::chrono::steady_clock::now() - began;
  };
  Expect(timed("test.site-a", "/state/projects/p/session.bak") < std::chrono::milliseconds(60),
         "a pass of another file does not match");
  Expect(timed("test.site-b", "/state/projects/p/session") < std::chrono::milliseconds(60),
         "a pass of another site does not match");
  Expect(timed("test.site-a", "/state/projects/p/session") < std::chrono::milliseconds(60),
         "the first matching pass is not the armed one");
  Expect(timed("test.site-a", "/state/projects/p/session") >= std::chrono::milliseconds(110),
         "the second matching pass stalls for the delay");
  Expect(CrashPointControl::Read().armed.empty(), "a fired rule is disarmed");
  Expect(timed("test.site-a", "/state/projects/p/session") < std::chrono::milliseconds(60),
         "and fires once");

  int fds[2] = {-1, -1};
  Expect(::pipe2(fds, O_CLOEXEC) == 0, "pipe2 should succeed");
  const pid_t child = ::fork();
  if (child == 0) {
    ::dup2(fds[1], STDERR_FILENO);
    std::string why;
    if (!CrashPointControl::Arm("kill:test.site-b@recents#1", &why)) {
      ::_exit(3);
    }
    CrashPoint("test.site-b", "/state/recents");
    ::_exit(0);
  }
  ::close(fds[1]);
  std::string said;
  char buffer[512];
  for (ssize_t got = 0; (got = ::read(fds[0], buffer, sizeof(buffer))) > 0;) {
    said.append(buffer, static_cast<std::size_t>(got));
  }
  ::close(fds[0]);
  int status = 0;
  ::waitpid(child, &status, 0);
  Expect(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "the armed pass kills the process");
  Expect(said.find("microide crash-point: killed at test.site-b (/state/recents), pass 1") != std::string::npos,
         "and says where first, got: " + said);

  CrashPointControl::Disarm();
  microide::util::SetCrashPointHook(nullptr);
}

void TestOpenFileLimitIsRaisedForTheEditorAndRestoredForItsChildren() {
  rlimit hard{};
  getrlimit(RLIMIT_NOFILE, &hard);
  if (hard.rlim_max <= 300) {
    return;
  }
  ScopedOpenFileLimit scoped(300);
  microide::platform::RaiseOpenFileLimit();
  rlimit raised{};
  getrlimit(RLIMIT_NOFILE, &raised);
  Expect(raised.rlim_cur > 300, "the editor's own soft limit is raised past the inherited one");
  Expect(hard.rlim_max == RLIM_INFINITY || raised.rlim_cur == hard.rlim_max,
         "the soft limit is raised to the hard one");

  const auto sync = RunSubprocess({"sh", "-c", "ulimit -Sn"},
                                  SubprocessOptions{
                                      .cwd = {},
                                      .stdin_text = {},
                                      .environment_overrides = {},
                                      .capture_stdout = true,
                                      .capture_stderr = false,
                                      .silence_stderr = true,
                                  });
  Expect(sync.stdout_text == "300\n",
         "a synchronous child starts with the inherited soft limit, got: " + sync.stdout_text);

  microide::platform::AsyncSubprocess process;
  Expect(process.Start({"sh", "-c", "ulimit -Sn; echo done"}), "async limit probe should start");
  std::string output;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline && output.find("done") == std::string::npos) {
    const auto chunk = process.Read(4096, 50);
    if (!chunk.has_value()) {
      break;
    }
    output += *chunk;
  }
  process.Shutdown(500);
  Expect(output.rfind("300\n", 0) == 0,
         "an async child starts with the inherited soft limit, got: " + output);
}

class ScopedIgnoredInterrupts {
 public:
  ScopedIgnoredInterrupts() {
    struct sigaction ignore{};
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    sigaction(SIGINT, &ignore, &saved_int_);
    sigaction(SIGQUIT, &ignore, &saved_quit_);
  }
  ~ScopedIgnoredInterrupts() {
    sigaction(SIGINT, &saved_int_, nullptr);
    sigaction(SIGQUIT, &saved_quit_, nullptr);
  }
  ScopedIgnoredInterrupts(const ScopedIgnoredInterrupts&) = delete;
  ScopedIgnoredInterrupts& operator=(const ScopedIgnoredInterrupts&) = delete;

 private:
  struct sigaction saved_int_{};
  struct sigaction saved_quit_{};
};

std::optional<unsigned long long> IgnoredSignalMask(std::string_view status_output) {
  const auto at = status_output.find("SigIgn:");
  if (at == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string hex(status_output.substr(at + 7));
  return std::strtoull(hex.c_str(), nullptr, 16);
}

bool IgnoresAnInterrupt(unsigned long long mask) {
  return (mask & (1ULL << (SIGINT - 1))) != 0 || (mask & (1ULL << (SIGQUIT - 1))) != 0;
}

void TestSubprocessChildDoesNotInheritIgnoredInterrupts() {
  const ScopedIgnoredInterrupts ignored;
  const auto result = RunSubprocess({"grep", "SigIgn", "/proc/self/status"},
                                    SubprocessOptions{
                                        .cwd = {},
                                        .stdin_text = {},
                                        .environment_overrides = {},
                                        .capture_stdout = true,
                                        .capture_stderr = false,
                                        .silence_stderr = true,
                                    });
  const auto mask = IgnoredSignalMask(result.stdout_text);
  Expect(mask.has_value(), "the probe should print its SigIgn mask, got: " + result.stdout_text);
  Expect(mask.has_value() && !IgnoresAnInterrupt(*mask),
         "a synchronous child must not inherit an ignored SIGINT/SIGQUIT, got: " +
             result.stdout_text);
}

void TestAsyncSubprocessChildDoesNotInheritIgnoredInterrupts() {
  const ScopedIgnoredInterrupts ignored;
  microide::platform::AsyncSubprocess process;
  Expect(process.Start({"grep", "SigIgn", "/proc/self/status"}),
         "async subprocess signal probe should start");
  std::string output;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline &&
         output.find('\n') == std::string::npos) {
    const auto chunk = process.Read(4096, 50);
    if (!chunk.has_value()) {
      break;
    }
    output += *chunk;
  }
  process.Shutdown(500);
  const auto mask = IgnoredSignalMask(output);
  Expect(mask.has_value(), "the async probe should print its SigIgn mask, got: " + output);
  Expect(mask.has_value() && !IgnoresAnInterrupt(*mask),
         "an async child must not inherit an ignored SIGINT/SIGQUIT, got: " + output);
}

void TestSubprocessLargeStdinDoesNotDeadlock() {
  microide::platform::IgnoreBrokenPipeSignal();
  std::string payload;
  payload.reserve(4u * 1024u * 1024u);
  for (std::size_t i = 0; i < 4u * 1024u * 1024u; ++i) {
    payload.push_back(static_cast<char>('A' + (i % 26)));
  }

  const auto result = RunSubprocess({"cat"}, SubprocessOptions{
                                                 .cwd = {},
                                                 .stdin_text = payload,
                                                 .environment_overrides = {},
                                                 .capture_stdout = true,
                                                 .capture_stderr = true,
                                                 .silence_stderr = false,
                                             });
  Expect(result.exit_code == 0, "large-stdin cat fixture should exit successfully");
  Expect(result.stdout_text.size() == payload.size(),
         "large-stdin cat should echo the entire payload without truncation");
  Expect(result.stdout_text == payload,
         "large-stdin cat should echo the payload byte-for-byte");
  Expect(result.stderr_text.empty(), "large-stdin cat should not write to stderr");
}

void TestSubprocessTimeoutKillsHungChild() {
  const auto start = std::chrono::steady_clock::now();
  const auto result = RunSubprocess({"sleep", "30"}, SubprocessOptions{
                                                         .cwd = {},
                                                         .stdin_text = {},
                                                         .environment_overrides = {},
                                                         .capture_stdout = true,
                                                         .capture_stderr = true,
                                                         .silence_stderr = false,
                                                         .timeout_ms = 200,
                                                     });
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
  Expect(result.timed_out, "a child that outlives timeout_ms should report timed_out");
  Expect(!result.success(), "a timed-out child should not report success");
  Expect(elapsed.count() < 5000,
         "timeout should return promptly after the deadline, not wait for the child to exit");
}

void TestSubprocessTimeoutKillsChildThatClosedStdioThenHung() {
  const auto start = std::chrono::steady_clock::now();
  const auto result = RunSubprocess({"sh", "-c", "exec 1>&- 2>&-; sleep 30"},
                                    SubprocessOptions{
                                        .cwd = {},
                                        .stdin_text = {},
                                        .environment_overrides = {},
                                        .capture_stdout = true,
                                        .capture_stderr = true,
                                        .silence_stderr = false,
                                        .timeout_ms = 200,
                                    });
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
  Expect(result.timed_out,
         "a child that closes stdio and then hangs must still hit the timeout");
  Expect(elapsed.count() < 5000,
         "the timeout must fire promptly, not block on the closed-stdio child forever");
}

void TestACancelledRunEndsItsChild() {
  TemporaryDirectory temp_dir;
  for (const std::string closing : {"", "exec 1>&- 2>&- 0<&-; "}) {
    const std::filesystem::path started = temp_dir.path() / "started";
    std::filesystem::remove(started);
    platform::RunCancellation cancellation;
    const std::jthread canceller([&] {
      Await([&] { return std::filesystem::exists(started); }, "the child runs");
      cancellation.Cancel();
    });
    const auto result = RunSubprocess({"sh", "-c", closing + "touch started; exec sleep 1000"},
                                      SubprocessOptions{.cwd = temp_dir.path(), .cancellation = &cancellation});
    Expect(result.cancelled && !result.timed_out && !result.success(), "a cancelled run ends and says so");
  }

  platform::RunCancellation cancellation;
  cancellation.Cancel();
  const SubprocessOptions options{.cwd = temp_dir.path(), .cancellation = &cancellation};
  Expect(RunSubprocess({"touch", "never"}, options).cancelled && !std::filesystem::exists(temp_dir.path() / "never"),
         "a run asked for after the cancel never starts");
  cancellation.Rearm();
  Expect(RunSubprocess({"true"}, options).success(), "and runs again once rearmed");
}

void TestSubprocessCaptureCapTruncatesFirehose() {
  microide::platform::IgnoreBrokenPipeSignal();
  const auto start = std::chrono::steady_clock::now();
  const auto result = RunSubprocess({"yes"}, SubprocessOptions{
                                                 .cwd = {},
                                                 .stdin_text = {},
                                                 .environment_overrides = {},
                                                 .capture_stdout = true,
                                                 .capture_stderr = true,
                                                 .silence_stderr = false,
                                             });
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
  Expect(result.truncated, "an endless firehose child should report truncated capture");
  Expect(result.stdout_text.size() >= 64ull * 1024 * 1024,
         "capture should fill up to the ceiling before truncating");
  Expect(result.stdout_text.size() <= 129ull * 1024 * 1024,
         "capture must not exceed the ceiling");
  Expect(elapsed.count() < 15000, "a firehose child should be torn down promptly, not read forever");
}

void TestSubprocessTimeoutDoesNotTripFastCommand() {
  const auto result = RunSubprocess({"cat"}, SubprocessOptions{
                                                 .cwd = {},
                                                 .stdin_text = "fast payload\n",
                                                 .environment_overrides = {},
                                                 .capture_stdout = true,
                                                 .capture_stderr = true,
                                                 .silence_stderr = false,
                                                 .timeout_ms = 5000,
                                             });
  Expect(!result.timed_out, "a fast command should not be reported as timed out");
  Expect(result.exit_code == 0, "a fast command under a generous timeout should still succeed");
  Expect(result.stdout_text == "fast payload\n",
         "a timed run should still capture stdout when it completes in time");
}

void TestSandboxProbeReportsConsistentSupport() {
  const microide::platform::SandboxSupport support = microide::platform::ProbeSandboxSupport();

  Expect(!support.landlock_runtime_available || support.compiled_with_landlock,
         "landlock cannot be runtime-available unless it was compiled in");
  Expect(!support.seccomp_runtime_available || support.compiled_with_seccomp,
         "seccomp cannot be runtime-available unless it was compiled in");
  Expect((support.landlock_abi >= 1) == support.landlock_runtime_available,
         "landlock_abi >= 1 must agree with landlock_runtime_available");
  Expect(support.landlock_abi >= 0, "landlock_abi must never be negative");

  const bool expected_active =
      support.landlock_runtime_available &&
      (support.compiled_with_seccomp ? support.seccomp_runtime_available : true);
  Expect(support.fully_active() == expected_active,
         "fully_active() must reflect the per-layer availability flags");

  const microide::platform::SandboxSupport again = microide::platform::ProbeSandboxSupport();
  Expect(again.landlock_runtime_available == support.landlock_runtime_available &&
             again.landlock_abi == support.landlock_abi &&
             again.seccomp_runtime_available == support.seccomp_runtime_available,
         "repeated sandbox probes must be stable (no host-process side effects)");
}

void TestSandboxReadFilesGrantsOnlyThatFile() {
  if (!microide::platform::ProbeSandboxSupport().landlock_runtime_available) {
    return;
  }
  std::filesystem::path base = std::filesystem::current_path();
  if (const char* home = std::getenv("HOME"); base.string().starts_with("/tmp/") && home != nullptr) {
    base = std::filesystem::path(home) / ".cache";
  }
  const std::filesystem::path dir = base / ("sandbox-read-files-" + std::to_string(::getpid()));
  std::filesystem::create_directories(dir);
  WriteFile(dir / "allowed.txt", "allowed\n");
  WriteFile(dir / "neighbour.txt", "neighbour\n");
  microide::platform::SubprocessSandbox sandbox;
  sandbox.enabled = true;
  sandbox.read_files.push_back(dir / "allowed.txt");
  const auto run = [&sandbox](const std::filesystem::path& file) {
    microide::platform::SubprocessOptions options;
    options.capture_stdout = true;
    options.capture_stderr = true;
    options.sandbox = sandbox;
    return RunSubprocess({"cat", file.string()}, options);
  };
  const auto allowed = run(dir / "allowed.txt");
  const auto neighbour = run(dir / "neighbour.txt");
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  Expect(allowed.exit_code == 0 && allowed.stdout_text == "allowed\n",
         "the granted file is readable under the sandbox");
  Expect(neighbour.exit_code != 0,
         "its neighbour in the same directory is not: the grant is the file, not the directory");
}

void TestAClosedStdinIsReopenedBeforeTheFirstPipe() {
  const pid_t child = ::fork();
  Expect(child >= 0, "fork");
  if (child == 0) {
    ::close(STDIN_FILENO);
    util::EnsureStandardDescriptorsOpen();
    if (::fcntl(STDIN_FILENO, F_GETFD) != 0) {
      ::_exit(3);
    }
    platform::AsyncSubprocess cat;
    if (!cat.Start({"cat"}, "")) {
      ::_exit(4);
    }
    if (!cat.Write("ping\n")) {
      ::_exit(5);
    }
    std::string echoed;
    for (int i = 0; i < 50 && echoed.find('\n') == std::string::npos; ++i) {
      const std::optional<std::string> chunk = cat.Read(64, 100);
      if (!chunk.has_value()) {
        break;
      }
      echoed += *chunk;
    }
    ::_exit(echoed == "ping\n" ? 0 : 6);
  }
  int status = 0;
  Expect(::waitpid(child, &status, 0) == child, "the child is reaped");
  Expect(WIFEXITED(status), "the child exits");
  const int code = WEXITSTATUS(status);
  Expect(code != 3, "fd 0 is open and inheritable after the reopen");
  Expect(code == 0, "a program spawned afterwards reads its stdin (exit " + std::to_string(code) + ")");
}


int g_child_signal_pipe = -1;

void WriteMarkOnSignal(int) {
  const char mark = 'x';
  (void)!::write(g_child_signal_pipe, &mark, 1);
}

template <typename StartChild>
bool ParentHandlerRanInChild(StartChild start_child, int* child_status) {
  int fds[2] = {-1, -1};
  Expect(::pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0, "the pipe opens");
  g_child_signal_pipe = fds[1];
  struct sigaction handler {};
  struct sigaction previous {};
  handler.sa_handler = WriteMarkOnSignal;
  sigemptyset(&handler.sa_mask);
  ::sigaction(SIGUSR1, &handler, &previous);
  const pid_t pid = start_child([] {
    ::kill(::getpid(), SIGUSR1);
    microide::platform::RestoreDefaultSignalsInChild();
    ::_exit(0);
  });
  ::waitpid(pid, child_status, 0);
  ::sigaction(SIGUSR1, &previous, nullptr);
  char mark = 0;
  const bool ran = ::read(fds[0], &mark, 1) == 1;
  ::close(fds[0]);
  ::close(fds[1]);
  g_child_signal_pipe = -1;
  return ran;
}

void TestAChildsEnvironmentNamesItsProgramAndLeavesTheParentsAlone() {
  TemporaryDirectory temp;
  const std::filesystem::path tool = temp.path() / "bin" / "microide-only-here";
  WriteFile(tool, "echo \"ran with $MARK\"\n");
  std::filesystem::permissions(tool, std::filesystem::perms::owner_all);
  const char* before = std::getenv("PATH");
  const std::string path_before = before != nullptr ? before : "";
  microide::platform::SubprocessOptions options;
  options.environment_overrides = {{"PATH", (temp.path() / "bin").string() + ":/usr/bin:/bin"}, {"MARK", "seven"}};
  const auto found = microide::platform::RunSubprocess({"microide-only-here"}, options);
  Expect(found.success() && found.stdout_text == "ran with seven\n",
         "a program is looked up in the child's own PATH, a script without a first line included: " +
             found.stdout_text);
  options.environment_overrides = {{"PATH", (temp.path() / "bin").string()}};
  Expect(microide::platform::RunSubprocess({"env"}, options).exit_code == 127,
         "and not in the parent's: a program only the parent's PATH holds is not found");
  Expect(microide::platform::RunSubprocess({"microide-only-here"}).exit_code == 127,
         "the parent's own lookup does not see the child's PATH");
  Expect(std::getenv("PATH") == path_before && std::getenv("MARK") == nullptr,
         "and the parent's environment is as it was");
}

void TestAForkedChildRunsNoHandlerOfTheParents() {
  int status = 0;
  if (!IsThreadSanitizerBuild()) {
    Expect(ParentHandlerRanInChild(
               [](const auto& run_in_child) {
                 const pid_t pid = ::fork();
                 if (pid == 0) {
                   run_in_child();
                 }
                 return pid;
               },
               &status),
           "a plain fork runs the parent's handler in the child (the defect this guards)");
  }
  Expect(!ParentHandlerRanInChild(
             [](const auto& run_in_child) { return microide::platform::StartChildSharingMemory(run_in_child); },
             &status),
         "a child started with signals blocked runs no handler of the parent's");
  Expect(WIFSIGNALED(status) && WTERMSIG(status) == SIGUSR1,
         "the signal it got before the reset takes its default action after it");
  sigset_t mask;
  ::pthread_sigmask(SIG_SETMASK, nullptr, &mask);
  Expect(::sigismember(&mask, SIGUSR1) == 0 && ::sigismember(&mask, SIGINT) == 0,
         "the parent's mask is restored after the fork");
}

void TestAProcessBeingEndedDoesNotHoldUpWhoAsksForIt() {
  TemporaryDirectory folder;
  const std::filesystem::path told = folder.path() / "told";
  const std::filesystem::path ready = folder.path() / "ready";
  platform::AsyncSubprocess process;
  Expect(process.Start({"sh", "-c", "trap ': > told' TERM; : > ready; while :; do sleep 0.01; done"},
                       folder.path().string()),
         "a program that outlives its SIGTERM starts");
  Await([&] { return std::filesystem::exists(ready); }, "it runs");
  const int pid = process.pid();
  std::thread ending([&process] { process.Shutdown(20000); });
  Await([&] { return std::filesystem::exists(told); }, "it is told to end");
  const bool running = process.IsRunning();
  kill(pid, SIGKILL);
  ending.join();
  Expect(running, "asked meanwhile, it says at once that the program still runs");
  Expect(!process.IsRunning(), "and once it is gone, that it is not");
}

}

void RegisterSubprocessTests(std::vector<TestCase>& tests) {
  AddTest(tests, "Subprocess/AProcessBeingEndedDoesNotHoldUpWhoAsksForIt",
          TestAProcessBeingEndedDoesNotHoldUpWhoAsksForIt);
  AddTest(tests, "Subprocess/ACancelledRunEndsItsChild", TestACancelledRunEndsItsChild);
  AddTest(tests, "Subprocess/AForkedChildRunsNoHandlerOfTheParents", TestAForkedChildRunsNoHandlerOfTheParents);
  AddTest(tests, "Subprocess/AChildsEnvironmentNamesItsProgramAndLeavesTheParentsAlone", TestAChildsEnvironmentNamesItsProgramAndLeavesTheParentsAlone);
  AddTest(tests, "Subprocess/AClosedStdinIsReopenedBeforeTheFirstPipe",
          TestAClosedStdinIsReopenedBeforeTheFirstPipe);
  AddTest(tests, "Subprocess/AllowUserToolchainsGrantsPerUserInstallsOnly",
          TestAllowUserToolchainsGrantsPerUserInstallsOnly);
  AddTest(tests, "Subprocess/SandboxProbeReportsConsistentSupport",
          TestSandboxProbeReportsConsistentSupport);
  AddTest(tests, "Subprocess/SandboxReadFilesGrantsOnlyThatFile",
          TestSandboxReadFilesGrantsOnlyThatFile);
  AddTest(tests, "Subprocess/CapturesStdoutAndStdin", TestSubprocessCapturesStdoutAndStdin);
  AddTest(tests, "Subprocess/CapturesStderrAndCwd", TestSubprocessCapturesStderrAndCwd);
  AddTest(tests, "Subprocess/AppliesEnvironmentOverrides",
          TestSubprocessAppliesEnvironmentOverrides);
  AddTest(tests, "Subprocess/WithoutExplicitStdinDoesNotInheritParentStdin",
          TestSubprocessWithoutExplicitStdinDoesNotInheritParentStdin);
  AddTest(tests, "Subprocess/AsyncReadTimeoutDoesNotBlockConcurrentWrite",
          TestAsyncSubprocessReadTimeoutDoesNotBlockConcurrentWrite);
  AddTest(tests, "Subprocess/AsyncMovedFromAccessorsDoNotCrash",
          TestAsyncSubprocessMovedFromAccessorsDoNotCrash);
  AddTest(tests, "Subprocess/IgnoreBrokenPipeSignalPreventsCrash",
          TestIgnoreBrokenPipeSignalPreventsCrash);
  AddTest(tests, "Subprocess/ChildGetsDefaultSigpipe", TestSubprocessChildGetsDefaultSigpipe);
  AddTest(tests, "AsyncSubprocess/KeepsWhatAnExitedChildSaidLast", TestAsyncSubprocessKeepsWhatAnExitedChildSaidLast);
  AddTest(tests, "AsyncSubprocess/FinishLetsTheChildReadWhatWasWrittenLast",
          TestAsyncSubprocessFinishLetsTheChildReadWhatWasWrittenLast);
  AddTest(tests, "AsyncSubprocess/ChildGetsDefaultSigpipe",
          TestAsyncSubprocessChildGetsDefaultSigpipe);
  AddTest(tests, "Subprocess/OpenFileLimitIsRaisedForTheEditorAndRestoredForItsChildren",
          TestOpenFileLimitIsRaisedForTheEditorAndRestoredForItsChildren);
  AddTest(tests, "CoverageProfile/FlushMatchesTheBuild", TestCoverageProfileFlushMatchesTheBuild);
  AddTest(tests, "CrashPointControl/CountsPassesAndFiresItsRule",
          TestCrashPointControlCountsPassesAndFiresItsRule);
#if MICROIDE_HAS_BACKTRACE && !MICROIDE_SANITIZER_OWNS_SIGNALS
  AddTest(tests, "CrashDiagnostics/CrashBacktraceIsPrintedAndTheSignalStillKills",
          TestCrashBacktraceIsPrintedAndTheSignalStillKills);
  AddTest(tests, "CrashDiagnostics/StallWatchdogReportsABusyTurnAndNotAnIdleWait",
          TestStallWatchdogReportsABusyTurnAndNotAnIdleWait);
#endif
  AddTest(tests, "Subprocess/ChildDoesNotInheritIgnoredInterrupts",
          TestSubprocessChildDoesNotInheritIgnoredInterrupts);
  AddTest(tests, "AsyncSubprocess/ChildDoesNotInheritIgnoredInterrupts",
          TestAsyncSubprocessChildDoesNotInheritIgnoredInterrupts);
  AddTest(tests, "Subprocess/LargeStdinDoesNotDeadlock",
          TestSubprocessLargeStdinDoesNotDeadlock);
  AddTest(tests, "Subprocess/TimeoutKillsHungChild", TestSubprocessTimeoutKillsHungChild);
  AddTest(tests, "Subprocess/TimeoutKillsChildThatClosedStdioThenHung",
          TestSubprocessTimeoutKillsChildThatClosedStdioThenHung);
  AddTest(tests, "Subprocess/CaptureCapTruncatesFirehose",
          TestSubprocessCaptureCapTruncatesFirehose);
  AddTest(tests, "Subprocess/TimeoutDoesNotTripFastCommand",
          TestSubprocessTimeoutDoesNotTripFastCommand);
}

}
