#include "mobile/HostLookup.h"

#include <sys/socket.h>

#include <optional>
#include <utility>

#include "mobile/AwaitedAnswer.h"
#include "mobile/CancelSignal.h"

namespace microide::mobile {

namespace {

HostAddresses Resolve(const std::string& address, const std::string& service, int flags) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = flags;
  addrinfo* found = nullptr;
  const int failed = ::getaddrinfo(address.c_str(), service.c_str(), &hints, &found);
  if (failed != 0) {
    return HostAddresses{.first = nullptr, .problem = ::gai_strerror(failed)};
  }
  return HostAddresses{.first = std::unique_ptr<addrinfo, AddressesFree>(found), .problem = {}};
}

HostAddresses NotFound(std::string problem) {
  return HostAddresses{.first = nullptr, .problem = std::move(problem)};
}

}

HostLookup::HostLookup(Resolver resolve, std::size_t most_at_once)
    : resolve_(std::move(resolve)), lookups_(most_at_once) {}

HostLookup& HostLookup::OfThePlatform() {
  static HostLookup& never_destroyed = *new HostLookup(
      [](const std::string& address, const std::string& service) { return Resolve(address, service, 0); });
  return never_destroyed;
}

HostAddresses HostLookup::Find(const std::string& address, std::uint16_t port,
                               const std::shared_ptr<project::remote::StreamCancel>& cancel,
                               std::chrono::steady_clock::time_point deadline) {
  const std::string service = std::to_string(port);
  if (HostAddresses numeric = Resolve(address, service, AI_NUMERICHOST); numeric.first != nullptr) {
    return numeric;
  }
  const CancelSignal cancelled(cancel);
  const auto answer = std::make_shared<AwaitedAnswer<HostAddresses>>();
  if (!cancelled.armed() || !answer->armed()) {
    return NotFound("No descriptor to wait for the name by");
  }
  lookups_.Submit([resolve = resolve_, waiting = std::weak_ptr(answer), address, service](const util::CancellationToken&) {
    if (waiting.expired()) {
      return;
    }
    HostAddresses found = resolve(address, service);
    if (const auto waited_for = waiting.lock()) {
      waited_for->Give(std::move(found));
    }
  });
  std::optional<HostAddresses> found = answer->Await(cancelled, deadline);
  if (cancel->cancelled()) {
    return NotFound(std::string(kCancelled));
  }
  if (!found.has_value()) {
    return NotFound("Timed out looking up " + address);
  }
  if (found->first == nullptr) {
    return NotFound("Could not resolve " + address + ": " + found->problem);
  }
  return std::move(*found);
}

}
