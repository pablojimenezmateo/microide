#include "server/RemoteServer.h"

#include <algorithm>
#include <csignal>
#include <map>
#include <span>
#include <cerrno>
#include <utility>

#include "platform/ListenerGate.h"
#include "platform/HostPlatform.h"
#include "project/GitMetadataSource.h"
#include "project/NotesLibrary.h"
#include "project/remote/RemoteServerPaths.h"
#include "server/ListeningPorts.h"
#include "server/ProcessActivity.h"
#include "util/HeapUsage.h"
#include "util/ContentHash.h"
#include "platform/HostIntegration.h"
#include "util/Log.h"
#include "util/TextFileIO.h"

#include <poll.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace microide::server {

namespace {

remote::ActivityFigures Reported(const ProcessActivity::Figures* figures) {
  if (figures == nullptr || figures->rss_bytes < 0) {
    return {};
  }
  return remote::ActivityFigures{.rss_bytes = figures->rss_bytes, .cpu_permille = figures->cpu_permille};
}

std::vector<remote::ServerTerminal> TerminalRows(const std::vector<TerminalTable::Listing>& terminals,
                                                 std::span<const ProcessActivity::Figures> figures) {
  std::vector<remote::ServerTerminal> rows;
  rows.reserve(terminals.size());
  for (std::size_t i = 0; i < terminals.size(); ++i) {
    const TerminalTable::Listing& terminal = terminals[i];
    rows.push_back(remote::ServerTerminal{
        .handle = terminal.handle,
        .root = terminal.root,
        .cwd = terminal.cwd,
        .command = terminal.exited ? std::string() : ProcessActivity::ForegroundCommand(terminal.pid),
        .clients = terminal.clients,
        .exited = terminal.exited,
        .pid = terminal.pid > 0 ? std::optional(terminal.pid) : std::nullopt,
        .scrollback_lines = terminal.scrollback_lines,
        .figures = Reported(i < figures.size() ? &figures[i] : nullptr)});
  }
  return rows;
}

std::vector<std::string> OfferedCapabilities(remote::LinkScope scope) {
  if (scope == remote::LinkScope::Background) {
    return {"tree", "watch"};
  }
  return {"proc", std::string(remote::kTerminalCapability), "tree", "watch",
          std::string(remote::method::kUploadCapability), std::string(remote::method::kStateCapability)};
}

std::optional<remote::NamedRoot> ResolveNamedRoot(std::string_view name, const std::filesystem::path& notes,
                                                  std::string* error) {
  if (name != remote::kNotesRootName) {
    *error = "this host serves no root named " + std::string(name);
    return std::nullopt;
  }
  if (notes.empty()) {
    *error = "this host has no data directory for notes";
    return std::nullopt;
  }
  std::error_code ec;
  std::filesystem::create_directories(notes, ec);
  const std::filesystem::path canonical = std::filesystem::canonical(notes, ec);
  if (ec) {
    *error = "cannot open the notes folder " + notes.string() + ": " + ec.message();
    return std::nullopt;
  }
  return remote::NamedRoot{.name = std::string(name),
                           .path = canonical.string(),
                           .machine_id = platform::MachineId()};
}

}

RemoteServer::RemoteServer(Config config)
    : config_(std::move(config)), notes_root_(project::notes::NotesRoot()), epoch_(remote::MakeDaemonEpoch()) {
  wake_.Open();
  processes_ = std::make_unique<ProcessTable>(ProcessTable::Sink{
      .content =
          [this](std::uint64_t connection, remote::FrameType type, std::uint64_t handle,
                 std::string_view bytes) {
            WithPeer(connection, [&](remote::RemotePeer& peer) {
              peer.SendContent(type, handle, bytes, remote::Lane::Interactive);
            });
          },
      .notify =
          [this](std::uint64_t connection, std::string_view method, std::uint64_t handle,
                 const util::JsonValue& params) {
            WithPeer(connection, [&](remote::RemotePeer& peer) {
              peer.Notify(method, params, remote::Lane::Interactive, handle);
            });
          },
      .git_exited =
          [this](const std::string& cwd) {
            const std::uint64_t generation = ++git_generation_;
            std::vector<std::shared_ptr<ServedTree>> trees;
            {
              std::lock_guard lock(mutex_);
              for (auto& [root, workspace] : workspaces_) {
                if (workspace.tree &&
                    (cwd == root || (cwd.size() > root.size() && cwd.starts_with(root) &&
                                     (root.back() == '/' || cwd[root.size()] == '/')))) {
                  trees.push_back(workspace.tree);
                }
              }
            }
            for (const std::shared_ptr<ServedTree>& tree : trees) {
              ScheduleGitStatus(*tree);
            }
            return generation;
          },
  }, ProcessTable::Limits{.keep_grace = config_.keep_grace});
  terminals_ = std::make_unique<TerminalTable>(TerminalTable::Sink{
      .frame =
          [this](std::uint64_t connection, std::uint64_t handle, std::string_view frame) {
            WithPeer(connection, [&](remote::RemotePeer& peer) {
              peer.SendContent(remote::FrameType::TermFrame, handle, frame,
                               remote::Lane::Interactive);
            });
          },
  });
  InstallTerminalForwarders();
}

void RemoteServer::InstallTerminalForwarders() {
  if (config_.socket_path.empty()) {
    return;
  }
  const std::filesystem::path dir = config_.socket_path.parent_path();
  std::error_code error;
  const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", error);
  if (error || self.empty()) {
    return;
  }
  std::vector<std::string> environment{"MICROIDE_SERVER_SOCKET_DIR=" + dir.string()};
  for (const auto& [variable, helper] : {std::pair{"BROWSER", remote::BrowserHelperPath(dir)},
                                         std::pair{"EDITOR", remote::EditorHelperPath(dir)}}) {
    std::filesystem::remove(helper, error);
    std::filesystem::create_symlink(self, helper, error);
    if (error) {
      util::Log("microide-server: cannot link " + helper.string() + ": " + error.message());
      continue;
    }
    environment.push_back(std::string(variable) + "=" + helper.string());
  }
  terminals_->SetShellEnvironment(std::move(environment));
}

bool RemoteServer::HandEditToTheClient(PendingEdit asked) {
  std::lock_guard lock(edits_mutex_);
  asked.edit.token = next_edit_token_++;
  asked.client = terminals_->RequestEdit(asked.handle, asked.edit);
  if (asked.client == 0) {
    return false;
  }
  const std::uint64_t token = asked.edit.token;
  pending_edits_[token] = std::move(asked);
  return true;
}

void RemoteServer::HandEditsToANewClient(const std::uint64_t handle, const std::uint64_t connection) {
  std::lock_guard lock(edits_mutex_);
  for (auto& [token, waiting] : pending_edits_) {
    if (waiting.handle == handle && waiting.client == 0) {
      waiting.client = terminals_->RequestEdit(handle, waiting.edit, connection);
    }
  }
}

void RemoteServer::AbandonEdits(std::uint64_t client, std::uint64_t handle) {
  std::vector<PendingEdit> abandoned;
  {
    std::lock_guard lock(edits_mutex_);
    std::erase_if(pending_edits_, [&](const auto& edit) {
      if (edit.second.client != client || edit.second.handle != handle) {
        return false;
      }
      abandoned.push_back(edit.second);
      return true;
    });
  }
  for (const PendingEdit& edit : abandoned) {
    WithPeer(edit.connection, [&](remote::RemotePeer& helper) {
      helper.ReplyError(edit.request, remote::kErrorCancelled, "the editor that had it open left the terminal");
    });
  }
}

void RemoteServer::WithPeer(std::uint64_t connection_id,
                            const std::function<void(remote::RemotePeer&)>& use) {
  std::lock_guard lock(mutex_);
  if (const std::shared_ptr<Connection> connection = OpenConnectionLocked(connection_id)) {
    use(connection->peer);
  }
}

std::shared_ptr<RemoteServer::Connection> RemoteServer::OpenConnectionLocked(std::uint64_t connection_id) const {
  const auto found = std::ranges::find_if(connections_, [&](const auto& connection) {
    return connection->id == connection_id && !connection->closed;
  });
  return found == connections_.end() ? nullptr : *found;
}

RemoteServer::~RemoteServer() {
  std::vector<std::shared_ptr<Connection>> connections;
  {
    std::lock_guard lock(mutex_);
    connections.swap(connections_);
  }
  for (auto& connection : connections) {
    (void)connection->peer.FlushForTeardown();
    connection->Stop();
  }
  std::unique_ptr<PeriodicSampler> samplers[2];
  {
    std::lock_guard lock(activity_mutex_);
    samplers[0] = std::move(activity_sampler_);
  }
  {
    std::lock_guard lock(ports_mutex_);
    samplers[1] = std::move(port_sampler_);
  }
  samplers[0].reset();
  samplers[1].reset();
  terminals_.reset();
  processes_.reset();
}

void RemoteServer::RequestShutdown() {
  shutdown_.store(true, std::memory_order_release);
  wake_.Wake();
}

RemoteServer::Connection& RemoteServer::Accept(int read_fd, int write_fd) {
  auto connection = std::make_shared<Connection>();
  Connection& ref = *connection;
  {
    std::lock_guard lock(mutex_);
    ref.id = next_connection_id_++;
    connections_.push_back(std::move(connection));
  }
  InstallHandlers(ref);
  InstallProcessHandlers(ref);
  InstallTerminalHandlers(ref);
  InstallTreeHandlers(ref);
  InstallFileHandlers(ref);
  InstallWatchHandlers(ref);
  InstallGitHandlers(ref);
  InstallSearchHandlers(ref);
  InstallPortHandlers(ref);
  InstallActivityHandlers(ref);
  ref.peer.OnDispatch([this, &ref](std::string_view method) {
    served_any_.store(true, std::memory_order_relaxed);
    if (method != remote::method::kServerHello && method != remote::method::kLinkScope &&
        method != remote::method::kServerStatus &&
        method != remote::method::kTermList && method != remote::method::kTermFolders &&
        method != remote::method::kServerLog && method != remote::method::kTermOpenUrl &&
        method != remote::method::kTermEdit) {
      ref.active.store(true, std::memory_order_relaxed);
    }
  });
  remote::RemotePeer::Options options;
  if (!ref.peer.Start(read_fd, write_fd, options)) {
    ref.closed = true;
  }
  return ref;
}

void RemoteServer::HandleHello(Connection& connection, std::uint64_t id, const util::JsonValue& params) {
  if (const auto refusal = remote::PreProfileRefusal(params, config_.release)) {
    connection.peer.ReplyError(id, remote::kErrorIncompatible, *refusal);
    return;
  }
  std::string error;
  const auto hello = remote::HelloRequestFromJson(params, &error);
  if (!hello.has_value()) {
    connection.peer.ReplyError(id, remote::kErrorInvalidParams, error);
    return;
  }
  const std::int64_t min_protocol = remote::MinClientProtocol(hello->profile);
  if (const auto incompatible = remote::CheckProtocolCompatibility(
          remote::ProtocolSide{.protocol = hello->protocol,
                               .min_protocol = hello->min_protocol,
                               .release = hello->release},
          remote::ProtocolSide{.protocol = remote::kProtocolVersion,
                               .min_protocol = min_protocol,
                               .release = config_.release},
          hello->profile)) {
    if (hello->profile == remote::ClientProfile::Mobile) {
      connection.peer.Reply(id, remote::ToJson(remote::HelloReply{
                                    .min_protocol = min_protocol,
                                    .release = config_.release,
                                    .daemon_epoch = epoch_}));
      return;
    }
    connection.peer.ReplyError(id, remote::kErrorIncompatible, *incompatible);
    return;
  }
  const bool background = connection.scope == remote::LinkScope::Background;
  if (background && !hello->root.empty()) {
    connection.peer.ReplyError(id, remote::kErrorPathRefused, remote::kBackgroundScopeMessage);
    return;
  }
  std::optional<remote::NamedRoot> named;
  std::string root = hello->root;
  WorkspaceTree::Membership membership = WorkspaceTree::Membership::Project;
  if (!hello->named_root.empty()) {
    named = ResolveNamedRoot(hello->named_root, notes_root_, &error);
    if (!named.has_value()) {
      connection.peer.ReplyError(id, remote::kErrorInvalidParams, error);
      return;
    }
    root = named->path;
    membership = WorkspaceTree::Membership::NotesHub;
  }
  bool served_otherwise = false;
  {
    std::lock_guard lock(mutex_);
    const auto existing = workspaces_.find(root);
    served_otherwise = existing != workspaces_.end() && existing->second.tree &&
                       existing->second.tree->tree.membership() != membership;
    if (connection.root.empty() && !root.empty() && !served_otherwise) {
      connection.root = root;
      Workspace& workspace = workspaces_[root];
      ++workspace.clients;
      if (!workspace.tree) {
        WorkspaceTree::Options tree_options;
        tree_options.membership = membership;
        tree_options.max_files = static_cast<std::size_t>(
            remote::EffectiveMaxManifestFiles(hello->settings.max_manifest_files));
        if (!config_.socket_path.empty()) {
          tree_options.cache_path =
              config_.socket_path.parent_path() / "cache" /
              util::HashContent(root).Hex().substr(0, 32);
        }
        workspace.tree = std::make_shared<ServedTree>(root, std::move(tree_options));
      }
    }
  }
  if (served_otherwise) {
    connection.peer.ReplyError(id, remote::kErrorPathRefused,
                               root + " is open on this host as a project and as the notes folder");
    return;
  }
  const std::int64_t backfill = remote::EffectiveBackfillInflightBytes(
      hello->settings.backfill_inflight_bytes);
  connection.peer.SetFixedBulkWindow(static_cast<std::size_t>(backfill));
  if (hello->profile == remote::ClientProfile::Mobile && !background) {
    connection.peer.Admit(remote::kMobileProfileAdmission);
  }
  connection.peer.Reply(
      id, remote::ToJson(remote::HelloReply{
              .min_protocol = min_protocol,
              .release = config_.release,
              .daemon_epoch = epoch_,
              .capabilities = OfferedCapabilities(connection.scope),
              .session_survival = config_.session_survival,
              .settings = {.backfill_inflight_bytes = backfill,
                           .max_manifest_files = remote::EffectiveMaxManifestFiles(
                               hello->settings.max_manifest_files)},
              .ephemeral_ports = EphemeralPortRange(),
              .named_root = std::move(named),
          }));
}

void RemoteServer::InstallHandlers(Connection& connection) {
  remote::RemotePeer& peer = connection.peer;
  peer.OnRequest(remote::method::kLinkScope, [&connection](std::uint64_t id, const util::JsonValue& params) {
    if (params["scope"].AsString() != remote::kBackgroundScopeName) {
      connection.peer.ReplyError(id, remote::kErrorInvalidParams, "unknown link scope");
      return;
    }
    connection.scope = remote::LinkScope::Background;
    connection.peer.Admit(remote::kBackgroundScopeAdmission);
    connection.peer.Reply(id, util::JsonValue(true));
  });
  peer.OnRequest(remote::method::kServerHello,
                 [this, &connection](std::uint64_t id, const util::JsonValue& params) {
                   HandleHello(connection, id, params);
                 });
  peer.OnRequest(remote::method::kServerStatus, [this, &connection](std::uint64_t id, const util::JsonValue& params) {
    connection.peer.Reply(id, StatusJson(params["activity"].AsBool(false)));
  });
  peer.OnRequest(remote::method::kServerLog, [this, &connection](std::uint64_t id, const util::JsonValue&) {
    util::JsonObject result;
    std::string text;
    std::string path;
    if (!config_.socket_path.empty()) {
      const std::filesystem::path log = remote::ServerLogPath(config_.socket_path.parent_path());
      path = log.string();
      if (std::optional<std::string> bytes = util::ReadTextFile(log)) {
        constexpr std::size_t kMaxLogReplyBytes = 256 * 1024;
        text = bytes->size() > kMaxLogReplyBytes ? bytes->substr(bytes->size() - kMaxLogReplyBytes)
                                                 : std::move(*bytes);
      }
    }
    result["path"] = util::JsonValue(std::move(path));
    result["text"] = util::JsonValue(std::move(text));
    connection.peer.Reply(id, util::JsonValue(std::move(result)));
  });
  peer.OnRequest(remote::method::kServerShutdown,
                 [this, &connection](std::uint64_t id, const util::JsonValue&) {
                   connection.peer.Reply(id, util::JsonValue(true));
                   util::Log("shutdown requested by a client");
                   RequestShutdown();
                 });
  peer.OnClosed([this, &connection](std::string_view reason) {
    util::Log("connection " + std::to_string(connection.id) + " closed: " + std::string(reason));
    if (const std::shared_ptr<ServedTree> tree = TreeOf(connection)) {
      std::lock_guard publish(tree->publish_mutex);
      tree->subscribers.erase(connection.id);
      tree->git_subscribers.erase(connection.id);
    }
    std::shared_ptr<ServedTree> released;
    {
      std::lock_guard lock(mutex_);
      if (!connection.root.empty()) {
        auto workspace = workspaces_.find(connection.root);
        if (workspace != workspaces_.end() && --workspace->second.clients == 0) {
          released = std::move(workspace->second.tree);
          workspaces_.erase(workspace);
        }
      }
    }
    released.reset();
    DropPortSubscriber(connection.id);
    DropActivitySubscriber(connection.id);
    processes_->Detach(connection.id);
    terminals_->Detach(connection.id);
    {
      std::lock_guard lock(edits_mutex_);
      std::erase_if(pending_edits_, [&](const auto& edit) { return edit.second.connection == connection.id; });
      for (auto& [token, waiting] : pending_edits_) {
        if (waiting.client == connection.id) {
          waiting.client = terminals_->RequestEdit(waiting.handle, waiting.edit, connection.id);
        }
      }
    }
    connection.closed = true;
    wake_.Wake();
  });
}

void RemoteServer::InstallProcessHandlers(Connection& connection) {
  remote::RemotePeer& peer = connection.peer;
  peer.OnRequest("proc/spawn", [this, &connection](std::uint64_t id, const util::JsonValue& params) {
    std::string error;
    std::optional<ProcessTable::SpawnRequest> request = ProcessTable::ParseSpawn(params, &error);
    if (!request.has_value()) {
      connection.peer.ReplyError(id, remote::kErrorInvalidParams, error);
      return;
    }
    request->root = connection.root;
    const ProcessTable::SpawnResult spawned = processes_->Spawn(connection.id, std::move(*request));
    if (spawned.handle == 0) {
      connection.peer.ReplyError(id, remote::kErrorInvalidParams, spawned.error);
      return;
    }
    util::JsonObject result;
    result["handle"] = util::JsonValue(static_cast<std::int64_t>(spawned.handle));
    result["pid"] = util::JsonValue(static_cast<std::int64_t>(spawned.pid));
    connection.peer.Reply(id, util::JsonValue(std::move(result)));
  });
  peer.OnRequest("git/metadata", [&connection](std::uint64_t id, const util::JsonValue& params) {
    const util::JsonValue& root = params["root"];
    if (!root.IsString() || root.AsString().empty() || root.AsString().front() != '/') {
      connection.peer.ReplyError(id, remote::kErrorInvalidParams, "root must be an absolute path");
      return;
    }
    util::JsonObject result;
    AddGitMetadata(root.AsString(), result);
    connection.peer.Reply(id, util::JsonValue(std::move(result)));
  });
  peer.OnRequest("proc/attach", [this, &connection](std::uint64_t id, const util::JsonValue& params) {
    const std::int64_t handle = params["handle"].AsInt(0);
    const std::int64_t out = params["stdout"].AsInt(-1);
    const std::int64_t err = params["stderr"].AsInt(-1);
    std::string error;
    const std::optional<std::uint64_t> stdin_taken =
        handle > 0 && out >= 0 && err >= 0
            ? processes_->Attach(connection.id, static_cast<std::uint64_t>(handle), static_cast<std::uint64_t>(out),
                                 static_cast<std::uint64_t>(err), &error)
            : std::nullopt;
    if (!stdin_taken.has_value()) {
      connection.peer.ReplyError(id, remote::kErrorInvalidParams,
                                 error.empty() ? "bad proc/attach" : error);
      return;
    }
    connection.peer.Reply(id, remote::StdinTakenJson(*stdin_taken));
  });
  const auto handle_of = [](const util::JsonValue& params) -> std::uint64_t {
    const std::int64_t handle = params["handle"].AsInt(0);
    return handle > 0 ? static_cast<std::uint64_t>(handle) : 0;
  };
  peer.OnNotification("proc/stdin_close", [this, &connection, handle_of](std::uint64_t, const util::JsonValue& params) {
    processes_->CloseStdin(connection.id, handle_of(params));
  });
  peer.OnNotification("proc/signal", [this, handle_of](std::uint64_t, const util::JsonValue& params) {
    static const std::map<std::string, int, std::less<>> kSignals = {
        {"TERM", SIGTERM}, {"KILL", SIGKILL}, {"INT", SIGINT},   {"HUP", SIGHUP},
        {"QUIT", SIGQUIT}, {"USR1", SIGUSR1}, {"USR2", SIGUSR2}, {"WINCH", SIGWINCH},
    };
    const auto signal = kSignals.find(params["signal"].AsString());
    if (signal != kSignals.end()) {
      processes_->Signal(handle_of(params), signal->second);
    }
  });
  peer.OnNotification("proc/ack", [this, handle_of](std::uint64_t, const util::JsonValue& params) {
    const std::int64_t out = params["stdout"].AsInt(0);
    const std::int64_t err = params["stderr"].AsInt(0);
    processes_->Ack(handle_of(params), static_cast<std::uint64_t>(std::max<std::int64_t>(out, 0)),
                    static_cast<std::uint64_t>(std::max<std::int64_t>(err, 0)));
  });
  peer.OnNotification("proc/release", [this, handle_of](std::uint64_t, const util::JsonValue& params) {
    processes_->Release(handle_of(params));
  });
  peer.OnNotification(remote::method::kProcEnd, [this, handle_of](std::uint64_t, const util::JsonValue& params) {
    processes_->End(handle_of(params));
  });
  peer.OnContent([this, &connection](remote::FrameType type, std::uint64_t handle, std::string bytes) {
    if (type == remote::FrameType::ProcStdin) {
      processes_->WriteStdin(connection.id, handle, bytes);
      if (const std::optional<std::uint64_t> taken = processes_->StdinToConfirm(connection.id, handle);
          taken.has_value()) {
        connection.peer.Notify(remote::method::kProcStdinTaken, remote::StdinTakenJson(*taken), remote::Lane::Interactive,
                               handle);
      }
    } else if (type == remote::FrameType::WriteData) {
      if (connection.upload_bytes + bytes.size() > kMaxUploadBytes) {
        connection.peer.Fail("too much unclaimed file/write content");
        return;
      }
      connection.upload_bytes += bytes.size();
      connection.uploads[handle].append(bytes);
    } else if (type == remote::FrameType::TermInput) {
      std::vector<terminal::TerminalInputEvent> events;
      if (!terminal::DecodeTerminalInputEvents(bytes, events)) {
        connection.peer.Fail("malformed term input");
        return;
      }
      terminals_->Input(connection.id, handle, events);
    }
  });
}

void RemoteServer::InstallTerminalHandlers(Connection& connection) {
  remote::RemotePeer& peer = connection.peer;
  peer.OnRequest(remote::method::kTermList, [this, &connection](std::uint64_t id, const util::JsonValue&) {
    util::JsonObject reply;
    reply["terminals"] = remote::ToJson(TerminalRows(terminals_->List(), {}));
    connection.peer.Reply(id, util::JsonValue(std::move(reply)));
  });
  peer.OnRequest(remote::method::kTermFolders, [this, &connection](std::uint64_t id, const util::JsonValue&) {
    std::vector<std::string> roots;
    for (WorkspaceRow& row : WorkspaceRows()) {
      if (!row.root.empty() && row.root.front() == '/') {
        roots.push_back(std::move(row.root));
      }
    }
    connection.peer.Reply(id, remote::FoldersToJson(roots));
  });
  peer.OnRequest(remote::method::kTermOpen,
                 [this, &connection](std::uint64_t id, const util::JsonValue& params) {
                   std::string error;
                   std::optional<TerminalTable::OpenRequest> request =
                       TerminalTable::ParseOpen(params, &error);
                   if (!request.has_value()) {
                     connection.peer.ReplyError(id, remote::kErrorInvalidParams, error);
                     return;
                   }
                   const TerminalTable::OpenResult opened =
                       terminals_->Open(connection.id, std::move(*request));
                   if (opened.handle == 0) {
                     connection.peer.ReplyError(id, remote::kErrorInvalidParams, opened.error);
                     return;
                   }
                   util::JsonObject result;
                   result["handle"] = util::JsonValue(static_cast<std::int64_t>(opened.handle));
                   result["credit_bytes"] =
                       util::JsonValue(static_cast<std::int64_t>(opened.credit_bytes));
                   connection.peer.Reply(id, util::JsonValue(std::move(result)));
                 });
  peer.OnRequest(remote::method::kTermOpenUrl,
                 [this, &connection](std::uint64_t id, const util::JsonValue& params) {
                   const std::int64_t handle = params["handle"].AsInt(0);
                   const std::string url = params["url"].IsString() ? params["url"].AsString() : std::string();
                   if (handle <= 0 || !platform::IsOpenableExternalUrl(url)) {
                     connection.peer.ReplyError(id, remote::kErrorInvalidParams,
                                                "not a terminal and an http(s) URL");
                     return;
                   }
                   util::JsonObject result;
                   result["delivered"] = util::JsonValue(
                       terminals_->RequestOpenUrl(static_cast<std::uint64_t>(handle), url));
                   connection.peer.Reply(id, util::JsonValue(std::move(result)));
                 });
  peer.OnRequest(remote::method::kTermEdit,
                 [this, &connection](std::uint64_t id, const util::JsonValue& params) {
                   const std::int64_t handle = params["handle"].AsInt(0);
                   const std::int64_t line = params["line"].AsInt(0);
                   terminal::TerminalHostEdit edit;
                   edit.path = params["path"].IsString() ? params["path"].AsString() : std::string();
                   edit.text = params["text"].IsString() ? params["text"].AsString() : std::string();
                   edit.line = static_cast<std::uint32_t>(std::clamp<std::int64_t>(line, 0, 0x7fffffff));
                   if (handle <= 0 || edit.path.empty() || edit.path.front() != '/' ||
                       edit.path.size() > terminal::kMaxHostEditPathBytes ||
                       edit.text.size() > terminal::kMaxHostEditBytes) {
                     connection.peer.ReplyError(id, remote::kErrorInvalidParams,
                                                "not a terminal and an absolute path with at most 1 MiB of text");
                     return;
                   }
                   if (HandEditToTheClient(PendingEdit{.connection = connection.id,
                                                       .request = id,
                                                       .handle = static_cast<std::uint64_t>(handle),
                                                       .edit = std::move(edit)})) {
                     return;
                   }
                   util::JsonObject result;
                   result["delivered"] = util::JsonValue(false);
                   connection.peer.Reply(id, util::JsonValue(std::move(result)));
                 });
  peer.OnRequest(remote::method::kTermEditDone,
                 [this, &connection](std::uint64_t id, const util::JsonValue& params) {
                   const std::int64_t token = params["token"].AsInt(0);
                   if (token <= 0) {
                     connection.peer.ReplyError(id, remote::kErrorInvalidParams, "a token");
                     return;
                   }
                   std::optional<PendingEdit> waiting;
                   {
                     std::lock_guard lock(edits_mutex_);
                     if (const auto it = pending_edits_.find(static_cast<std::uint64_t>(token));
                         it != pending_edits_.end()) {
                       waiting = it->second;
                       pending_edits_.erase(it);
                     }
                   }
                   bool delivered = false;
                   if (waiting.has_value()) {
                     util::JsonObject answer;
                     answer["delivered"] = util::JsonValue(true);
                     if (params["text"].IsString() &&
                         params["text"].AsString().size() <= terminal::kMaxHostEditBytes) {
                       answer["text"] = util::JsonValue(params["text"].AsString());
                     }
                     WithPeer(waiting->connection, [&](remote::RemotePeer& helper) {
                       delivered = helper.Reply(waiting->request, util::JsonValue(std::move(answer)));
                     });
                   }
                   util::JsonObject result;
                   result["delivered"] = util::JsonValue(delivered);
                   connection.peer.Reply(id, util::JsonValue(std::move(result)));
                 });
  peer.OnRequest(remote::method::kTermAttach,
                 [this, &connection](std::uint64_t id, const util::JsonValue& params) {
                   const std::int64_t handle = params["handle"].AsInt(0);
                   std::optional<TerminalTable::Resume> resume;
                   if (const util::JsonValue& top = params["screen_top"]; top.IsInt()) {
                     resume = TerminalTable::Resume{
                         .screen_top = static_cast<std::uint64_t>(std::max<std::int64_t>(top.AsInt(0), 0)),
                         .alternate = params["alternate"].AsBool(false)};
                   }
                   const std::optional<TerminalTable::Size> size = TerminalTable::ParseSize(params);
                   if (!size.has_value()) {
                     connection.peer.ReplyError(id, remote::kErrorInvalidParams,
                                                "an attach carries its rows and columns");
                     return;
                   }
                   const std::optional<std::size_t> credit =
                       handle > 0 ? terminals_->Attach(connection.id, static_cast<std::uint64_t>(handle), *size,
                                                       params[remote::kTermDropsPastScrollback].AsBool(false), resume)
                                  : std::nullopt;
                   if (!credit.has_value()) {
                     connection.peer.ReplyError(id, remote::kErrorInvalidParams,
                                                "no such terminal");
                     return;
                   }
                   connection.peer.Reply(id, util::JsonValue(util::JsonObject{
                                                 {"credit_bytes", util::JsonValue(static_cast<std::int64_t>(*credit))}}));
                   HandEditsToANewClient(static_cast<std::uint64_t>(handle), connection.id);
                 });
  const auto handle_of = [](const util::JsonValue& params) -> std::uint64_t {
    const std::int64_t handle = params["handle"].AsInt(0);
    return handle > 0 ? static_cast<std::uint64_t>(handle) : 0;
  };
  peer.OnNotification(remote::method::kTermResize,
                      [this, &connection, handle_of](std::uint64_t, const util::JsonValue& params) {
                        const std::int64_t rows = params["rows"].AsInt(0);
                        const std::int64_t columns = params["columns"].AsInt(0);
                        if (rows > 0 && columns > 0) {
                          terminals_->Resize(connection.id, handle_of(params),
                                             static_cast<std::size_t>(rows),
                                             static_cast<std::size_t>(columns));
                        }
                      });
  peer.OnNotification(remote::method::kTermClaimSize,
                      [this, &connection, handle_of](std::uint64_t, const util::JsonValue& params) {
                        terminals_->ClaimSize(connection.id, handle_of(params));
                      });
  peer.OnNotification(remote::method::kTermColors,
                      [this, &connection, handle_of](std::uint64_t, const util::JsonValue& params) {
                        if (const std::optional<terminal::TerminalColors> colors =
                                terminal::DecodeTerminalColors(params["colors"].AsString());
                            colors.has_value()) {
                          terminals_->SetColors(connection.id, handle_of(params), *colors);
                        }
                      });
  peer.OnRequest(remote::method::kTermScrollback, [this, &connection, handle_of](std::uint64_t id,
                                                                    const util::JsonValue& params) {
    const std::int64_t before = params["before"].AsInt(-1);
    const std::int64_t count = params["count"].AsInt(0);
    std::uint64_t first = 0;
    std::vector<terminal::TerminalLine> lines;
    if (before < 0 || count <= 0 ||
        !terminals_->History(handle_of(params), static_cast<std::uint64_t>(before),
                             static_cast<std::size_t>(std::min<std::int64_t>(count, 5000)), &first,
                             lines)) {
      connection.peer.ReplyError(id, remote::kErrorInvalidParams, "no such terminal");
      return;
    }
    std::string bytes;
    terminal::EncodeTerminalLines(bytes, lines);
    util::JsonObject result;
    result["first"] = util::JsonValue(static_cast<std::int64_t>(first));
    result["lines"] = util::JsonValue(std::move(bytes));
    connection.peer.Reply(id, util::JsonValue(std::move(result)), remote::Lane::Bulk);
  });
  peer.OnNotification(remote::method::kTermClose,
                      [this, &connection, handle_of](std::uint64_t, const util::JsonValue& params) {
                        terminals_->End(connection.id, handle_of(params));
                        AbandonEdits(connection.id, handle_of(params));
                      });
  peer.OnNotification(remote::method::kTermDetach,
                      [this, &connection, handle_of](std::uint64_t, const util::JsonValue& params) {
                        const util::JsonValue& end_if_last = params["end_if_last"];
                        if (!end_if_last.IsBool()) {
                          return;
                        }
                        terminals_->Detach(connection.id, handle_of(params), end_if_last.AsBool());
                        AbandonEdits(connection.id, handle_of(params));
                      });
  peer.OnNotification(remote::method::kTermAck,
                      [this, &connection, handle_of](std::uint64_t, const util::JsonValue& params) {
                        const std::int64_t bytes = params["bytes"].AsInt(0);
                        terminals_->Ack(connection.id, handle_of(params),
                                        static_cast<std::uint64_t>(std::max<std::int64_t>(bytes, 0)));
                      });
}

namespace {

void AddFigures(const ProcessActivity::Figures& figures, util::JsonObject& into) {
  remote::WriteFigures(Reported(&figures), into);
}

std::int64_t Milliseconds(std::chrono::steady_clock::duration duration) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
}

}

std::vector<RemoteServer::WorkspaceRow> RemoteServer::WorkspaceRows() {
  std::lock_guard lock(mutex_);
  std::vector<WorkspaceRow> rows;
  rows.reserve(workspaces_.size());
  for (const auto& [root, workspace] : workspaces_) {
    rows.push_back(WorkspaceRow{.root = root, .clients = workspace.clients, .tree = workspace.tree});
  }
  return rows;
}

util::JsonValue RemoteServer::StatusJson(bool activity) {
  util::JsonObject status;
  status["socket"] = util::JsonValue(config_.socket_path.string());
  status["pid"] = util::JsonValue(static_cast<std::int64_t>(::getpid()));
  status["release"] = util::JsonValue(config_.release);
  status["daemon_epoch"] = util::JsonValue(epoch_);
  status["on_demand"] = util::JsonValue(config_.on_demand);
  std::int64_t live = 0;
  {
    std::lock_guard lock(mutex_);
    for (const auto& connection : connections_) {
      live += connection->closed ? 0 : 1;
    }
  }
  const std::vector<WorkspaceRow> workspace_rows = WorkspaceRows();
  status["connections"] = util::JsonValue(live);
  const std::vector<TerminalTable::Listing> terminals = terminals_->List();
  const std::vector<ProcessTable::Listing> processes = processes_->List();

  std::vector<ProcessActivity::Figures> figures;
  if (activity) {
    std::vector<ProcessActivity::Root> roots;
    roots.reserve(1 + terminals.size() + processes.size());
    roots.push_back(ProcessActivity::Root{.pid = static_cast<int>(::getpid()), .subtree = false});
    for (const TerminalTable::Listing& terminal : terminals) {
      roots.push_back(ProcessActivity::Root{.pid = terminal.exited ? -1 : terminal.pid});
    }
    for (const ProcessTable::Listing& process : processes) {
      roots.push_back(ProcessActivity::Root{.pid = process.exited ? -1 : process.pid});
    }
    figures = activity_.Sample(roots);
  }
  const auto figures_at = [&](std::size_t index) -> const ProcessActivity::Figures* {
    return index < figures.size() ? &figures[index] : nullptr;
  };

  const auto now = std::chrono::steady_clock::now();
  util::JsonObject server;
  server["uptime_ms"] = util::JsonValue(Milliseconds(now - started_));
  if (const std::optional<util::HeapUsage> heap = util::CurrentHeapUsage()) {
    server["heap_in_use"] = util::JsonValue(static_cast<std::int64_t>(heap->in_use_bytes));
    server["heap_free"] = util::JsonValue(static_cast<std::int64_t>(heap->free_bytes));
  }
  if (const ProcessActivity::Figures* own = figures_at(0)) {
    AddFigures(*own, server);
  }
  {
    std::lock_guard lock(activity_mutex_);
    server["activity_subscribers"] = util::JsonValue(static_cast<std::int64_t>(activity_subscribers_.size()));
  }
  status["server"] = util::JsonValue(std::move(server));
  if (activity) {
    const HostActivity::Figures sampled = host_activity_.Sample();
    util::JsonObject host;
    if (sampled.cpus > 0) {
      host["cpus"] = util::JsonValue(static_cast<std::int64_t>(sampled.cpus));
    }
    if (sampled.cpu_permille >= 0) {
      host["cpu_permille"] = util::JsonValue(static_cast<std::int64_t>(sampled.cpu_permille));
    }
    if (sampled.memory.total_bytes > 0) {
      host["memory_total"] = util::JsonValue(sampled.memory.total_bytes);
      host["memory_available"] = util::JsonValue(sampled.memory.available_bytes);
    }
    status["host"] = util::JsonValue(std::move(host));
  }

  const std::vector<remote::ServerTerminal> terminal_rows = TerminalRows(
      terminals, figures.empty() ? std::span<const ProcessActivity::Figures>()
                                 : std::span<const ProcessActivity::Figures>(figures).subspan(1, terminals.size()));
  util::JsonArray process_rows;
  process_rows.reserve(processes.size());
  std::int64_t live_processes = 0;
  for (std::size_t i = 0; i < processes.size(); ++i) {
    const ProcessTable::Listing& process = processes[i];
    live_processes += process.exited ? 0 : 1;
    util::JsonObject row;
    row["handle"] = util::JsonValue(static_cast<std::int64_t>(process.handle));
    row["root"] = util::JsonValue(process.root);
    util::JsonArray argv;
    argv.reserve(process.argv.size());
    for (const std::string& arg : process.argv) {
      argv.push_back(util::JsonValue(arg));
    }
    row["argv"] = util::JsonValue(std::move(argv));
    row["pid"] = util::JsonValue(static_cast<std::int64_t>(process.pid));
    row["cwd"] = util::JsonValue(process.cwd);
    row["kept"] = util::JsonValue(process.kept);
    if (process.detached_for.has_value()) {
      row["detached_ms"] = util::JsonValue(static_cast<std::int64_t>(process.detached_for->count()));
    }
    row["exited"] = util::JsonValue(process.exited);
    row["buffered_bytes"] = util::JsonValue(static_cast<std::int64_t>(process.buffered_bytes));
    if (const ProcessActivity::Figures* own = figures_at(1 + terminals.size() + i)) {
      AddFigures(*own, row);
    }
    process_rows.push_back(util::JsonValue(std::move(row)));
  }

  util::JsonArray workspaces;
  workspaces.reserve(workspace_rows.size());
  for (const WorkspaceRow& workspace : workspace_rows) {
    const auto under = [&](const std::string& root) { return root == workspace.root; };
    util::JsonObject entry;
    entry["root"] = util::JsonValue(workspace.root);
    entry["clients"] = util::JsonValue(static_cast<std::int64_t>(workspace.clients));
    entry["terminals"] = util::JsonValue(static_cast<std::int64_t>(std::count_if(
        terminals.begin(), terminals.end(), [&](const TerminalTable::Listing& t) { return under(t.root); })));
    entry["processes"] = util::JsonValue(static_cast<std::int64_t>(std::count_if(
        processes.begin(), processes.end(),
        [&](const ProcessTable::Listing& p) { return !p.exited && under(p.root); })));
    struct statvfs disk {};
    if (::statvfs(workspace.root.c_str(), &disk) == 0) {
      const auto bytes = [&](std::uint64_t blocks) {
        return util::JsonValue(static_cast<std::int64_t>(blocks * static_cast<std::uint64_t>(disk.f_frsize)));
      };
      entry["disk_free"] = bytes(disk.f_bavail);
      entry["disk_total"] = bytes(disk.f_blocks);
      if (activity) {
        entry["disk_mount"] = util::JsonValue(HostActivity::MountPoint(workspace.root));
      }
    }
    if (workspace.tree) {
      entry["files"] = util::JsonValue(static_cast<std::int64_t>(workspace.tree->tree.manifest_files()));
      entry["hashed"] = util::JsonValue(static_cast<std::int64_t>(workspace.tree->tree.hashed_files()));
      const WatchMode mode = workspace.tree->watch_mode.load();
      entry["watch"] = util::JsonValue(std::string(mode == WatchMode::Native    ? "native"
                                                   : mode == WatchMode::Polling ? "polling"
                                                                                : "none"));
    }
    workspaces.push_back(util::JsonValue(std::move(entry)));
  }
  status["workspaces"] = util::JsonValue(std::move(workspaces));
  status["live_processes"] = util::JsonValue(live_processes);
  status["processes"] = util::JsonValue(std::move(process_rows));
  status["terminals"] = remote::ToJson(terminal_rows);
  util::JsonObject survival;
  survival["kill_user_processes"] = util::JsonValue(config_.session_survival.kill_user_processes);
  survival["linger"] = util::JsonValue(config_.session_survival.linger);
  status["session_survival"] = util::JsonValue(std::move(survival));
  return util::JsonValue(std::move(status));
}

void RemoteServer::InstallActivityHandlers(Connection& connection) {
  connection.peer.OnRequest(remote::method::kActivitySubscribe,
                            [this, &connection](std::uint64_t id, const util::JsonValue&) {
                              {
                                std::lock_guard lock(activity_mutex_);
                                activity_subscribers_.insert(connection.id);
                                if (activity_sampler_ == nullptr) {
                                  activity_sampler_ = std::make_unique<PeriodicSampler>(
                                      "srv-activity", config_.sample_interval, [this]() { SampleActivity(); });
                                }
                              }
                              connection.peer.Reply(id, StatusJson(true));
                            });
  connection.peer.OnNotification(remote::method::kActivityUnsubscribe,
                                 [this, &connection](std::uint64_t, const util::JsonValue&) {
                                   DropActivitySubscriber(connection.id);
                                 });
}

void RemoteServer::SampleActivity() {
  std::vector<std::uint64_t> subscribers;
  {
    std::lock_guard lock(activity_mutex_);
    subscribers.assign(activity_subscribers_.begin(), activity_subscribers_.end());
  }
  if (subscribers.empty()) {
    return;
  }
  const util::JsonValue message = StatusJson(true);
  for (const std::uint64_t subscriber : subscribers) {
    WithPeer(subscriber, [&](remote::RemotePeer& peer) { peer.Notify(remote::method::kActivityChanged, message); });
  }
}

void RemoteServer::DropActivitySubscriber(std::uint64_t connection_id) {
  std::unique_ptr<PeriodicSampler> stopped;
  {
    std::lock_guard lock(activity_mutex_);
    if (activity_subscribers_.erase(connection_id) > 0 && activity_subscribers_.empty()) {
      stopped = std::move(activity_sampler_);
    }
  }
}

namespace {

util::JsonValue PortsJson(const std::vector<Listener>& listeners,
                          const std::map<std::uint16_t, std::string>& roots) {
  util::JsonArray list;
  util::JsonObject sockets;
  for (auto first = listeners.begin(); first != listeners.end();) {
    const auto last = std::find_if(first, listeners.end(),
                                   [port = first->port](const Listener& listener) { return listener.port != port; });
    util::JsonArray inodes;
    for (auto listener = first; listener != last; ++listener) {
      inodes.push_back(util::JsonValue(static_cast<std::int64_t>(listener->inode)));
    }
    list.push_back(util::JsonValue(static_cast<std::int64_t>(first->port)));
    sockets[std::to_string(first->port)] = util::JsonValue(std::move(inodes));
    first = last;
  }
  util::JsonObject owners;
  for (const auto& [port, root] : roots) {
    owners[std::to_string(port)] = util::JsonValue(root);
  }
  util::JsonObject object;
  object["ports"] = util::JsonValue(std::move(list));
  object["roots"] = util::JsonValue(std::move(owners));
  object["listeners"] = util::JsonValue(std::move(sockets));
  return util::JsonValue(std::move(object));
}

}

std::vector<OwnerRoot> RemoteServer::PortOwnerRoots() const {
  std::vector<OwnerRoot> roots;
  for (const TerminalTable::Listing& terminal : terminals_->List()) {
    if (!terminal.exited && terminal.pid > 0 && !terminal.root.empty()) {
      roots.push_back(OwnerRoot{.pid = terminal.pid, .root = terminal.root});
    }
  }
  for (const ProcessTable::Listing& process : processes_->List()) {
    if (!process.exited && process.pid > 0 && !process.root.empty()) {
      roots.push_back(OwnerRoot{.pid = process.pid, .root = process.root});
    }
  }
  return roots;
}

void RemoteServer::InstallPortHandlers(Connection& connection) {
  connection.peer.OnRequest(remote::method::kPortsSubscribe,
                            [this, &connection](std::uint64_t id, const util::JsonValue&) {
                              std::lock_guard sampling(ports_sampling_);
                              SamplePortsLocked();
                              util::JsonValue listening;
                              {
                                std::lock_guard lock(ports_mutex_);
                                port_subscribers_.insert(connection.id);
                                listening = PortsJson(listeners_last_, port_roots_);
                                if (port_sampler_ == nullptr) {
                                  port_sampler_ = std::make_unique<PeriodicSampler>(
                                      "srv-ports", config_.sample_interval, [this]() { SamplePorts(); });
                                }
                              }
                              connection.peer.Reply(id, listening);
                            });
}

void RemoteServer::SamplePorts() {
  std::lock_guard sampling(ports_sampling_);
  SamplePortsLocked();
}

void RemoteServer::SamplePortsLocked() {
  const std::vector<Listener> listeners = ListeningSockets();
  std::vector<Listener> changed;
  {
    std::lock_guard lock(ports_mutex_);
    if (listeners == listeners_last_) {
      return;
    }
    std::vector<std::uint16_t> gained;
    for (const Listener& listener : listeners) {
      if (!std::binary_search(listeners_last_.begin(), listeners_last_.end(), listener) &&
          (gained.empty() || gained.back() != listener.port)) {
        gained.push_back(listener.port);
      }
    }
    for (const Listener& listener : listeners) {
      if (std::binary_search(gained.begin(), gained.end(), listener.port)) {
        changed.push_back(listener);
      }
    }
  }
  std::map<std::uint16_t, std::string> found = AttributeListeners(changed, PortOwnerRoots());
  const std::vector<std::uint16_t> ports = PortsOf(listeners);
  std::vector<std::uint64_t> subscribers;
  util::JsonValue message;
  {
    std::lock_guard lock(ports_mutex_);
    std::map<std::uint16_t, std::string> roots = port_roots_;
    for (auto it = roots.begin(); it != roots.end();) {
      const bool walked = std::any_of(changed.begin(), changed.end(),
                                      [&](const Listener& listener) { return listener.port == it->first; });
      it = !walked && std::binary_search(ports.begin(), ports.end(), it->first) ? std::next(it) : roots.erase(it);
    }
    roots.merge(found);
    listeners_last_ = listeners;
    port_roots_ = std::move(roots);
    subscribers.assign(port_subscribers_.begin(), port_subscribers_.end());
    message = PortsJson(listeners, port_roots_);
  }
  for (const std::uint64_t subscriber : subscribers) {
    WithPeer(subscriber, [&](remote::RemotePeer& peer) { peer.Notify(remote::method::kPortsListening, message); });
  }
}

void RemoteServer::DropPortSubscriber(std::uint64_t connection_id) {
  std::unique_ptr<PeriodicSampler> stopped;
  {
    std::scoped_lock lock(ports_sampling_, ports_mutex_);
    if (port_subscribers_.erase(connection_id) > 0 && port_subscribers_.empty()) {
      stopped = std::move(port_sampler_);
      listeners_last_.clear();
      port_roots_.clear();
    }
  }
}

bool RemoteServer::ReapClosed() {
  std::vector<std::shared_ptr<Connection>> dead;
  bool open = false;
  {
    std::lock_guard lock(mutex_);
    for (auto it = connections_.begin(); it != connections_.end();) {
      if ((*it)->closed) {
        dead.push_back(std::move(*it));
        it = connections_.erase(it);
      } else {
        ++it;
      }
    }
    const bool in_use = !workspaces_.empty() ||
                        std::any_of(connections_.begin(), connections_.end(), [](const auto& connection) {
                          return connection->active.load(std::memory_order_relaxed) ||
                                 !connection->root.empty();
                        });
    if (in_use) {
      idle_since_ = std::chrono::steady_clock::now();
    }
    open = !connections_.empty();
  }
  for (auto& connection : dead) {
    connection->Stop();
  }
  return open;
}

bool RemoteServer::Idle() {
  std::lock_guard lock(mutex_);
  const std::chrono::milliseconds timeout =
      served_any_.load(std::memory_order_relaxed) ? config_.idle_timeout
                                                  : std::max(config_.idle_timeout, kFirstClientWait);
  return config_.on_demand && connections_.empty() && workspaces_.empty() &&
         processes_->LiveCount() == 0 && terminals_->LiveCount() == 0 &&
         std::chrono::steady_clock::now() - idle_since_ >= timeout;
}

int RemoteServer::RunListener(int listen_fd) {
  util::Log("listening on " + config_.socket_path.string() + " (epoch " + epoch_ +
            (config_.on_demand ? ", on demand)" : ", started by hand)"));
  platform::ListenerGate gate(listen_fd);
  while (!shutdown_.load(std::memory_order_acquire)) {
    const bool connected = ReapClosed();
    if (Idle()) {
      util::Log("idle with no clients and no workspaces: exiting");
      break;
    }
    pollfd fds[2] = {gate.Watched(), {wake_.read_fd(), POLLIN, 0}};
    const int timeout_ms = config_.on_demand && !connected
                               ? static_cast<int>(std::min<std::int64_t>(
                                     config_.idle_timeout.count() + 1, 1000))
                               : -1;
    if (::poll(fds, 2, gate.TimeoutMs(timeout_ms)) < 0 && errno != EINTR) {
      util::Log("poll failed");
      break;
    }
    if ((fds[1].revents & POLLIN) != 0) {
      wake_.Drain();
    }
    if ((fds[0].revents & POLLIN) != 0 || gate.out_of_resources()) {
      const bool was_out = gate.out_of_resources();
      gate.AcceptWaiting([this](int client) {
        Connection& connection = Accept(client, client);
        util::Log("connection " + std::to_string(connection.id) + " accepted");
      });
      if (gate.out_of_resources() && !was_out) {
        util::Log("no file descriptor or memory left for a waiting client");
      }
    }
  }
  ::close(listen_fd);
  if (!config_.socket_path.empty()) {
    ::unlink(config_.socket_path.c_str());
  }
  return 0;
}

int RemoteServer::ServeOne(int read_fd, int write_fd) {
  Connection& connection = Accept(read_fd, write_fd);
  while (!connection.closed && !shutdown_.load(std::memory_order_acquire)) {
    pollfd fd{wake_.read_fd(), POLLIN, 0};
    ::poll(&fd, 1, -1);
    wake_.Drain();
  }
  (void)connection.peer.FlushForTeardown();
  connection.Stop();
  return 0;
}

}
