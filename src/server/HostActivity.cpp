#include "server/HostActivity.h"

#include <algorithm>
#include <cerrno>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "util/Parse.h"
#include "util/PosixFd.h"

namespace microide::server {
namespace {

std::string_view ReadHead(const char* path, char* buffer, std::size_t size) {
  const util::UniqueFd fd(::open(path, O_RDONLY | O_CLOEXEC));
  if (fd.Get() < 0) {
    return {};
  }
  ssize_t got = 0;
  do {
    got = ::read(fd.Get(), buffer, size);
  } while (got < 0 && errno == EINTR);
  return std::string_view(buffer, got > 0 ? static_cast<std::size_t>(got) : 0);
}

std::string_view NextWord(std::string_view& rest) {
  rest.remove_prefix(std::min(rest.find_first_not_of(' '), rest.size()));
  const std::size_t end = std::min(rest.find_first_of(" \n"), rest.size());
  const std::string_view word = rest.substr(0, end);
  rest.remove_prefix(end);
  return word;
}

std::int64_t MeminfoBytes(std::string_view meminfo, std::string_view key) {
  while (!meminfo.empty()) {
    const std::size_t end = std::min(meminfo.find('\n'), meminfo.size());
    std::string_view line = meminfo.substr(0, end);
    meminfo.remove_prefix(std::min(end + 1, meminfo.size()));
    if (!line.starts_with(key)) {
      continue;
    }
    line.remove_prefix(key.size());
    const std::optional<std::int64_t> kilobytes = util::ParseInt64(NextWord(line));
    constexpr std::int64_t kMaxKilobytes = std::int64_t{1} << 42;
    if (!kilobytes.has_value() || *kilobytes < 0 || *kilobytes > kMaxKilobytes || NextWord(line) != "kB") {
      return -1;
    }
    return *kilobytes * 1024;
  }
  return -1;
}

}

std::optional<HostActivity::CpuTimes> HostActivity::ParseCpuTimes(std::string_view stat) {
  std::string_view line = stat.substr(0, std::min(stat.find('\n'), stat.size()));
  if (NextWord(line) != "cpu") {
    return std::nullopt;
  }
  constexpr int kIdle = 3;
  constexpr int kIoWait = 4;
  constexpr int kCounted = 8;
  CpuTimes times;
  std::uint64_t idle = 0;
  int field = 0;
  for (; field < kCounted; ++field) {
    const std::string_view word = NextWord(line);
    if (word.empty()) {
      break;
    }
    const std::optional<std::int64_t> ticks = util::ParseInt64(word);
    if (!ticks.has_value() || *ticks < 0) {
      return std::nullopt;
    }
    times.total += static_cast<std::uint64_t>(*ticks);
    if (field == kIdle || field == kIoWait) {
      idle += static_cast<std::uint64_t>(*ticks);
    }
  }
  if (field <= kIdle) {
    return std::nullopt;
  }
  times.busy = times.total - idle;
  return times;
}

HostActivity::Memory HostActivity::ParseMemory(std::string_view meminfo) {
  Memory memory{.total_bytes = MeminfoBytes(meminfo, "MemTotal:"),
                .available_bytes = MeminfoBytes(meminfo, "MemAvailable:")};
  if (memory.total_bytes <= 0 || memory.available_bytes < 0 || memory.available_bytes > memory.total_bytes) {
    return Memory{};
  }
  return memory;
}

std::string HostActivity::MountPoint(const std::string& path) {
  struct stat here {};
  if (path.empty() || path.front() != '/' || ::stat(path.c_str(), &here) != 0) {
    return {};
  }
  std::string mount = path;
  while (mount.size() > 1) {
    const std::size_t slash = mount.rfind('/');
    std::string parent = slash == 0 ? std::string("/") : mount.substr(0, slash);
    struct stat above {};
    if (::stat(parent.c_str(), &above) != 0 || above.st_dev != here.st_dev) {
      break;
    }
    mount = std::move(parent);
  }
  return mount;
}

std::int32_t HostActivity::Measure(const std::optional<CpuTimes>& now) {
  std::lock_guard lock(mutex_);
  std::int32_t share = -1;
  if (now.has_value() && previous_.has_value() && now->total > previous_->total && now->busy >= previous_->busy) {
    const std::uint64_t elapsed = now->total - previous_->total;
    const std::uint64_t spent = std::min(now->busy - previous_->busy, elapsed);
    share = static_cast<std::int32_t>((spent * 1000 + elapsed / 2) / elapsed);
  }
  previous_ = now;
  return share;
}

HostActivity::Figures HostActivity::Sample() {
  char buffer[1024];
  Figures figures;
  figures.cpus = static_cast<int>(std::max<long>(::sysconf(_SC_NPROCESSORS_ONLN), 0));
  figures.cpu_permille = Measure(ParseCpuTimes(ReadHead("/proc/stat", buffer, sizeof(buffer))));
  figures.memory = ParseMemory(ReadHead("/proc/meminfo", buffer, sizeof(buffer)));
  return figures;
}

}
