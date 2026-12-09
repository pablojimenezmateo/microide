#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <vector>

namespace microide::persistence {

struct PersistedLogRead {
  bool found = false;
  bool torn = false;
  std::vector<std::vector<std::byte>> records;
  std::size_t intact_bytes = 0;
};

class PersistedRecordLog {
 public:
  [[nodiscard]] static bool Append(const std::filesystem::path& path, std::span<const std::byte> record);
  static PersistedLogRead Read(const std::filesystem::path& path);
  static PersistedLogRead Parse(std::span<const std::byte> file);
  static std::size_t FramedBytes(std::size_t record_bytes);
};

}
