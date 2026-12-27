#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

#include "project/remote/LinkHeartbeat.h"
#include "project/remote/RemoteFrame.h"
#include "project/remote/RemoteFrameTransport.h"
#include "project/remote/RemoteProtocol.h"
#include "util/JsonValue.h"

namespace microide::project::remote {

inline constexpr std::string_view kLinkDeadReason = "link dead: no answer to three pings";
inline constexpr std::string_view kUserDisconnectReason = "disconnected";

class RemotePeer {
 public:
  static constexpr std::size_t kMaxPendingIncoming = 4096;
  struct RpcError {
    std::int64_t code = 0;
    std::string message;
  };
  using ResponseHandler =
      std::function<void(std::optional<util::JsonValue> result, std::optional<RpcError> error)>;
  using RequestHandler = std::function<void(std::uint64_t id, const util::JsonValue& params)>;
  using NotificationHandler = std::function<void(std::uint64_t id, const util::JsonValue& params)>;
  using ContentHandler = std::function<void(FrameType type, std::uint64_t handle, std::string bytes)>;

  struct TeardownLimits {
    std::chrono::milliseconds stall{500};
    std::chrono::milliseconds total{5000};
  };

  struct Options {
    RemoteFrameTransport::Options transport;
    bool send_pings = false;
    LinkHeartbeat::Config heartbeat;
    TeardownLimits teardown;
  };

  RemotePeer() = default;
  ~RemotePeer();
  RemotePeer(const RemotePeer&) = delete;
  RemotePeer& operator=(const RemotePeer&) = delete;

  void OnRequest(std::string_view method, RequestHandler handler);
  void OnNotification(std::string_view method, NotificationHandler handler);
  void OnContent(ContentHandler handler);
  void OnCancel(std::function<void(std::uint64_t id)> handler);
  void OnClosed(std::function<void(std::string_view reason)> handler);
  void OnDispatch(std::function<void(std::string_view method)> handler);
  void Admit(const Admission& admission) { admission_ = admission; }
  std::uint64_t dropped_unadmitted() const { return dropped_unadmitted_.load(std::memory_order_relaxed); }

  [[nodiscard]] bool Start(int read_fd, int write_fd, Options options);
  void Stop();
  void Fail(std::string_view reason) { transport_.Fail(reason); }
  bool closed() const { return transport_.closed(); }
  std::size_t unwritten() const { return transport_.unwritten(); }
  bool OnIoThread() const { return transport_.OnIoThread(); }
  bool Flush(std::chrono::milliseconds stall, std::chrono::milliseconds limit) {
    return transport_.Flush(stall, limit);
  }
  [[nodiscard]] bool AwaitSendRoom(std::uint64_t request_id, std::size_t max_unwritten);
  bool FlushForTeardown(std::optional<std::chrono::steady_clock::time_point> give_up_at = std::nullopt) {
    return Flush(teardown_.stall, TeardownLimitBefore(give_up_at, std::chrono::steady_clock::now()));
  }
  std::chrono::milliseconds TeardownLimitBefore(std::optional<std::chrono::steady_clock::time_point> give_up_at,
                                                std::chrono::steady_clock::time_point now) const {
    if (!give_up_at.has_value()) {
      return teardown_.total;
    }
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(*give_up_at - now);
    return std::clamp(left, std::chrono::milliseconds(0), teardown_.total);
  }
  void FailAfterFlush(std::string_view reason) {
    (void)FlushForTeardown();
    Fail(reason);
  }

  std::uint64_t Request(std::string_view method, const util::JsonValue& params, Lane lane,
                        ResponseHandler handler);
  std::uint64_t Request(std::string_view method, const util::JsonValue& params, Lane lane,
                        ResponseHandler handler,
                        const std::function<void(std::uint64_t id)>& before_send);
  bool Cancel(std::uint64_t id);
  bool Notify(std::string_view method, const util::JsonValue& params,
              Lane lane = Lane::Interactive, std::uint64_t id = 0);
  bool Reply(std::uint64_t id, const util::JsonValue& result, Lane lane = Lane::Interactive);
  bool ReplyError(std::uint64_t id, std::int64_t code, std::string_view message);
  bool SendContent(FrameType type, std::uint64_t handle, std::string_view bytes,
                   Lane lane = Lane::Interactive);

  bool IsCancelled(std::uint64_t id) const;
  std::size_t pending_request_count() const;
  std::optional<std::int64_t> rtt_ms() const;
  std::chrono::steady_clock::time_point last_heard() const;
  std::size_t bulk_window() const { return transport_.bulk_window(); }
  void SetFixedBulkWindow(std::size_t bytes) { transport_.SetFixedBulkWindow(bytes); }

 private:
  void HandleFrame(Frame frame);
  [[nodiscard]] bool TakeIncoming(std::uint64_t id);
  bool Admitted(std::string_view method) const;
  bool Admitted(FrameType content) const;
  void HandleClosed(std::string_view reason, bool report);
  std::chrono::milliseconds HandleTick();
  bool SendControl(FrameType type, Lane lane, std::uint64_t id, const util::JsonValue& body);

  std::map<std::string, RequestHandler, std::less<>> request_handlers_;
  std::map<std::string, NotificationHandler, std::less<>> notification_handlers_;
  ContentHandler content_handler_;
  std::function<void(std::uint64_t)> cancel_handler_;
  std::function<void(std::string_view)> closed_handler_;
  std::function<void(std::string_view)> dispatch_handler_;
  std::optional<Admission> admission_;
  std::atomic<std::uint64_t> dropped_unadmitted_{0};

  RemoteFrameTransport transport_;
  bool send_pings_ = false;
  TeardownLimits teardown_;
  std::chrono::steady_clock::time_point epoch_ = std::chrono::steady_clock::now();
  std::atomic<std::chrono::steady_clock::rep> last_heard_since_epoch_{0};

  mutable std::mutex mutex_;
  std::uint64_t next_request_id_ = 1;
  struct PendingRequest {
    ResponseHandler handler;
    bool heartbeat = false;
    bool sent = false;
  };
  std::map<std::uint64_t, PendingRequest> pending_;
  std::unordered_set<std::uint64_t> incoming_in_flight_;
  std::unordered_set<std::uint64_t> incoming_cancelled_;
  LinkHeartbeat heartbeat_;
  bool closed_ = false;

  std::uint64_t SendRequest(std::string_view method, const util::JsonValue& params, Lane lane,
                            ResponseHandler handler,
                            const std::function<void(std::uint64_t id)>& before_send, bool heartbeat);
};

}
