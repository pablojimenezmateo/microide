#include "project/remote/RemoteProtocol.h"
#include "util/JsonValue.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  using namespace microide::project::remote;
  namespace util = microide::util;

  const std::string_view bytes(reinterpret_cast<const char*>(data), size);
  const std::optional<util::JsonValue> json = util::ParseJson(bytes);
  if (!json.has_value()) {
    return 0;
  }
  std::string error;
  if (const std::optional<HelloRequest> request = HelloRequestFromJson(*json, &error)) {
    if ((!request->root.empty() && !request->named_root.empty()) || request->named_root.size() > 64) {
      std::abort();
    }
    const std::optional<HelloRequest> again = HelloRequestFromJson(ToJson(*request), &error);
    if (!again.has_value() || again->named_root != request->named_root || again->root != request->root) {
      std::abort();
    }
  }
  if (const std::optional<HelloReply> reply = HelloReplyFromJson(*json, &error)) {
    if (reply->named_root.has_value() &&
        (reply->named_root->name.empty() || reply->named_root->name.size() > 64 ||
         reply->named_root->machine_id.size() > 64)) {
      std::abort();
    }
    const std::optional<HelloReply> again = HelloReplyFromJson(ToJson(*reply), &error);
    if (!again.has_value() || again->named_root != reply->named_root) {
      std::abort();
    }
  }
  return 0;
}
