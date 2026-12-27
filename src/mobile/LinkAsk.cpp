#include "mobile/LinkAsk.h"

#include <sys/eventfd.h>
#include <unistd.h>

#include <cstdint>
#include <mutex>
#include <utility>

#include "mobile/CancelSignal.h"
#include "project/remote/RemotePeer.h"
#include "project/remote/RemoteServerClient.h"
#include "util/CrashPoint.h"
#include "util/Poll.h"
#include "util/PosixFd.h"

namespace microide::mobile {

namespace {

struct Answer {
  std::mutex mutex;
  bool arrived = false;
  std::optional<util::JsonValue> result;
  std::string error;
  util::UniqueFd readable_once_arrived{::eventfd(0, EFD_CLOEXEC)};
};

}

std::optional<util::JsonValue> AskHost(project::remote::RemoteServerClient& client, std::string_view method,
                                       const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                       std::string* error) {
  const CancelSignal cancelled(cancel);
  const auto answer = std::make_shared<Answer>();
  if (!cancelled.armed() || !answer->readable_once_arrived.IsValid()) {
    *error = "No descriptor to wait for the host by";
    return std::nullopt;
  }
  const std::uint64_t id = client.peer().Request(
      method, util::JsonValue(util::JsonObject{}), project::remote::Lane::Interactive,
      [answer](std::optional<util::JsonValue> result, std::optional<project::remote::RemotePeer::RpcError> refused) {
        const std::lock_guard lock(answer->mutex);
        answer->result = std::move(result);
        if (refused.has_value()) {
          answer->error = std::move(refused->message);
        }
        answer->arrived = true;
        const std::uint64_t one = 1;
        (void)!::write(answer->readable_once_arrived.Get(), &one, sizeof one);
      });
  if (id == 0) {
    *error = "not connected";
    return std::nullopt;
  }
  util::CrashPoint("link.asked", method);
  pollfd watched[2] = {{.fd = answer->readable_once_arrived.Get(), .events = POLLIN, .revents = 0},
                       {.fd = cancelled.fd(), .events = POLLIN, .revents = 0}};
  const auto budget = std::chrono::duration_cast<std::chrono::milliseconds>(kAskBudget);
  (void)util::PollThroughSignals(watched, static_cast<int>(budget.count()));
  const std::lock_guard lock(answer->mutex);
  if (answer->arrived) {
    *error = std::move(answer->error);
    return std::move(answer->result);
  }
  (void)client.peer().Cancel(id);
  *error = cancel->cancelled() ? std::string(kCancelled) : std::string(method) + " timed out";
  return std::nullopt;
}

}
