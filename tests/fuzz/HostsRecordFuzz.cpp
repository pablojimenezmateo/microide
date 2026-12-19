#include "mobile/HostsRecord.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::byte> body(reinterpret_cast<const std::byte*>(data), size);
  const std::optional<microide::mobile::HostsList> decoded = microide::mobile::DecodeHostsRecord(body);
  if (!decoded.has_value()) {
    return 0;
  }
  std::vector<std::byte> encoded;
  if (!microide::mobile::EncodeHostsRecord(*decoded, &encoded) ||
      microide::mobile::DecodeHostsRecord(encoded) != decoded) {
    std::abort();
  }
  return 0;
}
