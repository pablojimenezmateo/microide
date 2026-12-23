#include "workspace/lsp/RetiredLspClients.h"

#include <utility>

namespace microide::workspace {

void RetiredLspClients::Add(std::unique_ptr<LspClient> client) {
  if (client != nullptr) {
    clients_.push_back(std::move(client));
  }
}

RetiredLspClients::Clients RetiredLspClients::Take() { return std::exchange(clients_, {}); }

void RetiredLspClients::DeliverAnswers() {
  for (std::unique_ptr<LspClient>& client : Take()) {
    if (client->DrainRetired()) {
      client->Shutdown();
    } else {
      Add(std::move(client));
    }
  }
}

void RetiredLspClients::DropFinished() {
  std::erase_if(clients_, [](const std::unique_ptr<LspClient>& client) {
    return client->IsShutdownComplete() && client->PendingRequestCount() == 0;
  });
}

void RetiredLspClients::ShutdownAll() {
  for (const std::unique_ptr<LspClient>& client : Take()) {
    client->Shutdown();
  }
}

void RetiredLspClients::WakeForQueuedCallbacks() const {
  for (const std::unique_ptr<LspClient>& client : clients_) {
    client->WakeIfCallbacksQueued();
  }
}

std::size_t RetiredLspClients::PendingRequestCount() const {
  std::size_t pending = 0;
  for (const std::unique_ptr<LspClient>& client : clients_) {
    pending += client->PendingRequestCount();
  }
  return pending;
}

}
