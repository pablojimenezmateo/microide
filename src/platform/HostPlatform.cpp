#include "platform/HostPlatform.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>

#include <clocale>
#include <csignal>
#include <cstdlib>
#include <langinfo.h>
#include <string_view>
#include <unistd.h>

#if defined(__linux__)
#include <sys/prctl.h>
#endif

namespace microide::platform {

void IgnoreBrokenPipeSignal() {
  std::signal(SIGPIPE, SIG_IGN);
}

void AllowParentToTraceWhenAskedByQa() {
#if defined(__linux__)
  const char* asked = std::getenv("MICROIDE_QA_PARENT_MAY_TRACE");
  if (asked != nullptr && std::string_view(asked) == "1") {
    (void)prctl(PR_SET_PTRACER, static_cast<unsigned long>(getppid()), 0, 0, 0);
  }
#endif
}

std::string UseUtf8CharacterLocale() {
  auto is_utf8 = [] {
    const std::string_view codeset = nl_langinfo(CODESET);
    return codeset == "UTF-8" || codeset == "utf8";
  };
  if (std::setlocale(LC_CTYPE, "") == nullptr || !is_utf8()) {
    if (std::setlocale(LC_CTYPE, "C.UTF-8") == nullptr) {
      (void)std::setlocale(LC_CTYPE, "C");
    }
  }
  const char* now = std::setlocale(LC_CTYPE, nullptr);
  return now != nullptr ? now : "";
}

bool InterruptProcess(int pid) {
  return pid > 0 && kill(pid, SIGINT) == 0;
}

bool KillProcessWithArgument(int pid, std::string_view argument) {
  if (pid <= 1 || argument.empty()) {
    return false;
  }
  std::ifstream file("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
  const std::string cmdline{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  for (std::string_view rest = cmdline; !rest.empty();) {
    const std::size_t end = std::min(rest.find('\0'), rest.size());
    if (rest.substr(0, end) == argument) {
      return kill(pid, SIGKILL) == 0;
    }
    rest.remove_prefix(std::min(end + 1, rest.size()));
  }
  return false;
}

std::string MachineIdFromText(std::string_view text) {
  constexpr std::size_t kMachineIdDigits = 32;
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
    text.remove_suffix(1);
  }
  const bool hex = std::ranges::all_of(text, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
  return text.size() == kMachineIdDigits && hex ? std::string(text) : std::string();
}

std::string MachineId() {
  for (const char* path : {"/etc/machine-id", "/var/lib/dbus/machine-id"}) {
    std::ifstream file(path);
    std::string text;
    std::getline(file, text);
    if (std::string id = MachineIdFromText(text); !id.empty()) {
      return id;
    }
  }
  return {};
}

std::filesystem::path ProcessWorkingDirectory(int pid) {
  if (pid > 0) {
    std::error_code error;
    std::filesystem::path cwd =
        std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/cwd", error);
    if (!error) {
      return cwd;
    }
  }
  return {};
}

}
