#include "server/TerminalTable.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

#include "platform/ProcessLauncher.h"
#include "project/remote/RemoteProtocol.h"
#include "terminal/TerminalHostInput.h"
#include "util/Log.h"
#include "util/ThreadName.h"
#include "util/ErrorOut.h"

namespace microide::server {
namespace {

constexpr std::size_t kMaxShellArgs = 256;
constexpr std::size_t kMaxShellBytes = 64 * 1024;

template <typename Request>
std::optional<Request> TakeFirst(std::deque<Request>& requests) {
  if (requests.empty()) {
    return std::nullopt;
  }
  std::optional<Request> first = std::move(requests.front());
  requests.pop_front();
  return first;
}

}

TerminalTable::TerminalTable(Sink sink, Limits limits) : sink_(std::move(sink)), limits_(limits) {
  thread_ = std::thread([this]() {
    util::NameCurrentThread("srv-terminals");
    Run();
  });
}

TerminalTable::~TerminalTable() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
  std::map<std::uint64_t, std::shared_ptr<Terminal>> terminals;
  {
    std::lock_guard lock(mutex_);
    terminals.swap(terminals_);
  }
  for (auto& [handle, terminal] : terminals) {
    (void)handle;
    terminal->session.Stop();
  }
}

std::optional<TerminalTable::Size> TerminalTable::ParseSize(const util::JsonValue& params) {
  const util::JsonValue& rows = params["rows"];
  const util::JsonValue& columns = params["columns"];
  const auto in_range = [](const util::JsonValue& value) {
    return value.IsInt() && value.AsInt(0) >= 1 && value.AsInt(0) <= terminal::kMaxHostTerminalDimension;
  };
  if (!in_range(rows) || !in_range(columns)) {
    return std::nullopt;
  }
  return Size{.rows = static_cast<std::size_t>(rows.AsInt(0)),
              .columns = static_cast<std::size_t>(columns.AsInt(0))};
}

std::optional<TerminalTable::OpenRequest> TerminalTable::ParseOpen(const util::JsonValue& params,
                                                                   std::string* error) {
  const auto fail = [&](std::string message) -> std::optional<OpenRequest> {
    util::SetError(error, std::move(message));
    return std::nullopt;
  };
  if (!params.IsObject()) {
    return fail("term/open params must be an object");
  }
  OpenRequest request;
  std::optional<std::string> root = project::remote::RootFromJson(params["root"]);
  if (!root.has_value()) {
    return fail("root must be an absolute path, or empty for a terminal of no workspace");
  }
  request.root = std::move(*root);
  const util::JsonValue& cwd = params["cwd"];
  if (cwd.IsNull()) {
    const char* home = std::getenv("HOME");
    request.cwd = home != nullptr && home[0] == '/' ? home : "/";
  } else if (!cwd.IsString() || cwd.AsString().empty() || cwd.AsString().front() != '/') {
    return fail("cwd must be an absolute path");
  } else {
    request.cwd = cwd.AsString();
  }
  if (const util::JsonValue& command = params["command"]; !command.IsNull()) {
    if (!command.IsString() || command.AsString().size() > kMaxShellBytes) {
      return fail("command must be a string");
    }
    request.command = command.AsString();
  }
  if (const util::JsonValue& shell = params["shell"]; !shell.IsNull()) {
    if (!shell.IsArray() || shell.AsArray().size() > kMaxShellArgs) {
      return fail("shell must be an argv array");
    }
    std::size_t bytes = 0;
    for (const util::JsonValue& arg : shell.AsArray()) {
      if (!arg.IsString() || arg.AsString().find('\0') != std::string::npos) {
        return fail("shell arguments must be strings without NUL");
      }
      bytes += arg.AsString().size();
      request.shell.push_back(arg.AsString());
    }
    if (bytes > kMaxShellBytes) {
      return fail("shell argv too large");
    }
  }
  const std::optional<Size> size = ParseSize(params);
  const std::int64_t scrollback = params["scrollback_lines"].AsInt(2000);
  if (!size.has_value() || scrollback < 1 || scrollback > 1000000) {
    return fail("rows, columns and scrollback_lines must be positive and bounded");
  }
  request.credit_bytes = static_cast<std::size_t>(
      std::clamp<std::int64_t>(params["credit_bytes"].AsInt(0), 0, 16 * 1024 * 1024));
  request.prefetch_lines = static_cast<std::size_t>(
      std::clamp<std::int64_t>(params["prefetch_lines"].AsInt(0), 0, 100000));
  request.drops_past_scrollback = params[project::remote::kTermDropsPastScrollback].AsBool(false);
  request.rows = size->rows;
  request.columns = size->columns;
  request.scrollback_lines = static_cast<std::size_t>(scrollback);
  return request;
}

TerminalTable::Client* TerminalTable::Terminal::LastTypedIn(const std::uint64_t attached_since) {
  Client* last = nullptr;
  for (Client& client : clients) {
    if (client.connection >= attached_since && (last == nullptr || client.written_at > last->written_at)) {
      last = &client;
    }
  }
  return last;
}

TerminalTable::Client* TerminalTable::Terminal::FindClient(std::uint64_t connection) {
  for (Client& client : clients) {
    if (client.connection == connection) {
      return &client;
    }
  }
  return nullptr;
}

void TerminalTable::ApplySharedSizeLocked(Terminal& terminal) {
  std::size_t rows = 0;
  std::size_t columns = 0;
  const Client* sizer = nullptr;
  for (const Client& client : terminal.clients) {
    if (client.rows == 0 || client.columns == 0) {
      continue;
    }
    if (client.sized_at != std::chrono::steady_clock::time_point{} &&
        (sizer == nullptr || client.sized_at > sizer->sized_at)) {
      sizer = &client;
    }
    rows = rows == 0 ? client.rows : std::min(rows, client.rows);
    columns = columns == 0 ? client.columns : std::min(columns, client.columns);
  }
  if (sizer != nullptr) {
    rows = sizer->rows;
    columns = sizer->columns;
  }
  if (rows == 0 || (rows == terminal.session.rows() && columns == terminal.session.columns())) {
    return;
  }
  terminal.session.Resize(rows, columns);
  terminal.output_generation.fetch_add(1, std::memory_order_acq_rel);
}

TerminalTable::OpenResult TerminalTable::Open(std::uint64_t connection, OpenRequest request) {
  auto terminal = std::make_shared<Terminal>();
  {
    std::lock_guard lock(mutex_);
    if (terminals_.size() >= limits_.max_terminals) {
      return OpenResult{.error = "too many terminals on this host"};
    }
    terminal->handle = next_handle_++;
    terminal->credit_bytes =
        request.credit_bytes != 0 ? std::max<std::size_t>(request.credit_bytes, 16 * 1024)
                                  : limits_.credit_bytes;
    terminal->prefetch_lines =
        request.prefetch_lines != 0 ? request.prefetch_lines : limits_.prefetch_lines;
    terminal->root = std::move(request.root);
    terminal->clients.push_back(
        Client{.connection = connection, .rows = request.rows, .columns = request.columns});
    terminal->clients.back().builder.set_drops_past_scrollback(request.drops_past_scrollback);
  }
  Terminal* raw = terminal.get();
  terminal->session.SetOutputObserver([this, raw]() {
    raw->output_generation.fetch_add(1, std::memory_order_acq_rel);
    Notify();
  });
  terminal->session.SetMaxScrollbackLines(request.scrollback_lines);
  std::vector<std::string> environment;
  {
    std::lock_guard lock(mutex_);
    environment = shell_environment_;
  }
  environment.push_back("MICROIDE_TERMINAL_HANDLE=" + std::to_string(terminal->handle));
  if (!terminal->session.StartArgv(platform::LocalProcessLauncher(), request.cwd, request.command,
                                   std::move(request.shell), {}, std::move(environment))) {
    terminal->session.Stop();
    return OpenResult{.error = "could not start a shell in " + request.cwd};
  }
  terminal->session.Resize(request.rows, request.columns);
  const std::uint64_t handle = terminal->handle;
  const std::size_t credit = terminal->credit_bytes;
  {
    std::lock_guard lock(mutex_);
    terminals_.emplace(handle, std::move(terminal));
  }
  Notify();
  return OpenResult{.handle = handle, .credit_bytes = credit};
}

void TerminalTable::SetShellEnvironment(std::vector<std::string> environment) {
  std::lock_guard lock(mutex_);
  shell_environment_ = std::move(environment);
}

bool TerminalTable::RequestOpenUrl(std::uint64_t handle, std::string url) {
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end() || it->second->clients.empty()) {
      return false;
    }
    Client& target = *it->second->LastTypedIn();
    if (target.open_urls.size() >= limits_.max_pending_requests) {
      return false;
    }
    target.open_urls.push_back(std::move(url));
  }
  Notify();
  return true;
}

std::uint64_t TerminalTable::RequestEdit(std::uint64_t handle, terminal::TerminalHostEdit edit,
                                         const std::uint64_t attached_since) {
  std::uint64_t connection = 0;
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end() || it->second->LastTypedIn(attached_since) == nullptr) {
      return 0;
    }
    Client& target = *it->second->LastTypedIn(attached_since);
    if (target.edits.size() >= limits_.max_pending_requests) {
      return 0;
    }
    target.edits.push_back(std::move(edit));
    connection = target.connection;
  }
  Notify();
  return connection;
}

std::optional<std::size_t> TerminalTable::Attach(std::uint64_t connection, std::uint64_t handle, Size size,
                                                 bool drops_past_scrollback, std::optional<Resume> resume) {
  std::size_t credit_bytes = 0;
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end()) {
      return std::nullopt;
    }
    Terminal& terminal = *it->second;
    credit_bytes = terminal.credit_bytes;
    Client* client = terminal.FindClient(connection);
    if (client == nullptr) {
      client = &terminal.clients.emplace_back();
    }
    *client = Client{.connection = connection,
                     .rows = size.rows,
                     .columns = size.columns,
                     .open_urls = std::move(client->open_urls),
                     .edits = std::move(client->edits)};
    if (resume.has_value()) {
      client->builder.Resume(resume->screen_top, resume->alternate);
    } else {
      client->builder.Reset();
    }
    client->builder.set_drops_past_scrollback(drops_past_scrollback);
    client->seen_generation = 0;
    ApplySharedSizeLocked(terminal);
  }
  Notify();
  return credit_bytes;
}

void TerminalTable::Input(std::uint64_t connection, std::uint64_t handle,
                          const std::vector<terminal::TerminalInputEvent>& events) {
  std::shared_ptr<Terminal> terminal;
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end() || events.empty() || it->second->FindClient(connection) == nullptr) {
      return;
    }
    terminal = it->second;
  }
  terminal::TerminalSession& session = terminal->session;
  {
    std::lock_guard lock(mutex_);
    if (Client* client = terminal->FindClient(connection)) {
      client->written_seq = std::max(client->written_seq, events.back().seq);
      client->written_at = std::chrono::steady_clock::now();
      client->sized_at = client->written_at;
      if (terminal->clients.size() > 1) {
        ApplySharedSizeLocked(*terminal);
      }
      client->written_generation = terminal->output_generation.load(std::memory_order_acquire);
      client->written_output = session.OutputCount();
    }
  }
  for (const terminal::TerminalInputEvent& event : events) {
    terminal::ApplyHostInput(session, event);
  }
  Notify();
}

void TerminalTable::Resize(std::uint64_t connection, std::uint64_t handle, std::size_t rows,
                           std::size_t columns) {
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end()) {
      return;
    }
    Client* client = it->second->FindClient(connection);
    if (client == nullptr) {
      return;
    }
    client->rows = std::clamp<std::size_t>(rows, 1, terminal::kMaxHostTerminalDimension);
    client->columns = std::clamp<std::size_t>(columns, 1, terminal::kMaxHostTerminalDimension);
    ApplySharedSizeLocked(*it->second);
  }
  Notify();
}

void TerminalTable::ClaimSize(std::uint64_t connection, std::uint64_t handle) {
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end()) {
      return;
    }
    Client* client = it->second->FindClient(connection);
    if (client == nullptr) {
      return;
    }
    client->sized_at = std::chrono::steady_clock::now();
    ApplySharedSizeLocked(*it->second);
  }
  Notify();
}

void TerminalTable::SetColors(std::uint64_t connection, std::uint64_t handle,
                              const terminal::TerminalColors& colors) {
  std::shared_ptr<Terminal> terminal;
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end() || it->second->FindClient(connection) == nullptr) {
      return;
    }
    terminal = it->second;
  }
  terminal->session.SetColors(colors);
}

void TerminalTable::Ack(std::uint64_t connection, std::uint64_t handle,
                        std::uint64_t received_bytes) {
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end()) {
      return;
    }
    Client* client = it->second->FindClient(connection);
    if (client == nullptr) {
      return;
    }
    client->acked_bytes = std::clamp(received_bytes, client->acked_bytes, client->sent_bytes);
  }
  Notify();
}

bool TerminalTable::History(std::uint64_t handle, std::uint64_t before, std::size_t count,
                            std::uint64_t* first, std::vector<terminal::TerminalLine>& lines) {
  std::shared_ptr<Terminal> terminal;
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end()) {
      return false;
    }
    terminal = it->second;
  }
  *first = terminal->session.CaptureHostHistory(before, count, lines);
  return true;
}

void TerminalTable::End(std::uint64_t connection, std::uint64_t handle) {
  std::shared_ptr<Terminal> terminal;
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end()) {
      return;
    }
    terminal = it->second;
    (void)RemoveClientLocked(*terminal, connection);
    if (terminal->clients.empty()) {
      terminals_.erase(it);
    }
  }
  terminal->session.Stop();
  terminal->output_generation.fetch_add(1, std::memory_order_acq_rel);
  Notify();
}

bool TerminalTable::RemoveClientLocked(Terminal& terminal, std::uint64_t connection) {
  const auto removed = std::erase_if(terminal.clients, [connection](const Client& client) {
    return client.connection == connection;
  });
  if (removed == 0) {
    return false;
  }
  ApplySharedSizeLocked(terminal);
  return true;
}

void TerminalTable::Detach(std::uint64_t connection, std::uint64_t handle, bool end_if_last) {
  std::shared_ptr<Terminal> ended;
  bool resized = false;
  {
    std::lock_guard lock(mutex_);
    const auto it = terminals_.find(handle);
    if (it == terminals_.end()) {
      return;
    }
    resized = RemoveClientLocked(*it->second, connection);
    if (end_if_last && it->second->clients.empty()) {
      ended = std::move(it->second);
      terminals_.erase(it);
    }
  }
  if (ended != nullptr) {
    ended->session.Stop();
    return;
  }
  if (resized) {
    Notify();
  }
}

void TerminalTable::Detach(std::uint64_t connection) {
  bool resized = false;
  {
    std::lock_guard lock(mutex_);
    for (auto& [handle, terminal] : terminals_) {
      (void)handle;
      resized = RemoveClientLocked(*terminal, connection) || resized;
    }
  }
  if (resized) {
    Notify();
  }
}

std::vector<TerminalTable::Listing> TerminalTable::List() const {
  std::lock_guard lock(mutex_);
  std::vector<Listing> list;
  list.reserve(terminals_.size());
  for (const auto& [handle, terminal] : terminals_) {
    list.push_back(Listing{.handle = handle,
                           .root = terminal->root,
                           .cwd = terminal->session.reported_working_directory().string(),
                           .clients = terminal->clients.size(),
                           .exited = !terminal->session.running(),
                           .pid = terminal->session.child_process_id(),
                           .scrollback_lines = terminal->session.LineCount()});
  }
  return list;
}

std::size_t TerminalTable::LiveCount() const {
  std::lock_guard lock(mutex_);
  return terminals_.size();
}

void TerminalTable::Notify() {
  {
    std::lock_guard lock(mutex_);
    woken_ = true;
  }
  wake_.notify_one();
}

void TerminalTable::Run() {
  using Clock = std::chrono::steady_clock;
  struct Outgoing {
    std::uint64_t connection = 0;
    std::uint64_t handle = 0;
    std::string wire;
  };
  struct Due {
    std::shared_ptr<Terminal> terminal;
    std::uint64_t connection = 0;
  };
  std::vector<Outgoing> outgoing;
  std::vector<Due> due;
  terminal::TerminalSession::HostCapture capture;
  terminal::TerminalHostFrame frame;
  std::unique_lock lock(mutex_);
  while (!stop_) {
    const Clock::time_point now = Clock::now();
    std::optional<Clock::time_point> next_wake;
    const auto wake_at = [&](Clock::time_point when) {
      next_wake = next_wake ? std::min(*next_wake, when) : when;
    };
    const auto echo_due = [&](const Terminal& terminal, const Client& client) {
      if (client.written_seq <= client.echo_ack) {
        return false;
      }
      if (terminal.output_generation.load(std::memory_order_acquire) > client.written_generation) {
        return true;
      }
      return now - client.written_at >= limits_.echo_timeout && !terminal.session.HasUnreadOutput();
    };
    due.clear();
    for (auto& [handle, terminal] : terminals_) {
      (void)handle;
      const std::uint64_t generation = terminal->output_generation.load(std::memory_order_acquire);
      for (Client& client : terminal->clients) {
        const bool echo = echo_due(*terminal, client);
        if (client.written_seq > client.echo_ack && !echo) {
          wake_at(std::max(client.written_at + limits_.echo_timeout, now + limits_.frame_interval));
        }
        if (client.seen_generation == generation && !echo && !client.signal_pending()) {
          continue;
        }
        const std::uint64_t in_flight = client.sent_bytes - client.acked_bytes;
        const auto interval = in_flight > terminal->credit_bytes / 2 ? limits_.congested_interval
                                                                   : limits_.frame_interval;
        if (now - client.last_sent < interval) {
          wake_at(client.last_sent + interval);
          continue;
        }
        due.push_back(Due{.terminal = terminal, .connection = client.connection});
      }
    }

    for (const Due& item : due) {
      Terminal& terminal = *item.terminal;
      Client* client = terminal.FindClient(item.connection);
      if (client == nullptr) {
        continue;
      }
      const bool unanswered = client->written_seq > client->echo_ack;
      const bool timed_out = unanswered && now - client->written_at >= limits_.echo_timeout &&
                             !terminal.session.HasUnreadOutput();
      client->seen_generation = terminal.output_generation.load(std::memory_order_acquire);
      terminal.session.CaptureForHost(
          client->builder.capture_from(),
          client->builder.capture_lines_before_screen(terminal.prefetch_lines),
          client->builder.program_status_generation(), capture);
      const bool answered = unanswered && capture.output_count > client->written_output;
      const std::uint64_t echo_ack = answered || timed_out ? client->written_seq : client->echo_ack;
      terminal::TerminalHostFrame& header = capture.header;
      if (header.has(terminal::TerminalHostFrame::kBell) || header.clipboard || header.notification) {
        for (Client& other : terminal.clients) {
          other.bell = other.bell || header.has(terminal::TerminalHostFrame::kBell);
          if (header.clipboard) {
            other.clipboard = header.clipboard;
          }
          if (header.notification) {
            other.notification = header.notification;
          }
        }
        header.flags &= static_cast<std::uint16_t>(~terminal::TerminalHostFrame::kBell);
        header.clipboard.reset();
        header.notification.reset();
      }
      if (echo_ack == client->echo_ack && !client->signal_pending() &&
          client->builder.UpToDate(capture)) {
        continue;
      }
      const std::uint64_t in_flight = client->sent_bytes - client->acked_bytes;
      const std::size_t budget = in_flight >= terminal.credit_bytes
                                     ? 0
                                     : terminal.credit_bytes - static_cast<std::size_t>(in_flight);
      client->builder.Build(capture, budget, frame);
      frame.echo_ack = echo_ack;
      if (client->bell) {
        frame.flags |= terminal::TerminalHostFrame::kBell;
      }
      frame.clipboard = std::move(client->clipboard);
      frame.notification = std::move(client->notification);
      frame.open_url = TakeFirst(client->open_urls);
      frame.edit = TakeFirst(client->edits);
      client->bell = false;
      client->clipboard.reset();
      client->notification.reset();
      client->echo_ack = echo_ack;
      Outgoing out{.connection = client->connection, .handle = terminal.handle};
      terminal::EncodeTerminalHostFrame(out.wire, frame);
      client->sent_bytes += out.wire.size();
      client->last_sent = now;
      outgoing.push_back(std::move(out));
    }

    if (!outgoing.empty()) {
      lock.unlock();
      for (const Outgoing& out : outgoing) {
        sink_.frame(out.connection, out.handle, out.wire);
      }
      outgoing.clear();
      lock.lock();
      continue;
    }
    if (woken_) {
      woken_ = false;
      continue;
    }
    if (next_wake) {
      wake_.wait_until(lock, *next_wake, [this] { return stop_ || woken_; });
    } else {
      wake_.wait(lock, [this] { return stop_ || woken_; });
    }
    woken_ = false;
  }
}

}
