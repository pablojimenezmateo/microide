#pragma once

#include "TestSupport.h"

#include <csignal>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include <sys/types.h>

namespace microide::tests {

inline bool EveryThreadIsStopped(pid_t process) {
  std::error_code error;
  for (const auto& thread :
       std::filesystem::directory_iterator("/proc/" + std::to_string(process) + "/task", error)) {
    std::ifstream status(thread.path() / "status");
    std::string line;
    while (std::getline(status, line) && !line.starts_with("State:")) {
    }
    if (line.starts_with("State:") && line.find('T') == std::string::npos) {
      return false;
    }
  }
  return true;
}

class StoppedProcess {
 public:
  explicit StoppedProcess(pid_t process) : process_(process > 0 ? process : 0) {
    if (process_ > 0) {
      ::kill(process_, SIGSTOP);
      Expect(WaitUntil([this] { return EveryThreadIsStopped(process_); }, std::chrono::seconds(30)),
             "every thread of the process stops");
    }
  }
  ~StoppedProcess() { Continue(); }
  StoppedProcess(const StoppedProcess&) = delete;
  StoppedProcess& operator=(const StoppedProcess&) = delete;

  void Continue() const {
    if (process_ > 0) {
      ::kill(process_, SIGCONT);
    }
  }

 private:
  pid_t process_;
};

}
