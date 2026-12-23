#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include "workspace/lsp/WorkspaceLspClient.h"

namespace microide::workspace {

class RetiredLspClients {
 public:
  using Clients = std::vector<std::unique_ptr<LspClient>>;

  void Add(std::unique_ptr<LspClient> client);
  Clients Take();

  void DeliverAnswers();
  void DropFinished();
  void ShutdownAll();
  void WakeForQueuedCallbacks() const;

  bool empty() const { return clients_.empty(); }
  std::size_t size() const { return clients_.size(); }
  std::size_t PendingRequestCount() const;

 private:
  Clients clients_;
};

}
