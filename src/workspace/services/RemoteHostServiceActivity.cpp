#include "workspace/services/RemoteHostService.h"

#include <algorithm>

#include "project/remote/RemoteProject.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/ServerStatusText.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/services/RemoteHostActivityRows.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {
namespace {

namespace remote = project::remote;

const remote::ServerTerminal* FindTerminal(const remote::ServerStatus& status, std::uint64_t handle) {
  if (!status.terminals.has_value()) {
    return nullptr;
  }
  const auto it = std::find_if(status.terminals->rows.begin(), status.terminals->rows.end(),
                               [&](const remote::ServerTerminal& t) { return t.handle == handle; });
  return it != status.terminals->rows.end() ? &*it : nullptr;
}

const remote::ServerProcess* FindProcess(const remote::ServerStatus& status, std::uint64_t handle) {
  if (!status.processes.has_value()) {
    return nullptr;
  }
  const auto it = std::find_if(status.processes->begin(), status.processes->end(),
                               [&](const remote::ServerProcess& p) { return p.handle == handle; });
  return it != status.processes->end() ? &*it : nullptr;
}

std::optional<ServerEnds> EndsOf(const remote::ServerStatus& status) {
  if (!status.terminals.has_value() || !status.processes.has_value()) {
    return std::nullopt;
  }
  const auto running = [](const auto& entries) {
    return static_cast<std::size_t>(
        std::count_if(entries.begin(), entries.end(), [](const auto& entry) { return !entry.exited; }));
  };
  return ServerEnds{.terminals = running(status.terminals->rows), .processes = running(*status.processes)};
}

}

std::shared_ptr<remote::RemoteServerClient> RemoteHostService::ConnectedClient(std::string_view host) const {
  const remote::RemoteHostSession* session = SessionFor(host);
  if (session == nullptr || session->status().state != remote::RemoteHostSession::State::Ready) {
    return nullptr;
  }
  std::shared_ptr<remote::RemoteServerClient> client = session->connection()->client();
  return client != nullptr && client->connected() ? client : nullptr;
}

std::optional<ServerStopRequest> RemoteHostService::ServerStop(std::string_view host, bool restart) const {
  const remote::RemoteHostSession* session = SessionFor(host);
  if (session == nullptr) {
    return std::nullopt;
  }
  return ServerStopRequest{.host = std::string(host),
                           .restart = restart,
                           .waiting_release = session->update_installed()
                                                  ? session->config().release
                                                  : std::string()};
}

std::optional<ServerEnds> RemoteHostService::LiveServerEnds(std::string_view host) const {
  const std::shared_ptr<remote::RemoteServerClient> client = ConnectedClient(host);
  const auto subscription = host_view_.subscriptions.find(host);
  const auto status = last_status_.find(host);
  if (client == nullptr || subscription == host_view_.subscriptions.end() ||
      subscription->second.client.lock() != client || status == last_status_.end() ||
      status->second.daemon_epoch != client->hello().daemon_epoch) {
    return std::nullopt;
  }
  return EndsOf(status->second);
}

std::optional<ServerEnds> RemoteHostService::ServerStopEnds(std::string_view host) const {
  if (std::optional<ServerEnds> live = LiveServerEnds(host); live.has_value()) {
    return live;
  }
  const auto answer = stop_answers_.find(host);
  const std::shared_ptr<remote::RemoteServerClient> client = ConnectedClient(host);
  return answer != stop_answers_.end() && client != nullptr && answer->second.client.lock() == client
             ? answer->second.ends
             : std::nullopt;
}

void RemoteHostService::AskServerStatus(std::string_view host) {
  if (const auto stale = stop_answers_.find(host); stale != stop_answers_.end()) {
    stop_answers_.erase(stale);
  }
  std::shared_ptr<remote::RemoteServerClient> client = ConnectedClient(host);
  if (client == nullptr) {
    return;
  }
  work_.Post([this, client = std::move(client), host = std::string(host)]() {
    std::string error;
    const std::optional<remote::ServerStatus> status = client->Status(&error);
    if (!status.has_value()) {
      return;
    }
    mailbox_.Post([this, client, host, ends = EndsOf(*status)]() {
      stop_answers_[host] = StopAnswer{.client = client, .ends = ends};
      util::InvokeIfSet(operations_.host_activity_updated);
    });
  });
}

bool RemoteHostService::ShowHost(std::string_view host) {
  if (SessionFor(host) == nullptr) {
    return false;
  }
  if (host_view_.collapsed.erase(HostGroupRowId(host)) + host_view_.collapsed.erase(std::string(kSoleHostGroupRowId)) > 0) {
    BuildHostRows();
  }
  UpdateActivitySubscription();
  return true;
}

void RemoteHostService::SetHostViewVisible(bool visible, const std::filesystem::path& active_root) {
  (void)active_root;
  if (visible == host_view_.visible) {
    return;
  }
  host_view_.visible = visible;
  if (visible) {
    BuildHostRows();
  }
  UpdateActivitySubscription();
}

void RemoteHostService::SetDockHost(std::string host) {
  if (host == host_view_.dock_host) {
    return;
  }
  host_view_.dock_host = std::move(host);
  UpdateActivitySubscription();
}

std::vector<plugin::PluginHost::SidebarItem> RemoteHostService::DockHostRows() const {
  const std::string& host = host_view_.dock_host;
  if (host.empty()) {
    return {};
  }
  std::string_view state;
  for (const auto& [tree, entry] : projects_) {
    (void)tree;
    if (!entry.closed && entry.host == host) {
      state = remote::RemoteHostSession::StateName(entry.status.state);
      break;
    }
  }
  const auto it = last_status_.find(host);
  return BuildDockHostRows(host, state, it != last_status_.end() ? &it->second : nullptr);
}

std::vector<std::string> RemoteHostService::CollapsedHostGroups() const {
  return {host_view_.collapsed.begin(), host_view_.collapsed.end()};
}

void RemoteHostService::RestoreCollapsedHostGroups(const std::vector<std::string>& ids) {
  host_view_.collapsed.clear();
  for (const std::string& id : ids) {
    if (const std::optional<HostRowId> row = ParseHostRowId(id);
        row.has_value() && (row->kind == HostRowId::Kind::Group || row->kind == HostRowId::Kind::Host)) {
      host_view_.collapsed.insert(id);
    }
  }
  BuildHostRows();
}

void RemoteHostService::UpdateActivitySubscription() {
  std::map<std::string, std::shared_ptr<remote::RemoteServerClient>, std::less<>> wanted;
  if (host_view_.visible) {
    for (std::string& host : OpenHosts()) {
      if (std::shared_ptr<remote::RemoteServerClient> client = ConnectedClient(host); client != nullptr) {
        wanted.emplace(std::move(host), std::move(client));
      }
    }
  }
  if (!host_view_.dock_host.empty() && !wanted.contains(host_view_.dock_host)) {
    if (std::shared_ptr<remote::RemoteServerClient> client = ConnectedClient(host_view_.dock_host); client != nullptr) {
      wanted.emplace(host_view_.dock_host, std::move(client));
    }
  }
  for (auto it = host_view_.subscriptions.begin(); it != host_view_.subscriptions.end();) {
    std::shared_ptr<remote::RemoteServerClient> current = it->second.client.lock();
    const auto keep = wanted.find(it->first);
    if (keep != wanted.end() && keep->second == current) {
      wanted.erase(keep);
      ++it;
      continue;
    }
    if (current != nullptr) {
      work_.Post([current]() { current->UnsubscribeActivity(); });
    }
    it = host_view_.subscriptions.erase(it);
  }
  for (auto& [host, client] : wanted) {
    const std::uint64_t generation = ++host_view_.next_generation;
    host_view_.subscriptions[host] = HostView::Subscription{.client = client, .generation = generation};
    work_.Post([this, client = std::move(client), host, generation]() {
      std::string error;
      std::optional<remote::ServerStatus> status = client->SubscribeActivity(
          [this, host, generation](const remote::ServerStatus& pushed) {
            mailbox_.PostLatest("remote-activity:" + host,
                                [this, host, generation, pushed]() { OnHostActivity(host, generation, pushed); });
          },
          &error);
      if (!status.has_value() && client->connected()) {
        status = client->Status(&error);
      }
      mailbox_.PostLatest("remote-activity:" + host,
                          [this, host, generation, status = std::move(status)]() mutable {
                            OnHostActivity(host, generation, std::move(status));
                          });
    });
  }
}

void RemoteHostService::OnHostActivity(const std::string& host, std::uint64_t generation,
                                       std::optional<remote::ServerStatus> status) {
  const auto it = host_view_.subscriptions.find(host);
  if (it == host_view_.subscriptions.end() || it->second.generation != generation || !status.has_value()) {
    return;
  }
  last_status_[host] = std::move(*status);
  BuildHostRows();
}

void RemoteHostService::BuildHostRows() {
  host_view_.rows.clear();
  const std::vector<std::string> hosts = OpenHosts();
  for (const std::string& host : hosts) {
    HostActivityInput input{.host = host, .collapsed = &host_view_.collapsed, .beside_other_hosts = hosts.size() > 1};
    for (const auto& [tree, entry] : projects_) {
      (void)tree;
      if (entry.closed || entry.host != host) {
        continue;
      }
      input.own_roots.push_back(entry.host_root);
      if (input.connection_state.empty()) {
        input.connection_state = std::string(remote::RemoteHostSession::StateName(entry.status.state));
        if (const auto client = entry.project->session().connection()->client(); client != nullptr) {
          input.server_release = client->hello().release;
        }
        if (entry.project->session().update_installed()) {
          input.waiting_release = entry.project->session().config().release;
        }
      }
    }
    if (const auto it = last_status_.find(host); it != last_status_.end()) {
      input.status = &it->second;
    }
    std::vector<plugin::PluginHost::SidebarItem> rows = BuildHostActivityRows(input);
    host_view_.rows.insert(host_view_.rows.end(), std::make_move_iterator(rows.begin()),
                           std::make_move_iterator(rows.end()));
  }
  util::InvokeIfSet(operations_.host_activity_updated);
}

std::vector<plugin::PluginHost::SidebarItem> RemoteHostService::HostRows() const {
  return host_view_.rows;
}

bool RemoteHostService::ToggleHostGroup(std::string_view id) {
  const std::optional<HostRowId> row = ParseHostRowId(id);
  if (!row.has_value() || (row->kind != HostRowId::Kind::Group && row->kind != HostRowId::Kind::Host)) {
    return false;
  }
  if (const auto it = host_view_.collapsed.find(id); it != host_view_.collapsed.end()) {
    host_view_.collapsed.erase(it);
  } else {
    host_view_.collapsed.emplace(id);
  }
  BuildHostRows();
  return true;
}

std::pair<std::string, std::string_view> RemoteHostService::HostOfRow(std::string_view id) const {
  const std::optional<HostRowId> row = ParseHostRowId(id);
  if (!row.has_value()) {
    return {};
  }
  std::string host(row->host);
  if (!id.starts_with('@')) {
    host = SoleHost();
  } else {
    const std::size_t space = id.find(' ');
    id = space == std::string_view::npos ? std::string_view() : id.substr(space + 1);
  }
  return {std::move(host), id};
}

std::filesystem::path RemoteHostService::HostTerminalProject(std::string_view host, std::uint64_t handle,
                                                             const std::filesystem::path& active_root) const {
  const auto status = last_status_.find(host);
  const remote::ServerTerminal* terminal =
      status != last_status_.end() ? FindTerminal(status->second, handle) : nullptr;
  for (const auto& [tree, entry] : projects_) {
    if (terminal != nullptr && !entry.closed && entry.host == host && entry.host_root == terminal->root) {
      return tree;
    }
  }
  const auto active = projects_.find(active_root);
  return active != projects_.end() && !active->second.closed && active->second.host == host ? active_root
                                                                                             : std::filesystem::path();
}

std::optional<RemoteHostService::RowCommand> RemoteHostService::HostRowOpenCommand(std::string_view id) const {
  const auto [view_host, local] = HostOfRow(id);
  const std::optional<HostRowId> row = ParseHostRowId(local);
  if (!row.has_value() || view_host.empty()) {
    return std::nullopt;
  }
  const std::string host = QuoteCommandArg(view_host);
  switch (row->kind) {
    case HostRowId::Kind::Terminal:
      return RowCommand{.command_line = "remote-attach-terminals " + host + " " + std::to_string(row->handle)};
    case HostRowId::Kind::Server: {
      const remote::RemoteHostSession* session = SessionFor(view_host);
      const bool waiting = session != nullptr && session->update_installed();
      return RowCommand{.command_line = (waiting ? "remote-restart-server " : "remote-stop-server ") + host};
    }
    case HostRowId::Kind::Group:
    case HostRowId::Kind::Host:
    case HostRowId::Kind::Workspace:
    case HostRowId::Kind::Process:
      return std::nullopt;
  }
  return std::nullopt;
}

std::optional<RemoteHostService::RowCommand> RemoteHostService::HostRowEndCommand(std::string_view id) const {
  const auto [view_host, local] = HostOfRow(id);
  const std::optional<HostRowId> row = ParseHostRowId(local);
  const auto status = last_status_.find(view_host);
  if (!row.has_value() || view_host.empty() || status == last_status_.end()) {
    return std::nullopt;
  }
  const std::string host = QuoteCommandArg(view_host);
  if (row->kind == HostRowId::Kind::Terminal) {
    const remote::ServerTerminal* terminal = FindTerminal(status->second, row->handle);
    if (terminal == nullptr) {
      return std::nullopt;
    }
    const std::shared_ptr<remote::RemoteServerClient> client = ConnectedClient(view_host);
    const bool here = client != nullptr && operations_.host_terminal_tab &&
                      operations_.host_terminal_tab(
                          terminal::HostIdentity{.epoch = client->hello().daemon_epoch, .handle = terminal->handle},
                          false);
    if (!terminal->exited && terminal->clients > (here ? 1u : 0u)) {
      return RowCommand{.refusal = "Terminal #" + std::to_string(terminal->handle) + " on " + view_host +
                                   " is open in another window; close it there"};
    }
    RowCommand command{.command_line = "remote-close-terminals " + host + " " + std::to_string(terminal->handle)};
    if (!terminal->exited) {
      const std::string place = remote::TerminalPlace(terminal->cwd, terminal->root);
      command.confirm = "End terminal #" + std::to_string(terminal->handle) +
                        (place.empty() ? std::string() : " (" + place + ")") + " on " + view_host +
                        "? Its shell and everything it runs end.";
    }
    return command;
  }
  if (row->kind == HostRowId::Kind::Process) {
    const remote::ServerProcess* process = FindProcess(status->second, row->handle);
    if (process == nullptr) {
      return std::nullopt;
    }
    RowCommand command{.command_line = "remote-end-process " + host + " " + std::to_string(process->handle)};
    if (!process->exited) {
      command.confirm = "End " + remote::ProcessDisplayName(process->argv) +
                        (process->pid.has_value() ? " (pid " + std::to_string(*process->pid) + ")" : std::string()) +
                        " on " + view_host + "?";
    }
    return command;
  }
  return std::nullopt;
}

bool RemoteHostService::EndHostProcess(std::string_view host, std::uint64_t handle) {
  const remote::RemoteHostSession* session = SessionFor(host);
  const std::shared_ptr<remote::RemoteServerClient> client =
      session != nullptr ? session->connection()->client() : nullptr;
  if (client == nullptr) {
    return false;
  }
  util::JsonObject params;
  params["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
  client->peer().Notify(remote::method::kProcEnd, util::JsonValue(std::move(params)));
  return true;
}

}
