#include "workspace/debug/WorkspaceDapManager.h"

#include <algorithm>
#include <utility>

#include "workspace/CommandSummary.h"

namespace microide::workspace {

DapManager::DapManager() = default;

DapManager::~DapManager() {
  for (SessionEntry& entry : sessions_) {
    entry.session->SetCallbacks({});
  }
  ShutdownAll();
}

void DapManager::SetWakeChannel(Uint32 event_type) {
  wake_event_type_ = event_type;
  for (SessionEntry& entry : sessions_) {
    entry.session->SetWakeChannel(wake_event_type_);
  }
}

void DapManager::RegisterAdapter(const std::string& type, std::shared_ptr<const platform::ProcessLauncher> launcher,
                                 const std::vector<std::string>& command,
                                 const platform::SubprocessSandbox& sandbox) {
  if (type.empty()) {
    return;
  }
  AdapterEntry& entry = adapters_[type];
  entry.launcher = std::move(launcher);
  entry.command = command;
  entry.sandbox = sandbox;
}

void DapManager::RetainAdaptersIn(const std::unordered_set<std::string>& types) {
  for (auto it = adapters_.begin(); it != adapters_.end();) {
    if (types.contains(it->first)) {
      ++it;
    } else {
      it = adapters_.erase(it);
    }
  }
}

bool DapManager::HasAdapter(const std::string& type) const {
  return adapters_.find(type) != adapters_.end();
}


std::vector<std::string> DapManager::AdapterTypes() const {
  std::vector<std::string> types;
  types.reserve(adapters_.size());
  for (const auto& [type, _] : adapters_) {
    types.push_back(type);
  }
  return types;
}

std::vector<DapManager::AdapterInfo> DapManager::AdapterDetails() const {
  std::vector<AdapterInfo> details;
  details.reserve(adapters_.size());
  for (const auto& [type, entry] : adapters_) {
    details.push_back(AdapterInfo{type, entry.command});
  }
  return details;
}

int DapManager::StartSession(const LaunchConfig& config,
                             std::function<DebugSession::Callbacks(int id)> make_callbacks,
                             const std::string& cwd) {
  last_error_.clear();
  auto it = adapters_.find(config.type);
  if (it == adapters_.end()) {
    last_error_ = "no debug adapter registered for type '" + config.type + "'";
    return 0;
  }

  AdapterEntry& entry = it->second;
  if (entry.command.empty()) {
    last_error_ = "debug adapter '" + config.type + "' has no command";
    return 0;
  }

  const int id = next_session_id_++;
  SessionEntry session_entry;
  session_entry.id = id;
  session_entry.session = std::make_unique<DebugSession>();
  if (wake_event_type_ != 0) {
    session_entry.session->SetWakeChannel(wake_event_type_);
  }
  session_entry.session->SetCallbacks(make_callbacks ? make_callbacks(id)
                                                     : DebugSession::Callbacks{});
  sessions_.push_back(std::move(session_entry));
  const int previously_active = std::exchange(active_session_id_, id);
  DebugSession& session = *sessions_.back().session;
  if (!session.Start(entry.launcher, entry.command, config, cwd, entry.sandbox)) {
    last_error_ = session.LastError();
    if (last_error_.empty()) {
      last_error_ = "debug adapter failed to start";
    }
    last_error_ += " [command: " + SummarizeCommandForError(entry.command) + "]";
    sessions_.pop_back();
    active_session_id_ = previously_active;
    return 0;
  }
  return id;
}

int DapManager::StartSession(const LaunchConfig& config, DebugSession::Callbacks callbacks,
                             const std::string& cwd) {
  return StartSession(
      config, [cb = std::move(callbacks)](int) mutable { return std::move(cb); }, cwd);
}

void DapManager::ReplaceActiveSessionWhenItEnds(const LaunchConfig& config, const std::string& cwd) {
  RetireActiveEntry();
  pending_replacement_ = PendingReplacement{.config = config, .cwd = cwd};
}

std::optional<DapManager::PendingReplacement> DapManager::TakeReadyReplacement() {
  if (!retiring_.empty()) {
    return std::nullopt;
  }
  return std::exchange(pending_replacement_, std::nullopt);
}

std::size_t DapManager::ActiveIndex() const {
  for (std::size_t i = 0; i < sessions_.size(); ++i) {
    if (sessions_[i].id == active_session_id_) {
      return i;
    }
  }
  return sessions_.size();
}

DebugSession* DapManager::ActiveSession() {
  const std::size_t index = ActiveIndex();
  return index < sessions_.size() ? sessions_[index].session.get() : nullptr;
}

const DebugSession* DapManager::ActiveSession() const {
  return const_cast<DapManager*>(this)->ActiveSession();
}

void DapManager::SetActiveSession(int id) {
  for (const SessionEntry& entry : sessions_) {
    if (entry.id == id) {
      active_session_id_ = id;
      return;
    }
  }
}

const platform::SubprocessSandbox* DapManager::AdapterSandboxForTesting(const std::string& type) const {
  const auto it = adapters_.find(type);
  return it != adapters_.end() ? &it->second.sandbox : nullptr;
}

std::size_t DapManager::PendingRequestCount() const {
  std::size_t count = 0;
  for (const SessionEntry& entry : sessions_) {
    count += entry.session->Client().PendingRequestCount();
  }
  return count;
}

std::map<std::string, std::size_t> DapManager::PendingRequestsByAdapter() const {
  std::map<std::string, std::size_t> pending;
  for (const SessionEntry& entry : sessions_) {
    pending[entry.session->Config().type] += entry.session->Client().PendingRequestCount();
  }
  return pending;
}

std::map<std::string, std::size_t> DapManager::OldestPendingMsByAdapter(
    std::chrono::steady_clock::time_point now) const {
  std::map<std::string, std::size_t> oldest;
  for (const SessionEntry& entry : sessions_) {
    if (const auto sent_at = entry.session->Client().OldestPendingRequestSentAt(); sent_at.has_value()) {
      const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(std::max(now, *sent_at) - *sent_at);
      std::size_t& shown = oldest[entry.session->Config().type];
      shown = std::max(shown, static_cast<std::size_t>(age.count()));
    }
  }
  return oldest;
}

void DapManager::WakeForQueuedCallbacks() const {
  for (const SessionEntry& entry : sessions_) {
    entry.session->Client().WakeIfCallbacksQueued();
  }
}

DebugSession* DapManager::SessionById(int id) {
  for (SessionEntry& entry : sessions_) {
    if (entry.id == id) {
      return entry.session.get();
    }
  }
  return nullptr;
}

void DapManager::SetSessionAttention(int id, bool attention) {
  for (SessionEntry& entry : sessions_) {
    if (entry.id == id) {
      entry.attention = attention;
      return;
    }
  }
}

std::vector<DapSessionInfo> DapManager::Sessions() const {
  std::vector<DapSessionInfo> infos;
  infos.reserve(sessions_.size());
  for (const SessionEntry& entry : sessions_) {
    DapSessionInfo info;
    info.id = entry.id;
    const LaunchConfig& config = entry.session->Config();
    info.name = !config.name.empty() ? config.name : config.type;
    info.state = entry.session->CurrentState();
    info.attention = entry.attention;
    infos.push_back(std::move(info));
  }
  return infos;
}

std::string DapManager::SessionLabel(int id) const {
  for (const SessionEntry& entry : sessions_) {
    if (entry.id == id) {
      const LaunchConfig& config = entry.session->Config();
      return !config.name.empty() ? config.name : config.type;
    }
  }
  return {};
}

void DapManager::StopActiveSession() {
  pending_replacement_.reset();
  if (DebugSession* session = ActiveSession(); session != nullptr) {
    session->RequestStop();
  }
}

std::unique_ptr<DebugSession> DapManager::Retired(SessionEntry entry) {
  entry.session->RequestStop();
  entry.session->Client().BeginShutdown();
  return std::move(entry.session);
}

void DapManager::RetireActiveEntry() {
  const std::size_t index = ActiveIndex();
  if (index >= sessions_.size()) {
    return;
  }
  SessionEntry entry = std::move(sessions_[index]);
  sessions_.erase(sessions_.begin() + static_cast<std::ptrdiff_t>(index));
  active_session_id_ = sessions_.empty() ? 0 : sessions_.back().id;
  retiring_.push_back(Retired(std::move(entry)));
}

std::vector<std::unique_ptr<DebugSession>> DapManager::RetireAll() {
  pending_replacement_.reset();
  active_session_id_ = 0;
  for (SessionEntry& entry : std::exchange(sessions_, {})) {
    entry.session->SetCallbacks({});
    retiring_.push_back(Retired(std::move(entry)));
  }
  return std::exchange(retiring_, {});
}


bool DapManager::ReapExitedSessions() {
  std::erase_if(retiring_, [](const std::unique_ptr<DebugSession>& retired) {
    return retired->Client().IsShutdownComplete();
  });
  bool changed = false;
  for (SessionEntry& entry : sessions_) {
    DebugSession& session = *entry.session;
    if (!session.Client().IsGoneAndHeard()) {
      continue;
    }
    session.DrainCallbacks();
    const DebugSession::State state = session.CurrentState();
    const bool terminal =
        state == DebugSession::State::Terminated || state == DebugSession::State::Failed;
    if (state == DebugSession::State::Inactive || terminal) {
      continue;
    }
    session.NotifyProcessExited();
    changed = true;
  }
  return changed;
}

std::vector<PrunedSession> DapManager::PruneTerminated() {
  std::vector<PrunedSession> removed;
  for (auto it = sessions_.begin(); it != sessions_.end();) {
    DebugSession& session = *it->session;
    const DebugSession::State state = session.CurrentState();
    const bool terminal =
        state == DebugSession::State::Terminated || state == DebugSession::State::Failed;
    const bool gone = terminal && session.Client().IsGoneAndHeard();
    if (gone) {
      session.Client().BeginShutdown();
    }
    if (gone && session.Client().IsShutdownComplete()) {
      const bool was_active = it->id == active_session_id_;
      const std::string& name = session.Config().name;
      removed.push_back(PrunedSession{
          .id = it->id,
          .failed = state == DebugSession::State::Failed,
          .console_label = !name.empty() ? name : session.Config().type,
          .error = session.LastError(),
      });
      it = sessions_.erase(it);
      if (was_active) {
        active_session_id_ = sessions_.empty() ? 0 : sessions_.back().id;
      }
    } else {
      ++it;
    }
  }
  return removed;
}

void DapManager::DrainCallbacks() {
  for (SessionEntry& entry : sessions_) {
    entry.session->DrainCallbacks();
  }
}

void DapManager::BeginShutdownAll() {
  pending_replacement_.reset();
  for (SessionEntry& entry : sessions_) {
    entry.session->RequestStop();
  }
}

void DapManager::ShutdownAll() {
  BeginShutdownAll();
  sessions_.clear();
  retiring_.clear();
  active_session_id_ = 0;
}

}
