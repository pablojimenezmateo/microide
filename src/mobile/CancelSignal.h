#pragma once

#include <memory>
#include <string_view>

#include "project/remote/RemoteStreamLink.h"
#include "util/PosixFd.h"

namespace microide::mobile {

inline constexpr std::string_view kCancelled = "cancelled";

class CancelSignal {
 public:
  explicit CancelSignal(const std::shared_ptr<project::remote::StreamCancel>& cancel);

  [[nodiscard]] bool armed() const { return readable_once_cancelled_.IsValid(); }
  [[nodiscard]] int fd() const { return readable_once_cancelled_.Get(); }

 private:
  util::UniqueFd readable_once_cancelled_;
  project::remote::StreamCancel::Registration on_cancel_;
};

}
