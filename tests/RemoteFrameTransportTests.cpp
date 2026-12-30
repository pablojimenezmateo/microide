#include "TestSupport.h"
#include "support/DelayRelay.h"

#include "project/remote/RemoteFrame.h"
#include "project/remote/RemoteFrameTransport.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

namespace microide::tests {
namespace {

using project::remote::AppendFrame;
using project::remote::Frame;
using project::remote::FrameDecoder;
using project::remote::FrameType;
using project::remote::Lane;
using project::remote::RemoteFrameTransport;

struct SocketPair {
  int a = -1;
  int b = -1;
  SocketPair() {
    int fds[2] = {-1, -1};
    Expect(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0, "socketpair");
    a = fds[0];
    b = fds[1];
  }
};

struct Inbox {
  std::mutex mutex;
  std::vector<Frame> frames;
  std::atomic<int> closes{0};
  std::string close_reason;

  RemoteFrameTransport::Callbacks Callbacks() {
    return RemoteFrameTransport::Callbacks{
        .on_frame =
            [this](Frame frame) {
              std::lock_guard lock(mutex);
              frames.push_back(std::move(frame));
            },
        .on_closed =
            [this](std::string_view reason) {
              {
                std::lock_guard lock(mutex);
                close_reason = std::string(reason);
              }
              closes.fetch_add(1);
            },
    };
  }
  std::size_t Count() {
    std::lock_guard lock(mutex);
    return frames.size();
  }
};

std::vector<Frame> ReadRawFrames(int fd, FrameDecoder& decoder, std::size_t want,
                                 std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
  std::vector<Frame> frames;
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (frames.size() < want && std::chrono::steady_clock::now() < deadline) {
    pollfd pfd{fd, POLLIN, 0};
    if (::poll(&pfd, 1, 50) <= 0) {
      continue;
    }
    char buffer[65536];
    const ssize_t n = ::read(fd, buffer, sizeof(buffer));
    if (n <= 0) {
      break;
    }
    decoder.Feed(std::string_view(buffer, static_cast<std::size_t>(n)));
    while (std::optional<Frame> frame = decoder.Next()) {
      frames.push_back(std::move(*frame));
    }
  }
  return frames;
}

std::string AckPayload(std::uint64_t bytes, std::uint64_t received_us) {
  std::string payload;
  for (const std::uint64_t value : {bytes, received_us}) {
    for (int i = 0; i < 8; ++i) {
      payload.push_back(static_cast<char>((value >> (8 * i)) & 0xffu));
    }
  }
  return payload;
}

constexpr int ChunksFor(double bytes) {
  return static_cast<int>(bytes / RemoteFrameTransport::kMaxBulkChunkBytes);
}

void WriteAll(int fd, const std::string& bytes) {
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const ssize_t n = ::write(fd, bytes.data() + offset, bytes.size() - offset);
    if (n > 0) {
      offset += static_cast<std::size_t>(n);
    } else if (n < 0 && errno != EINTR && errno != EAGAIN) {
      break;
    }
  }
}

void TestFramesRoundTripBetweenTwoTransports() {
  SocketPair pair;
  Inbox inbox_a;
  Inbox inbox_b;
  RemoteFrameTransport a;
  RemoteFrameTransport b;
  Expect(a.Start(pair.a, pair.a, inbox_a.Callbacks()), "start a");
  Expect(b.Start(pair.b, pair.b, inbox_b.Callbacks()), "start b");
  for (int i = 0; i < 200; ++i) {
    const Lane lane = i % 3 == 0 ? Lane::Bulk : Lane::Interactive;
    Expect(a.Send(i % 2 == 0 ? FrameType::ProcStdout : FrameType::Notification, lane,
                  static_cast<std::uint64_t>(i), std::string(static_cast<std::size_t>(i) * 97, 'q')),
           "send");
  }
  Expect(WaitUntil([&]() { return inbox_b.Count() == 200; }, std::chrono::seconds(5)),
         "every frame arrives");
  std::lock_guard lock(inbox_b.mutex);
  std::uint64_t last_interactive = 0;
  std::uint64_t last_bulk = 0;
  bool first_interactive = true;
  bool first_bulk = true;
  for (const Frame& frame : inbox_b.frames) {
    Expect(frame.type != FrameType::Ack, "acks are transport-internal");
    Expect(frame.payload == std::string(static_cast<std::size_t>(frame.id) * 97, 'q'),
           "payload intact");
    std::uint64_t& last = frame.lane == Lane::Bulk ? last_bulk : last_interactive;
    bool& first = frame.lane == Lane::Bulk ? first_bulk : first_interactive;
    Expect(first || frame.id > last, "per-lane order is preserved");
    first = false;
    last = frame.id;
  }
  Expect(inbox_a.closes.load() == 0 && inbox_b.closes.load() == 0, "nobody closed");
}

void TestInteractiveOvertakesABulkBacklog() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport sender;
  RemoteFrameTransport::Options options;
  options.bulk_window_initial = 256 * 1024;
  Expect(sender.Start(pair.a, pair.a, inbox.Callbacks(), options), "start");
  const std::string chunk(RemoteFrameTransport::kMaxBulkChunkBytes, 'b');
  for (int i = 0; i < 800; ++i) {
    Expect(sender.Send(FrameType::ProcStdout, Lane::Bulk, 1, chunk), "queue bulk");
  }
  Expect(sender.Send(FrameType::Notification, Lane::Interactive, 42, "keystroke"),
         "queue the keystroke");

  FrameDecoder raw;
  std::vector<Frame> received;
  while (true) {
    std::vector<Frame> more = ReadRawFrames(pair.b, raw, 1, std::chrono::seconds(5));
    Expect(!more.empty(), "frames keep arriving until the keystroke");
    bool found = false;
    for (Frame& frame : more) {
      found = found || frame.id == 42;
      received.push_back(std::move(frame));
    }
    if (found) {
      break;
    }
  }
  std::size_t bulk_before = 0;
  for (const Frame& frame : received) {
    if (frame.id == 42) {
      break;
    }
    bulk_before += frame.payload.size();
  }
  Expect(bulk_before <= options.bulk_window_initial + RemoteFrameTransport::kMaxBulkChunkBytes,
         "at most one window of bulk went ahead of the keystroke (" + std::to_string(bulk_before) +
             " bytes)");

  std::size_t bulk_total = 0;
  for (const Frame& frame : received) {
    bulk_total += frame.id == 42 ? 0 : frame.payload.size();
  }
  const std::vector<Frame> stalled = ReadRawFrames(pair.b, raw, 1, std::chrono::milliseconds(200));
  for (const Frame& frame : stalled) {
    bulk_total += frame.payload.size();
  }
  Expect(bulk_total <= options.bulk_window_initial + RemoteFrameTransport::kMaxBulkChunkBytes,
         "bulk stops at the window without acks");

  std::string ack;
  AppendFrame(ack, FrameType::Ack, Lane::Interactive, 0, AckPayload(bulk_total, 1));
  WriteAll(pair.b, ack);
  Expect(!ReadRawFrames(pair.b, raw, 1).empty(), "an ack releases the next window");
  Expect(inbox.closes.load() == 0, "and the transport is healthy");
}

void TestBulkWindowSettlesAtTheBandwidthDelayProduct() {
  SocketPair pair;
  constexpr auto kRtt = std::chrono::milliseconds(40);
  constexpr double kBytesPerSecond = 12'500'000.0;
  DelayRelay relay(pair.b, kRtt, static_cast<std::uint64_t>(kBytesPerSecond));
  Inbox sender_inbox;
  Inbox receiver_inbox;
  RemoteFrameTransport sender;
  RemoteFrameTransport receiver;
  Expect(sender.Start(pair.a, pair.a, sender_inbox.Callbacks(), {}), "start the sender");
  const int far = relay.TakeClientFd();
  Expect(receiver.Start(far, far, receiver_inbox.Callbacks(), {}), "start the receiver");
  const std::string chunk(RemoteFrameTransport::kMaxBulkChunkBytes, 'b');
  constexpr int kChunks = ChunksFor(12.5 * 1024 * 1024);
  const TimingWindow timing;
  for (int i = 0; i < kChunks; ++i) {
    Expect(sender.Send(FrameType::ProcStdout, Lane::Bulk, 1, chunk), "queue bulk");
  }
  Expect(WaitUntil([&] { return receiver_inbox.Count() == kChunks; }, std::chrono::seconds(30),
                   std::chrono::milliseconds(5)),
         "everything arrives");
  const double seconds = std::chrono::duration<double>(timing.Elapsed()).count();
  const double throughput = kChunks * static_cast<double>(chunk.size()) / seconds;
  const double window = static_cast<double>(sender.bulk_window());
  const double product = kBytesPerSecond * std::chrono::duration<double>(kRtt).count();
  const double base = std::chrono::duration<double>(sender.base_rtt()).count();
  const double rule = RemoteFrameTransport::BulkWindowTarget(sender.bulk_bandwidth(), sender.base_rtt());
  Expect(base > 0.0 && std::abs(window - std::clamp(rule, 64.0 * 1024, 1024.0 * 1024)) < window * 0.005,
         "the window follows bandwidth x (base RTT + allowance): window " + std::to_string(window) +
             ", rule " + std::to_string(rule));
  if (timing.Trustworthy() && base < 2 * std::chrono::duration<double>(kRtt).count()) {
    Expect(throughput > kBytesPerSecond * 0.75,
           "the link stays full: " + std::to_string(throughput / 1e6) + " MB/s");
    Expect(window >= product * 0.98 && window <= product + kBytesPerSecond * 0.015,
           "the window is the bandwidth-delay product plus a few ms of queue: window " +
               std::to_string(window) + ", product " + std::to_string(product));
  }
}

void TestBulkWindowClimbsBackFromItsFloor() {
  SocketPair pair;
  constexpr auto kRtt = std::chrono::milliseconds(40);
  constexpr double kBytesPerSecond = 12'500'000.0;
  DelayRelay relay(pair.b, kRtt, 500'000);
  Inbox sender_inbox;
  Inbox receiver_inbox;
  RemoteFrameTransport sender;
  RemoteFrameTransport receiver;
  Expect(sender.Start(pair.a, pair.a, sender_inbox.Callbacks(), {}), "start the sender");
  const int far = relay.TakeClientFd();
  Expect(receiver.Start(far, far, receiver_inbox.Callbacks(), {}), "start the receiver");
  const std::string chunk(RemoteFrameTransport::kMaxBulkChunkBytes, 'b');
  constexpr int kSlowChunks = ChunksFor(1.5 * 1024 * 1024);
  for (int i = 0; i < kSlowChunks; ++i) {
    Expect(sender.Send(FrameType::ProcStdout, Lane::Bulk, 1, chunk), "queue bulk");
  }
  Expect(WaitUntil([&] { return receiver_inbox.Count() >= kSlowChunks - 2; }, std::chrono::seconds(30),
                   std::chrono::milliseconds(5)),
         "the slow stretch is carried");
  const std::size_t slow_window = sender.bulk_window();
  relay.SetBytesPerSecond(static_cast<std::uint64_t>(kBytesPerSecond));
  constexpr int kFastChunks = ChunksFor(12.5 * 1024 * 1024);
  const TimingWindow timing;
  for (int i = 0; i < kFastChunks; ++i) {
    Expect(sender.Send(FrameType::ProcStdout, Lane::Bulk, 1, chunk), "queue bulk");
  }
  Expect(WaitUntil([&] { return receiver_inbox.Count() == kSlowChunks + kFastChunks; },
                   std::chrono::seconds(60), std::chrono::milliseconds(5)),
         "everything arrives");
  const double seconds = std::chrono::duration<double>(timing.Elapsed()).count();
  const double throughput = kFastChunks * static_cast<double>(chunk.size()) / seconds;
  if (timing.Trustworthy()) {
    Expect(throughput > kBytesPerSecond * 0.5,
           "the window climbs back with the link: " + std::to_string(throughput / 1e6) + " MB/s, window " +
               std::to_string(sender.bulk_window()) + " (it was " + std::to_string(slow_window) +
               " on the slow link)");
  }
}

void TestBulkBandwidthIgnoresCompressedAcks() {
  SocketPair pair;
  constexpr auto kRtt = std::chrono::milliseconds(40);
  constexpr double kBytesPerSecond = 12'500'000.0;
  DelayRelay relay(pair.b, kRtt, static_cast<std::uint64_t>(kBytesPerSecond));
  Inbox sender_inbox;
  Inbox receiver_inbox;
  RemoteFrameTransport sender;
  RemoteFrameTransport receiver;
  Expect(sender.Start(pair.a, pair.a, sender_inbox.Callbacks(), {}), "start the sender");
  const int far = relay.TakeClientFd();
  Expect(receiver.Start(far, far, receiver_inbox.Callbacks(), {}), "start the receiver");
  const std::string chunk(RemoteFrameTransport::kMaxBulkChunkBytes, 'b');
  constexpr int kChunks = ChunksFor(12.5 * 1024 * 1024);
  for (int i = 0; i < kChunks; ++i) {
    Expect(sender.Send(FrameType::ProcStdout, Lane::Bulk, 1, chunk), "queue bulk");
  }
  Expect(WaitUntil([&] { return receiver_inbox.Count() >= kChunks / 4; }, std::chrono::seconds(30),
                   std::chrono::milliseconds(1)),
         "the transfer is under way");
  relay.SetClientStalled(true);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  relay.SetClientStalled(false);
  double peak = 0.0;
  Expect(WaitUntil(
             [&] {
               peak = std::max(peak, sender.bulk_bandwidth());
               return receiver_inbox.Count() == kChunks;
             },
             std::chrono::seconds(30), std::chrono::milliseconds(1)),
         "everything arrives");
  Expect(peak < kBytesPerSecond * 2,
         "bunched acks do not read as a faster link: peak " + std::to_string(peak / 1e6) + " MB/s");
  Expect(sender.bulk_window() < 1024 * 1024,
         "nor pin the window at its cap: " + std::to_string(sender.bulk_window()));
}

void TestBulkBandwidthIgnoresAReaderThatFellBehind() {
  SocketPair pair;
  constexpr auto kRtt = std::chrono::milliseconds(40);
  constexpr double kBytesPerSecond = 12'500'000.0;
  DelayRelay relay(pair.b, kRtt, static_cast<std::uint64_t>(kBytesPerSecond));
  Inbox sender_inbox;
  RemoteFrameTransport sender;
  RemoteFrameTransport receiver;
  Expect(sender.Start(pair.a, pair.a, sender_inbox.Callbacks(), {}), "start the sender");
  const int far = relay.TakeClientFd();
  constexpr int kChunks = ChunksFor(12.5 * 1024 * 1024);
  constexpr int kChunksBetweenStalls = kChunks / 8;
  std::atomic<int> received{0};
  Expect(receiver.Start(far, far,
                        RemoteFrameTransport::Callbacks{
                            .on_frame =
                                [&received](const Frame&) {
                                  if (received.fetch_add(1) % kChunksBetweenStalls == kChunksBetweenStalls - 1) {
                                    std::this_thread::sleep_for(std::chrono::milliseconds(60));
                                  }
                                },
                            .on_closed = [](std::string_view) {}},
                        {}),
         "start the receiver");
  const std::string chunk(RemoteFrameTransport::kMaxBulkChunkBytes, 'b');
  for (int i = 0; i < kChunks; ++i) {
    Expect(sender.Send(FrameType::ProcStdout, Lane::Bulk, 1, chunk), "queue bulk");
  }
  Expect(WaitUntil([&] { return received.load() >= kChunksBetweenStalls / 2; }, std::chrono::seconds(30),
                   std::chrono::milliseconds(1)),
         "the transfer is under way");
  double peak = 0.0;
  Expect(WaitUntil(
             [&] {
               peak = std::max(peak, sender.bulk_bandwidth());
               return received.load() == kChunks;
             },
             std::chrono::seconds(30), std::chrono::milliseconds(1)),
         "everything arrives");
  Expect(peak < kBytesPerSecond * 2,
         "what a late reader finds waiting does not read as a faster link: peak " + std::to_string(peak / 1e6) +
             " MB/s");
}

void TestBulkWindowFillsALongLink() {
  SocketPair pair;
  constexpr auto kRtt = std::chrono::milliseconds(150);
  constexpr double kBytesPerSecond = 3'125'000.0;
  DelayRelay relay(pair.b, kRtt, static_cast<std::uint64_t>(kBytesPerSecond));
  Inbox sender_inbox;
  Inbox receiver_inbox;
  RemoteFrameTransport sender;
  RemoteFrameTransport receiver;
  Expect(sender.Start(pair.a, pair.a, sender_inbox.Callbacks(), {}), "start the sender");
  const int far = relay.TakeClientFd();
  Expect(receiver.Start(far, far, receiver_inbox.Callbacks(), {}), "start the receiver");
  const std::string chunk(RemoteFrameTransport::kMaxBulkChunkBytes, 'b');
  constexpr int kChunks = ChunksFor(10.0 * 1024 * 1024);
  const TimingWindow timing;
  for (int i = 0; i < kChunks; ++i) {
    Expect(sender.Send(FrameType::ProcStdout, Lane::Bulk, 1, chunk), "queue bulk");
  }
  Expect(WaitUntil([&] { return receiver_inbox.Count() == kChunks; }, std::chrono::seconds(60),
                   std::chrono::milliseconds(5)),
         "everything arrives");
  const double seconds = std::chrono::duration<double>(timing.Elapsed()).count();
  const double throughput = kChunks * static_cast<double>(chunk.size()) / seconds;
  const double product = kBytesPerSecond * std::chrono::duration<double>(kRtt).count();
  const double window = static_cast<double>(sender.bulk_window());
  const double base = std::chrono::duration<double>(sender.base_rtt()).count();
  const double measured_rule = RemoteFrameTransport::BulkWindowTarget(sender.bulk_bandwidth(), sender.base_rtt());
  Expect(base > 0.0 && std::abs(window - std::clamp(measured_rule, 64.0 * 1024, 1024.0 * 1024)) < window * 0.005,
         "the window follows the measured bandwidth x (base RTT + allowance): window " +
             std::to_string(window) + ", rule " + std::to_string(measured_rule));
  if (timing.StalledFraction() < 0.10) {
    Expect(window > static_cast<double>(RemoteFrameTransport::Options{}.bulk_window_initial),
           "the window grew past its start: window " + std::to_string(window) + "; " + timing.Describe());
  }
  const double nominal_rule = RemoteFrameTransport::BulkWindowTarget(kBytesPerSecond, kRtt);
  if (timing.Trustworthy()) {
    Expect(window >= nominal_rule * 0.80,
           "the window grew to the link's product: window " + std::to_string(window) +
               ", rule at the link's nominal rate " + std::to_string(nominal_rule) + ", product " +
               std::to_string(product));
    Expect(throughput > kBytesPerSecond * 0.7,
           "the link fills: " + std::to_string(throughput / 1e6) + " MB/s of " +
               std::to_string(kBytesPerSecond / 1e6));
  }
}

void TestGarbageFromThePeerClosesOnce() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport transport;
  Expect(transport.Start(pair.a, pair.a, inbox.Callbacks()), "start");
  WriteAll(pair.b, std::string(15, '\xff'));
  Expect(WaitUntil([&]() { return inbox.closes.load() == 1; }), "closed");
  Expect(transport.closed(), "reports closed");
  Expect(!transport.Send(FrameType::Notification, Lane::Interactive, 1, "x"),
         "sending after close fails");
  std::lock_guard lock(inbox.mutex);
  Expect(inbox.close_reason.find("ceiling") != std::string::npos ||
             inbox.close_reason.find("unknown") != std::string::npos,
         "the reason is the protocol error: " + inbox.close_reason);
}

void TestPeerHangupCloses() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport transport;
  Expect(transport.Start(pair.a, pair.a, inbox.Callbacks()), "start");
  ::close(pair.b);
  Expect(WaitUntil([&]() { return inbox.closes.load() == 1; }), "EOF closes the transport");
}

void TestAPeerThatLeavesWithBytesUnreadIsReportedAsClosed() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport transport;
  WriteAll(pair.a, "unread");
  Expect(transport.Start(pair.a, pair.a, inbox.Callbacks()), "start");
  ::close(pair.b);
  Await([&] { return inbox.closes.load() == 1; }, "a reset closes the transport");
  std::lock_guard lock(inbox.mutex);
  Expect(inbox.close_reason == "the peer closed the connection",
         "and is the peer leaving, not a failed read: " + inbox.close_reason);
}

void TestWhatAPeerSentBeforeItLeftIsHeard() {
  std::string last_words;
  Expect(AppendFrame(last_words, FrameType::Notification, Lane::Interactive, 0, "close it"), "a frame");
  const std::string output(1024, 'o');
  for (int round = 0; round < 300; ++round) {
    SocketPair pair;
    Inbox inbox;
    RemoteFrameTransport transport;
    Expect(transport.Start(pair.a, pair.a, inbox.Callbacks()), "start");
    for (int i = 0; i < 1000; ++i) {
      (void)transport.Send(FrameType::Notification, Lane::Interactive, 0, output);
    }
    char buffer[256 * 1024];
    (void)::read(pair.b, buffer, sizeof(buffer));
    WriteAll(pair.b, last_words);
    ::close(pair.b);
    Expect(WaitUntil([&] { return inbox.closes.load() == 1; }), "the transport sees that the peer left");
    Expect(inbox.Count() == 1, "and has heard what it sent before, in round " + std::to_string(round));
  }
}

void TestWedgedPeerIsTornDown() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport transport;
  RemoteFrameTransport::Options options;
  options.max_queued_bytes = 2 * 1024 * 1024;
  Expect(transport.Start(pair.a, pair.a, inbox.Callbacks(), options), "start");
  const std::string chunk(32 * 1024, 'w');
  bool refused = false;
  for (int i = 0; i < 10000 && !refused; ++i) {
    refused = !transport.Send(FrameType::ProcStdout, Lane::Interactive, 1, chunk);
  }
  Expect(refused, "the queue bound refuses further frames");
  Expect(WaitUntil([&]() { return inbox.closes.load() == 1; }), "and the transport closes");
  ::close(pair.b);
}

void TestLyingAckCloses() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport transport;
  Expect(transport.Start(pair.a, pair.a, inbox.Callbacks()), "start");
  std::string ack;
  AppendFrame(ack, FrameType::Ack, Lane::Interactive, 0, AckPayload(16, 1));
  WriteAll(pair.b, ack);
  Expect(WaitUntil([&]() { return inbox.closes.load() == 1; }), "closed");
  ::close(pair.b);
}

void TestAnAckWithoutTheReceiveClockCloses() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport transport;
  Expect(transport.Start(pair.a, pair.a, inbox.Callbacks()), "start");
  std::string ack;
  AppendFrame(ack, FrameType::Ack, Lane::Interactive, 0, AckPayload(0, 0).substr(0, 8));
  WriteAll(pair.b, ack);
  Expect(WaitUntil([&]() { return inbox.closes.load() == 1; }), "closed");
  std::lock_guard lock(inbox.mutex);
  Expect(inbox.close_reason == "malformed ack frame", "as malformed: " + inbox.close_reason);
  ::close(pair.b);
}

void TestFlushWaitsForQueuedFrames() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport transport;
  Expect(transport.Start(pair.a, pair.a, inbox.Callbacks()), "start");
  const std::string big(4 * 1024 * 1024, 'f');
  Expect(transport.Send(FrameType::ProcStdout, Lane::Interactive, 1, big), "queued");
  Expect(!transport.Flush(std::chrono::milliseconds(50), std::chrono::seconds(10)),
         "with nobody reading, the flush gives up once it has stalled");
  FrameDecoder decoder;
  std::vector<Frame> frames;
  std::jthread reader([&]() { frames = ReadRawFrames(pair.b, decoder, 1); });
  Expect(transport.Flush(std::chrono::seconds(10), std::chrono::seconds(10)),
         "once the peer reads, it completes");
  reader.join();
  Expect(frames.size() == 1 && frames[0].payload.size() == big.size(), "and the frame arrived whole");
  transport.Stop();
  ::close(pair.b);
}

long TimesThisThreadSlept() {
  rusage usage{};
  Expect(::getrusage(RUSAGE_THREAD, &usage) == 0, "this thread's usage");
  return usage.ru_nvcsw;
}

void TestAFlushSleepsWhileThePeerReadsNothing() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport transport;
  Expect(transport.Start(pair.a, pair.a, inbox.Callbacks()), "start");
  Expect(transport.Send(FrameType::ProcStdout, Lane::Interactive, 1, std::string(4 * 1024 * 1024, 'f')), "queued");
  const long before = TimesThisThreadSlept();
  Expect(!transport.Flush(std::chrono::milliseconds(100), std::chrono::seconds(10)), "nobody reads, so it gives up");
  const long slept = TimesThisThreadSlept() - before;
  Expect(slept < 20, "it wakes for bytes written and for its deadline, not to look again: " + std::to_string(slept));
  transport.Stop();
  ::close(pair.b);
}

void TestAFlushEndsWhenTheLinkCloses() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport transport;
  Expect(transport.Start(pair.a, pair.a, inbox.Callbacks()), "start");
  Expect(transport.Send(FrameType::ProcStdout, Lane::Interactive, 1, std::string(4 * 1024 * 1024, 'f')), "queued");
  std::jthread closer([&] { transport.Fail("ended"); });
  Expect(!transport.Flush(std::chrono::hours(1), std::chrono::hours(1)), "a closed link has nothing to wait for");
  closer.join();
  transport.Stop();
  ::close(pair.b);
}

void TestAPeerThatOnlyWritesIsOwedOneAck() {
  SocketPair pair;
  Inbox inbox;
  RemoteFrameTransport transport;
  Expect(transport.Start(pair.a, pair.a, inbox.Callbacks()), "start");
  Expect(transport.Send(FrameType::ProcStdout, Lane::Interactive, 1, std::string(4 * 1024 * 1024, 'f')),
         "more than the socket holds is queued for a peer that reads nothing");
  Await(
      [&] {
        int arrived = 0;
        return ::ioctl(pair.b, FIONREAD, &arrived) == 0 && arrived > 0;
      },
      "it is being written, so no ack goes ahead of it");
  constexpr std::size_t kBursts = 50;
  std::string burst;
  Expect(AppendFrame(burst, FrameType::WriteData, Lane::Bulk, 7, "bulk"), "a bulk frame");
  for (std::size_t sent = 1; sent <= kBursts; ++sent) {
    WriteAll(pair.b, burst);
    Await([&] { return inbox.Count() == sent; }, "the burst is received");
  }
  WriteAll(pair.b, [] {
    std::string last;
    AppendFrame(last, FrameType::Notification, Lane::Interactive, 0, "{}");
    return last;
  }());
  Await([&] { return inbox.Count() == kBursts + 1; }, "the frame behind the bursts is received");
  FrameDecoder decoder;
  std::vector<std::string> acks;
  bool whole = false;
  while (!whole || acks.empty()) {
    for (const Frame& frame : ReadRawFrames(pair.b, decoder, 1)) {
      whole = whole || frame.type == FrameType::ProcStdout;
      if (frame.type == FrameType::Ack) {
        acks.push_back(frame.payload);
      }
    }
  }
  Expect(transport.Send(FrameType::Notification, Lane::Interactive, 0, "{}"), "a frame behind every ack owed");
  for (bool seen = false; !seen;) {
    for (const Frame& frame : ReadRawFrames(pair.b, decoder, 1)) {
      seen = seen || frame.type == FrameType::Notification;
      if (frame.type == FrameType::Ack) {
        acks.push_back(frame.payload);
      }
    }
  }
  Expect(acks.size() == 1, "acks are cumulative, so one is kept for a peer that does not read, not one per burst: " +
                               std::to_string(acks.size()));
  Expect(acks.front().substr(0, 8) == AckPayload(kBursts * 4, 0).substr(0, 8), "and it covers everything received");
  transport.Stop();
  ::close(pair.b);
}

void TestAFlushWaitsForASlowReaderUpToItsLimit() {
  using project::remote::FlushPatience;
  using std::chrono::milliseconds;
  const FlushPatience::Clock::time_point start{};
  FlushPatience slow(milliseconds(300), milliseconds(1000), 100, start);
  Expect(!slow.RunsOut(100, start + milliseconds(299)), "a peer gets the whole stall time to read something");
  Expect(!slow.RunsOut(99, start + milliseconds(299)) && !slow.RunsOut(99, start + milliseconds(598)),
         "each byte it reads starts the stall time again");
  Expect(!slow.RunsOut(98, start + milliseconds(598)) && !slow.RunsOut(97, start + milliseconds(897)) &&
             !slow.RunsOut(96, start + milliseconds(999)),
         "a peer that keeps reading is waited for well past one stall time");
  Expect(slow.RunsOut(95, start + milliseconds(1000)), "and the limit still ends it");

  FlushPatience stalled(milliseconds(300), milliseconds(1000), 100, start);
  Expect(!stalled.RunsOut(99, start + milliseconds(100)) && !stalled.RunsOut(120, start + milliseconds(399)) &&
             stalled.RunsOut(120, start + milliseconds(400)),
         "frames queued meanwhile are not the peer reading");
}

}

void RegisterRemoteFrameTransportTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteFrameTransport/FramesRoundTripBetweenTwoTransports",
          TestFramesRoundTripBetweenTwoTransports);
  AddTest(tests, "RemoteFrameTransport/InteractiveOvertakesABulkBacklog",
          TestInteractiveOvertakesABulkBacklog);
  AddTest(tests, "RemoteFrameTransport/BulkWindowSettlesAtTheBandwidthDelayProduct",
          TestBulkWindowSettlesAtTheBandwidthDelayProduct);
  AddTest(tests, "RemoteFrameTransport/BulkWindowFillsALongLink", TestBulkWindowFillsALongLink);
  AddTest(tests, "RemoteFrameTransport/BulkWindowClimbsBackFromItsFloor", TestBulkWindowClimbsBackFromItsFloor);
  AddTest(tests, "RemoteFrameTransport/BulkBandwidthIgnoresCompressedAcks", TestBulkBandwidthIgnoresCompressedAcks);
  AddTest(tests, "RemoteFrameTransport/BulkBandwidthIgnoresAReaderThatFellBehind",
          TestBulkBandwidthIgnoresAReaderThatFellBehind);
  AddTest(tests, "RemoteFrameTransport/AnAckWithoutTheReceiveClockCloses", TestAnAckWithoutTheReceiveClockCloses);
  AddTest(tests, "RemoteFrameTransport/GarbageFromThePeerClosesOnce",
          TestGarbageFromThePeerClosesOnce);
  AddTest(tests, "RemoteFrameTransport/PeerHangupCloses", TestPeerHangupCloses);
  AddTest(tests, "RemoteFrameTransport/APeerThatLeavesWithBytesUnreadIsReportedAsClosed",
          TestAPeerThatLeavesWithBytesUnreadIsReportedAsClosed);
  AddTest(tests, "RemoteFrameTransport/WhatAPeerSentBeforeItLeftIsHeard", TestWhatAPeerSentBeforeItLeftIsHeard);
  AddTest(tests, "RemoteFrameTransport/WedgedPeerIsTornDown", TestWedgedPeerIsTornDown);
  AddTest(tests, "RemoteFrameTransport/FlushWaitsForQueuedFrames", TestFlushWaitsForQueuedFrames);
  AddTest(tests, "RemoteFrameTransport/AFlushSleepsWhileThePeerReadsNothing",
          TestAFlushSleepsWhileThePeerReadsNothing);
  AddTest(tests, "RemoteFrameTransport/AFlushEndsWhenTheLinkCloses", TestAFlushEndsWhenTheLinkCloses);
  AddTest(tests, "RemoteFrameTransport/APeerThatOnlyWritesIsOwedOneAck", TestAPeerThatOnlyWritesIsOwedOneAck);
  AddTest(tests, "RemoteFrameTransport/AFlushWaitsForASlowReaderUpToItsLimit",
          TestAFlushWaitsForASlowReaderUpToItsLimit);
  AddTest(tests, "RemoteFrameTransport/LyingAckCloses", TestLyingAckCloses);
}

}
