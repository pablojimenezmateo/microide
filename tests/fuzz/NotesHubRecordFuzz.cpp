#include "project/remote/NotesHubRecord.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  using microide::project::remote::DecodeHubRecord;
  using microide::project::remote::EncodeHubRecord;
  using microide::project::remote::HubIdentity;
  using microide::project::remote::kMaxHubPathBytes;

  const std::optional<HubIdentity> hub = DecodeHubRecord(std::string_view(reinterpret_cast<const char*>(data), size));
  if (!hub.has_value()) {
    return 0;
  }
  if (hub->path.empty() || hub->path.size() > kMaxHubPathBytes) {
    std::abort();
  }
  if (DecodeHubRecord(EncodeHubRecord(*hub)) != hub) {
    std::abort();
  }
  return 0;
}
