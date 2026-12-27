#include "TestSupport.h"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <csignal>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "platform/ListenerGate.h"
#include "server/OverwriteInPlace.h"
#include "support/ScopedOpenFileLimit.h"
#include "util/PosixFd.h"

namespace microide::tests {
namespace {

class ScopedFileSizeLimit {
 public:
  explicit ScopedFileSizeLimit(rlim_t soft) : previous_(std::signal(SIGXFSZ, SIG_IGN)) {
    getrlimit(RLIMIT_FSIZE, &saved_);
    rlimit lowered = saved_;
    lowered.rlim_cur = soft;
    setrlimit(RLIMIT_FSIZE, &lowered);
  }
  ~ScopedFileSizeLimit() {
    setrlimit(RLIMIT_FSIZE, &saved_);
    std::signal(SIGXFSZ, previous_);
  }
  ScopedFileSizeLimit(const ScopedFileSizeLimit&) = delete;
  ScopedFileSizeLimit& operator=(const ScopedFileSizeLimit&) = delete;

 private:
  rlimit saved_{};
  void (*previous_)(int);
};

sockaddr_un AddressOf(const std::filesystem::path& path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const std::string text = path.string();
  Expect(text.size() < sizeof(address.sun_path), "the socket's path fits its address");
  std::memcpy(address.sun_path, text.c_str(), text.size() + 1);
  return address;
}

void TestAListenerOutOfDescriptorsIsNotWatchedUntilItCanAccept() {
  TemporaryDirectory temp;
  const sockaddr_un address = AddressOf(temp.path() / "s");
  const auto* const generic = reinterpret_cast<const sockaddr*>(&address);
  const util::UniqueFd listener(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
  Expect(::bind(listener.Get(), generic, sizeof(address)) == 0 && ::listen(listener.Get(), 4) == 0, "it listens");
  const util::UniqueFd client(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  Expect(::connect(client.Get(), generic, sizeof(address)) == 0, "a client waits to be accepted");

  platform::ListenerGate gate(listener.Get());
  int accepted = 0;
  const auto count = [&accepted](int fd) {
    ++accepted;
    ::close(fd);
  };
  {
    const ScopedOpenFileLimit none(0);
    gate.AcceptWaiting(count);
  }
  Expect(accepted == 0 && gate.out_of_resources(), "no descriptor was left to accept it with");
  Expect(gate.Watched().fd == -1, "the listener, readable for as long as the client waits, does not wake the loop");
  Expect(gate.TimeoutMs(-1) == platform::ListenerGate::kRetryMs && gate.TimeoutMs(10) == 10,
         "the loop looks again after a pause, or sooner when it had a reason to");

  gate.AcceptWaiting(count);
  Expect(accepted == 1 && gate.Watched().fd == listener.Get() && gate.TimeoutMs(-1) == -1,
         "with a descriptor free the client is accepted and the listener watched again");
}

void TestAnEditThatDoesNotFitKeepsTheOldText() {
  TemporaryDirectory temp;
  const std::filesystem::path file = temp.path() / "crontab";
  const std::string original(3000, 'o');
  WriteFile(file, original);
  std::error_code failure;
  {
    const ScopedFileSizeLimit limit(4096);
    failure = server::OverwriteInPlace(file, std::string(9000, 'n'), original);
  }
  Expect(static_cast<bool>(failure), "the write reports that it did not fit");
  Expect(ReadFile(file) == original, "the file still has its old text, whole");
}

void TestAnEditIsWrittenIntoTheSameFile() {
  TemporaryDirectory temp;
  const std::filesystem::path file = temp.path() / "crontab";
  WriteFile(file, "a longer text\n");
  struct stat before{};
  struct stat after{};
  Expect(::stat(file.c_str(), &before) == 0, "it is there");
  Expect(!server::OverwriteInPlace(file, "short\n", "a longer text\n"), "it is written");
  Expect(::stat(file.c_str(), &after) == 0 && before.st_ino == after.st_ino,
         "a program that holds the file open, as crontab does, reads the edit");
  Expect(ReadFile(file) == "short\n", "and nothing of the longer text is left");
  Expect(!server::OverwriteInPlace(temp.path() / "new", "made\n", {}) && ReadFile(temp.path() / "new") == "made\n",
         "a file that was not there is made");
}

}

void RegisterServerResourceLimitTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ServerResourceLimit/AListenerOutOfDescriptorsIsNotWatchedUntilItCanAccept",
          TestAListenerOutOfDescriptorsIsNotWatchedUntilItCanAccept);
  AddTest(tests, "ServerResourceLimit/AnEditThatDoesNotFitKeepsTheOldText", TestAnEditThatDoesNotFitKeepsTheOldText);
  AddTest(tests, "ServerResourceLimit/AnEditIsWrittenIntoTheSameFile", TestAnEditIsWrittenIntoTheSameFile);
}

}
