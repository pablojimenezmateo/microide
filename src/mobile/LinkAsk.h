#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "project/remote/RemoteStreamLink.h"
#include "util/JsonValue.h"

namespace microide::project::remote {
class RemoteServerClient;
}

namespace microide::mobile {

inline constexpr std::chrono::seconds kAskBudget{30};

[[nodiscard]] std::optional<util::JsonValue> AskHost(project::remote::RemoteServerClient& client,
                                                     std::string_view method,
                                                     const std::shared_ptr<project::remote::StreamCancel>& cancel,
                                                     std::string* error);

}
