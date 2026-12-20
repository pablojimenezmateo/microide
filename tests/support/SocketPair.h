#pragma once

#include <sys/socket.h>

#include "TestSupport.h"
#include "util/PosixFd.h"

namespace microide::tests {

struct SocketPair {
  util::UniqueFd near;
  util::UniqueFd far;
};

inline SocketPair MakeSocketPair() {
  int pair[2] = {-1, -1};
  Expect(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0, "a socket pair");
  return SocketPair{.near = util::UniqueFd(pair[0]), .far = util::UniqueFd(pair[1])};
}

}
