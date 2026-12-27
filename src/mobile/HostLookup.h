#pragma once

#include <netdb.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "project/remote/RemoteStreamLink.h"
#include "util/TaskExecutor.h"

namespace microide::mobile {

struct AddressesFree {
  void operator()(addrinfo* addresses) const { ::freeaddrinfo(addresses); }
};

struct HostAddresses {
  std::unique_ptr<addrinfo, AddressesFree> first;
  std::string problem;
};

class HostLookup {
 public:
  using Resolver = std::function<HostAddresses(const std::string& address, const std::string& service)>;

  static constexpr std::size_t kMostAtOnce = 4;

  explicit HostLookup(Resolver resolve, std::size_t most_at_once = kMostAtOnce);

  [[nodiscard]] static HostLookup& OfThePlatform();

  [[nodiscard]] HostAddresses Find(const std::string& address, std::uint16_t port,
                                   const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                   std::chrono::steady_clock::time_point deadline);

 private:
  Resolver resolve_;
  util::TaskExecutor lookups_;
};

}
