#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "project/remote/RemoteFrame.h"
#include "util/ContentHash.h"
#include "util/JsonValue.h"

namespace microide::project::remote {

inline constexpr std::int64_t kProtocolVersion = 9;
inline constexpr std::int64_t kMinProtocolVersion = 9;

namespace method {
inline constexpr std::string_view kServerHello = "server/hello";
inline constexpr std::string_view kServerShutdown = "server/shutdown";
inline constexpr std::string_view kServerStatus = "server/status";
inline constexpr std::string_view kActivitySubscribe = "activity/subscribe";
inline constexpr std::string_view kActivityUnsubscribe = "activity/unsubscribe";
inline constexpr std::string_view kActivityChanged = "activity/changed";
inline constexpr std::string_view kProcEnd = "proc/end";
inline constexpr std::string_view kProcStdinTaken = "proc/stdin_taken";
inline constexpr std::string_view kLinkPing = "link/ping";
inline constexpr std::string_view kLinkScope = "link/scope";
inline constexpr std::string_view kOpCancel = "op/cancel";
inline constexpr std::string_view kTermOpen = "term/open";
inline constexpr std::string_view kTermAttach = "term/attach";
inline constexpr std::string_view kTermResize = "term/resize";
inline constexpr std::string_view kTermColors = "term/colors";
inline constexpr std::string_view kTermClose = "term/close";
inline constexpr std::string_view kTermDetach = "term/detach";
inline constexpr std::string_view kTermList = "term/list";
inline constexpr std::string_view kTermFolders = "term/folders";
inline constexpr std::string_view kTermClaimSize = "term/claim-size";
inline constexpr std::string_view kTermAck = "term/ack";
inline constexpr std::string_view kTermScrollback = "term/scrollback";
inline constexpr std::string_view kTermOpenUrl = "term/open-url";
inline constexpr std::string_view kTermEdit = "term/edit";
inline constexpr std::string_view kTermEditDone = "term/edit-done";
inline constexpr std::string_view kTreeManifest = "tree/manifest";
inline constexpr std::string_view kObjectFetch = "object/fetch";
inline constexpr std::string_view kFileWrite = "file/write";
inline constexpr std::string_view kFsOp = "fs/op";
inline constexpr std::string_view kFileUpload = "file/upload";
inline constexpr std::string_view kUploadCapability = "upload";
inline constexpr std::string_view kStatePut = "state/put";
inline constexpr std::string_view kStateGet = "state/get";
inline constexpr std::string_view kStateCapability = "state";
inline constexpr std::size_t kMaxWorkspaceStateBytes = 512u * 1024;
bool IsWorkspaceStateKey(std::string_view key);
inline constexpr std::string_view kWatchSubscribe = "watch/subscribe";
inline constexpr std::string_view kWatchMoved = "watch/moved";
inline constexpr std::string_view kFileRead = "file/read";
inline constexpr std::string_view kServerLog = "server/log";
inline constexpr std::string_view kPortsSubscribe = "ports/subscribe";
inline constexpr std::string_view kPortsListening = "ports/listening";
}

inline constexpr std::string_view kTermDropsPastScrollback = "drops_past_scrollback";

struct Precondition {
  enum class Kind {
    Hash,
    Absent,
    Any,
    Replace,
  };
  Kind kind = Kind::Absent;
  util::ContentHash hash;

  static Precondition Of(const util::ContentHash& hash) { return Precondition{Kind::Hash, hash}; }
  static Precondition NotThere() { return Precondition{Kind::Absent, {}}; }
  static Precondition Anything() { return Precondition{Kind::Any, {}}; }
  static Precondition Replacing() { return Precondition{Kind::Replace, {}}; }
  friend bool operator==(const Precondition&, const Precondition&) = default;
};
util::JsonValue ToJson(const Precondition& precondition);
std::optional<Precondition> PreconditionFromJson(const util::JsonValue& json);

inline constexpr std::int64_t kErrorProtocol = -32600;
inline constexpr std::int64_t kErrorUnknownMethod = -32601;
inline constexpr std::string_view kNotOfferedMessage = "the method is not offered to this client";
inline constexpr std::int64_t kErrorInvalidParams = -32602;
inline constexpr std::int64_t kErrorCancelled = -32800;
inline constexpr std::int64_t kErrorIncompatible = -32001;
inline constexpr std::int64_t kErrorPathRefused = -32002;

struct SessionSurvival {
  bool kill_user_processes = false;
  bool linger = false;
};

struct HelloSettings {
  std::int64_t backfill_inflight_bytes = 0;
  std::int64_t max_manifest_files = 0;
};
inline constexpr std::int64_t kDefaultMaxManifestFiles = 500'000;
inline constexpr std::int64_t kMaxManifestFilesCeiling = 2'000'000;
std::int64_t EffectiveMaxManifestFiles(std::int64_t requested);
std::int64_t EffectiveBackfillInflightBytes(std::int64_t requested);

enum class ClientProfile { Desktop, Mobile };
inline constexpr std::int64_t kFirstProfileProtocol = 7;
inline constexpr std::int64_t kMinMobileClientProtocol = kProtocolVersion;
inline constexpr std::int64_t kMinServerProtocolForMobile = kProtocolVersion;
inline constexpr std::array<std::string_view, 13> kMobileProfileMethods{
    method::kServerHello,   method::kLinkPing,   method::kTermList,       method::kTermFolders,
    method::kTermOpen,      method::kTermAttach, method::kTermResize,     method::kTermClaimSize,
    method::kTermColors,    method::kTermAck,    method::kTermScrollback, method::kTermDetach,
    method::kTermClose};
std::int64_t MinClientProtocol(ClientProfile profile);

struct Admission {
  std::span<const std::string_view> methods;
  std::span<const FrameType> content;
  std::string_view refusal;
};

inline constexpr std::array<FrameType, 1> kMobileProfileContent{FrameType::TermInput};
inline constexpr Admission kMobileProfileAdmission{
    .methods = kMobileProfileMethods, .content = kMobileProfileContent, .refusal = kNotOfferedMessage};

inline constexpr std::string_view kTerminalCapability = "term";
enum class LinkScope { Full, Background };
inline constexpr std::string_view kBackgroundScopeName = "background";
inline constexpr std::string_view kBackgroundScopeMessage =
    "this link has the background scope, which only syncs notes";
inline constexpr std::array<std::string_view, 8> kBackgroundScopeMethods{
    method::kServerHello,    method::kLinkPing,    method::kOpCancel,  method::kTreeManifest,
    method::kWatchSubscribe, method::kObjectFetch, method::kFileWrite, method::kFsOp};
inline constexpr std::array<FrameType, 1> kBackgroundScopeContent{FrameType::WriteData};
inline constexpr Admission kBackgroundScopeAdmission{
    .methods = kBackgroundScopeMethods, .content = kBackgroundScopeContent, .refusal = kBackgroundScopeMessage};
inline constexpr std::string_view kNotesRootName = "notes";
inline constexpr std::size_t kMaxMachineIdBytes = 64;

struct HelloRequest {
  std::int64_t protocol = kProtocolVersion;
  std::int64_t min_protocol = kMinProtocolVersion;
  std::string release;
  std::string root;
  std::string named_root;
  HelloSettings settings;
  ClientProfile profile = ClientProfile::Desktop;
};
HelloRequest MobileHello(std::string release);
std::string DescribeRefusal(const HelloRequest& hello);

struct NamedRoot {
  std::string name;
  std::string path;
  std::string machine_id;
  bool operator==(const NamedRoot&) const = default;
};

struct PortRange {
  std::uint16_t low = 32768;
  std::uint16_t high = 60999;
  bool Contains(std::uint16_t port) const { return port >= low && port <= high; }
  bool operator==(const PortRange&) const = default;
};

struct HelloReply {
  std::int64_t protocol = kProtocolVersion;
  std::int64_t min_protocol = kMinProtocolVersion;
  std::string release;
  std::string daemon_epoch;
  std::vector<std::string> capabilities;
  SessionSurvival session_survival;
  HelloSettings settings;
  std::optional<PortRange> ephemeral_ports;
  std::optional<NamedRoot> named_root;
};

util::JsonValue ToJson(const HelloRequest& hello);
util::JsonValue ToJson(const HelloReply& hello);
std::optional<HelloRequest> HelloRequestFromJson(const util::JsonValue& json, std::string* error);
std::optional<std::string> PreProfileRefusal(const util::JsonValue& json, std::string_view server_release);
std::optional<HelloReply> HelloReplyFromJson(const util::JsonValue& json, std::string* error);

struct ActivityFigures {
  std::optional<std::int64_t> rss_bytes;
  std::optional<std::int32_t> cpu_permille;
  bool operator==(const ActivityFigures&) const = default;
};
void WriteFigures(const ActivityFigures& figures, util::JsonObject& into);
struct ServerTerminal {
  std::uint64_t handle = 0;
  std::string root;
  std::string cwd;
  std::string command;
  std::size_t clients = 0;
  bool exited = false;
  std::optional<int> pid;
  std::optional<std::size_t> scrollback_lines;
  ActivityFigures figures;
  bool operator==(const ServerTerminal&) const = default;
};
struct ServerTerminals {
  std::vector<ServerTerminal> rows;
  bool complete = true;
  bool operator==(const ServerTerminals&) const = default;
};
util::JsonValue ToJson(const ServerTerminal& terminal);
util::JsonValue ToJson(const std::vector<ServerTerminal>& terminals);
std::optional<ServerTerminals> ServerTerminalsFromJson(const util::JsonValue& rows);
struct ServerProcess {
  std::uint64_t handle = 0;
  std::string root;
  std::vector<std::string> argv;
  std::optional<int> pid;
  std::string cwd;
  bool kept = false;
  std::optional<std::chrono::milliseconds> detached_for;
  bool exited = false;
  std::size_t buffered_bytes = 0;
  ActivityFigures figures;
  bool operator==(const ServerProcess&) const = default;
};
struct ServerWorkspace {
  std::string root;
  std::size_t clients = 0;
  std::size_t terminals = 0;
  std::size_t processes = 0;
  std::optional<std::size_t> files;
  std::optional<std::size_t> hashed;
  std::string watch;
  std::optional<std::int64_t> disk_free;
  std::optional<std::int64_t> disk_total;
  std::string disk_mount;
  bool operator==(const ServerWorkspace&) const = default;
};
struct ServerHost {
  std::optional<int> cpus;
  std::optional<std::int32_t> cpu_permille;
  std::optional<std::int64_t> memory_total;
  std::optional<std::int64_t> memory_available;
  bool operator==(const ServerHost&) const = default;
};
struct ServerStatus {
  std::string daemon_epoch;
  std::string release;
  std::optional<int> pid;
  std::optional<SessionSurvival> session_survival;
  std::optional<std::chrono::milliseconds> uptime;
  std::size_t activity_subscribers = 0;
  ActivityFigures server;
  ServerHost host;
  std::vector<ServerWorkspace> workspaces;
  std::optional<ServerTerminals> terminals;
  std::optional<std::vector<ServerProcess>> processes;
};
inline constexpr std::size_t kMaxListedTerminals = 256;
inline constexpr std::size_t kMaxListedProcesses = 1024;
inline constexpr std::size_t kMaxListedWorkspaces = 256;
ServerStatus ServerStatusFromJson(const util::JsonValue& json);
std::optional<std::size_t> CreditFromJson(const util::JsonValue& reply);
std::optional<std::string> RootFromJson(const util::JsonValue& value);
util::JsonValue FoldersToJson(const std::vector<std::string>& roots);
std::optional<std::vector<std::string>> FoldersFromJson(const util::JsonValue& reply);

struct ProtocolSide {
  std::int64_t protocol = 0;
  std::int64_t min_protocol = 0;
  std::string_view release;
};
std::optional<std::string> CheckProtocolCompatibility(const ProtocolSide& client,
                                                      const ProtocolSide& server,
                                                      ClientProfile profile);

bool ReleaseIsOlder(std::string_view a, std::string_view b);

bool IsGitMutation(const std::vector<std::string>& argv);

util::JsonValue StdinTakenJson(std::uint64_t offset);
std::optional<std::uint64_t> StdinTakenFromJson(const util::JsonValue& value);

}
