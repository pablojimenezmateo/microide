#include "mobile/LinkAsk.h"

#include <cstdint>
#include <utility>

#include "mobile/AwaitedAnswer.h"
#include "mobile/CancelSignal.h"
#include "project/remote/RemotePeer.h"
#include "project/remote/RemoteServerClient.h"
#include "util/CrashPoint.h"

namespace microide::mobile {

namespace {

struct Answer {
  std::optional<util::JsonValue> result;
  std::string error;
};

}

std::optional<util::JsonValue> AskHost(project::remote::RemoteServerClient& client, std::string_view method,
                                       const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                       std::string* error) {
  const CancelSignal cancelled(cancel);
  const auto answer = std::make_shared<AwaitedAnswer<Answer>>();
  if (!cancelled.armed() || !answer->armed()) {
    *error = "No descriptor to wait for the host by";
    return std::nullopt;
  }
  const std::uint64_t id = client.peer().Request(
      method, util::JsonValue(util::JsonObject{}), project::remote::Lane::Interactive,
      [answer](std::optional<util::JsonValue> result, std::optional<project::remote::RemotePeer::RpcError> refused) {
        answer->Give({.result = std::move(result), .error = refused.has_value() ? std::move(refused->message) : ""});
      });
  if (id == 0) {
    *error = "not connected";
    return std::nullopt;
  }
  util::CrashPoint("link.asked", method);
  if (std::optional<Answer> given = answer->Await(cancelled, std::chrono::steady_clock::now() + kAskBudget)) {
    *error = std::move(given->error);
    return std::move(given->result);
  }
  (void)client.peer().Cancel(id);
  *error = cancel->cancelled() ? std::string(kCancelled) : std::string(method) + " timed out";
  return std::nullopt;
}

}
