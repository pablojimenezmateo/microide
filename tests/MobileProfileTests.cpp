#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "RemoteServerTestSupport.h"
#include "TestSupport.h"
#include "platform/UnixSocket.h"
#include "project/remote/RemoteFrame.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerPaths.h"
#include "project/remote/RemoteTerminalChannel.h"
#include "terminal/TerminalSession.h"
#include "support/SocketPair.h"
#include "support/TerminalHostMirror.h"
#include "support/TerminalScreenText.h"
#include "util/JsonValue.h"
#include "util/PosixFd.h"

namespace microide::tests {

namespace {

namespace remote = project::remote;

constexpr const char* kRecordVariable = "MICROIDE_RECORD_MOBILE_FRAMES";
constexpr std::string_view kVolatileKeys[] = {"release", "daemon_epoch", "clock", "ephemeral_ports",
                                               "session_survival", "pid"};
constexpr auto kWait = std::chrono::seconds(10);
constexpr std::size_t kPrintedLines = 1200;
constexpr std::int64_t kPrefetchedLines = 1000;

class FrameWire {
 public:
  explicit FrameWire(int fd) : fd_(fd) {}

  int fd() const { return fd_; }

  bool Send(const remote::Frame& frame) {
    std::string bytes;
    if (!remote::AppendFrame(bytes, frame.type, frame.lane, frame.id, frame.payload)) {
      return false;
    }
    for (std::size_t sent = 0; sent < bytes.size();) {
      const ssize_t count = ::send(fd_, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
      if (count <= 0) {
        return false;
      }
      sent += static_cast<std::size_t>(count);
    }
    return true;
  }

  bool Fill() {
    char buffer[16 * 1024];
    const ssize_t count = ::read(fd_, buffer, sizeof(buffer));
    if (count <= 0) {
      return false;
    }
    decoder_.Feed(std::string_view(buffer, static_cast<std::size_t>(count)));
    return true;
  }

  std::optional<remote::Frame> Next() { return decoder_.Next(); }

  std::optional<remote::Frame> Receive(std::chrono::steady_clock::time_point deadline) {
    while (true) {
      if (std::optional<remote::Frame> frame = Next()) {
        return frame;
      }
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      pollfd readable{fd_, POLLIN, 0};
      if (left.count() <= 0 || ::poll(&readable, 1, static_cast<int>(left.count())) <= 0 || !Fill()) {
        return std::nullopt;
      }
    }
  }

 private:
  int fd_;
  remote::FrameDecoder decoder_;
};

template <std::size_t N, typename OnFrame>
void PumpFramesUntilHangUp(std::array<FrameWire*, N> wires, OnFrame on_frame) {
  while (true) {
    std::array<pollfd, N> ready{};
    for (std::size_t side = 0; side < N; ++side) {
      ready[side] = pollfd{wires[side]->fd(), POLLIN, 0};
    }
    if (::poll(ready.data(), N, -1) <= 0) {
      continue;
    }
    for (std::size_t side = 0; side < N; ++side) {
      if (ready[side].revents == 0) {
        continue;
      }
      if (!wires[side]->Fill()) {
        return;
      }
      while (std::optional<remote::Frame> frame = wires[side]->Next()) {
        on_frame(side, *frame);
      }
    }
  }
}

struct PhoneSession {
  bool connected = false;
  bool ponged = false;
  std::optional<remote::ServerTerminals> terminals;
  std::optional<std::vector<std::string>> folders;
  bool attached = false;
  bool started_and_ended = false;
  std::string error;
};

bool ReadsHistory(remote::RemoteTerminalChannel& channel) {
  constexpr std::uint64_t kBefore = 100;
  constexpr std::size_t kLines = 2;
  const auto read = std::make_shared<std::atomic<std::size_t>>(0);
  return channel.FetchHistory(kBefore, kLines,
                              [read](std::uint64_t, const terminal::HostHistoryPage& page) { *read = page ? page->size() : 0; }) &&
         WaitUntil([&] { return read->load() == kLines; }, kWait);
}

bool AttachReadClaimRotateAndLeave(const std::shared_ptr<remote::RemoteServerClient>& client, std::uint64_t handle,
                                   std::string* error) {
  terminal::TerminalSession session;
  const auto channel = remote::RemoteTerminalChannel::Attach(client, handle, session,
                                                             [](const std::filesystem::path& path) { return path; });
  if (channel == nullptr) {
    *error = "the attach was not sent";
    return false;
  }
  if (!WaitUntil([&] { return channel->received_bytes() > 0; }, kWait)) {
    *error = "the attach showed no screen";
    return false;
  }
  if (!ReadsHistory(*channel)) {
    *error = "the host sent no history";
    return false;
  }
  channel->ClaimSize();
  channel->Resize(80, 24);
  const bool answered_after_the_attach = client->Terminals(error).has_value();
  session.LeaveHost(terminal::HostLeave::Detach);
  return answered_after_the_attach;
}

bool StartAndEnd(const std::shared_ptr<remote::RemoteServerClient>& client, std::string* error) {
  terminal::TerminalSession session;
  const auto channel = remote::RemoteTerminalChannel::Open(
      client, terminal::HostTerminalSource::OpenRequest{.root = "/", .working_directory = "/", .shell = {"sleep", "600"}}, session,
      [](const std::filesystem::path& path) { return path; });
  if (channel == nullptr || !WaitUntil([&] { return channel->handle() != 0; }, kWait)) {
    *error = "the host named no new terminal";
    return false;
  }
  channel->Leave(terminal::HostLeave::End);
  return client->Terminals(error).has_value();
}

PhoneSession RunThePhone(util::UniqueFd end) {
  PhoneSession session;
  auto client = remote::RemoteServerClient::Create();
  const int fd = end.Release();
  session.connected = client->ConnectFds(fd, fd, remote::MobileHello("0.0.0"), &session.error);
  session.ponged =
      session.connected && WaitUntil([&] { return client->peer().rtt_ms().has_value(); }, kWait);
  if (session.connected) {
    session.terminals = client->Terminals(&session.error);
    session.folders = client->Folders(&session.error);
  }
  if (session.terminals.has_value() && !session.terminals->rows.empty()) {
    session.attached = AttachReadClaimRotateAndLeave(client, session.terminals->rows.front().handle, &session.error);
    session.started_and_ended = session.attached && StartAndEnd(client, &session.error);
  }
  return session;
}

void Blank(util::JsonValue& value) {
  if (util::JsonArray* items = value.MutableArray()) {
    std::for_each(items->begin(), items->end(), Blank);
  } else if (util::JsonObject* object = value.MutableObject()) {
    for (util::JsonObjectEntry& entry : *object) {
      Blank(entry.value);
    }
  } else if (value.IsInt()) {
    value = util::JsonValue(std::int64_t{0});
  } else if (value.IsString()) {
    value = util::JsonValue("recorded");
  } else if (value.IsBool()) {
    value = util::JsonValue(false);
  }
}

void Mask(util::JsonValue& value) {
  if (util::JsonArray* items = value.MutableArray()) {
    std::for_each(items->begin(), items->end(), Mask);
  } else if (util::JsonObject* object = value.MutableObject()) {
    for (util::JsonObjectEntry& entry : *object) {
      const bool varies =
          std::find(std::begin(kVolatileKeys), std::end(kVolatileKeys), entry.key) != std::end(kVolatileKeys);
      varies ? Blank(entry.value) : Mask(entry.value);
    }
  }
}

util::JsonValue Payload(const remote::Frame& frame) {
  std::optional<util::JsonValue> payload = util::ParseJson(frame.payload);
  Expect(payload.has_value(), "a recorded frame carries JSON: " + frame.payload);
  return *payload;
}

std::string Line(const remote::Frame& frame, std::uint64_t id) {
  util::JsonValue payload = Payload(frame);
  Mask(payload);
  return util::SerializeJson(util::JsonValue(util::JsonObject{
      {"type", util::JsonValue(static_cast<std::int64_t>(frame.type))},
      {"lane", util::JsonValue(static_cast<std::int64_t>(frame.lane))},
      {"id", util::JsonValue(static_cast<std::int64_t>(id))},
      {"payload", std::move(payload)}}));
}

remote::Frame FromLine(std::string_view line) {
  const std::optional<util::JsonValue> json = util::ParseJson(line);
  Expect(json.has_value() && remote::IsKnownFrameType(static_cast<std::uint16_t>((*json)["type"].AsInt())),
         "a recording line is a frame: " + std::string(line));
  return remote::Frame{.type = static_cast<remote::FrameType>((*json)["type"].AsInt()),
                       .lane = static_cast<remote::Lane>((*json)["lane"].AsInt()),
                       .id = static_cast<std::uint64_t>((*json)["id"].AsInt()),
                       .payload = util::SerializeJson((*json)["payload"])};
}

struct Recording {
  std::vector<std::string> client;
  std::vector<std::string> server;
  bool operator==(const Recording&) const = default;
};

std::size_t MethodRank(std::string_view method) {
  const auto* found = std::find(remote::kMobileProfileMethods.begin(), remote::kMobileProfileMethods.end(), method);
  return static_cast<std::size_t>(found - remote::kMobileProfileMethods.begin());
}

struct MethodRequest {
  const remote::Frame* frame;
  std::string method;
};

bool CarriesJson(remote::FrameType type) {
  return type == remote::FrameType::Request || type == remote::FrameType::Response ||
         type == remote::FrameType::Notification;
}

Recording Canonical(const std::vector<remote::Frame>& from_client, const std::vector<remote::Frame>& from_server) {
  std::vector<MethodRequest> requests;
  std::vector<const remote::Frame*> others;
  std::set<std::string> methods;
  for (const remote::Frame& frame : from_client) {
    if (!CarriesJson(frame.type)) {
      continue;
    }
    std::string method = Payload(frame)["method"].AsString();
    if (!methods.insert(method).second) {
      continue;
    }
    if (frame.type == remote::FrameType::Request) {
      requests.push_back(MethodRequest{.frame = &frame, .method = std::move(method)});
    } else {
      others.push_back(&frame);
    }
  }
  std::stable_sort(requests.begin(), requests.end(), [](const MethodRequest& a, const MethodRequest& b) {
    return std::pair(MethodRank(a.method), std::string_view(a.method)) <
           std::pair(MethodRank(b.method), std::string_view(b.method));
  });
  Recording recording;
  std::map<std::uint64_t, std::uint64_t> renumbered;
  for (const MethodRequest& request : requests) {
    renumbered[request.frame->id] = renumbered.size() + 1;
    recording.client.push_back(Line(*request.frame, renumbered[request.frame->id]));
  }
  for (const remote::Frame* other : others) {
    recording.client.push_back(Line(*other, other->id));
  }
  std::map<std::uint64_t, std::string> replies;
  std::vector<std::string> notices;
  std::set<std::string> noticed;
  for (const remote::Frame& frame : from_server) {
    if (!CarriesJson(frame.type)) {
      continue;
    }
    if (frame.type != remote::FrameType::Response) {
      if (noticed.insert(Payload(frame)["method"].AsString()).second) {
        notices.push_back(Line(frame, frame.id));
      }
    } else if (const auto it = renumbered.find(frame.id); it != renumbered.end()) {
      replies.emplace(it->second, Line(frame, it->second));
    }
  }
  for (auto& [id, reply] : replies) {
    recording.server.push_back(std::move(reply));
  }
  recording.server.insert(recording.server.end(), notices.begin(), notices.end());
  return recording;
}

std::shared_ptr<remote::RemoteServerClient> OpenASettledTerminal(const ShortServerDir& dir) {
  auto desktop = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
  std::string error;
  Expect(fd >= 0 && desktop->ConnectFds(fd, fd, remote::HelloRequest{.release = "test", .root = "/"}, &error),
         "a desktop connects to open the terminal the phone will list: " + error);
  const std::string print_then_wait = "awk 'BEGIN { for (i = 1; i <= " + std::to_string(kPrintedLines) +
                                      "; i++) printf \"%077d\\n\", i }'; exec sleep 600";
  const util::JsonValue opened = desktop->Call(
      remote::method::kTermOpen,
      util::JsonValue(util::JsonObject{{"root", util::JsonValue("/")},
                                       {"cwd", util::JsonValue("/")},
                                       {"rows", util::JsonValue(std::int64_t{24})},
                                       {"columns", util::JsonValue(std::int64_t{80})},
                                       {"prefetch_lines", util::JsonValue(kPrefetchedLines)},
                                       {"shell", util::JsonValue(util::JsonArray{util::JsonValue("sh"),
                                                                                 util::JsonValue("-c"),
                                                                                 util::JsonValue(print_then_wait)})}}),
      &error).value_or(util::JsonValue());
  Expect(opened["handle"].IsInt(), "the desktop opens a terminal: " + error);
  Expect(WaitUntil(
             [&] {
               const std::optional<remote::ServerTerminals> listed = desktop->Terminals(&error);
               return listed.has_value() && listed->rows.size() == 1 &&
                      listed->rows.front().scrollback_lines == kPrintedLines + 1;
             },
             kWait),
         "and everything it prints is in the host's scrollback: " + error);
  return desktop;
}

Recording RecordASession() {
  ShortServerDir dir;
  StartServer(dir);
  const auto desktop = OpenASettledTerminal(dir);
  util::UniqueFd upstream(platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path())));
  Expect(upstream.Get() >= 0, "the recorder reaches the server");
  SocketPair pair = MakeSocketPair();
  std::mutex mutex;
  std::vector<remote::Frame> from_client;
  std::vector<remote::Frame> from_server;
  std::thread relay([&] {
    FrameWire phone(pair.far.Get());
    FrameWire server(upstream.Get());
    PumpFramesUntilHangUp<2>({&phone, &server}, [&](std::size_t side, const remote::Frame& frame) {
      {
        std::lock_guard lock(mutex);
        (side == 0 ? from_client : from_server).push_back(frame);
      }
      (void)(side == 0 ? server : phone).Send(frame);
    });
  });
  const PhoneSession phone = RunThePhone(std::move(pair.near));
  relay.join();
  Expect(phone.connected, "the phone's client says hello through the recorder: " + phone.error);
  Expect(phone.ponged, "and its heartbeat ping is answered");
  Expect(phone.terminals.has_value() && phone.terminals->complete,
         "and it lists the host's terminals: " + phone.error);
  Expect(phone.attached, "and it attaches to the settled terminal, reads its history, claims its size and leaves it: " + phone.error);
  Expect(phone.folders == std::vector<std::string>{"/"}, "and it lists the desktop's folder: " + phone.error);
  Expect(phone.started_and_ended, "and it starts a terminal and ends it: " + phone.error);
  std::lock_guard lock(mutex);
  return Canonical(from_client, from_server);
}

std::filesystem::path Recordings() { return FixturePath("remote/mobile"); }

std::vector<std::string> ReadLines(const std::filesystem::path& path) {
  Expect(std::filesystem::exists(path), "the recording " + path.string() + " exists");
  std::vector<std::string> lines;
  std::istringstream text(ReadFile(path));
  for (std::string line; std::getline(text, line);) {
    if (!line.empty()) {
      lines.push_back(line);
    }
  }
  return lines;
}

std::string Joined(const std::vector<std::string>& lines) {
  std::string text;
  for (const std::string& line : lines) {
    text += line + "\n";
  }
  return text;
}

Recording ReadRecording(std::int64_t protocol) {
  const std::filesystem::path dir = Recordings() / std::to_string(protocol);
  return Recording{.client = ReadLines(dir / "client.jsonl"), .server = ReadLines(dir / "server.jsonl")};
}

std::string RecordCommand() {
  return std::string(kRecordVariable) + "=" + Recordings().string() + " " +
         std::filesystem::read_symlink("/proc/self/exe").string() + " MobileProfile/TheRecordingsAreCurrent";
}

std::set<std::string> SentMethods(const std::vector<std::string>& lines) {
  std::set<std::string> methods;
  for (const std::string& line : lines) {
    methods.insert(Payload(FromLine(line))["method"].AsString());
  }
  return methods;
}

void TestTheRecordingsAreCurrent() {
  const Recording first = RecordASession();
  const Recording second = RecordASession();
  Expect(first == second, [&] {
    return "two recordings in a row differ, so a field of the phone's session varies: add it to kVolatileKeys\n" +
           Joined(first.client) + Joined(first.server) + "---\n" + Joined(second.client) + Joined(second.server);
  });
  if (const char* target = std::getenv(kRecordVariable); target != nullptr) {
    const std::filesystem::path dir = std::filesystem::path(target) / std::to_string(remote::kProtocolVersion);
    std::filesystem::create_directories(dir);
    WriteFile(dir / "client.jsonl", Joined(first.client));
    WriteFile(dir / "server.jsonl", Joined(first.server));
    return;
  }
  const std::string rerecord = "; if the change is on purpose, record again with\n  " + RecordCommand();
  const Recording kept = ReadRecording(remote::kProtocolVersion);
  Expect(kept.client == first.client, [&] {
    return "the phone's frames changed:\n" + Joined(kept.client) + "---\n" + Joined(first.client) + rerecord;
  });
  Expect(kept.server == first.server, [&] {
    return "the server's replies to the phone changed:\n" + Joined(kept.server) + "---\n" + Joined(first.server) +
           rerecord;
  });
  std::set<std::string> window;
  for (std::int64_t protocol = std::min(remote::kMinMobileClientProtocol, remote::kMinServerProtocolForMobile);
       protocol <= remote::kProtocolVersion; ++protocol) {
    window.insert(std::to_string(protocol));
  }
  std::set<std::string> present;
  for (const auto& entry : std::filesystem::directory_iterator(Recordings())) {
    present.insert(entry.path().filename().string());
  }
  Expect(present == window, [&] {
    std::string text = "the recordings are exactly the protocols of the mobile window; present:";
    for (const std::string& name : present) {
      text += " " + name;
    }
    return text + "; remove those outside the window" + rerecord;
  });
  const std::set<std::string> listed(remote::kMobileProfileMethods.begin(), remote::kMobileProfileMethods.end());
  for (const std::string& protocol : present) {
    Expect(SentMethods(ReadLines(Recordings() / protocol / "client.jsonl")) == listed,
           "the recording of protocol " + protocol + " uses exactly kMobileProfileMethods" + rerecord);
  }
}

void TestAPhoneInTheWindowIsServed() {
  for (std::int64_t protocol = remote::kMinMobileClientProtocol; protocol <= remote::kProtocolVersion; ++protocol) {
    const Recording recorded = ReadRecording(protocol);
    ShortServerDir dir;
    StartServer(dir);
    const auto desktop = OpenASettledTerminal(dir);
    util::UniqueFd socket(platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path())));
    Expect(socket.Get() >= 0, "the recorded phone reaches the server");
    FrameWire wire(socket.Get());
    std::map<std::uint64_t, std::string> asked;
    for (const std::string& line : recorded.client) {
      const remote::Frame frame = FromLine(line);
      if (frame.type == remote::FrameType::Request) {
        asked[frame.id] = Payload(frame)["method"].AsString();
      }
      Expect(wire.Send(frame), "the recorded phone sends its frame");
    }
    const auto deadline = std::chrono::steady_clock::now() + kWait;
    while (!asked.empty()) {
      const std::optional<remote::Frame> frame = wire.Receive(deadline);
      Expect(frame.has_value(), "the server answers the phone of protocol " + std::to_string(protocol));
      const auto it = asked.find(frame->id);
      if (frame->type != remote::FrameType::Response || it == asked.end()) {
        continue;
      }
      const util::JsonValue reply = Payload(*frame);
      Expect(reply.HasKey("result") && !reply.HasKey("error"),
             it->second + " from a phone of protocol " + std::to_string(protocol) + " is served: " + frame->payload);
      if (it->second == remote::method::kServerHello) {
        std::string why;
        const std::optional<remote::HelloReply> hello = remote::HelloReplyFromJson(reply["result"], &why);
        Expect(hello.has_value() && hello->min_protocol == remote::kMinMobileClientProtocol &&
                   !hello->capabilities.empty(),
               "the hello reply decodes, names the mobile minimum and grants capabilities: " + why);
      }
      asked.erase(it);
    }
  }
}

std::optional<remote::RemotePeer::RpcError> Refusal(remote::RemoteServerClient& client, std::string_view method) {
  std::mutex mutex;
  std::optional<remote::RemotePeer::RpcError> refusal;
  std::atomic<bool> done{false};
  client.peer().Request(method, util::JsonValue(util::JsonObject{}), remote::Lane::Interactive,
                        [&](std::optional<util::JsonValue>, std::optional<remote::RemotePeer::RpcError> error) {
                          std::lock_guard lock(mutex);
                          refusal = std::move(error);
                          done = true;
                        });
  Expect(WaitUntil([&] { return done.load(); }, kWait), [&] { return "the server answers " + std::string(method); });
  std::lock_guard lock(mutex);
  return refusal;
}

void TestAPhoneIsServedOnlyItsMethods() {
  ShortServerDir dir;
  StartServer(dir);
  auto phone = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
  std::string error;
  Expect(fd >= 0 && phone->ConnectFds(fd, fd, remote::MobileHello("0.0.0"), &error), "a phone says hello: " + error);
  for (const std::string_view method : {remote::method::kServerStatus, remote::method::kFileRead,
                                        remote::method::kFsOp, std::string_view("proc/spawn")}) {
    const std::optional<remote::RemotePeer::RpcError> refusal = Refusal(*phone, method);
    Expect(refusal.has_value() && refusal->code == remote::kErrorUnknownMethod &&
               refusal->message == remote::kNotOfferedMessage,
           std::string(method) + " is not offered to a phone");
  }
  for (const std::string_view method : remote::kMobileProfileMethods) {
    const std::optional<remote::RemotePeer::RpcError> refusal = Refusal(*phone, method);
    Expect(!refusal.has_value() || refusal->message != remote::kNotOfferedMessage,
           std::string(method) + " is offered to a phone");
  }
}

void TestAPhoneKeepsReceivingPastItsCredit() {
  ShortServerDir dir;
  StartServer(dir);
  auto phone = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
  std::string error;
  Expect(fd >= 0 && phone->ConnectFds(fd, fd, remote::MobileHello("0.0.0"), &error), "a phone says hello: " + error);
  constexpr std::size_t kCredit = 16 * 1024;
  terminal::TerminalSession session;
  const auto channel = remote::RemoteTerminalChannel::Open(
      phone,
      terminal::HostTerminalSource::OpenRequest{
          .working_directory = "/",
          .shell = {"sh", "-c", "head -c 1000000 /dev/zero | tr '\\0' x; echo; echo past-$((6*7)); sleep 600"},
          .credit_bytes = kCredit},
      session, [](const std::filesystem::path& path) { return path; });
  Expect(channel != nullptr, "the phone opens a terminal");
  Expect(WaitUntil([&] { return ScreenText(session).find("past-42") != std::string::npos; }, kWait),
         [&] { return "a phone sent sixty times its credit keeps receiving to the end:\n" + ScreenText(session); });
  session.Stop();
}

void TestThePhoneTalksToAServerInTheWindow() {
  Mirror screen(24, 80);
  screen.Write("ready");
  const std::string first_frame = screen.NextWire();
  for (std::int64_t protocol = remote::kMinServerProtocolForMobile; protocol <= remote::kProtocolVersion;
       ++protocol) {
    const Recording recorded = ReadRecording(protocol);
    std::map<std::uint64_t, std::string> methods;
    for (const std::string& line : recorded.client) {
      const remote::Frame frame = FromLine(line);
      methods[frame.id] = Payload(frame)["method"].AsString();
    }
    std::map<std::string, remote::Frame> answers;
    for (const std::string& line : recorded.server) {
      const remote::Frame frame = FromLine(line);
      if (frame.type == remote::FrameType::Response) {
        answers[methods[frame.id]] = frame;
      }
    }
    SocketPair pair = MakeSocketPair();
    std::mutex mutex;
    std::vector<std::string> unanswered;
    std::thread server([&] {
      FrameWire wire(pair.far.Get());
      PumpFramesUntilHangUp<1>({&wire}, [&](std::size_t, const remote::Frame& frame) {
        if (frame.type != remote::FrameType::Request) {
          return;
        }
        const std::string method = Payload(frame)["method"].AsString();
        const auto answer = answers.find(method);
        if (answer == answers.end()) {
          std::lock_guard lock(mutex);
          unanswered.push_back(method);
          return;
        }
        remote::Frame reply = answer->second;
        reply.id = frame.id;
        (void)wire.Send(reply);
        if (method == remote::method::kTermAttach) {
          (void)wire.Send(remote::Frame{.type = remote::FrameType::TermFrame,
                                        .id = static_cast<std::uint64_t>(Payload(frame)["params"]["handle"].AsInt()),
                                        .payload = first_frame});
        }
      });
    });
    const PhoneSession phone = RunThePhone(std::move(pair.near));
    server.join();
    const std::string server_name = "a recorded server of protocol " + std::to_string(protocol);
    Expect(phone.connected, "the phone says hello to " + server_name + ": " + phone.error);
    Expect(phone.ponged, "and its heartbeat is answered by " + server_name);
    Expect(phone.attached, "and it attaches to the terminal " + server_name + " lists: " + phone.error);
    Expect(phone.folders.has_value(), "and it lists the folders of " + server_name + ": " + phone.error);
    Expect(phone.started_and_ended, "and it starts and ends a terminal on " + server_name + ": " + phone.error);
    Expect(unanswered.empty(), [&] {
      return "the phone asked " + server_name + " for what it never recorded: " +
             (unanswered.empty() ? std::string() : unanswered.front());
    });
  }
}

}

void RegisterMobileProfileTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MobileProfile/TheRecordingsAreCurrent", TestTheRecordingsAreCurrent);
  AddTest(tests, "MobileProfile/APhoneInTheWindowIsServed", TestAPhoneInTheWindowIsServed);
  AddTest(tests, "MobileProfile/ThePhoneTalksToAServerInTheWindow", TestThePhoneTalksToAServerInTheWindow);
  AddTest(tests, "MobileProfile/APhoneIsServedOnlyItsMethods", TestAPhoneIsServedOnlyItsMethods);
  AddTest(tests, "MobileProfile/APhoneKeepsReceivingPastItsCredit", TestAPhoneKeepsReceivingPastItsCredit);
}

}
