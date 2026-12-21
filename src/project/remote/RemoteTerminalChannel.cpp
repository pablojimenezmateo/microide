#include "project/remote/RemoteTerminalChannel.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include "project/remote/RemoteConnection.h"
#include "project/remote/RemotePeer.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "terminal/TerminalHostWire.h"
#include "terminal/TerminalSession.h"

namespace microide::project::remote {
namespace {

constexpr std::size_t kDefaultCreditBytes = 256 * 1024;

util::JsonValue HandleParams(std::uint64_t handle,
                             std::initializer_list<std::pair<const char*, std::uint64_t>> extra = {}) {
  util::JsonObject params;
  params["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
  for (const auto& [key, value] : extra) {
    params[key] = util::JsonValue(static_cast<std::int64_t>(value));
  }
  return util::JsonValue(std::move(params));
}

void PutSize(util::JsonObject& params, std::size_t rows, std::size_t columns) {
  params["rows"] = util::JsonValue(static_cast<std::int64_t>(rows));
  params["columns"] = util::JsonValue(static_cast<std::int64_t>(columns));
}

util::JsonValue AttachParams(std::uint64_t handle, std::size_t rows, std::size_t columns,
                             const std::optional<terminal::TerminalSession::HostResumePoint>& resume) {
  util::JsonObject params;
  params["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
  PutSize(params, rows, columns);
  params[kTermDropsPastScrollback] = util::JsonValue(true);
  if (resume.has_value()) {
    params["screen_top"] = util::JsonValue(static_cast<std::int64_t>(resume->screen_top));
    params["alternate"] = util::JsonValue(resume->alternate);
  }
  return util::JsonValue(std::move(params));
}

std::string_view PlainOutageCause(std::string_view reason) {
  if (reason == kLinkDeadReason) {
    return "it stopped answering";
  }
  if (reason == kUserDisconnectReason) {
    return "you disconnected";
  }
  return "the connection closed";
}

}

std::shared_ptr<RemoteTerminalChannel> RemoteTerminalChannel::Open(
    std::shared_ptr<RemoteServerClient> client,
    const terminal::HostTerminalSource::OpenRequest& request, terminal::TerminalSession& session,
    HostToLocal host_to_local) {
  if (client == nullptr || !client->connected()) {
    return nullptr;
  }
  auto channel =
      std::make_shared<RemoteTerminalChannel>(client, session, std::move(host_to_local), request.host_label);
  session.ReattachHost(channel);
  if (!request.attach.empty()) {
    if (client->hello().daemon_epoch == request.attach.epoch) {
      {
        std::lock_guard lock(channel->mutex_);
        channel->handle_ = request.attach.handle;
        channel->reattach_state_ = terminal::HostReattach::Pending;
        channel->fallback_ = request;
        channel->fallback_->attach = {};
      }
      return channel->SendAttach(client, request.attach.handle, std::nullopt, false)
                 ? channel
                 : nullptr;
    }
    std::lock_guard lock(channel->mutex_);
    channel->reattach_state_ = terminal::HostReattach::ServerRestarted;
  }
  return channel->SendOpen(client, request) ? channel : nullptr;
}

bool RemoteTerminalChannel::SendOpen(const std::shared_ptr<RemoteServerClient>& client,
                                     const terminal::HostTerminalSource::OpenRequest& request) {
  util::JsonObject params;
  if (!request.working_directory.empty()) {
    params["cwd"] = util::JsonValue(request.working_directory.string());
  }
  if (!request.command.empty()) {
    params["command"] = util::JsonValue(request.command);
  }
  if (!request.shell.empty()) {
    util::JsonArray shell;
    for (const std::string& arg : request.shell) {
      shell.push_back(util::JsonValue(arg));
    }
    params["shell"] = util::JsonValue(std::move(shell));
  }
  const GridSize size = SizeToSend();
  PutSize(params, size.rows, size.columns);
  params["scrollback_lines"] = util::JsonValue(static_cast<std::int64_t>(request.scrollback_lines));
  params[kTermDropsPastScrollback] = util::JsonValue(true);
  if (request.credit_bytes != 0) {
    params["credit_bytes"] = util::JsonValue(static_cast<std::int64_t>(request.credit_bytes));
  }
  if (request.prefetch_lines != 0) {
    params["prefetch_lines"] = util::JsonValue(static_cast<std::int64_t>(request.prefetch_lines));
  }
  const std::weak_ptr<RemoteTerminalChannel> weak = weak_from_this();
  const std::weak_ptr<RemoteServerClient> weak_client = client;
  return client->peer().Request(
             method::kTermOpen, util::JsonValue(std::move(params)), Lane::Interactive,
             [weak, weak_client](std::optional<util::JsonValue> result,
                                 std::optional<RemotePeer::RpcError> error) {
               const std::shared_ptr<RemoteServerClient> client = weak_client.lock();
               if (client == nullptr) {
                 return;
               }
               const std::shared_ptr<RemoteTerminalChannel> channel = weak.lock();
               const std::int64_t handle = result.has_value() ? (*result)["handle"].AsInt(0) : 0;
               if (channel == nullptr) {
                 if (handle > 0) {
                   client->peer().Notify(method::kTermClose,
                                         HandleParams(static_cast<std::uint64_t>(handle)));
                 }
                 return;
               }
               if (handle <= 0) {
                 channel->OpenFailed(error.has_value() ? error->message : "the host refused term/open");
                 return;
               }
               channel->Attached(client, static_cast<std::uint64_t>(handle),
                                 static_cast<std::size_t>(
                                     (*result)["credit_bytes"].AsInt(kDefaultCreditBytes)),
                                 false);
             }) != 0;
}

bool RemoteTerminalChannel::FallBackToOpen(const std::shared_ptr<RemoteServerClient>& client) {
  std::optional<terminal::HostTerminalSource::OpenRequest> request;
  {
    std::lock_guard lock(mutex_);
    if (session_ == nullptr || !fallback_.has_value()) {
      return false;
    }
    request.swap(fallback_);
    handle_ = 0;
    reattach_state_ = terminal::HostReattach::Gone;
  }
  if (!SendOpen(client, *request)) {
    OpenFailed("the connection closed");
  }
  return true;
}

std::shared_ptr<RemoteTerminalChannel> RemoteTerminalChannel::Attach(
    std::shared_ptr<RemoteServerClient> client, std::uint64_t handle,
    terminal::TerminalSession& session, HostToLocal host_to_local,
    std::optional<terminal::TerminalSession::HostResumePoint> resume) {
  if (client == nullptr || !client->connected() || handle == 0) {
    return nullptr;
  }
  auto channel = std::make_shared<RemoteTerminalChannel>(client, session, std::move(host_to_local));
  session.ReattachHost(channel);
  {
    std::lock_guard lock(channel->mutex_);
    channel->handle_ = handle;
  }
  return channel->SendAttach(client, handle, resume, false) ? channel : nullptr;
}

void RemoteTerminalChannel::Reattach(std::shared_ptr<RemoteServerClient> client) {
  std::shared_ptr<RemoteServerClient> previous;
  std::uint64_t handle = 0;
  std::optional<terminal::TerminalSession::HostResumePoint> resume;
  bool restarted = false;
  {
    std::lock_guard lock(mutex_);
    if (session_ == nullptr || handle_ == 0 || client == nullptr) {
      return;
    }
    previous = std::exchange(client_, client);
    handle = handle_;
    resume = session_->host_resume_point();
    attached_ = false;
    reattaching_ = false;
    received_bytes_ = 0;
    acked_bytes_ = 0;
    const std::string& before = previous != nullptr ? previous->hello().daemon_epoch : std::string();
    restarted = !before.empty() && before != client->hello().daemon_epoch;
  }
  if (previous != nullptr) {
    previous->UnregisterTerminal(handle);
  }
  if (restarted) {
    Ended(terminal::HostReattach::ServerRestarted, "the host's server restarted");
    return;
  }
  SendAttach(client, handle, resume, true);
}

void RemoteTerminalChannel::Ended(terminal::HostReattach outcome, const std::string& reason) {
  std::lock_guard lock(mutex_);
  handle_ = 0;
  reattach_state_ = outcome;
  if (session_ != nullptr) {
    session_->HostEnded(terminal::HostEnd::TerminalGone, reason);
  }
}

bool RemoteTerminalChannel::SendAttach(
    const std::shared_ptr<RemoteServerClient>& client, std::uint64_t handle,
    const std::optional<terminal::TerminalSession::HostResumePoint>& resume, bool reattach) {
  const GridSize size = SizeToSend();
  const std::weak_ptr<RemoteTerminalChannel> weak = weak_from_this();
  const std::weak_ptr<RemoteServerClient> weak_client = client;
  return client->peer().Request(
             method::kTermAttach, AttachParams(handle, size.rows, size.columns, resume), Lane::Interactive,
             [weak, weak_client, handle, reattach](std::optional<util::JsonValue> result,
                                                   std::optional<RemotePeer::RpcError> error) {
               const std::shared_ptr<RemoteTerminalChannel> channel = weak.lock();
               const std::shared_ptr<RemoteServerClient> client = weak_client.lock();
               if (channel == nullptr || client == nullptr) {
                 return;
               }
               if (!result.has_value()) {
                 if (!reattach && channel->FallBackToOpen(client)) {
                   return;
                 }
                 if (reattach && client->connected()) {
                   channel->Ended(terminal::HostReattach::Gone,
                                  "the host no longer has this terminal (" +
                                      (error.has_value() ? error->message : std::string("refused")) + ")");
                   return;
                 }
                 channel->OpenFailed(error.has_value() ? error->message
                                                       : "the host refused term/attach");
                 return;
               }
               channel->Attached(client, handle, kDefaultCreditBytes, reattach);
             }) != 0;
}

RemoteTerminalChannel::GridSize RemoteTerminalChannel::SizeToSend() {
  std::lock_guard lock(mutex_);
  sent_rows_ = pending_rows_;
  sent_columns_ = pending_columns_;
  return GridSize{.rows = sent_rows_, .columns = sent_columns_};
}

std::optional<std::chrono::milliseconds> RemoteTerminalChannel::RoundTrip() const {
  const std::shared_ptr<RemoteServerClient> client = Client();
  const std::optional<std::int64_t> rtt =
      client != nullptr ? client->peer().rtt_ms() : std::optional<std::int64_t>();
  if (!rtt.has_value()) {
    return std::nullopt;
  }
  return std::chrono::milliseconds(*rtt);
}

std::uint64_t RemoteTerminalChannel::handle() const {
  std::lock_guard lock(mutex_);
  return handle_;
}

std::uint64_t RemoteTerminalChannel::received_bytes() const {
  std::lock_guard lock(mutex_);
  return received_bytes_;
}

terminal::HostIdentity RemoteTerminalChannel::identity() const {
  std::lock_guard lock(mutex_);
  return terminal::HostIdentity{.epoch = handle_ != 0 && client_ != nullptr ? client_->hello().daemon_epoch
                                                                            : std::string(),
                                .handle = handle_};
}

terminal::HostReattach RemoteTerminalChannel::reattach() const {
  std::lock_guard lock(mutex_);
  return reattach_state_;
}

std::shared_ptr<RemoteServerClient> RemoteTerminalChannel::Client() const {
  std::lock_guard lock(mutex_);
  return client_;
}

RemoteTerminalChannel::RemoteTerminalChannel(std::shared_ptr<RemoteServerClient> client,
                                             terminal::TerminalSession& session,
                                             HostToLocal host_to_local, std::string host_label)
    : host_to_local_(std::move(host_to_local)),
      host_label_(std::move(host_label)),
      client_(std::move(client)),
      session_(&session),
      pending_rows_(session.rows()),
      pending_columns_(session.columns()) {}

RemoteTerminalChannel::~RemoteTerminalChannel() { Close(); }

void RemoteTerminalChannel::Attached(const std::shared_ptr<RemoteServerClient>& client,
                                     std::uint64_t handle, std::size_t credit_bytes,
                                     bool reattach) {
  std::string input;
  std::size_t rows = 0;
  std::size_t columns = 0;
  bool resize = false;
  terminal::TerminalColors colors;
  bool claim = false;
  {
    std::lock_guard lock(mutex_);
    if (session_ == nullptr || client_ != client) {
      if (session_ == nullptr && !reattach && !detached_) {
        client->peer().Notify(method::kTermClose, HandleParams(handle));
      }
      return;
    }
    handle_ = handle;
    attached_ = true;
    fallback_.reset();
    const bool reattached = reattach_state_ == terminal::HostReattach::Pending;
    if (reattached) {
      reattach_state_ = terminal::HostReattach::Reattached;
    }
    credit_bytes_ = std::max<std::size_t>(credit_bytes, 4096);
    input.swap(pending_input_);
    if (session_->host_status().detached) {
      input.clear();
    }
    if (!input.empty()) {
      client->peer().SendContent(FrameType::TermInput, handle, input, Lane::Interactive);
    }
    rows = pending_rows_;
    columns = pending_columns_;
    resize = rows != sent_rows_ || columns != sent_columns_;
    sent_rows_ = rows;
    sent_columns_ = columns;
    claim = std::exchange(claim_pending_, false);
    if (reattach) {
      session_->ReattachHost(shared_from_this());
    } else if (reattached) {
      session_->NoteHostReattached();
    }
    colors = session_->Colors();
  }
  auto events = std::make_shared<RemoteServerClient::TerminalEvents>();
  const std::weak_ptr<RemoteTerminalChannel> weak = weak_from_this();
  events->frame = [weak](std::string_view bytes) {
    if (const auto channel = weak.lock()) {
      channel->ApplyFrame(bytes);
    }
  };
  events->lost = [weak](std::string_view reason, std::chrono::steady_clock::time_point last_heard) {
    if (const auto channel = weak.lock()) {
      std::lock_guard lock(channel->mutex_);
      channel->attached_ = false;
      if (channel->session_ != nullptr) {
        channel->session_->HostEnded(terminal::HostEnd::LinkLost, PlainOutageCause(reason), last_heard);
      }
    }
  };
  client->RegisterTerminal(handle, std::move(events));
  if (resize) {
    SendResize(client, handle, rows, columns);
  }
  if (claim) {
    client->peer().Notify(method::kTermClaimSize, HandleParams(handle));
  }
  SendColors(client, handle, colors);
}

void RemoteTerminalChannel::OpenFailed(const std::string& error) {
  std::lock_guard lock(mutex_);
  if (session_ != nullptr) {
    session_->HostEnded(terminal::HostEnd::OpenFailed, "could not open a terminal on the host: " + error);
  }
}

void RemoteTerminalChannel::ApplyFrame(std::string_view bytes) {
  std::optional<terminal::TerminalHostFrame> frame = terminal::DecodeTerminalHostFrame(bytes);
  if (!frame.has_value()) {
    if (const std::shared_ptr<RemoteServerClient> client = Client()) {
      client->peer().Fail("malformed terminal frame");
    }
    return;
  }
  std::lock_guard lock(mutex_);
  if (frame->working_directory.has_value() && !frame->working_directory->empty() &&
      host_to_local_) {
    *frame->working_directory = host_to_local_(*frame->working_directory).string();
  }
  if (host_to_local_) {
    for (terminal::TerminalHostCellExtra& extra : frame->extras) {
      if (extra.uri.starts_with("file:///")) {
        extra.uri = "file://" + host_to_local_(extra.uri.substr(7)).string();
      }
    }
  }
  if (session_ == nullptr) {
    return;
  }
  const bool reset = frame->has(terminal::TerminalHostFrame::kReset);
  const bool consistent = session_->ApplyHostFrame(std::move(*frame));
  received_bytes_ += bytes.size();
  if (received_bytes_ - acked_bytes_ >= credit_bytes_ / 4) {
    acked_bytes_ = received_bytes_;
    client_->peer().Notify(method::kTermAck, HandleParams(handle_, {{"bytes", received_bytes_}}));
  }
  if (reset) {
    reattaching_ = false;
  }
  if (!consistent && !reattaching_) {
    reattaching_ = true;
    received_bytes_ = 0;
    acked_bytes_ = 0;
    client_->peer().Request(method::kTermAttach,
                            AttachParams(handle_, sent_rows_, sent_columns_, std::nullopt),
                            Lane::Interactive,
                            [](std::optional<util::JsonValue>, std::optional<RemotePeer::RpcError>) {});
  }
}

void RemoteTerminalChannel::Send(const terminal::TerminalInputEvent& event) {
  std::string bytes;
  terminal::EncodeTerminalInputEvent(bytes, event);
  std::shared_ptr<RemoteServerClient> client;
  std::uint64_t handle = 0;
  {
    std::lock_guard lock(mutex_);
    if (session_ == nullptr) {
      return;
    }
    if (!attached_) {
      pending_input_ += bytes;
      return;
    }
    client = client_;
    handle = handle_;
  }
  client->peer().SendContent(FrameType::TermInput, handle, bytes, Lane::Interactive);
}

void RemoteTerminalChannel::SendResize(const std::shared_ptr<RemoteServerClient>& client,
                                       std::uint64_t handle, std::size_t rows,
                                       std::size_t columns) {
  client->peer().Notify(method::kTermResize,
                        HandleParams(handle, {{"rows", rows}, {"columns", columns}}));
}

void RemoteTerminalChannel::SendColors(const std::shared_ptr<RemoteServerClient>& client,
                                       std::uint64_t handle, const terminal::TerminalColors& colors) {
  util::JsonObject params;
  params["handle"] = util::JsonValue(static_cast<std::int64_t>(handle));
  params["colors"] = util::JsonValue(terminal::EncodeTerminalColors(colors));
  client->peer().Notify(method::kTermColors, util::JsonValue(std::move(params)));
}

void RemoteTerminalChannel::SetColors(const terminal::TerminalColors& colors) {
  std::shared_ptr<RemoteServerClient> client;
  std::uint64_t handle = 0;
  {
    std::lock_guard lock(mutex_);
    if (session_ == nullptr || !attached_) {
      return;
    }
    client = client_;
    handle = handle_;
  }
  SendColors(client, handle, colors);
}

void RemoteTerminalChannel::ClaimSize() {
  std::shared_ptr<RemoteServerClient> client;
  std::uint64_t handle = 0;
  {
    std::lock_guard lock(mutex_);
    if (session_ == nullptr) {
      return;
    }
    if (!attached_) {
      claim_pending_ = true;
      return;
    }
    client = client_;
    handle = handle_;
  }
  client->peer().Notify(method::kTermClaimSize, HandleParams(handle));
}

void RemoteTerminalChannel::Resize(std::size_t rows, std::size_t columns) {
  std::shared_ptr<RemoteServerClient> client;
  std::uint64_t handle = 0;
  {
    std::lock_guard lock(mutex_);
    if (session_ == nullptr) {
      return;
    }
    pending_rows_ = rows;
    pending_columns_ = columns;
    if (!attached_ || (rows == sent_rows_ && columns == sent_columns_)) {
      return;
    }
    sent_rows_ = rows;
    sent_columns_ = columns;
    client = client_;
    handle = handle_;
  }
  SendResize(client, handle, rows, columns);
}

bool RemoteTerminalChannel::FetchHistory(std::uint64_t before, std::size_t count,
                                         HistoryDone done) {
  std::shared_ptr<RemoteServerClient> client;
  std::uint64_t handle = 0;
  {
    std::lock_guard lock(mutex_);
    if (session_ == nullptr || !attached_) {
      return false;
    }
    client = client_;
    handle = handle_;
  }
  return client->peer().Request(
             "term/scrollback", HandleParams(handle, {{"before", before}, {"count", count}}),
             Lane::Bulk,
             [weak = weak_from_this(), count, done = std::move(done)](std::optional<util::JsonValue> result,
                                                               std::optional<RemotePeer::RpcError>) {
               const auto channel = weak.lock();
               if (!channel) {
                 return;
               }
               std::lock_guard lock(channel->mutex_);
               if (channel->session_ == nullptr) {
                 return;
               }
               std::optional<std::vector<terminal::TerminalLine>> lines;
               std::uint64_t first = 0;
               if (result.has_value() && (*result)["first"].IsInt() && (*result)["first"].AsInt() >= 0) {
                 first = static_cast<std::uint64_t>((*result)["first"].AsInt());
                 lines = terminal::DecodeTerminalLines((*result)["lines"].AsString(), count);
               }
               done(first, lines.has_value() ? std::move(*lines) : std::vector<terminal::TerminalLine>{});
             }) != 0;
}

void RemoteTerminalChannel::Detach() {
  std::shared_ptr<RemoteServerClient> client;
  std::uint64_t handle = 0;
  {
    std::lock_guard lock(mutex_);
    if (session_ == nullptr) {
      return;
    }
    session_ = nullptr;
    detached_ = handle_ != 0;
    client = client_;
    handle = handle_;
  }
  if (handle != 0 && client != nullptr) {
    client->UnregisterTerminal(handle);
    client->peer().Notify(method::kTermDetach, HandleParams(handle));
  }
}

void RemoteTerminalChannel::Close() {
  std::shared_ptr<RemoteServerClient> client;
  std::uint64_t handle = 0;
  {
    std::lock_guard lock(mutex_);
    if (session_ == nullptr) {
      return;
    }
    session_ = nullptr;
    client = client_;
    handle = handle_;
  }
  if (handle != 0 && client != nullptr) {
    client->UnregisterTerminal(handle);
    client->peer().Notify(method::kTermClose, HandleParams(handle));
  }
}

}
