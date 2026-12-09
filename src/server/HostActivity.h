#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace microide::server {

class HostActivity {
 public:
  struct CpuTimes {
    std::uint64_t busy = 0;
    std::uint64_t total = 0;
  };
  static std::optional<CpuTimes> ParseCpuTimes(std::string_view stat);

  struct Memory {
    std::int64_t total_bytes = -1;
    std::int64_t available_bytes = -1;
  };
  static Memory ParseMemory(std::string_view meminfo);

  static std::string MountPoint(const std::string& path);

  struct Figures {
    int cpus = 0;
    std::int32_t cpu_permille = -1;
    Memory memory;
  };
  Figures Sample();
  std::int32_t Measure(const std::optional<CpuTimes>& now);

 private:
  std::mutex mutex_;
  std::optional<CpuTimes> previous_;
};

}
