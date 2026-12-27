#include "mobile/CancelSignal.h"

#include <sys/socket.h>

#include <utility>

namespace microide::mobile {

CancelSignal::CancelSignal(const std::shared_ptr<project::remote::StreamCancel>& cancel) {
  int pair[2] = {-1, -1};
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
    return;
  }
  readable_once_cancelled_ = util::UniqueFd(pair[0]);
  on_cancel_ = cancel->ShutDownOnCancel(util::UniqueFd(pair[1]));
}

}
