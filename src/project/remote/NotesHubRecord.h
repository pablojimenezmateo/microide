#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace microide::project::remote {

inline constexpr std::size_t kMaxHubPathBytes = 4096;

struct HubIdentity {
  std::string machine_id;
  std::string path;
  bool operator==(const HubIdentity&) const = default;
};

std::string EncodeHubRecord(const HubIdentity& hub);
std::optional<HubIdentity> DecodeHubRecord(std::string_view body);

}
