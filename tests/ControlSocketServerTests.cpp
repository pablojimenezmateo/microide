#include "TestSupport.h"

#include "platform/ControlSocketLimits.h"

#include <chrono>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "platform/ControlSocketServer.h"
#include "support/ScopedOpenFileLimit.h"
#include "util/Log.h"
#include "util/PosixFd.h"

#include <mutex>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace microide::tests {
namespace {

using microide::platform::ControlRequestLineScan;
using microide::platform::ScanControlRequestLines;

void TestScanControlRequestLinesRejectsOversizeCompleteLine() {
  {
    const ControlRequestLineScan scan = ScanControlRequestLines("a\r\nbb\nccc", 1024);
    Expect(scan.lines.size() == 2, "two complete lines are produced");
    Expect(scan.lines[0] == "a", "trailing CR is stripped");
    Expect(scan.lines[1] == "bb", "second complete line is intact");
    Expect(scan.consumed_bytes == 6, "consumed covers 'a\\r\\n' + 'bb\\n', not the trailing 'ccc'");
    Expect(!scan.oversize_line, "no complete line exceeded the cap");
  }
  {
    const ControlRequestLineScan scan = ScanControlRequestLines("\n\nx\n", 1024);
    Expect(scan.lines.size() == 1 && scan.lines[0] == "x",
           "blank lines are skipped, only the real line surfaces");
    Expect(scan.consumed_bytes == 4, "all three newlines are consumed");
    Expect(!scan.oversize_line, "blank lines never trip the cap");
  }
  {
    std::string buffer = "ok\n";
    const std::size_t prefix = buffer.size();
    buffer.append(std::string(64, 'z'));
    buffer.push_back('\n');
    const ControlRequestLineScan scan = ScanControlRequestLines(buffer, 8);
    Expect(scan.oversize_line, "a complete line past the cap is flagged");
    Expect(scan.lines.size() == 1 && scan.lines[0] == "ok",
           "valid lines before the over-cap line are still produced");
    Expect(scan.consumed_bytes == prefix,
           "the scan stops before the over-cap line (its bytes are not consumed)");
  }
  {
    const ControlRequestLineScan at_cap = ScanControlRequestLines("12345678\n", 8);
    Expect(!at_cap.oversize_line && at_cap.lines.size() == 1,
           "a line exactly at the cap is accepted");
    const ControlRequestLineScan over_cap = ScanControlRequestLines("123456789\n", 8);
    Expect(over_cap.oversize_line && over_cap.lines.empty(),
           "a line one byte over the cap is rejected");
  }
}

using microide::platform::ControlInboundMessage;
using microide::platform::ControlSocketServer;
using namespace std::chrono_literals;

bool ConnectTo(int fd, const std::filesystem::path& path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const std::string path_string = path.string();
  std::memcpy(address.sun_path, path_string.c_str(), path_string.size() + 1);
  return ::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
}

int ConnectUnix(const std::filesystem::path& path) {
  util::UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
  return fd.IsValid() && ConnectTo(fd.Get(), path) ? fd.Release() : -1;
}

std::optional<std::string> ReadLine(int fd, std::chrono::milliseconds timeout) {
  std::string buf;
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    pollfd p{fd, POLLIN, 0};
    const int ready = ::poll(&p, 1, 25);
    if (ready <= 0) {
      continue;
    }
    char chunk[256];
    const ssize_t count = ::recv(fd, chunk, sizeof(chunk), 0);
    if (count > 0) {
      buf.append(chunk, static_cast<std::size_t>(count));
      const std::size_t newline = buf.find('\n');
      if (newline != std::string::npos) {
        return buf.substr(0, newline);
      }
    } else if (count == 0) {
      const std::size_t newline = buf.find('\n');
      return newline == std::string::npos ? std::nullopt
                                          : std::optional<std::string>(buf.substr(0, newline));
    }
  }
  return std::nullopt;
}

std::optional<ControlInboundMessage> DrainOne(ControlSocketServer& server,
                                              std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    for (ControlInboundMessage& message : server.TakeInbound()) {
      return message;
    }
    std::this_thread::sleep_for(5ms);
  }
  return std::nullopt;
}

bool WaitForConnectionCount(const ControlSocketServer& server, std::size_t target,
                            std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (server.ConnectionCount() == target) {
      return true;
    }
    std::this_thread::sleep_for(5ms);
  }
  return server.ConnectionCount() == target;
}

void TestStartRefusesToDeleteNonSocketFile() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "not-a-socket";
  WriteFile(socket_path, "precious user data\n");

  ControlSocketServer server;
  Expect(!server.Start(socket_path),
         "Start must refuse when a non-socket file occupies the socket path");
  Expect(std::filesystem::exists(socket_path), "the user's file must not be deleted");
  Expect(ReadFile(socket_path) == "precious user data\n", "the file's contents are intact");

  const std::filesystem::path clean_path = temp_dir.path() / "control.sock";
  ControlSocketServer clean_server;
  Expect(clean_server.Start(clean_path), "Start succeeds on a clean path");
}

void TestHalfClosedClientStillReceivesReply() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");

  const int client = ConnectUnix(socket_path);
  Expect(client >= 0, "client should connect");
  Expect(SendAll(client, "{\"id\":1,\"query\":\"status\"}\n"), "client should send a request");
  ::shutdown(client, SHUT_WR);

  const std::optional<ControlInboundMessage> message = DrainOne(server, 2s);
  Expect(message.has_value(), "server should surface the half-closed client's request");

  const std::string reply = "{\"id\":1,\"ok\":true}";
  server.SendLine(message->connection_id, reply);

  const std::optional<std::string> got = ReadLine(client, 2s);
  Expect(got.has_value() && *got == reply,
         "a half-closed client must still receive its reply");

  ::close(client);
  Expect(WaitForConnectionCount(server, 0, 2s),
         "the connection should be reaped once drained");
  server.Stop();
}

util::UniqueFd ConnectAndAsk(const std::filesystem::path& socket_path) {
  util::UniqueFd client(ConnectUnix(socket_path));
  Expect(client.IsValid() && SendAll(client.Get(), "{\"id\":1,\"query\":\"idle\"}\n"), "a client connects and asks");
  return client;
}

util::UniqueFd AskAndCloseTheWriteSide(const std::filesystem::path& socket_path) {
  util::UniqueFd client = ConnectAndAsk(socket_path);
  ::shutdown(client.Get(), SHUT_WR);
  return client;
}

std::uint64_t AwaitARequest(ControlSocketServer& server) {
  std::vector<ControlInboundMessage> taken;
  Await([&] { return !(taken = server.TakeInbound()).empty(); }, "a request reaches the server");
  return taken.front().connection_id;
}

std::string MoreThanASocketHolds() { return std::string(4u << 20, 'x'); }

void TestAHalfClosedClientIsKeptForAsLongAsItsAnswerTakes() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server(0ms);
  Expect(server.Start(socket_path), "server should start");
  const util::UniqueFd waiting = AskAndCloseTheWriteSide(socket_path);
  const std::uint64_t slow = AwaitARequest(server);

  const util::UniqueFd other = ConnectAndAsk(socket_path);
  server.SendLine(AwaitARequest(server), "quick");
  Expect(ReadLine(other.Get(), 5s) == std::optional<std::string>("quick"),
         "another client is served after the first closed its write side");

  server.SendLine(slow, "slow");
  Expect(ReadLine(waiting.Get(), 5s) == std::optional<std::string>("slow"),
         "a command that takes long is answered all the same: its client is not let go before");
}

void TestAHalfClosedClientThatReadsNoAnswerIsLetGo() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server(0ms);
  Expect(server.Start(socket_path), "server should start");
  const util::UniqueFd client = AskAndCloseTheWriteSide(socket_path);
  server.SendLine(AwaitARequest(server), MoreThanASocketHolds());
  Await([&] { return server.ConnectionCount() == 0; }, "a client that reads nothing of its answer is let go");
}

void TestAHalfClosedClientAwaitingItsReplyCostsNoWakeups() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");
  const util::UniqueFd client = AskAndCloseTheWriteSide(socket_path);
  (void)AwaitARequest(server);
  std::filesystem::remove(socket_path);
  Await([&] { return server.ConsumeRebound(); }, "the server sleeps until its next look at the socket's path");
  Expect(server.IoWakeups() < 32, "the wait for the reply sleeps instead of polling a closed side again and again: " +
                                      std::to_string(server.IoWakeups()) + " wakeups");
}

class NoDescriptorLeft {
 public:
  NoDescriptorLeft() {
    int highest = -1;
    while (highest < static_cast<int>(kLimit)) {
      highest = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
      Expect(highest >= 0, "the descriptors under the limit can be taken");
      taken_.emplace_back(highest);
    }
    limit_.emplace(kLimit);
  }

 private:
  static constexpr rlim_t kLimit = 64;
  std::vector<util::UniqueFd> taken_;
  std::optional<ScopedOpenFileLimit> limit_;
};

void TestAClientWaitingForADescriptorCostsFewWakeups() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");
  const util::UniqueFd asking = ConnectAndAsk(socket_path);
  const std::uint64_t asked = AwaitARequest(server);
  const util::UniqueFd late(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  std::optional<NoDescriptorLeft> none(std::in_place);
  ::shutdown(asking.Get(), SHUT_WR);
  Expect(ConnectTo(late.Get(), socket_path) && SendAll(late.Get(), "{\"id\":2,\"query\":\"idle\"}\n"),
         "another connects with no descriptor left to accept it with");
  server.SendLine(asked, MoreThanASocketHolds());
  Expect(DrainOne(server, 5s).has_value(), "it is accepted once the first is let go");
  none.reset();
  Expect(server.IoWakeups() < 64,
         "the server slept while it had no descriptor: " + std::to_string(server.IoWakeups()) + " wakeups");
  server.Stop();
}

void TestPartialLineAtEofReapsCleanly() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");

  const int client = ConnectUnix(socket_path);
  Expect(client >= 0, "client should connect");
  Expect(SendAll(client, "{\"id\":1,\"quer"), "client should send a partial line");
  ::close(client);

  Expect(WaitForConnectionCount(server, 0, 2s),
         "a partial-line connection should reap without hanging");
  server.Stop();
}

void TestOpenConnectionHandlesMultipleRequests() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");

  const int client = ConnectUnix(socket_path);
  Expect(client >= 0, "client should connect");

  for (int i = 0; i < 3; ++i) {
    const std::string request = "{\"id\":" + std::to_string(i) + "}\n";
    Expect(SendAll(client, request), "client should send a request");
    const std::optional<ControlInboundMessage> message = DrainOne(server, 2s);
    Expect(message.has_value(), "server should surface each request");
    const std::string reply = "{\"id\":" + std::to_string(i) + ",\"ok\":true}";
    server.SendLine(message->connection_id, reply);
    const std::optional<std::string> got = ReadLine(client, 2s);
    Expect(got.has_value() && *got == reply, "each reply should arrive on the open connection");
  }
  Expect(server.ConnectionCount() == 1, "the connection should stay open between requests");

  ::close(client);
  Expect(WaitForConnectionCount(server, 0, 2s), "closing the client should reap the connection");
  server.Stop();
}

void TestOversizedUnterminatedLineIsShed() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");

  const int client = ConnectUnix(socket_path);
  Expect(client >= 0, "client should connect");
  Expect(WaitForConnectionCount(server, 1, 2s), "server should accept the connection");

  const std::string flood(4u * 1024 * 1024, 'x');
  (void)SendAll(client, flood);

  Expect(WaitForConnectionCount(server, 0, 3s),
         "an oversized unterminated line should shed the connection, not OOM");

  ::close(client);
  server.Stop();
}

void TestInboundQueueFloodIsShed() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");

  const int client = ConnectUnix(socket_path);
  Expect(client >= 0, "client should connect");
  Expect(WaitForConnectionCount(server, 1, 2s), "server should accept the connection");

  std::string flood;
  flood.reserve(20000 * 3);
  for (int i = 0; i < 20000; ++i) {
    flood += "{}\n";
  }
  (void)SendAll(client, flood);

  Expect(WaitForConnectionCount(server, 0, 3s),
         "an undrained request flood should shed the connection, not grow the queue");

  ::close(client);
  server.Stop();
}

void TestOversizedCompleteLineIsShed() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");

  const int client = ConnectUnix(socket_path);
  Expect(client >= 0, "client should connect");
  Expect(WaitForConnectionCount(server, 1, 2s), "server should accept the connection");

  std::string oversize(2u * 1024 * 1024, 'x');
  oversize.push_back('\n');
  (void)SendAll(client, oversize);

  Expect(WaitForConnectionCount(server, 0, 3s),
         "an oversized complete line must shed the connection, not queue it");
  Expect(!DrainOne(server, 200ms).has_value(),
         "the oversized line must never surface as an inbound message");

  ::close(client);
  server.Stop();
}

void TestIdleConnectionFloodIsCapped() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");

  std::vector<int> clients;
  for (int i = 0; i < 180; ++i) {
    const int client = ConnectUnix(socket_path);
    if (client >= 0) {
      clients.push_back(client);
    }
  }

  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (std::chrono::steady_clock::now() < deadline && server.ConnectionCount() < 128) {
    std::this_thread::sleep_for(5ms);
  }
  std::this_thread::sleep_for(100ms);

  Expect(server.ConnectionCount() <= 128,
         "idle connection floods must be capped so the poll set stays bounded");

  for (int client : clients) {
    ::close(client);
  }
  Expect(WaitForConnectionCount(server, 0, 3s),
         "closing flood clients should reap every accepted connection");
  server.Stop();
}

void TestLargeMultiLineBroadcastDeliveredInOrder() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");

  const int client = ConnectUnix(socket_path);
  Expect(client >= 0, "client should connect");
  Expect(WaitForConnectionCount(server, 1, 2s), "server should accept the connection");

  constexpr int kLineCount = 100;
  constexpr std::size_t kPadBytes = 16u << 10;
  std::vector<std::string> expected;
  expected.reserve(kLineCount);
  for (int i = 0; i < kLineCount; ++i) {
    std::string line = "evt-" + std::to_string(i) + ":";
    line.append(kPadBytes, static_cast<char>('a' + (i % 26)));
    expected.push_back(line);
    server.Broadcast(line);
  }

  std::vector<std::string> got;
  std::string buf;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (static_cast<int>(got.size()) < kLineCount &&
         std::chrono::steady_clock::now() < deadline) {
    std::size_t newline = buf.find('\n');
    while (newline != std::string::npos && static_cast<int>(got.size()) < kLineCount) {
      got.push_back(buf.substr(0, newline));
      buf.erase(0, newline + 1);
      newline = buf.find('\n');
    }
    if (static_cast<int>(got.size()) >= kLineCount) {
      break;
    }
    pollfd p{client, POLLIN, 0};
    if (::poll(&p, 1, 25) <= 0) {
      continue;
    }
    char chunk[4096];
    const ssize_t count = ::recv(client, chunk, sizeof(chunk), 0);
    if (count > 0) {
      buf.append(chunk, static_cast<std::size_t>(count));
    } else if (count == 0) {
      break;
    }
  }

  Expect(static_cast<int>(got.size()) == kLineCount,
         "every broadcast line should be delivered");
  bool all_match = got.size() == expected.size();
  for (std::size_t i = 0; i < got.size() && i < expected.size(); ++i) {
    if (got[i] != expected[i]) {
      all_match = false;
      break;
    }
  }
  Expect(all_match, "broadcast lines should arrive intact and in order");

  ::close(client);
  Expect(WaitForConnectionCount(server, 0, 2s), "closing the client should reap the connection");
  server.Stop();
}

void TestAClientNotReadingEventsKeepsItsConnectionAndItsReplies() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path socket_path = temp_dir.path() / "control.sock";
  ControlSocketServer server;
  Expect(server.Start(socket_path), "server should start");
  const int client = ConnectUnix(socket_path);
  Expect(client >= 0 && SendAll(client, "ping\n"), "the client sends a request");
  const std::optional<ControlInboundMessage> request = DrainOne(server, 2s);
  Expect(request.has_value(), "the request arrives");
  if (!request.has_value()) {
    ::close(client);
    server.Stop();
    return;
  }

  const std::string event = "{\"event\":\"output\",\"text\":\"" + std::string(64u << 10, 'x') + "\"}";
  for (int i = 0; i < 200; ++i) {
    server.Broadcast(event);
  }
  std::this_thread::sleep_for(300ms);
  Expect(server.ConnectionCount() == 1,
         "a debuggee flooding output events does not cost a slow client its connection");
  server.SendLine(request->connection_id, "{\"id\":1,\"ok\":true}");

  bool reply = false;
  bool dropped_notice = false;
  std::string buf;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (!reply && std::chrono::steady_clock::now() < deadline) {
    pollfd p{client, POLLIN, 0};
    if (::poll(&p, 1, 25) <= 0) {
      continue;
    }
    char chunk[65536];
    const ssize_t count = ::recv(client, chunk, sizeof(chunk), 0);
    if (count <= 0) {
      break;
    }
    buf.append(chunk, static_cast<std::size_t>(count));
    for (std::size_t newline = buf.find('\n'); newline != std::string::npos; newline = buf.find('\n')) {
      const std::string line = buf.substr(0, newline);
      buf.erase(0, newline + 1);
      dropped_notice = dropped_notice || line.find("\"eventsDropped\"") != std::string::npos;
      reply = reply || line == "{\"id\":1,\"ok\":true}";
    }
  }
  Expect(reply, "the reply reaches the client");
  Expect(dropped_notice, "and the client is told that events were dropped");
  ::close(client);
  server.Stop();
}

void TestControlRequestCeilingIsOneValue() {
  Expect(microide::platform::kMaxControlRequestLineBytes == (1u << 20),
         "the shared control request ceiling is 1 MiB");
}

void TestShedClientIsLoggedWithItsReason() {
  std::mutex mutex;
  std::vector<std::string> lines;
  microide::util::SetLogSink([&](std::string_view line) {
    std::lock_guard<std::mutex> lock(mutex);
    lines.emplace_back(line);
  });
  struct RestoreSink {
    ~RestoreSink() { microide::util::SetLogSink(nullptr); }
  } restore;

  TemporaryDirectory temp_dir;
  ControlSocketServer server;
  Expect(server.Start(temp_dir.path() / "control.sock"), "server should start");
  const int client = ConnectUnix(temp_dir.path() / "control.sock");
  Expect(client >= 0 && SendAll(client, "ping\n"), "client should connect and send a request");
  const std::optional<ControlInboundMessage> request = DrainOne(server, 2s);
  Expect(request.has_value(), "the request arrives");

  const std::string reply(64u * 1024, 'r');
  for (int i = 0; i < 400 && request.has_value() && server.ConnectionCount() == 1; ++i) {
    server.SendLine(request->connection_id, reply);
  }
  Expect(WaitForConnectionCount(server, 0, 3s), "a client that never reads its replies should be shed");
  server.Stop();
  ::close(client);

  std::lock_guard<std::mutex> lock(mutex);
  bool logged = false;
  for (const std::string& line : lines) {
    logged = logged || (line.find("dropped client") != std::string::npos &&
                        line.find("not reading") != std::string::npos);
  }
  Expect(logged, "the shed should be logged with its reason");
}

}

void RegisterControlSocketServerTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ControlSocketServer/RequestCeilingIsOneValue",
          TestControlRequestCeilingIsOneValue);
  AddTest(tests, "ControlSocketServer/ScanRejectsOversizeCompleteLine",
          TestScanControlRequestLinesRejectsOversizeCompleteLine);
  AddTest(tests, "ControlSocketServer/StartRefusesToDeleteNonSocketFile",
          TestStartRefusesToDeleteNonSocketFile);
  AddTest(tests, "ControlSocketServer/OversizedCompleteLineIsShed",
          TestOversizedCompleteLineIsShed);
  AddTest(tests, "ControlSocketServer/HalfClosedClientStillReceivesReply",
          TestHalfClosedClientStillReceivesReply);
  AddTest(tests, "ControlSocketServer/AClientWaitingForADescriptorCostsFewWakeups",
          TestAClientWaitingForADescriptorCostsFewWakeups);
  AddTest(tests, "ControlSocketServer/AHalfClosedClientAwaitingItsReplyCostsNoWakeups",
          TestAHalfClosedClientAwaitingItsReplyCostsNoWakeups);
  AddTest(tests, "ControlSocketServer/PartialLineAtEofReapsCleanly",
          TestPartialLineAtEofReapsCleanly);
  AddTest(tests, "ControlSocketServer/AHalfClosedClientIsKeptForAsLongAsItsAnswerTakes",
          TestAHalfClosedClientIsKeptForAsLongAsItsAnswerTakes);
  AddTest(tests, "ControlSocketServer/AHalfClosedClientThatReadsNoAnswerIsLetGo",
          TestAHalfClosedClientThatReadsNoAnswerIsLetGo);
  AddTest(tests, "ControlSocketServer/OpenConnectionHandlesMultipleRequests",
          TestOpenConnectionHandlesMultipleRequests);
  AddTest(tests, "ControlSocketServer/OversizedUnterminatedLineIsShed",
          TestOversizedUnterminatedLineIsShed);
  AddTest(tests, "ControlSocketServer/InboundQueueFloodIsShed",
          TestInboundQueueFloodIsShed);
  AddTest(tests, "ControlSocketServer/IdleConnectionFloodIsCapped",
          TestIdleConnectionFloodIsCapped);
  AddTest(tests, "ControlSocketServer/ShedClientIsLoggedWithItsReason",
          TestShedClientIsLoggedWithItsReason);
  AddTest(tests, "ControlSocketServer/AClientNotReadingEventsKeepsItsConnectionAndItsReplies",
          TestAClientNotReadingEventsKeepsItsConnectionAndItsReplies);
  AddTest(tests, "ControlSocketServer/LargeMultiLineBroadcastDeliveredInOrder",
          TestLargeMultiLineBroadcastDeliveredInOrder);
}

}
