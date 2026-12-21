#include "project/remote/NotesHubRecord.h"

#include <cstdint>

#include "project/remote/RemoteProtocol.h"
#include "util/ByteCodec.h"

namespace microide::project::remote {

namespace {

constexpr std::uint64_t kHubRecordVersion = 1;

}

std::string EncodeHubRecord(const HubIdentity& hub) {
  std::string body;
  util::PutVarint(body, kHubRecordVersion);
  util::PutBytes(body, hub.machine_id);
  util::PutBytes(body, hub.path);
  return body;
}

std::optional<HubIdentity> DecodeHubRecord(std::string_view body) {
  util::ByteReader in(body);
  const std::uint64_t version = in.Varint();
  HubIdentity hub;
  hub.machine_id = std::string(in.Bytes(kMaxMachineIdBytes));
  hub.path = std::string(in.Bytes(kMaxHubPathBytes));
  if (in.failed() || version != kHubRecordVersion || hub.path.empty()) {
    return std::nullopt;
  }
  return hub;
}

}
