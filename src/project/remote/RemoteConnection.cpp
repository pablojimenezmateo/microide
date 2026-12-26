#include "project/remote/RemoteConnection.h"

#include <algorithm>
#include <utility>

#include "project/remote/RemoteServerClient.h"

namespace microide::project::remote {

void RemoteConnection::Replace(std::shared_ptr<RemoteServerClient> client) {
  std::shared_ptr<RemoteServerClient> refused;
  std::vector<std::shared_ptr<Reattachable>> live;
  {
    std::lock_guard lock(mutex_);
    if (closed_) {
      refused = std::exchange(client, nullptr);
    }
    client_ = client;
    std::erase_if(items_, [](const std::weak_ptr<Reattachable>& weak) { return weak.expired(); });
    for (const auto& weak : items_) {
      if (auto item = weak.lock()) {
        live.push_back(std::move(item));
      }
    }
  }
  for (const auto& item : live) {
    item->Reattach(client);
  }
}

void RemoteConnection::Close(std::string_view reason) {
  std::shared_ptr<RemoteServerClient> last;
  {
    std::lock_guard lock(mutex_);
    closed_ = true;
    last = client_;
  }
  if (last != nullptr) {
    last->peer().FailAfterFlush(reason);
  }
}

void RemoteConnection::Track(const std::shared_ptr<Reattachable>& item,
                             const std::shared_ptr<RemoteServerClient>& opened_on) {
  std::shared_ptr<RemoteServerClient> current;
  {
    std::lock_guard lock(mutex_);
    std::erase_if(items_, [](const std::weak_ptr<Reattachable>& weak) { return weak.expired(); });
    items_.push_back(item);
    if (client_ == opened_on) {
      return;
    }
    current = client_;
  }
  item->Reattach(std::move(current));
}

}
