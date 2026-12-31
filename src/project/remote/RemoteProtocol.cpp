#include "project/remote/RemoteProtocol.h"

#include "util/Parse.h"

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <utility>

namespace microide::project::remote {
namespace {

constexpr std::size_t kMaxReleaseBytes = 64;
constexpr std::size_t kMaxRootBytes = 4096;
constexpr std::size_t kMaxCapabilities = 64;
constexpr std::size_t kMaxCapabilityBytes = 64;
constexpr std::size_t kMaxEpochBytes = 64;
constexpr std::size_t kMaxRootNameBytes = 64;

bool ReadVersion(const util::JsonValue& json, std::string_view key, std::int64_t* out,
                 std::string* error) {
  const util::JsonValue& value = json[key];
  if (!value.IsInt() || value.AsInt() < 1 || value.AsInt() > 1'000'000) {
    *error = std::string(key) + " must be a positive integer";
    return false;
  }
  *out = value.AsInt();
  return true;
}

bool ReadString(const util::JsonValue& json, std::string_view key, std::size_t max_bytes,
                bool required, std::string* out, std::string* error) {
  const util::JsonValue& value = json[key];
  if (value.IsNull() && !required) {
    out->clear();
    return true;
  }
  if (!value.IsString() || value.AsString().size() > max_bytes) {
    *error = std::string(key) + " must be a string of at most " + std::to_string(max_bytes) +
             " bytes";
    return false;
  }
  *out = value.AsString();
  return true;
}

util::JsonValue SettingsJson(const HelloSettings& settings) {
  util::JsonObject object;
  object["backfill_inflight_bytes"] = util::JsonValue(settings.backfill_inflight_bytes);
  object["max_manifest_files"] = util::JsonValue(settings.max_manifest_files);
  return util::JsonValue(std::move(object));
}

constexpr std::string_view kDesktopProfile = "desktop";
constexpr std::string_view kMobileProfile = "mobile";

bool ReadProfile(const util::JsonValue& json, ClientProfile* out, std::string* error) {
  const util::JsonValue& value = json["profile"];
  if (value.IsString() && value.AsString() == kDesktopProfile) {
    *out = ClientProfile::Desktop;
    return true;
  }
  if (value.IsString() && value.AsString() == kMobileProfile) {
    *out = ClientProfile::Mobile;
    return true;
  }
  *error = "profile must be desktop or mobile";
  return false;
}

std::string_view ClientName(ClientProfile profile) {
  return profile == ClientProfile::Mobile ? "app" : "microide";
}

std::string Described(std::string_view release, std::int64_t protocol) {
  return std::string(release.empty() ? std::string_view("unknown") : release) + " (protocol " +
         std::to_string(protocol) + ")";
}

bool ReadSettings(const util::JsonValue& json, HelloSettings* out, std::string* error) {
  const util::JsonValue& settings = json["settings"];
  if (settings.IsNull()) {
    return true;
  }
  const util::JsonValue& bytes = settings["backfill_inflight_bytes"];
  if (!settings.IsObject() || (!bytes.IsNull() && (!bytes.IsInt() || bytes.AsInt() < 0))) {
    *error = "settings.backfill_inflight_bytes must be a non-negative integer";
    return false;
  }
  out->backfill_inflight_bytes = bytes.IsNull() ? 0 : bytes.AsInt();
  const util::JsonValue& files = settings["max_manifest_files"];
  if (!files.IsNull() && (!files.IsInt() || files.AsInt() < 0)) {
    *error = "settings.max_manifest_files must be a non-negative integer";
    return false;
  }
  out->max_manifest_files = files.IsNull() ? 0 : files.AsInt();
  return true;
}

}

std::int64_t MinClientProtocol(ClientProfile profile) {
  switch (profile) {
    case ClientProfile::Mobile:
      return kMinMobileClientProtocol;
    case ClientProfile::Desktop:
      break;
  }
  return kMinProtocolVersion;
}

HelloRequest MobileHello(std::string release) {
  return HelloRequest{.min_protocol = kMinServerProtocolForMobile,
                      .release = std::move(release),
                      .profile = ClientProfile::Mobile};
}

std::string DescribeRefusal(const HelloRequest& hello) {
  std::string message = "the host's microide-server refused this " + std::string(ClientName(hello.profile)) +
                        " " + Described(hello.release, hello.protocol);
  if (hello.profile == ClientProfile::Mobile) {
    message += ": update the app and microide on the PC to the same release";
  }
  return message;
}

std::int64_t EffectiveMaxManifestFiles(std::int64_t requested) {
  return requested <= 0 ? kDefaultMaxManifestFiles : std::min(requested, kMaxManifestFilesCeiling);
}

std::int64_t EffectiveBackfillInflightBytes(std::int64_t requested) {
  constexpr std::int64_t kFloor = 64 * 1024;
  constexpr std::int64_t kCap = 64 * 1024 * 1024;
  return requested <= 0 ? 0 : std::clamp(requested, kFloor, kCap);
}

util::JsonValue ToJson(const HelloRequest& hello) {
  util::JsonObject object;
  object["protocol"] = util::JsonValue(hello.protocol);
  object["min_protocol"] = util::JsonValue(hello.min_protocol);
  object["release"] = util::JsonValue(hello.release);
  object["root"] = util::JsonValue(hello.root);
  if (!hello.named_root.empty()) {
    object["named_root"] = util::JsonValue(hello.named_root);
  }
  object["settings"] = SettingsJson(hello.settings);
  object["profile"] =
      util::JsonValue(std::string(hello.profile == ClientProfile::Mobile ? kMobileProfile : kDesktopProfile));
  return util::JsonValue(std::move(object));
}

util::JsonValue ToJson(const HelloReply& hello) {
  util::JsonObject object;
  object["protocol"] = util::JsonValue(hello.protocol);
  object["min_protocol"] = util::JsonValue(hello.min_protocol);
  object["release"] = util::JsonValue(hello.release);
  object["daemon_epoch"] = util::JsonValue(hello.daemon_epoch);
  util::JsonArray capabilities;
  for (const std::string& capability : hello.capabilities) {
    capabilities.push_back(util::JsonValue(capability));
  }
  object["capabilities"] = util::JsonValue(std::move(capabilities));
  util::JsonObject survival;
  survival["kill_user_processes"] = util::JsonValue(hello.session_survival.kill_user_processes);
  survival["linger"] = util::JsonValue(hello.session_survival.linger);
  object["session_survival"] = util::JsonValue(std::move(survival));
  object["settings"] = SettingsJson(hello.settings);
  if (hello.ephemeral_ports.has_value()) {
    util::JsonArray range;
    range.push_back(util::JsonValue(static_cast<std::int64_t>(hello.ephemeral_ports->low)));
    range.push_back(util::JsonValue(static_cast<std::int64_t>(hello.ephemeral_ports->high)));
    object["ephemeral_ports"] = util::JsonValue(std::move(range));
  }
  if (hello.named_root.has_value()) {
    util::JsonObject named;
    named["name"] = util::JsonValue(hello.named_root->name);
    named["path"] = util::JsonValue(hello.named_root->path);
    named["machine_id"] = util::JsonValue(hello.named_root->machine_id);
    object["named_root"] = util::JsonValue(std::move(named));
  }
  return util::JsonValue(std::move(object));
}

namespace {

struct HelloVersion {
  std::int64_t protocol = 0;
  std::int64_t min_protocol = 0;
  std::string release;
};

std::optional<HelloVersion> HelloVersionFromJson(const util::JsonValue& json, std::string* error) {
  if (!json.IsObject()) {
    *error = "hello must be an object";
    return std::nullopt;
  }
  HelloVersion version;
  if (!ReadVersion(json, "protocol", &version.protocol, error) ||
      !ReadVersion(json, "min_protocol", &version.min_protocol, error) ||
      !ReadString(json, "release", kMaxReleaseBytes, true, &version.release, error)) {
    return std::nullopt;
  }
  return version;
}

}

static_assert(kMinProtocolVersion >= kFirstProfileProtocol);

std::optional<std::string> PreProfileRefusal(const util::JsonValue& json, std::string_view server_release) {
  std::string unread;
  const std::optional<HelloVersion> version = HelloVersionFromJson(json, &unread);
  if (!version.has_value() || version->protocol >= kFirstProfileProtocol || !json["profile"].IsNull()) {
    return std::nullopt;
  }
  return CheckProtocolCompatibility(
      ProtocolSide{.protocol = version->protocol, .min_protocol = version->min_protocol, .release = version->release},
      ProtocolSide{.protocol = kProtocolVersion, .min_protocol = kMinProtocolVersion, .release = server_release},
      ClientProfile::Desktop);
}

std::optional<HelloRequest> HelloRequestFromJson(const util::JsonValue& json, std::string* error) {
  std::optional<HelloVersion> version = HelloVersionFromJson(json, error);
  if (!version.has_value()) {
    return std::nullopt;
  }
  HelloRequest hello{.protocol = version->protocol,
                     .min_protocol = version->min_protocol,
                     .release = std::move(version->release)};
  if (!ReadString(json, "root", kMaxRootBytes, false, &hello.root, error) ||
      !ReadString(json, "named_root", kMaxRootNameBytes, false, &hello.named_root, error) ||
      !ReadSettings(json, &hello.settings, error) || !ReadProfile(json, &hello.profile, error)) {
    return std::nullopt;
  }
  if (!hello.root.empty() && !hello.named_root.empty()) {
    *error = "a hello names a root by path or by name, not both";
    return std::nullopt;
  }
  if (hello.min_protocol > hello.protocol) {
    *error = "min_protocol is above protocol";
    return std::nullopt;
  }
  return hello;
}

std::optional<HelloReply> HelloReplyFromJson(const util::JsonValue& json, std::string* error) {
  if (!json.IsObject()) {
    *error = "hello reply must be an object";
    return std::nullopt;
  }
  HelloReply hello;
  if (!ReadVersion(json, "protocol", &hello.protocol, error) ||
      !ReadVersion(json, "min_protocol", &hello.min_protocol, error) ||
      !ReadString(json, "release", kMaxReleaseBytes, true, &hello.release, error) ||
      !ReadString(json, "daemon_epoch", kMaxEpochBytes, true, &hello.daemon_epoch, error) ||
      !ReadSettings(json, &hello.settings, error)) {
    return std::nullopt;
  }
  if (hello.min_protocol > hello.protocol) {
    *error = "min_protocol is above protocol";
    return std::nullopt;
  }
  const util::JsonValue& capabilities = json["capabilities"];
  if (!capabilities.IsNull()) {
    if (!capabilities.IsArray() || capabilities.AsArray().size() > kMaxCapabilities) {
      *error = "capabilities must be an array of at most 64 strings";
      return std::nullopt;
    }
    for (const util::JsonValue& capability : capabilities.AsArray()) {
      if (!capability.IsString() || capability.AsString().size() > kMaxCapabilityBytes) {
        *error = "a capability must be a short string";
        return std::nullopt;
      }
      hello.capabilities.push_back(capability.AsString());
    }
  }
  const util::JsonValue& survival = json["session_survival"];
  if (!survival.IsNull()) {
    if (!survival.IsObject()) {
      *error = "session_survival must be an object";
      return std::nullopt;
    }
    hello.session_survival.kill_user_processes = survival["kill_user_processes"].AsBool(false);
    hello.session_survival.linger = survival["linger"].AsBool(false);
  }
  const util::JsonValue& range = json["ephemeral_ports"];
  if (range.IsArray() && range.AsArray().size() == 2 && range.AsArray()[0].IsInt() &&
      range.AsArray()[1].IsInt()) {
    const std::int64_t low = range.AsArray()[0].AsInt();
    const std::int64_t high = range.AsArray()[1].AsInt();
    if (low >= 1 && low <= high && high <= 65535) {
      hello.ephemeral_ports = PortRange{.low = static_cast<std::uint16_t>(low), .high = static_cast<std::uint16_t>(high)};
    }
  }
  const util::JsonValue& named = json["named_root"];
  if (!named.IsNull()) {
    if (!named.IsObject()) {
      *error = "named_root must be an object";
      return std::nullopt;
    }
    NamedRoot root;
    if (!ReadString(named, "name", kMaxRootNameBytes, true, &root.name, error) ||
        !ReadString(named, "path", kMaxRootBytes, true, &root.path, error) ||
        !ReadString(named, "machine_id", kMaxMachineIdBytes, false, &root.machine_id, error)) {
      return std::nullopt;
    }
    hello.named_root = std::move(root);
  }
  return hello;
}

namespace {

constexpr std::int64_t kMaxHandle = std::int64_t{1} << 53;
constexpr std::int64_t kMaxClients = 1 << 20;
constexpr std::int64_t kMaxCount = std::int64_t{1} << 40;
constexpr std::int64_t kMaxPid = 1 << 30;
constexpr std::size_t kMaxListedArgs = 64;
constexpr std::size_t kMaxListedArgBytes = 4096;
constexpr std::int64_t kMaxBytes = std::int64_t{1} << 60;

std::optional<std::int64_t> ReadCount(const util::JsonValue& value, std::int64_t max = kMaxCount) {
  if (!value.IsInt() || value.AsInt() < 0 || value.AsInt() > max) {
    return std::nullopt;
  }
  return value.AsInt();
}

std::optional<int> ReadPid(const util::JsonValue& value) {
  if (!value.IsInt() || value.AsInt() <= 0 || value.AsInt() > kMaxPid) {
    return std::nullopt;
  }
  return static_cast<int>(value.AsInt());
}

std::optional<std::chrono::milliseconds> ReadMilliseconds(const util::JsonValue& value) {
  const std::optional<std::int64_t> ms = ReadCount(value);
  return ms.has_value() ? std::optional(std::chrono::milliseconds(*ms)) : std::nullopt;
}

ActivityFigures ReadFigures(const util::JsonValue& row) {
  ActivityFigures figures;
  if (const std::optional<std::int64_t> rss = ReadCount(row["rss_bytes"], std::int64_t{1} << 52)) {
    figures.rss_bytes = *rss;
  }
  if (const std::optional<std::int64_t> cpu = ReadCount(row["cpu_permille"], 1'000'000)) {
    figures.cpu_permille = static_cast<std::int32_t>(*cpu);
  }
  return figures;
}

std::optional<std::uint64_t> ReadHandle(const util::JsonValue& value) {
  if (!value.IsInt() || value.AsInt() <= 0 || value.AsInt() > kMaxHandle) {
    return std::nullopt;
  }
  return static_cast<std::uint64_t>(value.AsInt());
}

std::string ReadPath(const util::JsonValue& value) {
  return value.IsString() && value.AsString().size() <= kMaxRootBytes ? value.AsString() : std::string();
}

std::string ReadCommandName(const util::JsonValue& value) {
  constexpr std::size_t kMaxCommandBytes = 64;
  if (!value.IsString() || value.AsString().size() > kMaxCommandBytes) {
    return {};
  }
  std::string name = value.AsString();
  for (char& c : name) {
    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
      c = '?';
    }
  }
  return name;
}

}

void WriteFigures(const ActivityFigures& figures, util::JsonObject& into) {
  if (figures.rss_bytes.has_value()) {
    into["rss_bytes"] = util::JsonValue(*figures.rss_bytes);
  }
  if (figures.cpu_permille.has_value()) {
    into["cpu_permille"] = util::JsonValue(static_cast<std::int64_t>(*figures.cpu_permille));
  }
}

util::JsonValue ToJson(const ServerTerminal& terminal) {
  util::JsonObject row;
  row["handle"] = util::JsonValue(static_cast<std::int64_t>(terminal.handle));
  row["root"] = util::JsonValue(terminal.root);
  row["cwd"] = util::JsonValue(terminal.cwd);
  if (!terminal.command.empty()) {
    row["command"] = util::JsonValue(terminal.command);
  }
  row["clients"] = util::JsonValue(static_cast<std::int64_t>(terminal.clients));
  row["exited"] = util::JsonValue(terminal.exited);
  if (terminal.pid.has_value()) {
    row["pid"] = util::JsonValue(static_cast<std::int64_t>(*terminal.pid));
  }
  if (terminal.scrollback_lines.has_value()) {
    row["scrollback_lines"] = util::JsonValue(static_cast<std::int64_t>(*terminal.scrollback_lines));
  }
  WriteFigures(terminal.figures, row);
  return util::JsonValue(std::move(row));
}

util::JsonValue ToJson(const std::vector<ServerTerminal>& terminals) {
  util::JsonArray rows;
  rows.reserve(terminals.size());
  for (const ServerTerminal& terminal : terminals) {
    rows.push_back(ToJson(terminal));
  }
  return util::JsonValue(std::move(rows));
}

std::optional<std::size_t> CreditFromJson(const util::JsonValue& reply) {
  const util::JsonValue& credit = reply["credit_bytes"];
  if (!credit.IsInt() || credit.AsInt() <= 0) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(credit.AsInt());
}

std::optional<std::string> RootFromJson(const util::JsonValue& value) {
  if (!value.IsString() || value.AsString().size() > kMaxRootBytes ||
      value.AsString().find('\0') != std::string::npos ||
      (!value.AsString().empty() && value.AsString().front() != '/')) {
    return std::nullopt;
  }
  return value.AsString();
}

util::JsonValue FoldersToJson(const std::vector<std::string>& roots) {
  util::JsonArray list;
  const std::size_t listed = std::min(roots.size(), kMaxListedWorkspaces);
  list.reserve(listed);
  for (std::size_t i = 0; i < listed; ++i) {
    list.push_back(util::JsonValue(roots[i]));
  }
  util::JsonObject reply;
  reply["roots"] = util::JsonValue(std::move(list));
  return util::JsonValue(std::move(reply));
}

std::optional<std::vector<std::string>> FoldersFromJson(const util::JsonValue& reply) {
  const util::JsonValue& list = reply["roots"];
  if (!reply.IsObject() || !list.IsArray() || list.AsArray().size() > kMaxListedWorkspaces) {
    return std::nullopt;
  }
  std::vector<std::string> roots;
  roots.reserve(list.AsArray().size());
  for (const util::JsonValue& listed : list.AsArray()) {
    std::optional<std::string> root = RootFromJson(listed);
    if (!root.has_value() || root->empty()) {
      return std::nullopt;
    }
    roots.push_back(std::move(*root));
  }
  return roots;
}

std::optional<ServerTerminals> ServerTerminalsFromJson(const util::JsonValue& rows) {
  if (!rows.IsArray()) {
    return std::nullopt;
  }
  ServerTerminals terminals;
  for (const util::JsonValue& row : rows.AsArray()) {
    if (terminals.rows.size() >= kMaxListedTerminals) {
      terminals.complete = false;
      break;
    }
    const std::optional<std::uint64_t> handle = ReadHandle(row["handle"]);
    const util::JsonValue& root = row["root"];
    const std::optional<std::int64_t> clients = ReadCount(row["clients"], kMaxClients);
    if (!row.IsObject() || !handle.has_value() || !root.IsString() || root.AsString().size() > kMaxRootBytes ||
        !clients.has_value()) {
      terminals.complete = false;
      continue;
    }
    ServerTerminal terminal{.handle = *handle,
                            .root = root.AsString(),
                            .cwd = ReadPath(row["cwd"]),
                            .command = ReadCommandName(row["command"]),
                            .clients = static_cast<std::size_t>(*clients),
                            .exited = row["exited"].AsBool(false),
                            .pid = ReadPid(row["pid"]),
                            .figures = ReadFigures(row)};
    if (const std::optional<std::int64_t> lines = ReadCount(row["scrollback_lines"])) {
      terminal.scrollback_lines = static_cast<std::size_t>(*lines);
    }
    terminals.rows.push_back(std::move(terminal));
  }
  return terminals;
}

ServerStatus ServerStatusFromJson(const util::JsonValue& json) {
  ServerStatus status;
  if (!json.IsObject()) {
    return status;
  }
  if (const util::JsonValue& epoch = json["daemon_epoch"];
      epoch.IsString() && epoch.AsString().size() <= kMaxEpochBytes) {
    status.daemon_epoch = epoch.AsString();
  }
  if (const util::JsonValue& release = json["release"];
      release.IsString() && release.AsString().size() <= kMaxReleaseBytes) {
    status.release = release.AsString();
  }
  status.pid = ReadPid(json["pid"]);
  if (const util::JsonValue& survival = json["session_survival"]; survival.IsObject()) {
    status.session_survival = SessionSurvival{
        .kill_user_processes = survival["kill_user_processes"].AsBool(false),
        .linger = survival["linger"].AsBool(false)};
  }
  if (const util::JsonValue& server = json["server"]; server.IsObject()) {
    status.uptime = ReadMilliseconds(server["uptime_ms"]);
    status.server = ReadFigures(server);
    status.activity_subscribers =
        static_cast<std::size_t>(ReadCount(server["activity_subscribers"], kMaxClients).value_or(0));
  }
  if (const util::JsonValue& host = json["host"]; host.IsObject()) {
    constexpr std::int64_t kMaxCpus = 65536;
    if (const std::optional<std::int64_t> cpus = ReadCount(host["cpus"], kMaxCpus); cpus.has_value() && *cpus > 0) {
      status.host.cpus = static_cast<int>(*cpus);
    }
    if (const std::optional<std::int64_t> cpu = ReadCount(host["cpu_permille"], 1000)) {
      status.host.cpu_permille = static_cast<std::int32_t>(*cpu);
    }
    const std::optional<std::int64_t> total = ReadCount(host["memory_total"], kMaxBytes);
    const std::optional<std::int64_t> available = ReadCount(host["memory_available"], kMaxBytes);
    if (total.has_value() && *total > 0 && available.has_value() && *available <= *total) {
      status.host.memory_total = total;
      status.host.memory_available = available;
    }
  }
  if (const util::JsonValue& workspaces = json["workspaces"]; workspaces.IsArray()) {
    for (const util::JsonValue& row : workspaces.AsArray()) {
      if (status.workspaces.size() >= kMaxListedWorkspaces) {
        break;
      }
      const util::JsonValue& root = row["root"];
      if (!row.IsObject() || !root.IsString() || root.AsString().size() > kMaxRootBytes) {
        continue;
      }
      ServerWorkspace workspace{.root = root.AsString(),
                                .clients = static_cast<std::size_t>(ReadCount(row["clients"], kMaxClients).value_or(0)),
                                .terminals = static_cast<std::size_t>(ReadCount(row["terminals"]).value_or(0)),
                                .processes = static_cast<std::size_t>(ReadCount(row["processes"]).value_or(0))};
      if (const std::optional<std::int64_t> files = ReadCount(row["files"])) {
        workspace.files = static_cast<std::size_t>(*files);
      }
      if (const std::optional<std::int64_t> hashed = ReadCount(row["hashed"])) {
        workspace.hashed = static_cast<std::size_t>(*hashed);
      }
      if (const util::JsonValue& watch = row["watch"];
          watch.IsString() && (watch.AsString() == "native" || watch.AsString() == "polling" ||
                               watch.AsString() == "none")) {
        workspace.watch = watch.AsString();
      }
      workspace.disk_free = ReadCount(row["disk_free"], kMaxBytes);
      workspace.disk_total = ReadCount(row["disk_total"], kMaxBytes);
      workspace.disk_mount = ReadPath(row["disk_mount"]);
      status.workspaces.push_back(std::move(workspace));
    }
  }
  status.terminals = ServerTerminalsFromJson(json["terminals"]);
  if (const util::JsonValue& processes = json["processes"]; processes.IsArray()) {
    std::vector<ServerProcess>& rows = status.processes.emplace();
    for (const util::JsonValue& row : processes.AsArray()) {
      if (rows.size() >= kMaxListedProcesses) {
        break;
      }
      const std::optional<std::uint64_t> handle = ReadHandle(row["handle"]);
      const util::JsonValue& root = row["root"];
      const util::JsonValue& argv = row["argv"];
      if (!row.IsObject() || !handle.has_value() || !root.IsString() ||
          root.AsString().size() > kMaxRootBytes || !argv.IsArray()) {
        continue;
      }
      ServerProcess process{.handle = *handle, .root = root.AsString()};
      bool argv_ok = true;
      for (const util::JsonValue& arg : argv.AsArray()) {
        if (!arg.IsString() || arg.AsString().size() > kMaxListedArgBytes) {
          argv_ok = false;
          break;
        }
        if (process.argv.size() < kMaxListedArgs) {
          process.argv.push_back(arg.AsString());
        }
      }
      if (!argv_ok) {
        continue;
      }
      process.pid = ReadPid(row["pid"]);
      process.cwd = ReadPath(row["cwd"]);
      process.kept = row["kept"].AsBool(false);
      process.detached_for = ReadMilliseconds(row["detached_ms"]);
      process.exited = row["exited"].AsBool(false);
      process.buffered_bytes = static_cast<std::size_t>(ReadCount(row["buffered_bytes"]).value_or(0));
      process.figures = ReadFigures(row);
      rows.push_back(std::move(process));
    }
  }
  return status;
}

bool method::IsWorkspaceStateKey(std::string_view key) {
  return !key.empty() && key.size() <= 32 && std::all_of(key.begin(), key.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
  });
}

std::optional<std::string> CheckProtocolCompatibility(const ProtocolSide& client,
                                                      const ProtocolSide& server,
                                                      ClientProfile profile) {
  const bool mobile = profile == ClientProfile::Mobile;
  const std::string this_client =
      "this " + std::string(ClientName(profile)) + " " + Described(client.release, client.protocol);
  const std::string host_server = "the host's microide-server " + Described(server.release, server.protocol);
  if (server.protocol < client.min_protocol) {
    return host_server + " is too old for " + this_client +
           (mobile ? ": open the host once from microide on a PC to update it" : "");
  }
  if (client.protocol < server.min_protocol) {
    return this_client + " is too old for " + host_server + (mobile ? ": update the app" : "");
  }
  return std::nullopt;
}

util::JsonValue ToJson(const Precondition& precondition) {
  switch (precondition.kind) {
    case Precondition::Kind::Absent:
      return util::JsonValue(std::string("absent"));
    case Precondition::Kind::Any:
      return util::JsonValue(std::string("any"));
    case Precondition::Kind::Replace:
      return util::JsonValue(std::string("replace"));
    case Precondition::Kind::Hash:
      break;
  }
  return util::JsonValue(precondition.hash.Hex());
}

std::optional<Precondition> PreconditionFromJson(const util::JsonValue& json) {
  if (!json.IsString()) {
    return std::nullopt;
  }
  const std::string& text = json.AsString();
  if (text == "absent") {
    return Precondition::NotThere();
  }
  if (text == "any") {
    return Precondition::Anything();
  }
  if (text == "replace") {
    return Precondition::Replacing();
  }
  if (const auto hash = util::ContentHash::FromHex(text)) {
    return Precondition::Of(*hash);
  }
  return std::nullopt;
}

namespace {

std::optional<std::vector<std::uint64_t>> ParseRelease(std::string_view text) {
  std::vector<std::uint64_t> parts;
  while (!text.empty()) {
    const std::size_t dot = text.find('.');
    const std::string_view part = text.substr(0, dot);
    const std::optional<std::size_t> value = util::ParseSize(part);
    if (part.empty() || !value.has_value()) {
      return std::nullopt;
    }
    parts.push_back(*value);
    if (dot == std::string_view::npos) {
      break;
    }
    text.remove_prefix(dot + 1);
    if (text.empty()) {
      return std::nullopt;
    }
  }
  if (parts.empty()) {
    return std::nullopt;
  }
  return parts;
}

}

bool ReleaseIsOlder(std::string_view a, std::string_view b) {
  std::optional<std::vector<std::uint64_t>> left = ParseRelease(a);
  std::optional<std::vector<std::uint64_t>> right = ParseRelease(b);
  if (!left.has_value() || !right.has_value()) {
    return false;
  }
  const std::size_t size = std::max(left->size(), right->size());
  left->resize(size, 0);
  right->resize(size, 0);
  return *left < *right;
}

bool IsGitMutation(const std::vector<std::string>& argv) {
  if (argv.empty() || std::filesystem::path(argv.front()).filename() != "git") {
    return false;
  }
  static constexpr std::string_view kReadOnly[] = {
      "status",   "diff",      "log",       "show",        "blame",       "for-each-ref",
      "rev-parse", "rev-list", "ls-files",  "ls-tree",     "cat-file",    "merge-base",
      "show-ref", "describe",  "name-rev",  "check-ignore", "check-attr", "grep",
      "shortlog", "version",   "var",       "count-objects", "diff-tree", "diff-index",
      "diff-files"};
  static constexpr std::pair<std::string_view, std::string_view> kReadOnlyForms[] = {
      {"config", "--get"}, {"worktree", "list"}};
  for (std::size_t i = 1; i < argv.size(); ++i) {
    const std::string& arg = argv[i];
    if (arg == "-C" || arg == "-c" || arg == "--git-dir" || arg == "--work-tree" ||
        arg == "--namespace") {
      ++i;
      continue;
    }
    if (!arg.empty() && arg.front() == '-') {
      continue;
    }
    const std::string_view form = i + 1 < argv.size() ? std::string_view(argv[i + 1]) : std::string_view{};
    return std::find(std::begin(kReadOnly), std::end(kReadOnly), arg) == std::end(kReadOnly) &&
           std::find(std::begin(kReadOnlyForms), std::end(kReadOnlyForms),
                     std::pair<std::string_view, std::string_view>(arg, form)) == std::end(kReadOnlyForms);
  }
  return false;
}

util::JsonValue StdinTakenJson(std::uint64_t offset) {
  return util::JsonValue(util::JsonObject{{"stdin", util::JsonValue(static_cast<std::int64_t>(offset))}});
}

std::optional<std::uint64_t> StdinTakenFromJson(const util::JsonValue& value) {
  const std::int64_t offset = value["stdin"].AsInt(-1);
  return offset >= 0 ? std::optional(static_cast<std::uint64_t>(offset)) : std::nullopt;
}

}
