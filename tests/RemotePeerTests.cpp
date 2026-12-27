#include "TestSupport.h"

#include "platform/HostPlatform.h"

#include "project/remote/LinkHeartbeat.h"
#include "project/remote/RemoteFrame.h"
#include "project/remote/RemotePeer.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteWorkspace.h"
#include "util/JsonValue.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace microide::tests {
namespace {

using project::remote::LinkHeartbeat;
namespace remote = project::remote;

void TestHeartbeatDeclaresDeathAfterThreeMisses() {
  LinkHeartbeat heartbeat;
  Expect(heartbeat.Tick(0) == 0, "the first ping goes at once");
  Expect(!heartbeat.Tick(1999).has_value(), "nothing before the interval");
  Expect(heartbeat.Tick(2000) == 2000 && heartbeat.Tick(4000) == 4000, "one ping per interval");
  Expect(!heartbeat.dead(), "two seconds into the third miss it is not dead yet");
  Expect(!heartbeat.Tick(6000).has_value() && heartbeat.dead(),
         "three misses: dead at 6 s, no fourth ping");
}

void TestHeartbeatSleepsUntilItsNextDeadline() {
  LinkHeartbeat heartbeat;
  Expect(heartbeat.NextTickDelayMs(0) == 0, "before the first ping: due now");
  std::int64_t now = 0;
  std::vector<std::int64_t> pings;
  int ticks = 0;
  while (!heartbeat.dead() && ticks < 10) {
    ++ticks;
    if (const auto stamp = heartbeat.Tick(now)) {
      pings.push_back(*stamp);
    }
    now += heartbeat.NextTickDelayMs(now);
  }
  Expect((pings == std::vector<std::int64_t>{0, 2000, 4000}) && heartbeat.dead() && ticks == 4,
         "three pings and the verdict in four ticks: " + std::to_string(ticks));
  LinkHeartbeat answered;
  (void)answered.Tick(0);
  Expect(answered.NextTickDelayMs(500) == 1500, "mid-interval: sleep the rest of it");
  answered.OnPong(0, 700);
  Expect(answered.NextTickDelayMs(700) == 1300, "an answer does not move the next ping");
}

void TestHeartbeatAnswerResetsMissesAndMeasuresRtt() {
  LinkHeartbeat heartbeat;
  (void)heartbeat.Tick(0);
  (void)heartbeat.Tick(2000);
  (void)heartbeat.Tick(4000);
  heartbeat.OnPong(4000, 4080);
  Expect(heartbeat.outstanding() == 0 && heartbeat.rtt_ms() == 80, "an answer clears the misses");
  (void)heartbeat.Tick(6000);
  Expect(!heartbeat.dead(), "and the link lives");
  heartbeat.OnPong(6000, 6160);
  Expect(heartbeat.rtt_ms() == 80 + (160 - 80) / 8, "the RTT is smoothed, not replaced");
  heartbeat.OnPong(123456, 123500);
  heartbeat.OnPong(-5, 0);
  Expect(heartbeat.rtt_ms() == 90, "stamps it never sent are ignored");
}

void TestHeartbeatCountsAnythingHeardAsLife() {
  LinkHeartbeat heartbeat;
  (void)heartbeat.Tick(0);
  (void)heartbeat.Tick(2000);
  (void)heartbeat.Tick(4000);
  heartbeat.OnHeard(4500);
  (void)heartbeat.Tick(6000);
  Expect(!heartbeat.dead() && heartbeat.outstanding() == 1,
         "a link busy with a large file is alive while its pongs wait behind the file");
  (void)heartbeat.Tick(8000);
  (void)heartbeat.Tick(10000);
  heartbeat.OnHeard(4500);
  (void)heartbeat.Tick(12000);
  Expect(heartbeat.dead(), "what was heard before the last ping does not keep a silent link alive");
}

void TestANamedRootRoundTripsAndIsChecked() {
  std::string error;
  const auto request = remote::HelloRequestFromJson(
      *util::ParseJson(util::SerializeJson(remote::ToJson(remote::HelloRequest{.release = "x", .named_root = "notes"}))),
      &error);
  Expect(request.has_value() && request->named_root == "notes" && request->root.empty(),
         "a hello naming a root round-trips: " + error);
  Expect(!remote::HelloRequestFromJson(
              *util::ParseJson(R"({"protocol":8,"min_protocol":8,"release":"x","root":"/p","named_root":"notes"})"),
              &error)
              .has_value(),
         "a hello naming a root by path and by name is refused");
  Expect(!remote::HelloRequestFromJson(*util::ParseJson(R"({"protocol":8,"min_protocol":8,"release":"x","named_root":")" +
                                                         std::string(65, 'n') + R"("})"),
                                       &error)
              .has_value(),
         "an oversized root name is refused");
  const remote::NamedRoot notes{
      .name = "notes", .path = "/home/dev/.local/share/microide/notes", .machine_id = std::string(32, 'a')};
  const auto reply = remote::HelloReplyFromJson(
      *util::ParseJson(util::SerializeJson(
          remote::ToJson(remote::HelloReply{.release = "x", .daemon_epoch = "e", .named_root = notes}))),
      &error);
  Expect(reply.has_value() && reply->named_root == std::optional(notes), "the served root round-trips: " + error);
  for (const char* named : {R"("notes")", R"({"path":"/n"})", R"({"name":"notes","path":"/n","machine_id":7})"}) {
    const std::string json = R"({"protocol":8,"min_protocol":8,"release":"x","daemon_epoch":"e","named_root":)" +
                             std::string(named) + "}";
    Expect(!remote::HelloReplyFromJson(*util::ParseJson(json), &error).has_value(),
           std::string("a malformed served root is refused: ") + named);
  }
}

void TestTheMachineIdIsThirtyTwoHexDigits() {
  Expect(platform::MachineIdFromText("0123456789abcdef0123456789abcdef\n") == "0123456789abcdef0123456789abcdef",
         "the id is read without its newline");
  Expect(platform::MachineIdFromText("").empty() && platform::MachineIdFromText("uninitialized\n").empty() &&
             platform::MachineIdFromText("0123456789ABCDEF0123456789abcdef").empty() &&
             platform::MachineIdFromText("0123456789abcdef0123456789abcde").empty(),
         "an empty, uninitialized, upper-case or short id is no id");
}

void TestHelloRoundTripsAndValidates() {
  remote::HelloReply reply{.release = "2.14.0",
                           .daemon_epoch = "e-1",
                           .capabilities = {"git", "watch"},
                           .session_survival = {.kill_user_processes = true, .linger = false},
                           .settings = {.backfill_inflight_bytes = 131072}};
  std::string error;
  const auto decoded = remote::HelloReplyFromJson(
      *util::ParseJson(util::SerializeJson(remote::ToJson(reply))), &error);
  Expect(decoded.has_value() && decoded->release == "2.14.0" && decoded->daemon_epoch == "e-1" &&
             decoded->capabilities.size() == 2 && decoded->session_survival.kill_user_processes &&
             decoded->settings.backfill_inflight_bytes == 131072,
         "a hello reply round-trips: " + error);
  Expect(!decoded.has_value() || !decoded->ephemeral_ports.has_value(),
         "an unreported ephemeral range stays unreported");
  reply.ephemeral_ports = remote::PortRange{.low = 40000, .high = 50000};
  const auto with_range = remote::HelloReplyFromJson(
      *util::ParseJson(util::SerializeJson(remote::ToJson(reply))), &error);
  Expect(with_range.has_value() && with_range->ephemeral_ports == remote::PortRange{.low = 40000, .high = 50000} &&
             with_range->ephemeral_ports->Contains(40000) && !with_range->ephemeral_ports->Contains(39999),
         "the host's ephemeral range round-trips: " + error);
  for (const char* range : {R"([50000,40000])", R"([0,10])", R"([1,70000])", R"(["1","2"])", R"([1])", R"(7)"}) {
    const std::string json = R"({"protocol":1,"min_protocol":1,"release":"x","daemon_epoch":"e","ephemeral_ports":)" +
                             std::string(range) + "}";
    const auto odd = remote::HelloReplyFromJson(*util::ParseJson(json), &error);
    Expect(odd.has_value() && !odd->ephemeral_ports.has_value(),
           std::string("a malformed range is not reported, and not a failure: ") + range + " " + error);
  }
  const auto request = remote::HelloRequestFromJson(
      *util::ParseJson(util::SerializeJson(remote::ToJson(
          remote::HelloRequest{.release = "x", .settings = {.backfill_inflight_bytes = 5}}))),
      &error);
  Expect(request.has_value() && request->settings.backfill_inflight_bytes == 5,
         "the client's settings round-trip: " + error);
  const auto with_cap = remote::HelloRequestFromJson(
      *util::ParseJson(util::SerializeJson(remote::ToJson(
          remote::HelloRequest{.release = "x", .settings = {.max_manifest_files = 250'000}}))),
      &error);
  Expect(with_cap.has_value() && with_cap->settings.max_manifest_files == 250'000,
         "the content-set cap round-trips: " + error);
  const auto older = remote::HelloRequestFromJson(
      *util::ParseJson(R"({"protocol":1,"min_protocol":1,"release":"x","settings":{"backfill_inflight_bytes":0},"profile":"desktop"})"),
      &error);
  Expect(older.has_value() && older->settings.max_manifest_files == 0, "an older client names no cap");
  Expect(remote::EffectiveMaxManifestFiles(0) == remote::kDefaultMaxManifestFiles &&
             remote::kDefaultMaxManifestFiles > 99'093 &&
             remote::EffectiveMaxManifestFiles(10) == 10 &&
             remote::EffectiveMaxManifestFiles(std::int64_t{1} << 40) == remote::kMaxManifestFilesCeiling &&
             static_cast<std::int64_t>(remote::RemoteWorkspace::kMaxManifestRows) >=
                 remote::kMaxManifestFilesCeiling,
         "0 is the default; anything else is clamped to what a client accepts");
  Expect(remote::EffectiveBackfillInflightBytes(0) == 0 &&
             remote::EffectiveBackfillInflightBytes(5) == 64 * 1024 &&
             remote::EffectiveBackfillInflightBytes(std::int64_t{1} << 40) == 64 * 1024 * 1024,
         "0 stays adaptive; anything else is clamped");

  const auto bad = [](std::string_view json) {
    std::string why;
    return !remote::HelloRequestFromJson(*util::ParseJson(json), &why).has_value() && !why.empty();
  };
  Expect(bad(R"({"protocol":1,"min_protocol":1})"), "a missing release is refused");
  Expect(bad(R"({"protocol":"1","min_protocol":1,"release":"x"})"), "a string version is refused");
  Expect(bad(R"({"protocol":1,"min_protocol":2,"release":"x","profile":"desktop"})"), "min above protocol is refused");
  Expect(bad(R"({"protocol":0,"min_protocol":0,"release":"x"})"), "version 0 is refused");
  Expect(bad(std::string(R"({"protocol":1,"min_protocol":1,"release":")") + std::string(100, 'x') +
             "\"}"),
         "an oversized release is refused");
  Expect(bad("[]"), "a non-object is refused");
  Expect(bad(R"({"protocol":1,"min_protocol":1,"release":"x","settings":{"backfill_inflight_bytes":-1}})"),
         "a negative bulk bound is refused");
  Expect(bad(R"({"protocol":1,"min_protocol":1,"release":"x","settings":{"max_manifest_files":-1}})"),
         "a negative content-set cap is refused");
}

void TestMinimumProtocolVersionIsADeliberateChoice() {
  Expect(remote::kMinProtocolVersion == 9,
         "kMinProtocolVersion changed: an upgrade now restarts host servers (and ends their "
         "terminals) -- say so in CHANGELOG.md, then update this pin");
}

void TestAGitCommandCountsAsAMutationByWhatItsFormDoes() {
  using remote::IsGitMutation;
  Expect(!IsGitMutation({"git", "config", "--get", "branch.main.remote"}), "reading a setting");
  Expect(IsGitMutation({"git", "config", "branch.main.remote", "origin"}), "writing a setting");
  Expect(IsGitMutation({"git", "config", "--unset", "branch.main.remote"}), "removing a setting");
  Expect(!IsGitMutation({"git", "-C", "/w", "worktree", "list", "--porcelain"}), "listing the worktrees");
  Expect(IsGitMutation({"git", "worktree", "add", "../other"}), "adding a worktree");
  Expect(IsGitMutation({"git", "config"}), "a form that is not named is not known to be a read");
}

void TestReleaseOrderingIsNumericAndRefusesTheUnparseable() {
  Expect(remote::ReleaseIsOlder("2.12.0", "2.13.0"), "a minor bump is newer");
  Expect(remote::ReleaseIsOlder("2.9.0", "2.10.0"), "numerically, not as text");
  Expect(remote::ReleaseIsOlder("2.13", "2.13.1"), "a missing part reads as 0");
  Expect(!remote::ReleaseIsOlder("2.13", "2.13.0"), "equal is not older");
  Expect(!remote::ReleaseIsOlder("2.14.0", "2.13.9"), "newer is not older");
  Expect(!remote::ReleaseIsOlder("test", "2.13.0") && !remote::ReleaseIsOlder("2.12.0", "test"),
         "an unparseable release never orders");
  Expect(!remote::ReleaseIsOlder("2.12.", "2.13") && !remote::ReleaseIsOlder("", "1") &&
             !remote::ReleaseIsOlder("2.x", "3"),
         "nor does a malformed one");
}

void TestCompatibilityNamesBothReleases() {
  Expect(!remote::CheckProtocolCompatibility({.protocol = 3, .min_protocol = 2, .release = "2.14"},
                                         {.protocol = 2, .min_protocol = 1, .release = "2.12"}, remote::ClientProfile::Desktop).has_value(),
         "a newer client and an older server whose wire still fits are compatible");
  const auto too_old = remote::CheckProtocolCompatibility({.protocol = 3, .min_protocol = 3, .release = "2.14"},
                                         {.protocol = 2, .min_protocol = 1, .release = "2.12"}, remote::ClientProfile::Desktop);
  Expect(too_old.has_value() && too_old->find("2.12") != std::string::npos &&
             too_old->find("2.14") != std::string::npos &&
             too_old->find("too old for this microide") != std::string::npos,
         "a server below the client's floor is reported, naming both releases");
  const auto client_old = remote::CheckProtocolCompatibility({.protocol = 1, .min_protocol = 1, .release = "2.10"},
                                         {.protocol = 4, .min_protocol = 3, .release = "2.20"}, remote::ClientProfile::Desktop);
  Expect(client_old.has_value() && client_old->find("this microide 2.10") != std::string::npos,
         "and so is a client below the server's floor");
}

void TestAHelloNamesItsProfile() {
  std::string error;
  const auto round_trip = [&](const remote::HelloRequest& hello) {
    return remote::HelloRequestFromJson(*util::ParseJson(util::SerializeJson(remote::ToJson(hello))), &error);
  };
  const auto phone = round_trip(remote::MobileHello("3.1.0"));
  Expect(phone.has_value() && phone->profile == remote::ClientProfile::Mobile && phone->release == "3.1.0" &&
             phone->protocol == remote::kProtocolVersion &&
             phone->min_protocol == remote::kMinServerProtocolForMobile,
         "a phone's hello says mobile and carries the phone's own minimum for servers: " + error);
  const auto desktop = round_trip(remote::HelloRequest{.release = "3.1.0"});
  Expect(desktop.has_value() && desktop->profile == remote::ClientProfile::Desktop, "a desktop's says desktop");
  error.clear();
  const auto unnamed = remote::HelloRequestFromJson(
      *util::ParseJson(R"({"protocol":1,"min_protocol":1,"release":"x"})"), &error);
  Expect(!unnamed.has_value() && error == "profile must be desktop or mobile",
         "a hello that names no profile is refused: " + error);
  for (const std::string_view profile : {R"("tablet")", R"("Mobile")", "1"}) {
    error.clear();
    const auto refused = remote::HelloRequestFromJson(
        *util::ParseJson(R"({"protocol":1,"min_protocol":1,"release":"x","profile":)" + std::string(profile) + "}"),
        &error);
    Expect(!refused.has_value() && error == "profile must be desktop or mobile",
           [&] { return "an unknown profile is refused: " + std::string(profile) + " -> " + error; });
  }
}

void TestAPhoneSaysWhichSideIsTooOldAndWhatToUpdate() {
  Expect(remote::CheckProtocolCompatibility({.protocol = 6, .min_protocol = 6, .release = "3.0.0"},
                                         {.protocol = 8, .min_protocol = 7, .release = "3.2.0"}, remote::ClientProfile::Mobile) ==
             "this app 3.0.0 (protocol 6) is too old for the host's microide-server 3.2.0 (protocol 8): "
             "update the app",
         "an app below the server's mobile minimum is told to update the app");
  Expect(remote::CheckProtocolCompatibility({.protocol = 8, .min_protocol = 7, .release = "3.2.0"},
                                         {.protocol = 6, .min_protocol = 6, .release = "3.0.0"}, remote::ClientProfile::Mobile) ==
             "the host's microide-server 3.0.0 (protocol 6) is too old for this app 3.2.0 (protocol 8): "
             "open the host once from microide on a PC to update it",
         "a server below the app's minimum is updated from a PC, which installs its own");
  Expect(remote::DescribeRefusal(remote::MobileHello("3.1.0")) ==
             "the host's microide-server refused this app 3.1.0 (protocol " +
                 std::to_string(remote::kProtocolVersion) +
                 "): update the app and microide on the PC to the same release",
         "a refusal without a reply to judge says only what is known");
  Expect(remote::DescribeRefusal(remote::HelloRequest{.protocol = 3, .release = ""}) ==
             "the host's microide-server refused this microide unknown (protocol 3)",
         "a desktop's refusal keeps its words");
}

struct Pair {
  int a = -1;
  int b = -1;
  Pair() {
    int fds[2];
    Expect(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0, "socketpair");
    a = fds[0];
    b = fds[1];
  }
};

struct Result {
  std::mutex mutex;
  std::optional<util::JsonValue> value;
  std::optional<remote::RemotePeer::RpcError> error;
  std::atomic<bool> done{false};
  remote::RemotePeer::ResponseHandler Handler() {
    return [this](std::optional<util::JsonValue> result,
                  std::optional<remote::RemotePeer::RpcError> rpc_error) {
      std::lock_guard lock(mutex);
      value = std::move(result);
      error = std::move(rpc_error);
      done = true;
    };
  }
};

void TestRequestsAndErrorsRoundTrip() {
  Pair pair;
  remote::RemotePeer server;
  server.OnRequest("echo", [&server](std::uint64_t id, const util::JsonValue& params) {
    server.Reply(id, params);
  });
  remote::RemotePeer client;
  Expect(server.Start(pair.b, pair.b, {}) && client.Start(pair.a, pair.a, {}), "start");

  Result echoed;
  util::JsonObject params;
  params["text"] = util::JsonValue("héllo");
  Expect(client.Request("echo", util::JsonValue(params), remote::Lane::Interactive,
                        echoed.Handler()) != 0,
         "the request is sent");
  Result unknown;
  client.Request("nope", util::JsonValue(nullptr), remote::Lane::Interactive, unknown.Handler());
  Expect(WaitUntil([&]() { return echoed.done.load() && unknown.done.load(); }), "both answered");
  std::lock_guard lock_a(echoed.mutex);
  Expect(echoed.value.has_value() && (*echoed.value)["text"].AsString() == "héllo", "echoed");
  std::lock_guard lock_b(unknown.mutex);
  Expect(unknown.error.has_value() && unknown.error->code == remote::kErrorUnknownMethod,
         "unknown method is an error reply");
}

void TestACrowdedPeerTurnsARequestAwayAndGoesOn() {
  Pair pair;
  remote::RemotePeer server;
  server.OnRequest("wait", [](std::uint64_t, const util::JsonValue&) {});
  remote::RemotePeer client;
  Expect(server.Start(pair.b, pair.b, {}) && client.Start(pair.a, pair.a, {}), "start");
  std::uint64_t first = 0;
  for (std::size_t i = 0; i < remote::RemotePeer::kMaxPendingIncoming; ++i) {
    const std::uint64_t id = client.Request("wait", util::JsonValue(nullptr), remote::Lane::Interactive,
                                            [](std::optional<util::JsonValue>, std::optional<remote::RemotePeer::RpcError>) {});
    first = first == 0 ? id : first;
  }
  Result refused;
  client.Request("wait", util::JsonValue(nullptr), remote::Lane::Interactive, refused.Handler());
  Expect(WaitUntil([&] { return refused.done.load(); }, std::chrono::seconds(30)), "one request too many is answered");
  Expect(refused.error.has_value(), "with a refusal");
  server.Reply(first, util::JsonValue(true));
  Result next;
  client.Request("nope", util::JsonValue(nullptr), remote::Lane::Interactive, next.Handler());
  Expect(WaitUntil([&] { return next.done.load(); }, std::chrono::seconds(30)), "and the connection goes on");
}

void TestAnAdmittedSetTurnsAwayEveryOtherMethod() {
  Pair pair;
  remote::RemotePeer server;
  std::atomic<int> heard{0};
  server.OnRequest("echo", [&server](std::uint64_t id, const util::JsonValue& params) { server.Reply(id, params); });
  server.OnRequest("other", [&server](std::uint64_t id, const util::JsonValue& params) { server.Reply(id, params); });
  server.OnNotification("note", [&heard](std::uint64_t, const util::JsonValue&) { ++heard; });
  server.OnNotification("aside", [&heard](std::uint64_t, const util::JsonValue&) { ++heard; });
  std::atomic<int> typed{0};
  std::atomic<int> written{0};
  server.OnContent([&](remote::FrameType type, std::uint64_t, std::string) {
    ++(type == remote::FrameType::WriteData ? written : typed);
  });
  static constexpr std::array<std::string_view, 2> kMethods{"echo", "note"};
  static constexpr std::array<remote::FrameType, 1> kContent{remote::FrameType::WriteData};
  server.Admit({.methods = kMethods, .content = kContent, .refusal = "not on this link"});
  remote::RemotePeer client;
  Expect(server.Start(pair.b, pair.b, {}) && client.Start(pair.a, pair.a, {}), "start");

  Result admitted;
  Result refused;
  client.Request("echo", util::JsonValue(nullptr), remote::Lane::Interactive, admitted.Handler());
  client.Request("other", util::JsonValue(nullptr), remote::Lane::Interactive, refused.Handler());
  client.SendContent(remote::FrameType::ProcStdin, 1, "x", remote::Lane::Interactive);
  client.SendContent(remote::FrameType::TermInput, 1, "x", remote::Lane::Interactive);
  client.SendContent(remote::FrameType::WriteData, 1, "x", remote::Lane::Interactive);
  Expect(client.Notify("aside", util::JsonValue(nullptr)) && client.Notify("note", util::JsonValue(nullptr)),
         "the notifications are sent");
  Expect(WaitUntil([&]() { return admitted.done.load() && refused.done.load() && heard.load() == 1; }),
         "every message is answered or heard");
  std::lock_guard lock_a(admitted.mutex);
  Expect(admitted.value.has_value(), "an admitted request is served");
  std::lock_guard lock_b(refused.mutex);
  Expect(refused.error.has_value() && refused.error->code == remote::kErrorUnknownMethod &&
             refused.error->message == "not on this link",
         "a request outside the set gets the set's one refusal, though a handler exists");
  Expect(written.load() == 1 && typed.load() == 0, "content the set does not name reaches no handler");
  Expect(server.dropped_unadmitted() == 3, "and what is dropped, a notification or content, is counted");
}

void TestLastHeardIsWhenTheOtherSideLastAnswered() {
  Pair pair;
  remote::RemotePeer server;
  server.OnRequest("echo", [&server](std::uint64_t id, const util::JsonValue& params) {
    server.Reply(id, params);
  });
  remote::RemotePeer client;
  Expect(server.Start(pair.b, pair.b, {}) && client.Start(pair.a, pair.a, {}), "start");
  const auto asked = std::chrono::steady_clock::now();
  Expect(client.last_heard() <= asked, "nothing heard yet");
  Result echoed;
  Expect(client.Request("echo", util::JsonValue(nullptr), remote::Lane::Interactive, echoed.Handler()) != 0,
         "the request is sent");
  Expect(WaitUntil([&]() { return echoed.done.load(); }), "answered");
  Expect(client.last_heard() >= asked && client.last_heard() <= std::chrono::steady_clock::now(),
         "the answer's arrival is when the other side was last heard");
}

void TestMalformedBodyIsRejectedAndTheConnectionContinues() {
  Pair pair;
  remote::RemotePeer server;
  std::atomic<int> handled{0};
  server.OnRequest("ok", [&](std::uint64_t id, const util::JsonValue&) {
    handled.fetch_add(1);
    server.Reply(id, util::JsonValue(true));
  });
  Expect(server.Start(pair.b, pair.b, {}), "start");
  std::string wire;
  remote::AppendFrame(wire, remote::FrameType::Request, remote::Lane::Interactive, 7, "{not json");
  remote::AppendFrame(wire, remote::FrameType::Request, remote::Lane::Interactive, 8,
                      R"({"method":"ok","params":null})");
  Expect(::write(pair.a, wire.data(), wire.size()) == static_cast<ssize_t>(wire.size()), "write");
  remote::FrameDecoder decoder;
  std::vector<remote::Frame> replies;
  Expect(WaitUntil([&]() {
           char buffer[4096];
           const ssize_t n = ::recv(pair.a, buffer, sizeof(buffer), MSG_DONTWAIT);
           if (n > 0) {
             decoder.Feed(std::string_view(buffer, static_cast<std::size_t>(n)));
             while (auto frame = decoder.Next()) replies.push_back(std::move(*frame));
           }
           return replies.size() >= 2;
         }),
         "both requests are answered");
  Expect(replies[0].id == 7 && util::ParseJson(replies[0].payload)->HasKey("error"),
         "the malformed one gets an error");
  Expect(replies[1].id == 8 && handled.load() == 1, "the next one is handled normally");
  Expect(!server.closed(), "the connection is still up");
  ::close(pair.a);
}

void TestCancelReachesTheHandler() {
  Pair pair;
  remote::RemotePeer server;
  std::atomic<std::uint64_t> held{0};
  std::atomic<std::uint64_t> cancelled{0};
  server.OnRequest("stream", [&](std::uint64_t id, const util::JsonValue&) { held = id; });
  server.OnCancel([&](std::uint64_t id) {
    cancelled = id;
    server.ReplyError(id, remote::kErrorCancelled, "cancelled");
  });
  remote::RemotePeer client;
  Expect(server.Start(pair.b, pair.b, {}) && client.Start(pair.a, pair.a, {}), "start");
  Result result;
  const std::uint64_t id =
      client.Request("stream", util::JsonValue(nullptr), remote::Lane::Bulk, result.Handler());
  Expect(WaitUntil([&]() { return held.load() == id; }), "the handler holds the request");
  Expect(!server.IsCancelled(id), "not cancelled yet");
  Expect(client.Cancel(id), "cancel is sent");
  Expect(WaitUntil([&]() { return result.done.load(); }), "the terminal reply arrives");
  Expect(cancelled.load() == id, "the server's cancel hook saw the id");
  std::lock_guard lock(result.mutex);
  Expect(result.error.has_value() && result.error->code == remote::kErrorCancelled,
         "the caller sees the cancellation");
}

void TestPendingRequestsAreAnsweredOnClose() {
  Pair pair;
  remote::RemotePeer client;
  std::atomic<int> closes{0};
  client.OnClosed([&](std::string_view) { closes.fetch_add(1); });
  Expect(client.Start(pair.a, pair.a, {}), "start");
  Result result;
  client.Request("never", util::JsonValue(nullptr), remote::Lane::Interactive, result.Handler());
  ::close(pair.b);
  Expect(WaitUntil([&]() { return result.done.load() && closes.load() == 1; }),
         "the request is answered and the close reported");
  Expect(client.Request("later", util::JsonValue(nullptr), remote::Lane::Interactive,
                        result.Handler()) == 0,
         "nothing can be sent afterwards");
}

void TestAStreamWaitsForRoomUntilItsReaderCancels() {
  Pair pair;
  remote::RemotePeer host;
  std::atomic<std::uint64_t> asked{0};
  host.OnRequest("stream", [&](std::uint64_t id, const util::JsonValue&) { asked = id; });
  Expect(host.Start(pair.a, pair.a, {}), "start");
  const auto client_sends = [&](remote::FrameType type, std::uint64_t id, std::string_view body) {
    std::string frame;
    Expect(remote::AppendFrame(frame, type, remote::Lane::Interactive, id, body) &&
               ::write(pair.b, frame.data(), frame.size()) == static_cast<ssize_t>(frame.size()),
           "the client's frame is written");
  };
  client_sends(remote::FrameType::Request, 7, R"({"method":"stream","params":null})");
  Await([&] { return asked.load() == 7; }, "the host has the request");
  Expect(host.AwaitSendRoom(7, 0), "with nothing queued there is room");
  Expect(host.SendContent(remote::FrameType::ObjectData, 7, std::string(4 * 1024 * 1024, 'o')), "queued");
  Expect(host.unwritten() > 0, "the client reads nothing, so part of it is unsent");
  std::atomic<bool> ended{false};
  std::atomic<bool> room{true};
  std::jthread stream([&] {
    room = host.AwaitSendRoom(7, 0);
    ended = true;
  });
  Expect(host.AwaitSendRoom(7, 8 * 1024 * 1024), "less than the limit is unsent, so there is room");
  Expect(!ended.load(), "the stream with a lower limit still waits");
  client_sends(remote::FrameType::Notification, 0, R"({"method":"op/cancel","params":{"id":7}})");
  stream.join();
  Expect(!room.load(), "a cancel ends the wait");
  host.Stop();
  ::close(pair.b);
}

void TestAStreamWaitsForRoomUntilItsReaderReads() {
  Pair pair;
  remote::RemotePeer host;
  Expect(host.Start(pair.a, pair.a, {}), "start");
  Expect(host.SendContent(remote::FrameType::ObjectData, 7, std::string(4 * 1024 * 1024, 'o')), "queued");
  std::atomic<bool> room{false};
  std::jthread stream([&] { room = host.AwaitSendRoom(7, 0); });
  remote::RemotePeer client;
  Expect(client.Start(pair.b, pair.b, {}), "the client starts reading");
  stream.join();
  Expect(room.load(), "what the client read made room");
}

void TestAStreamStopsWaitingWhenItsPeerStops() {
  Pair pair;
  remote::RemotePeer host;
  Expect(host.Start(pair.a, pair.a, {}), "start");
  Expect(host.SendContent(remote::FrameType::ObjectData, 7, std::string(4 * 1024 * 1024, 'o')), "queued");
  std::atomic<bool> room{true};
  std::jthread stream([&] { room = host.AwaitSendRoom(7, 0); });
  host.Stop();
  stream.join();
  Expect(!room.load(), "a stopped peer has no room to give");
  ::close(pair.b);
}

void TestADisconnectSendsWhatWasQueuedFirst() {
  Pair pair;
  std::atomic<bool> last_heard{false};
  std::atomic<bool> host_closed{false};
  remote::RemotePeer host;
  host.OnNotification("last", [&](std::uint64_t, const util::JsonValue&) { last_heard = true; });
  host.OnClosed([&](std::string_view) { host_closed = true; });
  {
    remote::RemotePeer client;
    Expect(client.Start(pair.a, pair.a,
                        {.teardown = {.stall = std::chrono::minutes(10), .total = std::chrono::minutes(10)}}),
           "start");
    const util::JsonValue filler(std::string(32 * 1024, '#'));
    constexpr int kMoreThanTheSocketHolds = 256;
    for (int i = 0; i < kMoreThanTheSocketHolds; ++i) {
      client.Notify("filler", filler);
    }
    client.Notify("last", util::JsonValue(nullptr));
    Expect(client.unwritten() > 0, "the host reads nothing yet, so part of the queue is still unsent");
    std::atomic<bool> leaving{false};
    std::thread user([&] {
      leaving = true;
      client.FailAfterFlush(remote::kUserDisconnectReason);
    });
    Expect(WaitUntil([&] { return leaving.load(); }), "the user disconnects");
    Expect(host.Start(pair.b, pair.b, {}), "the host starts reading");
    user.join();
    Expect(client.closed(), "the client is disconnected");
  }
  Expect(WaitUntil([&] { return host_closed.load(); }), "the host sees the client go");
  Expect(last_heard.load(), "and heard what the client had queued before the disconnect");
}

void TestARequestTheCloseTookIsCompletedOnce() {
  Pair pair;
  remote::RemotePeer client;
  Expect(client.Start(pair.a, pair.a, {}), "start");
  std::atomic<int> answered{0};
  const std::uint64_t id = client.Request(
      "racing", util::JsonValue(nullptr), remote::Lane::Interactive,
      [&](std::optional<util::JsonValue>, std::optional<remote::RemotePeer::RpcError>) { answered.fetch_add(1); },
      [&](std::uint64_t) {
        client.Fail("the link dropped");
        Expect(WaitUntil([&]() { return answered.load() > 0; }), "the close answers the request");
      });
  const int completions = answered.load() + (id == 0 ? 1 : 0);
  Expect(completions == 1, "completed exactly once, not " + std::to_string(completions) + " (id " +
                               std::to_string(id) + ", handler ran " + std::to_string(answered.load()) + ")");
}

void TestHeartbeatMeasuresRttAndDetectsADeadPeer() {
  Pair pair;
  remote::RemotePeer server;
  remote::RemotePeer client;
  remote::RemotePeer::Options options;
  options.send_pings = true;
  options.heartbeat.interval_ms = 20;
  Expect(server.Start(pair.b, pair.b, {}) && client.Start(pair.a, pair.a, options), "start");
  Expect(WaitUntil([&]() { return client.rtt_ms().has_value(); }), "an RTT is measured");
  server.Stop();

  Pair silent;
  remote::RemotePeer lonely;
  std::atomic<int> closes{0};
  std::string reason;
  std::mutex reason_mutex;
  lonely.OnClosed([&](std::string_view why) {
    std::lock_guard lock(reason_mutex);
    reason = std::string(why);
    closes.fetch_add(1);
  });
  Expect(lonely.Start(silent.a, silent.a, options), "start the lonely client");
  Expect(WaitUntil([&]() {
           pollfd arrived{.fd = silent.b, .events = POLLIN, .revents = 0};
           return ::poll(&arrived, 1, 0) == 1;
         }),
         "a ping was sent");
  Expect(lonely.pending_request_count() == 0, "unanswered pings are not pending requests: " +
                                                  std::to_string(lonely.pending_request_count()));
  Expect(WaitUntil([&]() { return closes.load() == 1; }, std::chrono::seconds(5)),
         "a peer that never answers is declared dead");
  std::lock_guard lock(reason_mutex);
  Expect(reason.find("link dead") != std::string::npos, "and the reason says so: " + reason);
  ::close(silent.b);
}

}

void RegisterRemotePeerTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemotePeer/AStreamWaitsForRoomUntilItsReaderCancels",
          TestAStreamWaitsForRoomUntilItsReaderCancels);
  AddTest(tests, "RemotePeer/AStreamWaitsForRoomUntilItsReaderReads", TestAStreamWaitsForRoomUntilItsReaderReads);
  AddTest(tests, "RemotePeer/AStreamStopsWaitingWhenItsPeerStops", TestAStreamStopsWaitingWhenItsPeerStops);
  AddTest(tests, "RemotePeer/LastHeardIsWhenTheOtherSideLastAnswered", TestLastHeardIsWhenTheOtherSideLastAnswered);
  AddTest(tests, "RemotePeer/ACrowdedPeerTurnsARequestAwayAndGoesOn", TestACrowdedPeerTurnsARequestAwayAndGoesOn);
  AddTest(tests, "RemotePeer/AnAdmittedSetTurnsAwayEveryOtherMethod", TestAnAdmittedSetTurnsAwayEveryOtherMethod);
  AddTest(tests, "RemotePeer/HeartbeatDeclaresDeathAfterThreeMisses",
          TestHeartbeatDeclaresDeathAfterThreeMisses);
  AddTest(tests, "RemotePeer/HeartbeatSleepsUntilItsNextDeadline", TestHeartbeatSleepsUntilItsNextDeadline);
  AddTest(tests, "RemotePeer/HeartbeatAnswerResetsMissesAndMeasuresRtt",
          TestHeartbeatAnswerResetsMissesAndMeasuresRtt);
  AddTest(tests, "RemotePeer/HeartbeatCountsAnythingHeardAsLife", TestHeartbeatCountsAnythingHeardAsLife);
  AddTest(tests, "RemotePeer/ANamedRootRoundTripsAndIsChecked", TestANamedRootRoundTripsAndIsChecked);
  AddTest(tests, "RemotePeer/TheMachineIdIsThirtyTwoHexDigits", TestTheMachineIdIsThirtyTwoHexDigits);
  AddTest(tests, "RemotePeer/HelloRoundTripsAndValidates", TestHelloRoundTripsAndValidates);
  AddTest(tests, "RemotePeer/CompatibilityNamesBothReleases", TestCompatibilityNamesBothReleases);
  AddTest(tests, "RemotePeer/AHelloNamesItsProfile", TestAHelloNamesItsProfile);
  AddTest(tests, "RemotePeer/APhoneSaysWhichSideIsTooOldAndWhatToUpdate",
          TestAPhoneSaysWhichSideIsTooOldAndWhatToUpdate);
  AddTest(tests, "RemotePeer/MinimumProtocolVersionIsADeliberateChoice",
          TestMinimumProtocolVersionIsADeliberateChoice);
  AddTest(tests, "RemotePeer/AGitCommandCountsAsAMutationByWhatItsFormDoes",
          TestAGitCommandCountsAsAMutationByWhatItsFormDoes);
  AddTest(tests, "RemotePeer/ReleaseOrderingIsNumericAndRefusesTheUnparseable",
          TestReleaseOrderingIsNumericAndRefusesTheUnparseable);
  AddTest(tests, "RemotePeer/RequestsAndErrorsRoundTrip", TestRequestsAndErrorsRoundTrip);
  AddTest(tests, "RemotePeer/ADisconnectSendsWhatWasQueuedFirst", TestADisconnectSendsWhatWasQueuedFirst);
  AddTest(tests, "RemotePeer/ARequestTheCloseTookIsCompletedOnce", TestARequestTheCloseTookIsCompletedOnce);
  AddTest(tests, "RemotePeer/MalformedBodyIsRejectedAndTheConnectionContinues",
          TestMalformedBodyIsRejectedAndTheConnectionContinues);
  AddTest(tests, "RemotePeer/CancelReachesTheHandler", TestCancelReachesTheHandler);
  AddTest(tests, "RemotePeer/PendingRequestsAreAnsweredOnClose",
          TestPendingRequestsAreAnsweredOnClose);
  AddTest(tests, "RemotePeer/HeartbeatMeasuresRttAndDetectsADeadPeer",
          TestHeartbeatMeasuresRttAndDetectsADeadPeer);
}

}
