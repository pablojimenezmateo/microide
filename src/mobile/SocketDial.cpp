#include "mobile/SocketDial.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::mobile {

namespace {

struct AddressesFree {
  void operator()(addrinfo* addresses) const { ::freeaddrinfo(addresses); }
};

constexpr std::chrono::milliseconds kNextAddressAfter{250};
constexpr std::string_view kDialTimedOut = "Timed out connecting";

using Clock = std::chrono::steady_clock;

util::UniqueFd StartConnect(const addrinfo& address, std::string* error) {
  util::UniqueFd fd(::socket(address.ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  if (fd.IsValid() && (::connect(fd.Get(), address.ai_addr, address.ai_addrlen) == 0 || errno == EINPROGRESS)) {
    return fd;
  }
  *error = std::strerror(errno);
  return {};
}

std::optional<util::UniqueFd> AwaitFirstConnected(std::vector<util::UniqueFd>& trying, int cancelled_fd,
                                                  Clock::time_point until, std::string* error) {
  std::vector<pollfd> watched{{.fd = cancelled_fd, .events = POLLIN, .revents = 0}};
  for (const util::UniqueFd& fd : trying) {
    watched.push_back({.fd = fd.Get(), .events = POLLOUT, .revents = 0});
  }
  const auto left = std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now());
  if (::poll(watched.data(), watched.size(), static_cast<int>(std::max<std::int64_t>(0, left.count()))) <= 0) {
    return std::nullopt;
  }
  for (std::size_t index = trying.size(); index-- > 0;) {
    if (watched[index + 1].revents == 0) {
      continue;
    }
    util::UniqueFd settled = std::move(trying[index]);
    trying.erase(trying.begin() + static_cast<std::ptrdiff_t>(index));
    int socket_error = 0;
    socklen_t length = sizeof socket_error;
    if (::getsockopt(settled.Get(), SOL_SOCKET, SO_ERROR, &socket_error, &length) == 0 && socket_error == 0) {
      return settled;
    }
    *error = std::strerror(socket_error != 0 ? socket_error : errno);
  }
  return std::nullopt;
}

std::optional<DialedSocket> HandOver(util::UniqueFd connected,
                                     const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                     std::string* error) {
  util::UniqueFd duplicate(::fcntl(connected.Get(), F_DUPFD_CLOEXEC, 0));
  if (!duplicate.IsValid()) {
    *error = std::strerror(errno);
    return std::nullopt;
  }
  return DialedSocket{.fd = std::move(connected), .on_cancel = cancel->ShutDownOnCancel(std::move(duplicate))};
}

}

std::optional<DialedSocket> DialFirstReachable(const addrinfo* addresses,
                                               const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                               Clock::time_point deadline, std::string* error) {
  int pair[2] = {-1, -1};
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
    *error = std::strerror(errno);
    return std::nullopt;
  }
  const util::UniqueFd cancelled(pair[0]);
  const project::remote::StreamCancel::Registration on_cancel = cancel->ShutDownOnCancel(util::UniqueFd(pair[1]));
  std::vector<util::UniqueFd> trying;
  Clock::time_point next_at = Clock::now();
  while (addresses != nullptr || !trying.empty()) {
    const Clock::time_point now = Clock::now();
    if (cancel->cancelled() || now >= deadline) {
      *error = cancel->cancelled() ? kDialCancelled : kDialTimedOut;
      return std::nullopt;
    }
    if (addresses != nullptr && (trying.empty() || now >= next_at)) {
      if (util::UniqueFd started = StartConnect(*addresses, error); started.IsValid()) {
        trying.push_back(std::move(started));
      }
      addresses = addresses->ai_next;
      next_at = now + kNextAddressAfter;
      continue;
    }
    const Clock::time_point until = addresses != nullptr ? std::min(deadline, next_at) : deadline;
    if (std::optional<util::UniqueFd> connected = AwaitFirstConnected(trying, cancelled.Get(), until, error)) {
      return HandOver(std::move(*connected), cancel, error);
    }
  }
  return std::nullopt;
}

std::optional<DialedSocket> DialHost(const std::string& address, std::uint16_t port,
                                     const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                     std::chrono::steady_clock::time_point deadline, std::string* error) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  const std::string service = std::to_string(port);
  if (const int failed = ::getaddrinfo(address.c_str(), service.c_str(), &hints, &found); failed != 0) {
    *error = "Could not resolve " + address + ": " + ::gai_strerror(failed);
    return std::nullopt;
  }
  const std::unique_ptr<addrinfo, AddressesFree> addresses(found);
  return DialFirstReachable(addresses.get(), cancel, deadline, error);
}

}
