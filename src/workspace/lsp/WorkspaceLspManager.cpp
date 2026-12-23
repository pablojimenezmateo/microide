#include "workspace/lsp/WorkspaceLspManager.h"

#include <chrono>
#include <utility>

#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"
#include "util/StartupTrace.h"
#include "workspace/CommandSummary.h"

namespace microide::workspace {

namespace {

std::string DeadServerError(const std::vector<std::string>& command, const LspClient& client) {
  const std::string why = client.LastError();
  return (why.empty() ? std::string("language server process exited unexpectedly") : why) +
         " [command: " + SummarizeCommandForError(command) + "]";
}

}

LspManager::LspManager() = default;

LspManager::~LspManager() { ShutdownAll(); }

void LspManager::SetWakeChannel(Uint32 event_type) {
  wake_event_type_ = event_type;
}

LspManager::ServerEntry* LspManager::ResolveEntry(const std::string& language_id) {
  return const_cast<ServerEntry*>(std::as_const(*this).ResolveEntry(language_id));
}

const LspManager::ServerEntry* LspManager::ResolveEntry(const std::string& language_id) const {
  auto alias_it = alias_.find(language_id);
  if (alias_it == alias_.end()) {
    return nullptr;
  }
  auto it = servers_.find(alias_it->second);
  return it == servers_.end() ? nullptr : &it->second;
}

void LspManager::ServeLanguages(const std::vector<std::string>& language_ids, const std::string& key) {
  for (const std::string& id : language_ids) {
    alias_[id] = key;
  }
}

void LspManager::RegisterServer(const std::vector<std::string>& language_ids,
                                const platform::ProcessLauncher& launcher,
                                const std::vector<std::string>& command,
                                const std::string& root_uri,
                                const std::string& cwd,
                                bool eager_start,
                                const util::JsonValue& initialization_options,
                                const util::JsonValue& settings,
                                const platform::SubprocessSandbox& sandbox) {
  if (language_ids.empty()) {
    return;
  }
  const std::string& key = language_ids.front();
  auto it = servers_.find(key);
  if (it != servers_.end()) {
    ServerEntry& existing = it->second;
    if (existing.language_ids == language_ids && existing.launcher == &launcher &&
        existing.command == command &&
        existing.root_uri == root_uri && existing.cwd == cwd &&
        existing.initialization_options == initialization_options &&
        existing.settings == settings && existing.sandbox == sandbox) {
      ServeLanguages(language_ids, key);
      if (eager_start) {
        (void)EnsureStarted(existing);
      }
      return;
    }
    if (existing.client != nullptr) {
      existing.client->BeginShutdown();
      retiring_clients_.push_back(std::move(existing.client));
    }
  }
  ServerEntry& entry = servers_[key];
  entry = ServerEntry{};
  entry.language_ids = language_ids;
  entry.launcher = &launcher;
  entry.command = command;
  entry.root_uri = root_uri;
  entry.cwd = cwd;
  entry.initialization_options = initialization_options;
  entry.settings = settings;
  entry.sandbox = sandbox;
  for (auto alias_it = alias_.begin(); alias_it != alias_.end();) {
    if (alias_it->second == key) {
      alias_it = alias_.erase(alias_it);
    } else {
      ++alias_it;
    }
  }
  ServeLanguages(language_ids, key);
  if (eager_start) {
    (void)EnsureStarted(entry);
  }
}

void LspManager::BeginShutdownServersNotIn(const std::unordered_set<std::string>& language_ids) {
  for (auto it = servers_.begin(); it != servers_.end();) {
    bool keep = false;
    for (const std::string& id : it->second.language_ids) {
      if (language_ids.contains(id) && alias_[id] == it->first) {
        keep = true;
        break;
      }
    }
    if (keep) {
      ++it;
      continue;
    }
    if (it->second.client != nullptr) {
      it->second.client->BeginShutdown();
      retiring_clients_.push_back(std::move(it->second.client));
    }
    it = servers_.erase(it);
  }
  for (auto alias_it = alias_.begin(); alias_it != alias_.end();) {
    if (servers_.find(alias_it->second) == servers_.end()) {
      alias_it = alias_.erase(alias_it);
    } else {
      ++alias_it;
    }
  }
  CollectRetiredClients();
}

LspClient* LspManager::EnsureStarted(ServerEntry& entry) {
  if (entry.test_install && entry.client != nullptr) {
    return entry.client.get();
  }
  if (entry.client == nullptr) {
    if (!entry.starts.Take(std::chrono::steady_clock::now())) {
      return nullptr;
    }
    util::StartupTrace::Scope trace_scope("LspManager::GetServer::InitializeServer");
    entry.last_error.clear();
    entry.client = std::make_unique<LspClient>();
    entry.client->SetWakeChannel(wake_event_type_);
    const std::string& label =
        entry.language_ids.empty() ? std::string() : entry.language_ids.front();
    if (!entry.client->Start(*entry.launcher, entry.command, entry.root_uri, label, entry.cwd,
                             entry.initialization_options, entry.settings, entry.sandbox)) {
      entry.last_error = entry.client->LastError();
      if (entry.last_error.empty()) {
        entry.last_error = "language server failed to start";
      }
      entry.last_error += " [command: " + SummarizeCommandForError(entry.command) + "]";
      entry.client = nullptr;
      return nullptr;
    }
  }

  if (entry.client->IsRunning()) {
    return entry.client.get();
  }
  if (entry.last_error.empty()) {
    entry.last_error = DeadServerError(entry.command, *entry.client);
  }
  entry.client = nullptr;
  return nullptr;
}

LspClient* LspManager::GetServer(const std::string& language_id) {
  ServerEntry* entry = ResolveEntry(language_id);
  return entry == nullptr ? nullptr : EnsureStarted(*entry);
}

LspClient* LspManager::FindStartedServer(const std::string& language_id) {
  ServerEntry* entry = ResolveEntry(language_id);
  if (entry == nullptr || entry->client == nullptr) {
    return nullptr;
  }
  if (entry->test_install) {
    return entry->client.get();
  }
  return entry->client->IsRunning() ? entry->client.get() : nullptr;
}

std::size_t LspManager::CloseDocumentEverywhere(const std::string& uri) {
  std::size_t closed = 0;
  for (auto& [key, entry] : servers_) {
    (void)key;
    LspClient* client = entry.client.get();
    if (client == nullptr || (!entry.test_install && !client->IsRunning()) || !client->HasOpenDocument(uri)) {
      continue;
    }
    client->DidClose(uri);
    ++closed;
  }
  return closed;
}

bool LspManager::HasServer(const std::string& language_id) const {
  return ResolveEntry(language_id) != nullptr;
}

bool LspManager::HasRegisteredServers() const {
  return !servers_.empty();
}

std::size_t LspManager::NotifyWatchedFileChanges(
    const std::vector<WatchedFileChange>& changes) {
  if (changes.empty()) {
    return 0;
  }
  util::PerformanceTrace::Scope perf_scope("LspManager::NotifyWatchedFileChanges");
  std::size_t notified = 0;
  std::vector<LspClient::WatchedFileChange> wanted;
  for (auto& [_, entry] : servers_) {
    LspClient* const client = entry.client.get();
    if (client == nullptr || !client->WantsWatchedFiles()) {
      continue;
    }
    wanted.clear();
    for (const WatchedFileChange& change : changes) {
      if (!client->WantsWatchedFileChange(change.relative_path, change.absolute_path,
                                          change.type)) {
        continue;
      }
      wanted.push_back(LspClient::WatchedFileChange{
          .uri = change.uri,
          .type = change.type,
      });
    }
    util::AddPerformanceCounter(util::PerfCounterId::LspWatchedFileChangesConsidered,
                                changes.size());
    if (wanted.empty()) {
      continue;
    }
    if (client->DidChangeWatchedFiles(wanted)) {
      ++notified;
      util::AddPerformanceCounter(util::PerfCounterId::LspWatchedFileEventsSent, wanted.size());
    }
  }
  util::AddPerformanceCounter(util::PerfCounterId::LspWatchedFileNotifiedServers, notified);
  return notified;
}

void LspManager::DrainCallbacks() {
  util::StartupTrace::Scope trace_scope("LspManager::DrainCallbacks");
  for (auto& [_, entry] : servers_) {
    if (entry.client) {
      entry.client->DrainCallbacks();
    }
  }
  CollectRetiredClients(RetiredCallbacks::Deliver);
}

std::map<std::string, std::size_t> LspManager::PendingRequestsByServer() const {
  std::map<std::string, std::size_t> pending;
  for (const auto& [key, entry] : servers_) {
    if (entry.client) {
      pending[key] += entry.client->PendingRequestCount();
    }
  }
  for (const std::unique_ptr<LspClient>& retiring : retiring_clients_) {
    pending["retiring"] += retiring->PendingRequestCount();
  }
  return pending;
}

void LspManager::WakeForQueuedCallbacks() const {
  for (const auto& [_, entry] : servers_) {
    if (entry.client) {
      entry.client->WakeIfCallbacksQueued();
    }
  }
  for (const std::unique_ptr<LspClient>& retiring : retiring_clients_) {
    retiring->WakeIfCallbacksQueued();
  }
}

bool LspManager::IsServerRunning(const std::string& language_id) const {
  const ServerEntry* entry = ResolveEntry(language_id);
  return entry != nullptr && entry->client != nullptr && entry->client->IsRunning();
}

std::string LspManager::LastServerError(const std::string& language_id) const {
  const ServerEntry* entry = ResolveEntry(language_id);
  if (entry == nullptr) {
    return {};
  }
  if (!entry->last_error.empty()) {
    return entry->last_error;
  }
  if (entry->client != nullptr && !entry->test_install && !entry->client->IsRunning()) {
    return DeadServerError(entry->command, *entry->client);
  }
  return {};
}

void LspManager::StopServers() {
  for (auto& [_, entry] : servers_) {
    if (entry.client) {
      entry.client->BeginShutdown();
      retiring_clients_.push_back(std::move(entry.client));
    }
    entry.client = nullptr;
    entry.test_install = false;
    entry.last_error.clear();
    entry.starts = {};
  }
}

void LspManager::BeginShutdownAll() {
  StopServers();
  servers_.clear();
  alias_.clear();
  CollectRetiredClients();
}

std::vector<std::unique_ptr<LspClient>> LspManager::BeginShutdownAllAndTakeClients() {
  BeginShutdownAll();
  return TakeRetiringClients();
}

std::vector<std::unique_ptr<LspClient>> LspManager::StopServersAndTakeClients() {
  StopServers();
  CollectRetiredClients();
  return TakeRetiringClients();
}

std::vector<std::unique_ptr<LspClient>> LspManager::TakeRetiringClients() {
  return std::exchange(retiring_clients_, {});
}

void LspManager::ShutdownAll() {
  BeginShutdownAll();
  for (auto& client : retiring_clients_) {
    if (client != nullptr) {
      client->Shutdown();
    }
  }
  retiring_clients_.clear();
}

void LspManager::InstallTestClientForTesting(const std::vector<std::string>& language_ids,
                                              std::unique_ptr<LspClient> client) {
  if (language_ids.empty()) {
    return;
  }
  const std::string& key = language_ids.front();
  ServerEntry& entry = servers_[key];
  entry = ServerEntry{};
  entry.language_ids = language_ids;
  entry.client = std::move(client);
  entry.test_install = true;
  ServeLanguages(language_ids, key);
}

void LspManager::InstallTestClientForTesting(const std::string& language_id,
                                              std::unique_ptr<LspClient> client) {
  InstallTestClientForTesting(std::vector<std::string>{language_id}, std::move(client));
}

bool LspManager::InstallTestClientIntoExistingForTesting(const std::string& language_id,
                                                         std::unique_ptr<LspClient> client) {
  ServerEntry* entry = ResolveEntry(language_id);
  if (entry == nullptr) {
    return false;
  }
  entry->client = std::move(client);
  entry->test_install = true;
  entry->last_error.clear();
  return true;
}

void LspManager::CollectRetiredClients(RetiredCallbacks callbacks) {
  auto write_it = retiring_clients_.begin();
  for (auto read_it = retiring_clients_.begin(); read_it != retiring_clients_.end(); ++read_it) {
    if (*read_it != nullptr && (callbacks == RetiredCallbacks::Deliver ? (*read_it)->DrainRetired()
                                                                        : (*read_it)->IsShutdownComplete())) {
      (*read_it)->Shutdown();
      continue;
    }
    if (write_it != read_it) {
      *write_it = std::move(*read_it);
    }
    ++write_it;
  }
  retiring_clients_.erase(write_it, retiring_clients_.end());
}

}
