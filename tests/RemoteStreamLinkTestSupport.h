#pragma once

#include "TestSupport.h"

#include "project/remote/RemoteConnection.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteStreamLink.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace microide::tests {

inline std::filesystem::path MakeOwnerOnlyDirectories(const std::filesystem::path& root,
                                                      const std::filesystem::path& relative) {
  std::filesystem::path path = root;
  for (const std::filesystem::path& part : relative) {
    path /= part;
    if (std::filesystem::create_directory(path)) {
      std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    }
  }
  return path;
}

inline constexpr std::chrono::milliseconds kCancelBound{1000};

inline std::string Millis(std::chrono::steady_clock::duration took) {
  return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(took).count()) + " ms";
}

using LinkState = project::remote::RemoteStreamLink::State;
using LinkStatus = project::remote::RemoteStreamLink::Status;

struct LinkStateLog {
  std::mutex mutex;
  std::vector<LinkStatus> seen;

  project::remote::RemoteStreamLink::Listener Listener() {
    return [this](const LinkStatus& status) {
      std::lock_guard lock(mutex);
      seen.push_back(status);
    };
  }
  std::vector<LinkState> States() {
    std::lock_guard lock(mutex);
    std::vector<LinkState> states;
    for (const auto& status : seen) {
      states.push_back(status.state);
    }
    return states;
  }
  std::string Message(std::size_t index) {
    std::lock_guard lock(mutex);
    return index < seen.size() ? seen[index].message : std::string();
  }
  std::chrono::milliseconds RetryIn(std::size_t index) {
    std::lock_guard lock(mutex);
    return index < seen.size() ? seen[index].retry_in : std::chrono::milliseconds(-1);
  }
  std::string Describe() {
    std::lock_guard lock(mutex);
    std::string text;
    for (const auto& status : seen) {
      text += std::to_string(static_cast<int>(status.state)) + " " + status.message + "\n";
    }
    return text;
  }
  std::size_t Count(LinkState state) {
    const std::vector<LinkState> states = States();
    return static_cast<std::size_t>(std::count(states.begin(), states.end(), state));
  }
};

class ReattachLog final : public project::remote::Reattachable {
 public:
  void Reattach(std::shared_ptr<project::remote::RemoteServerClient> client) override {
    std::lock_guard lock(mutex_);
    clients_.push_back(std::move(client));
  }
  std::vector<std::shared_ptr<project::remote::RemoteServerClient>> clients() const {
    std::lock_guard lock(mutex_);
    return clients_;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<std::shared_ptr<project::remote::RemoteServerClient>> clients_;
};

inline bool WaitForLinkState(LinkStateLog& log, LinkState state) {
  return WaitUntil(
      [&] {
        const std::vector<LinkState> states = log.States();
        return !states.empty() && states.back() == state;
      },
      std::chrono::seconds(20), std::chrono::milliseconds(5));
}

inline bool Answers(const std::shared_ptr<project::remote::RemoteServerClient>& client) {
  std::string error;
  return client != nullptr && client->Terminals(&error).has_value();
}

}
