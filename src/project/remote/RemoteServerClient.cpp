#include "project/remote/RemoteServerClient.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <thread>
#include <utility>

#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>

#include "util/PerformanceCounters.h"
#include "util/Parse.h"
#include "util/ThreadName.h"
#include "util/ErrorOut.h"
#include "util/InvokeIfSet.h"

namespace microide::project::remote {
namespace {

RemoteServerClient::HostPorts PortsFromJson(const util::JsonValue& json) {
  RemoteServerClient::HostPorts result;
  if (json["ports"].IsArray()) {
    for (const util::JsonValue& port : json["ports"].AsArray()) {
      if (port.IsInt() && port.AsInt() > 0 && port.AsInt() <= 0xFFFF) {
        result.ports.push_back(static_cast<std::uint16_t>(port.AsInt()));
      }
    }
  }
  std::sort(result.ports.begin(), result.ports.end());
  if (json["roots"].IsObject()) {
    for (const auto& [key, root] : json["roots"].AsObject()) {
      const std::optional<int> port = util::ParseInt(key);
      if (port.has_value() && *port > 0 && *port <= 0xFFFF && root.IsString() && !root.AsString().empty() &&
          std::binary_search(result.ports.begin(), result.ports.end(), static_cast<std::uint16_t>(*port))) {
        result.roots[static_cast<std::uint16_t>(*port)] = root.AsString();
      }
    }
  }
  if (json["listeners"].IsObject()) {
    for (const auto& [key, inodes] : json["listeners"].AsObject()) {
      const std::optional<int> port = util::ParseInt(key);
      if (!port.has_value() || *port <= 0 || *port > 0xFFFF || !inodes.IsArray() ||
          !std::binary_search(result.ports.begin(), result.ports.end(), static_cast<std::uint16_t>(*port))) {
        continue;
      }
      std::vector<std::uint64_t>& identity = result.listeners[static_cast<std::uint16_t>(*port)];
      for (const util::JsonValue& inode : inodes.AsArray()) {
        if (inode.IsInt() && inode.AsInt() > 0) {
          identity.push_back(static_cast<std::uint64_t>(inode.AsInt()));
        }
      }
      std::sort(identity.begin(), identity.end());
    }
  }
  return result;
}

constexpr std::size_t kMaxOrphanBytes = 4 * 1024 * 1024;

}

std::shared_ptr<RemoteServerClient> RemoteServerClient::Create() {
  return std::shared_ptr<RemoteServerClient>(new RemoteServerClient(), [](RemoteServerClient* client) {
    if (client->peer_.OnIoThread()) {
      std::thread([client] {
        util::NameCurrentThread("client-release");
        delete client;
      }).detach();
      return;
    }
    delete client;
  });
}

template <typename DropLink>
void RemoteServerClient::SendQueuedThen(std::optional<std::chrono::steady_clock::time_point> give_up_at,
                                        const DropLink& drop_link) {
  std::lock_guard ending(end_mutex_);
  const auto started = std::chrono::steady_clock::now();
  const auto gives_up = started + peer_.TeardownLimitBefore(give_up_at, started);
  const bool command_holds_what_was_sent = !peer_.closed() && peer_.FlushForTeardown(gives_up);
  drop_link();
  peer_.Stop();
  if (command_.IsRunning()) {
    command_.FinishBy(command_holds_what_was_sent ? gives_up : started,
                      static_cast<int>(teardown_.command_kill.count()));
  }
}

void RemoteServerClient::EndBy(std::optional<std::chrono::steady_clock::time_point> give_up_at) {
  SendQueuedThen(give_up_at, [] {});
}

void RemoteServerClient::Disconnect(std::string_view reason) {
  SendQueuedThen(std::nullopt, [&] { peer_.Fail(reason); });
}

RemoteServerClient::~RemoteServerClient() {
  EndBy(std::nullopt);
  if (command_stderr_fd_ >= 0) {
    ::close(command_stderr_fd_);
  }
}

bool RemoteServerClient::ConnectCommand(const std::vector<std::string>& argv,
                                        const HelloRequest& hello, std::string* error,
                                        LinkHeartbeat::Config heartbeat, ClientTeardownLimits teardown) {
  teardown_ = teardown;
  if (command_stderr_fd_ < 0) {
    command_stderr_fd_ = ::memfd_create("microide-remote-stderr", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  }
  if (!command_.Start(argv, {}, {}, command_stderr_fd_)) {
    *error = "could not run " + (argv.empty() ? std::string("<nothing>") : argv.front());
    return false;
  }
  RemotePeer::Options options;
  options.send_pings = true;
  options.heartbeat = heartbeat;
  options.teardown = teardown.flush;
  options.transport.owns_fds = false;
  InstallRouting();
  if (!peer_.Start(command_.stdout_fd(), command_.stdin_fd(), options)) {
    *error = "could not start the connection";
    return false;
  }
  if (!Handshake(hello, error)) {
    AppendCommandStderr(error);
    return false;
  }
  if (command_stderr_fd_ >= 0 && ::ftruncate(command_stderr_fd_, 0) == 0) {
    (void)::fcntl(command_stderr_fd_, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL);
  }
  return true;
}

void RemoteServerClient::AppendCommandStderr(std::string* error) {
  if (command_stderr_fd_ < 0 || error == nullptr) {
    return;
  }
  if (peer_.closed()) {
    (void)command_exit_code(std::chrono::seconds(2));
  }
  std::string text;
  char buffer[4096];
  off_t offset = 0;
  for (ssize_t n = 0; (n = ::pread(command_stderr_fd_, buffer, sizeof(buffer), offset)) > 0;) {
    text.append(buffer, static_cast<std::size_t>(n));
    offset += n;
    if (text.size() > 64 * 1024) {
      break;
    }
  }
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
    text.pop_back();
  }
  const std::size_t newline = text.find_last_of('\n');
  const std::string last = newline == std::string::npos ? text : text.substr(newline + 1);
  if (!last.empty()) {
    *error += " (" + last + ")";
  }
}

std::optional<int> RemoteServerClient::command_exit_code(std::chrono::milliseconds wait) {
  const auto deadline = std::chrono::steady_clock::now() + wait;
  while (command_.IsRunning() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return command_.exit_code();
}

bool RemoteServerClient::ConnectFds(int read_fd, int write_fd, const HelloRequest& hello,
                                    std::string* error, RemotePeer::TeardownLimits teardown,
                                    LinkHeartbeat::Config heartbeat) {
  RemotePeer::Options options;
  options.send_pings = true;
  options.heartbeat = heartbeat;
  options.teardown = teardown;
  InstallRouting();
  if (!peer_.Start(read_fd, write_fd, options)) {
    *error = "could not start the connection";
    return false;
  }
  return Handshake(hello, error);
}

void RemoteServerClient::InstallRouting() {
  peer_.OnContent([this](FrameType type, std::uint64_t handle, std::string bytes) {
    if (type == FrameType::TermFrame) {
      DeliverTerminalFrame(handle, std::move(bytes));
      return;
    }
    if (type == FrameType::WatchDelta) {
      std::shared_ptr<std::function<void(std::uint64_t, std::string)>> handler;
      {
        std::lock_guard lock(mutex_);
        handler = watch_handler_;
      }
      if (handler && *handler) {
        (*handler)(handle, std::move(bytes));
      }
      return;
    }
    if (type == FrameType::TreeRows || type == FrameType::ObjectData) {
      std::shared_ptr<StreamContent> route;
      {
        std::lock_guard lock(mutex_);
        const auto it = streams_.find(handle);
        if (it != streams_.end()) {
          route = it->second;
        }
      }
      if (route && *route) {
        (*route)(type, std::move(bytes));
      }
      return;
    }
    Deliver(handle, type, std::move(bytes));
  });
  peer_.OnClosed([this](std::string_view reason) {
    std::map<std::uint64_t, std::shared_ptr<TerminalEvents>> terminals;
    {
      std::lock_guard lock(mutex_);
      terminals.swap(terminals_);
    }
    const std::chrono::steady_clock::time_point last_heard = peer_.last_heard();
    for (auto& [handle, events] : terminals) {
      (void)handle;
      util::InvokeIfSet(events->lost, reason, last_heard);
    }
    if (connected_ && closed_handler_) {
      closed_handler_(reason);
    }
  });
  peer_.OnNotification("proc/exit", [this](std::uint64_t handle, const util::JsonValue& params) {
    DeliverExit(handle, params);
  });
  peer_.OnNotification(method::kProcStdinTaken, [this](std::uint64_t handle, const util::JsonValue& params) {
    DeliverStdinTaken(handle, params);
  });
  peer_.OnNotification("search/results", [this](std::uint64_t id, const util::JsonValue& params) {
    std::shared_ptr<std::function<void(const util::JsonValue&)>> route;
    {
      std::lock_guard lock(mutex_);
      if (const auto it = search_routes_.find(id); it != search_routes_.end()) {
        route = it->second;
      }
    }
    if (route && *route) {
      (*route)(params);
    }
  });
  peer_.OnNotification(method::kPortsListening, [this](std::uint64_t, const util::JsonValue& params) {
    std::shared_ptr<PortsHandler> handler;
    {
      std::lock_guard lock(mutex_);
      handler = ports_handler_;
    }
    if (handler && *handler) {
      (*handler)(PortsFromJson(params));
    }
  });
  peer_.OnNotification(method::kActivityChanged, [this](std::uint64_t, const util::JsonValue& params) {
    std::shared_ptr<ActivityHandler> handler;
    {
      std::lock_guard lock(mutex_);
      handler = activity_handler_;
    }
    if (handler && *handler) {
      (*handler)(ServerStatusFromJson(params));
    }
  });
  peer_.OnNotification(method::kWatchMoved, [this](std::uint64_t, const util::JsonValue& params) {
    const util::JsonValue& manifest = params["manifest"];
    if (!manifest.IsInt() || manifest.AsInt() < 0) {
      return;
    }
    std::shared_ptr<std::function<void(std::uint64_t)>> handler;
    {
      std::lock_guard lock(mutex_);
      handler = watch_moved_handler_;
    }
    if (handler && *handler) {
      (*handler)(static_cast<std::uint64_t>(manifest.AsInt()));
    }
  });
  peer_.OnNotification("git/status", [this](std::uint64_t, const util::JsonValue& params) {
    const util::JsonValue& root = params["root"];
    const util::JsonValue& generation = params["generation"];
    if (!root.IsString() || !generation.IsInt() || generation.AsInt() < 0) {
      return;
    }
    std::shared_ptr<std::function<void(const std::string&)>> handler;
    std::optional<GitMetadata> metadata;
    if (params["repository"].IsBool()) {
      metadata = GitMetadata{.repository = params["repository"].AsBool(false),
                             .git_dir = params["git_dir"].AsString()};
    }
    {
      std::lock_guard lock(mutex_);
      const auto it = pushed_git_.find(root.AsString());
      if (params["unchanged"].AsBool(false)) {
        if (it == pushed_git_.end()) {
          return;
        }
        const auto new_generation = static_cast<std::uint64_t>(generation.AsInt());
        const bool now_current = it->second.generation < git_required_generation_ &&
                                 new_generation >= git_required_generation_;
        const bool moved = metadata.has_value() && it->second.metadata != metadata;
        it->second.generation = new_generation;
        if (metadata.has_value()) {
          it->second.metadata = std::move(metadata);
        }
        if (!now_current && !moved) {
          return;
        }
      } else {
        PushedGitStatus& entry =
            it != pushed_git_.end() ? it->second : pushed_git_[root.AsString()];
        entry.status = project::GitStatusOutput{
            .exit_code = static_cast<int>(params["exit_code"].AsInt(-1)),
            .output = params["output"].AsString(),
            .truncated = params["truncated"].AsBool(false)};
        entry.generation = static_cast<std::uint64_t>(generation.AsInt());
        if (metadata.has_value()) {
          entry.metadata = std::move(metadata);
        }
      }
      handler = git_status_handler_;
    }
    if (handler && *handler) {
      (*handler)(root.AsString());
    }
  });
}

bool RemoteServerClient::Handshake(const HelloRequest& hello, std::string* error) {
  std::string why;
  std::int64_t code = 0;
  const std::optional<util::JsonValue> reply =
      Call(method::kServerHello, ToJson(hello), &why, std::chrono::seconds(30), &code);
  if (!reply.has_value()) {
    if (code == kErrorIncompatible) {
      *error = DescribeRefusal(hello);
      incompatible_ = true;
      return false;
    }
    *error = why.empty() ? "the server did not answer the hello" : why;
    return false;
  }
  std::optional<HelloReply> parsed = HelloReplyFromJson(*reply, &why);
  if (!parsed.has_value()) {
    *error = "malformed hello reply: " + why;
    return false;
  }
  if (const auto incompatible =
          CheckProtocolCompatibility(
              ProtocolSide{.protocol = hello.protocol, .min_protocol = hello.min_protocol, .release = hello.release},
              ProtocolSide{.protocol = parsed->protocol, .min_protocol = parsed->min_protocol, .release = parsed->release},
              hello.profile)) {
    *error = *incompatible;
    incompatible_ = true;
    return false;
  }
  peer_.SetFixedBulkWindow(static_cast<std::size_t>(
      EffectiveBackfillInflightBytes(parsed->settings.backfill_inflight_bytes)));
  hello_reply_ = std::move(*parsed);
  connected_ = true;
  if (peer_.closed()) {
    *error = "the connection closed after the hello";
    return false;
  }
  return true;
}

bool RemoteServerClient::IsAnotherServerThan(const RemoteServerClient& before) const {
  return !before.hello().daemon_epoch.empty() && before.hello().daemon_epoch != hello().daemon_epoch;
}

std::uint64_t RemoteServerClient::RequestStream(std::string_view method,
                                                const util::JsonValue& params, Lane lane,
                                                StreamContent content,
                                                RemotePeer::ResponseHandler done) {
  auto route = std::make_shared<StreamContent>(std::move(content));
  auto registered = std::make_shared<std::uint64_t>(0);
  const std::uint64_t id = peer_.Request(
      method, params, lane,
      [this, registered, done = std::move(done)](std::optional<util::JsonValue> result,
                                                 std::optional<RemotePeer::RpcError> error) {
        {
          std::lock_guard lock(mutex_);
          streams_.erase(*registered);
        }
        done(std::move(result), std::move(error));
      },
      [&](std::uint64_t allocated) {
        std::lock_guard lock(mutex_);
        streams_[allocated] = route;
        *registered = allocated;
      });
  if (id == 0 && *registered != 0) {
    std::lock_guard lock(mutex_);
    streams_.erase(*registered);
  }
  return id;
}

std::optional<util::JsonValue> RemoteServerClient::Call(std::string_view method,
                                                        const util::JsonValue& params,
                                                        std::string* error,
                                                        std::chrono::milliseconds timeout,
                                                        std::int64_t* error_code,
                                                        std::function<void(const util::JsonValue&)> answered_late) {
  struct State {
    std::mutex mutex;
    std::condition_variable done;
    bool finished = false;
    bool given_up = false;
    std::optional<util::JsonValue> result;
    std::string error;
    std::int64_t code = 0;
  };
  auto state = std::make_shared<State>();
  const std::uint64_t id = peer_.Request(
      method, params, Lane::Interactive,
      [state, answered_late = std::move(answered_late)](std::optional<util::JsonValue> result,
                                                        std::optional<RemotePeer::RpcError> rpc) {
        std::unique_lock lock(state->mutex);
        if (state->given_up) {
          lock.unlock();
          if (result.has_value() && answered_late) {
            answered_late(*result);
          }
          return;
        }
        state->result = std::move(result);
        if (rpc.has_value()) {
          state->error = rpc->message;
          state->code = rpc->code;
        }
        state->finished = true;
        state->done.notify_all();
      });
  if (id == 0) {
    *error = "not connected";
    return std::nullopt;
  }
  std::unique_lock lock(state->mutex);
  if (!state->done.wait_for(lock, timeout, [&]() { return state->finished; })) {
    state->given_up = true;
    *error = std::string(method) + " timed out";
    return std::nullopt;
  }
  *error = state->error;
  if (error_code != nullptr) {
    *error_code = state->code;
  }
  return std::move(state->result);
}

RemoteServerClient::Spawned RemoteServerClient::Spawn(
    const std::vector<std::string>& argv, const std::filesystem::path& host_cwd,
    const std::vector<std::pair<std::string, std::optional<std::string>>>& env,
    bool keep_on_detach, ProcessEvents events, std::chrono::milliseconds timeout) {
  util::JsonArray args;
  for (const std::string& arg : argv) {
    args.push_back(util::JsonValue(arg));
  }
  util::JsonObject params;
  params["argv"] = util::JsonValue(std::move(args));
  if (!host_cwd.empty()) {
    params["cwd"] = util::JsonValue(host_cwd.string());
  }
  if (!env.empty()) {
    util::JsonObject env_object;
    for (const auto& [key, value] : env) {
      env_object[key] = value.has_value() ? util::JsonValue(*value) : util::JsonValue(nullptr);
    }
    params["env"] = util::JsonValue(std::move(env_object));
  }
  params["keep_on_detach"] = util::JsonValue(keep_on_detach);
  {
    std::lock_guard lock(mutex_);
    ++spawns_in_flight_;
  }
  std::string error;
  const std::optional<util::JsonValue> reply =
      Call("proc/spawn", util::JsonValue(std::move(params)), &error, timeout, nullptr,
           [this](const util::JsonValue& late) { EndUnclaimedProcess(late["handle"].AsInt(0)); });
  if (!reply.has_value() || (*reply)["handle"].AsInt(0) <= 0) {
    EndSpawn();
    return Spawned{.error = error.empty() ? "proc/spawn failed" : error};
  }
  const auto handle = static_cast<std::uint64_t>((*reply)["handle"].AsInt());
  RegisterProcess(handle, std::move(events));
  EndSpawn();
  return Spawned{.handle = handle, .pid = static_cast<int>((*reply)["pid"].AsInt(-1))};
}

void RemoteServerClient::EndUnclaimedProcess(std::int64_t handle) {
  if (handle <= 0) {
    return;
  }
  const auto unclaimed = static_cast<std::uint64_t>(handle);
  RegisterProcess(unclaimed, ProcessEvents{.output = {}, .exit = [this, unclaimed](std::optional<int>, std::optional<int>) {
                                             Release(unclaimed);
                                           }});
  (void)Signal(unclaimed, "KILL");
}

void RemoteServerClient::EndSpawn() {
  std::lock_guard lock(mutex_);
  if (--spawns_in_flight_ == 0) {
    orphans_.clear();
  }
}

void RemoteServerClient::RegisterProcess(std::uint64_t handle, ProcessEvents events) {
  const auto shared = std::make_shared<ProcessEvents>(std::move(events));
  for (;;) {
    std::vector<std::pair<FrameType, std::string>> output;
    std::optional<util::JsonValue> exit;
    {
      std::lock_guard lock(mutex_);
      const auto orphan = orphans_.find(handle);
      if (orphan != orphans_.end()) {
        output.swap(orphan->second.output);
        orphan->second.bytes = 0;
      }
      if (output.empty()) {
        processes_[handle] = shared;
        if (orphan != orphans_.end()) {
          exit = std::move(orphan->second.exit);
          orphans_.erase(orphan);
        }
      }
    }
    if (output.empty()) {
      if (exit.has_value()) {
        DeliverExit(handle, *exit);
      }
      return;
    }
    for (const auto& [type, bytes] : output) {
      util::InvokeIfSet(shared->output, type, bytes);
    }
  }
}

std::optional<std::uint64_t> RemoteServerClient::AttachProcess(std::uint64_t handle, std::uint64_t stdout_offset,
                                                               std::uint64_t stderr_offset, std::string* error) {
  util::JsonObject params;
  params["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
  params["stdout"] = util::JsonValue(static_cast<std::int64_t>(stdout_offset));
  params["stderr"] = util::JsonValue(static_cast<std::int64_t>(stderr_offset));
  std::string why;
  const std::optional<util::JsonValue> attached = Call("proc/attach", util::JsonValue(std::move(params)), &why);
  const std::optional<std::uint64_t> stdin_taken =
      attached.has_value() ? StdinTakenFromJson(*attached) : std::nullopt;
  if (!stdin_taken.has_value() && error != nullptr) {
    *error = why;
  }
  return stdin_taken;
}

void RemoteServerClient::Deliver(std::uint64_t handle, FrameType type, std::string bytes) {
  std::shared_ptr<ProcessEvents> events;
  {
    std::lock_guard lock(mutex_);
    const auto it = processes_.find(handle);
    if (it == processes_.end()) {
      if (spawns_in_flight_ == 0) {
        return;
      }
      Orphan& orphan = orphans_[handle];
      if (orphan.bytes + bytes.size() <= kMaxOrphanBytes) {
        orphan.bytes += bytes.size();
        orphan.output.emplace_back(type, std::move(bytes));
      }
      return;
    }
    events = it->second;
  }
  util::InvokeIfSet(events->output, type, bytes);
}

void RemoteServerClient::DeliverExit(std::uint64_t handle, const util::JsonValue& params) {
  if (const util::JsonValue& generation = params["git_generation"]; generation.IsInt()) {
    const auto value = static_cast<std::uint64_t>(std::max<std::int64_t>(generation.AsInt(), 0));
    std::uint64_t seen = last_git_generation_.load();
    while (value > seen && !last_git_generation_.compare_exchange_weak(seen, value)) {
    }
  }
  std::shared_ptr<ProcessEvents> events;
  {
    std::lock_guard lock(mutex_);
    const auto it = processes_.find(handle);
    if (it == processes_.end()) {
      if (spawns_in_flight_ != 0) {
        orphans_[handle].exit = params;
      }
      return;
    }
    events = it->second;
  }
  if (events->exit) {
    std::optional<int> code;
    std::optional<int> signal;
    if (params.HasKey("signal")) {
      signal = static_cast<int>(params["signal"].AsInt());
    } else {
      code = static_cast<int>(params["code"].AsInt(-1));
    }
    events->exit(code, signal);
  }
}

void RemoteServerClient::DeliverStdinTaken(std::uint64_t handle, const util::JsonValue& params) {
  std::shared_ptr<ProcessEvents> events;
  {
    std::lock_guard lock(mutex_);
    if (const auto it = processes_.find(handle); it != processes_.end()) {
      events = it->second;
    }
  }
  if (const std::optional<std::uint64_t> taken = StdinTakenFromJson(params); events != nullptr && taken.has_value()) {
    util::InvokeIfSet(events->stdin_taken, *taken);
  }
}

void RemoteServerClient::DeliverTerminalFrame(std::uint64_t handle, std::string bytes) {
  std::shared_ptr<TerminalEvents> events;
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end()) {
      if (terminal_requests_in_flight_ == 0) {
        return;
      }
      Orphan& orphan = terminal_orphans_[handle];
      if (orphan.bytes + bytes.size() <= kMaxOrphanBytes) {
        orphan.bytes += bytes.size();
        orphan.output.emplace_back(FrameType::TermFrame, std::move(bytes));
      }
      return;
    }
    events = it->second;
  }
  util::InvokeIfSet(events->frame, bytes);
}

void RemoteServerClient::RegisterTerminal(std::uint64_t handle,
                                          std::shared_ptr<TerminalEvents> events) {
  std::lock_guard lock(mutex_);
  if (const auto orphan = terminal_orphans_.find(handle); orphan != terminal_orphans_.end()) {
    for (auto& [type, bytes] : orphan->second.output) {
      (void)type;
      util::InvokeIfSet(events->frame, bytes);
    }
    terminal_orphans_.erase(orphan);
  }
  terminals_[handle] = std::move(events);
}

std::uint64_t RemoteServerClient::RequestTerminal(std::string_view method, const util::JsonValue& params,
                                                  RemotePeer::ResponseHandler done) {
  {
    std::lock_guard lock(mutex_);
    ++terminal_requests_in_flight_;
  }
  const std::uint64_t id = peer_.Request(
      method, params, Lane::Interactive,
      [this, done = std::move(done)](std::optional<util::JsonValue> result,
                                     std::optional<RemotePeer::RpcError> error) {
        done(std::move(result), std::move(error));
        EndTerminalRequest();
      });
  if (id == 0) {
    EndTerminalRequest();
  }
  return id;
}

void RemoteServerClient::EndTerminalRequest() {
  std::lock_guard lock(mutex_);
  if (--terminal_requests_in_flight_ == 0) {
    terminal_orphans_.clear();
  }
}

void RemoteServerClient::UnregisterTerminal(std::uint64_t handle) {
  std::lock_guard lock(mutex_);
  terminals_.erase(handle);
  terminal_orphans_.erase(handle);
}

bool RemoteServerClient::WriteStdin(std::uint64_t handle, std::string_view bytes) {
  while (!bytes.empty()) {
    const std::size_t chunk = std::min<std::size_t>(bytes.size(), 64 * 1024);
    if (!peer_.SendContent(FrameType::ProcStdin, handle, bytes.substr(0, chunk))) {
      return false;
    }
    bytes.remove_prefix(chunk);
  }
  return true;
}

bool RemoteServerClient::CloseStdin(std::uint64_t handle) {
  util::JsonObject params;
  params["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
  return peer_.Notify("proc/stdin_close", util::JsonValue(std::move(params)));
}

bool RemoteServerClient::Signal(std::uint64_t handle, std::string_view signal) {
  util::JsonObject params;
  params["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
  params["signal"] = util::JsonValue(std::string(signal));
  return peer_.Notify("proc/signal", util::JsonValue(std::move(params)));
}

void RemoteServerClient::Ack(std::uint64_t handle, std::uint64_t stdout_offset,
                             std::uint64_t stderr_offset) {
  util::JsonObject params;
  params["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
  params["stdout"] = util::JsonValue(static_cast<std::int64_t>(stdout_offset));
  params["stderr"] = util::JsonValue(static_cast<std::int64_t>(stderr_offset));
  peer_.Notify("proc/ack", util::JsonValue(std::move(params)));
}

void RemoteServerClient::Release(std::uint64_t handle) {
  {
    std::lock_guard lock(mutex_);
    processes_.erase(handle);
    orphans_.erase(handle);
  }
  util::JsonObject params;
  params["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
  peer_.Notify("proc/release", util::JsonValue(std::move(params)));
}

bool RemoteServerClient::SubscribeGitStatus(std::function<void(const std::string&)> changed,
                                            std::string* error) {
  {
    std::lock_guard lock(mutex_);
    git_status_handler_ =
        std::make_shared<std::function<void(const std::string&)>>(std::move(changed));
  }
  std::string why;
  if (!Call("git/subscribe", util::JsonValue(util::JsonObject{}), &why).has_value()) {
    return util::Fail(error, why);
  }
  return true;
}

std::optional<RemoteServerClient::GitMetadata> RemoteServerClient::PushedGitMetadata(
    const std::string& host_root) {
  std::lock_guard lock(mutex_);
  const auto it = pushed_git_.find(host_root);
  return it != pushed_git_.end() ? it->second.metadata : std::nullopt;
}

std::optional<RemoteServerClient::HostPorts> RemoteServerClient::SubscribePorts(PortsHandler changed,
                                                                         std::string* error) {
  {
    std::lock_guard lock(mutex_);
    ports_handler_ = std::make_shared<PortsHandler>(std::move(changed));
  }
  util::AddPerformanceCounter(util::PerfCounterId::RemotePortSubscriptions);
  std::string why;
  const std::optional<util::JsonValue> reply = Call(method::kPortsSubscribe, util::JsonValue(util::JsonObject{}), &why);
  if (!reply.has_value()) {
    util::SetError(error, why);
    return std::nullopt;
  }
  return PortsFromJson(*reply);
}

std::optional<project::GitStatusOutput> RemoteServerClient::CurrentGitStatus(
    const std::string& host_root) {
  std::lock_guard lock(mutex_);
  if (git_mutations_in_flight_ > 0) {
    return std::nullopt;
  }
  const auto it = pushed_git_.find(host_root);
  if (it == pushed_git_.end() || it->second.generation < git_required_generation_) {
    return std::nullopt;
  }
  return it->second.status;
}

std::optional<util::JsonValue> RemoteServerClient::RunSearch(
    const util::JsonValue& params, std::function<void(const util::JsonValue&)> on_results,
    const std::function<bool()>& cancelled, std::string* error) {
  struct Outcome {
    std::mutex mutex;
    std::condition_variable done_cv;
    bool done = false;
    std::optional<util::JsonValue> result;
    std::string error;
  };
  auto outcome = std::make_shared<Outcome>();
  auto route = std::make_shared<std::function<void(const util::JsonValue&)>>(std::move(on_results));
  std::uint64_t registered = 0;
  const std::uint64_t id = peer_.Request(
      "search/run", params, Lane::Bulk,
      [outcome](std::optional<util::JsonValue> result, std::optional<RemotePeer::RpcError> rpc_error) {
        std::lock_guard lock(outcome->mutex);
        outcome->result = std::move(result);
        if (rpc_error.has_value()) {
          outcome->error = std::move(rpc_error->message);
        }
        outcome->done = true;
        outcome->done_cv.notify_all();
      },
      [&](std::uint64_t allocated) {
        std::lock_guard lock(mutex_);
        search_routes_[allocated] = route;
        registered = allocated;
      });
  const auto unregister = [&]() {
    std::lock_guard lock(mutex_);
    search_routes_.erase(registered);
  };
  if (id == 0) {
    unregister();
    util::SetError(error, "not connected to the host");
    return std::nullopt;
  }
  bool cancel_sent = false;
  std::unique_lock lock(outcome->mutex);
  while (!outcome->done) {
    outcome->done_cv.wait_for(lock, std::chrono::milliseconds(50));
    if (!outcome->done && !cancel_sent && cancelled && cancelled()) {
      cancel_sent = true;
      lock.unlock();
      peer_.Cancel(id);
      lock.lock();
    }
  }
  lock.unlock();
  unregister();
  if (!outcome->result.has_value() && error != nullptr) {
    *error = outcome->error;
  }
  return std::move(outcome->result);
}

void RemoteServerClient::BeginGitMutation() {
  std::lock_guard lock(mutex_);
  ++git_mutations_in_flight_;
}

void RemoteServerClient::EndGitMutation() {
  std::lock_guard lock(mutex_);
  --git_mutations_in_flight_;
  git_required_generation_ = std::max(git_required_generation_, last_git_generation_.load());
}

std::optional<ServerStatus> RemoteServerClient::Status(std::string* error, bool activity) {
  util::JsonObject params;
  if (activity) {
    params["activity"] = util::JsonValue(true);
  }
  const std::optional<util::JsonValue> reply = Call(method::kServerStatus, util::JsonValue(std::move(params)), error);
  if (!reply.has_value()) {
    return std::nullopt;
  }
  return ServerStatusFromJson(*reply);
}

std::optional<ServerTerminals> RemoteServerClient::Terminals(std::string* error) {
  const std::optional<util::JsonValue> reply = Call(method::kTermList, util::JsonValue(util::JsonObject{}), error);
  return reply.has_value() ? TerminalsIn(*reply, error) : std::nullopt;
}

std::optional<ServerTerminals> RemoteServerClient::TerminalsIn(const util::JsonValue& reply, std::string* error) {
  std::optional<ServerTerminals> terminals = ServerTerminalsFromJson(reply["terminals"]);
  if (!terminals.has_value()) {
    *error = "the terminal list is not a list";
  }
  return terminals;
}

std::optional<std::vector<std::string>> RemoteServerClient::Folders(std::string* error) {
  const std::optional<util::JsonValue> reply = Call(method::kTermFolders, util::JsonValue(util::JsonObject{}), error);
  return reply.has_value() ? FoldersIn(*reply, error) : std::nullopt;
}

std::optional<std::vector<std::string>> RemoteServerClient::FoldersIn(const util::JsonValue& reply,
                                                                      std::string* error) {
  std::optional<std::vector<std::string>> folders = FoldersFromJson(reply);
  if (!folders.has_value()) {
    *error = "the folder list is not a list of absolute paths";
  }
  return folders;
}

std::optional<ServerStatus> RemoteServerClient::SubscribeActivity(ActivityHandler changed, std::string* error) {
  {
    std::lock_guard lock(mutex_);
    activity_handler_ = std::make_shared<ActivityHandler>(std::move(changed));
  }
  std::string why;
  const std::optional<util::JsonValue> reply =
      Call(method::kActivitySubscribe, util::JsonValue(util::JsonObject{}), &why);
  if (!reply.has_value()) {
    std::lock_guard lock(mutex_);
    activity_handler_.reset();
    util::SetError(error, why);
    return std::nullopt;
  }
  return ServerStatusFromJson(*reply);
}

void RemoteServerClient::UnsubscribeActivity() {
  {
    std::lock_guard lock(mutex_);
    activity_handler_.reset();
  }
  peer_.Notify(method::kActivityUnsubscribe, util::JsonValue(util::JsonObject{}));
}

std::optional<RemoteServerClient::GitMetadata> RemoteServerClient::QueryGitMetadata(
    const std::filesystem::path& host_root) {
  util::JsonObject params;
  params["root"] = util::JsonValue(host_root.string());
  std::string error;
  const auto reply = Call("git/metadata", util::JsonValue(std::move(params)), &error);
  if (!reply.has_value()) {
    return std::nullopt;
  }
  return GitMetadata{.repository = (*reply)["repository"].AsBool(false),
                     .git_dir = (*reply)["git_dir"].AsString()};
}

}
