#pragma once

#include "TestSupport.h"
#include "RemoteServerTestSupport.h"
#include "RemoteStreamLinkTestSupport.h"
#include "support/SocketPair.h"

#include "project/remote/RemoteStreamLink.h"
#include "support/TestPaths.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <sys/wait.h>
#include <unistd.h>

namespace microide::tests {

class LocalStream final : public project::remote::RemoteStream {
 public:
  LocalStream(const std::string& command, const std::filesystem::path& home) {
    SocketPair pair = MakeSocketPair();
    const std::string home_entry = "HOME=" + home.string();
    const std::string path_entry = "PATH=" + (home / "bin").string();
    char* const environment[] = {const_cast<char*>(home_entry.c_str()), const_cast<char*>(path_entry.c_str()),
                                 nullptr};
    pid_ = ::fork();
    if (pid_ == 0) {
      ::setpgid(0, 0);
      ::dup2(pair.far.Get(), STDIN_FILENO);
      ::dup2(pair.far.Get(), STDOUT_FILENO);
      ::execle("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr), environment);
      ::_exit(126);
    }
    fd_ = pair.near.Release();
  }
  ~LocalStream() override {
    if (fd_ >= 0) {
      ::close(fd_);
    }
    if (pid_ > 0 && !WaitForExit(std::chrono::seconds(10)).known) {
      ::kill(pid_, SIGKILL);
      ::waitpid(pid_, nullptr, 0);
    }
  }
  LocalStream(const LocalStream&) = delete;
  LocalStream& operator=(const LocalStream&) = delete;

  pid_t pid() const { return pid_; }
  int TakeFd() override { return std::exchange(fd_, -1); }
  project::remote::StreamExit WaitForExit(std::chrono::milliseconds wait) override {
    project::remote::StreamExit exit;
    int status = 0;
    if (pid_ > 0 && WaitUntil([&] { return ::waitpid(pid_, &status, WNOHANG) == pid_; }, wait,
                              std::chrono::milliseconds(5))) {
      pid_ = -1;
      exit.known = true;
      if (WIFEXITED(status)) {
        exit.code = static_cast<std::uint32_t>(WEXITSTATUS(status));
      }
    }
    return exit;
  }

 private:
  int fd_ = -1;
  pid_t pid_ = -1;
};

struct LocalStreamHost {
  FakeSshHost fake;
  std::atomic<int> opens{0};
  std::atomic<int> refusals_left{0};
  std::atomic<bool> lasting{false};
  std::atomic<pid_t> last_pid{-1};

  void InstallServer() const {
    std::filesystem::create_symlink("/bin/sh", MakeOwnerOnlyDirectories(fake.home, "bin") / "sh");
    std::filesystem::create_symlink(ServerBinary(),
                       MakeOwnerOnlyDirectories(fake.home, ".local/share/microide/server") / "microide-server");
  }

  project::remote::StreamOpener Opener() {
    return [this](std::string_view command, const std::shared_ptr<project::remote::StreamCancel>&) -> project::remote::StreamOpened {
      ++opens;
      if (refusals_left > 0) {
        --refusals_left;
        return project::remote::StreamRefusal{.lasting = lasting, .message = "Network is unreachable"};
      }
      auto stream = std::make_unique<LocalStream>(std::string(command), fake.home);
      last_pid = stream->pid();
      return stream;
    };
  }

  project::remote::RemoteStreamLink::Config Config(std::chrono::milliseconds max_backoff = std::chrono::milliseconds(40)) {
    return project::remote::RemoteStreamLink::Config{.opener = Opener(),
                                    .hello = project::remote::HelloRequest{.release = "test", .root = {}, .settings = {}},
                                    .min_backoff = std::chrono::milliseconds(20),
                                    .max_backoff = max_backoff};
  }
};

}
