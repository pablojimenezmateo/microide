#include "persistence/PersistedRecordLog.h"

#include <cstddef>
#include <cstdint>
#include <span>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (data == nullptr) {
    return 0;
  }
  const std::span<const std::byte> file(reinterpret_cast<const std::byte*>(data), size);
  const microide::persistence::PersistedLogRead read = microide::persistence::PersistedRecordLog::Parse(file);
  std::size_t framed = read.records.empty() ? 0 : 8;
  for (const auto& record : read.records) {
    framed += microide::persistence::PersistedRecordLog::FramedBytes(record.size());
  }
  if (framed > read.intact_bytes || read.intact_bytes > size || read.torn == (read.intact_bytes == size)) {
    __builtin_trap();
  }
  return 0;
}
