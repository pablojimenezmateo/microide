#include "mobile/HostsRecord.h"

#include <algorithm>
#include <array>
#include <utility>

#include "persistence/PersistedRecord.h"

namespace microide::mobile {

namespace {

using persistence::PrimitiveReader;
using persistence::PrimitiveWriter;

constexpr std::uint32_t kHostsSchema = 1;

enum class HostsTag : std::uint16_t {
  Schema = 1,
  Host = 2,
};

constexpr std::size_t kMaxAddressBytes = 253;
constexpr std::size_t kMaxUserBytes = 64;
constexpr std::size_t kMaxNameBytes = 100;
constexpr std::size_t kHostIdHexDigits = 32;
constexpr std::string_view kFingerprintPrefix = "SHA256:";
constexpr std::size_t kFingerprintDigits = 43;

constexpr std::array kHostKeyTypes{
    HostKeyType{.name = "ssh-ed25519", .algorithms = "ssh-ed25519", .public_file = "/etc/ssh/ssh_host_ed25519_key.pub"},
    HostKeyType{.name = "ecdsa-sha2-nistp256",
                .algorithms = "ecdsa-sha2-nistp256",
                .public_file = "/etc/ssh/ssh_host_ecdsa_key.pub"},
    HostKeyType{.name = "ecdsa-sha2-nistp384",
                .algorithms = "ecdsa-sha2-nistp384",
                .public_file = "/etc/ssh/ssh_host_ecdsa_key.pub"},
    HostKeyType{.name = "ecdsa-sha2-nistp521",
                .algorithms = "ecdsa-sha2-nistp521",
                .public_file = "/etc/ssh/ssh_host_ecdsa_key.pub"},
    HostKeyType{.name = "ssh-rsa", .algorithms = "rsa-sha2-512,rsa-sha2-256", .public_file = "/etc/ssh/ssh_host_rsa_key.pub"},
};

bool IsSha256Fingerprint(std::string_view text) {
  if (!text.starts_with(kFingerprintPrefix)) {
    return false;
  }
  const std::string_view digits = text.substr(kFingerprintPrefix.size());
  return digits.size() == kFingerprintDigits && std::all_of(digits.begin(), digits.end(), [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '/';
         });
}

bool IsControl(char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; }

bool IsPlainToken(std::string_view text, std::size_t max_bytes) {
  return !text.empty() && text.size() <= max_bytes && text.front() != '-' &&
         std::none_of(text.begin(), text.end(), [](char c) { return IsControl(c) || c == ' '; });
}

bool IsAddress(std::string_view text) {
  return IsPlainToken(text, kMaxAddressBytes) && std::all_of(text.begin(), text.end(), [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                  c == '-' || c == ':' || c == '_';
         });
}

bool IsHostId(std::string_view text) {
  return text.size() == kHostIdHexDigits &&
         std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string EndpointProblem(const HostEndpoint& endpoint, std::string_view what) {
  if (!IsAddress(endpoint.address)) {
    return std::string(what) + " address is not a host name or an IP address";
  }
  if (endpoint.port == 0) {
    return std::string(what) + " port must be between 1 and 65535";
  }
  if (!IsPlainToken(endpoint.user, kMaxUserBytes)) {
    return std::string(what) + " user name is empty or holds a space or a control character";
  }
  if (!endpoint.pinned_key.empty() && PinnedKeyType(endpoint.pinned_key) == nullptr) {
    return std::string(what) + " pinned key is not a key type and its SHA256 fingerprint";
  }
  return {};
}

bool SameMachine(const HostEndpoint& a, const HostEndpoint& b) { return a.address == b.address && a.port == b.port; }

Host* FindMutableHost(HostsList& list, std::string_view id) {
  const auto it = std::find_if(list.hosts.begin(), list.hosts.end(), [id](const Host& host) { return host.id == id; });
  return it == list.hosts.end() ? nullptr : &*it;
}

HostEndpoint* EndpointAt(Host& host, Hop hop) {
  if (hop == Hop::Target) {
    return &host.target;
  }
  return host.jump.has_value() ? &*host.jump : nullptr;
}

bool WriteEndpoint(PrimitiveWriter& writer, const HostEndpoint& endpoint) {
  return writer.WriteString(endpoint.address) && writer.WriteU16(endpoint.port) && writer.WriteString(endpoint.user) &&
         writer.WriteString(endpoint.pinned_key);
}

bool ReadEndpoint(PrimitiveReader& reader, HostEndpoint* endpoint) {
  return reader.ReadString(&endpoint->address) && reader.ReadU16(&endpoint->port) &&
         reader.ReadString(&endpoint->user) && reader.ReadString(&endpoint->pinned_key);
}

bool WriteCommands(PrimitiveWriter& writer, const std::vector<std::string>& commands) {
  return writer.WriteU32(static_cast<std::uint32_t>(commands.size())) &&
         std::all_of(commands.begin(), commands.end(),
                     [&writer](const std::string& command) { return writer.WriteString(command); });
}

bool WriteHost(PrimitiveWriter& writer, const Host& host) {
  return writer.WriteString(host.id) && writer.WriteString(host.name) && WriteEndpoint(writer, host.target) &&
         writer.WriteOptional(host.jump, WriteEndpoint) && writer.WriteBool(host.notes_hub) &&
         WriteCommands(writer, host.commands);
}

bool ReadHost(PrimitiveReader& reader, Host* host) {
  return reader.ReadString(&host->id) && reader.ReadString(&host->name) && ReadEndpoint(reader, &host->target) &&
         reader.ReadOptional(&host->jump, ReadEndpoint) && reader.ReadBool(&host->notes_hub) &&
         reader.ReadVector(&host->commands,
                           [](PrimitiveReader& item, std::string* command) { return item.ReadString(command); });
}

std::string CommandsProblem(const std::vector<std::string>& commands) {
  if (commands.size() > kMaxSavedCommands) {
    return "A host keeps at most " + std::to_string(kMaxSavedCommands) + " saved commands";
  }
  for (std::size_t i = 0; i < commands.size(); ++i) {
    const std::string& command = commands[i];
    if (command.empty() || command.size() > kMaxSavedCommandBytes ||
        std::any_of(command.begin(), command.end(), IsControl)) {
      return "A saved command is empty, longer than " + std::to_string(kMaxSavedCommandBytes) +
             " bytes, or holds a control character";
    }
    if (std::find(commands.begin(), commands.begin() + static_cast<std::ptrdiff_t>(i), command) !=
        commands.begin() + static_cast<std::ptrdiff_t>(i)) {
      return "A command is saved twice";
    }
  }
  return {};
}

bool AppendRecord(HostsTag tag, std::vector<std::byte>* out, const auto& write) {
  return persistence::AppendTaggedRecordWith(static_cast<std::uint16_t>(tag), out, [&] {
    PrimitiveWriter writer(out);
    return write(writer);
  });
}

bool IsConsistent(const HostsList& list) {
  if (list.hosts.size() > kMaxHosts) {
    return false;
  }
  std::size_t hubs = 0;
  for (std::size_t i = 0; i < list.hosts.size(); ++i) {
    const Host& host = list.hosts[i];
    if (!IsHostId(host.id) || !HostProblem(host).empty()) {
      return false;
    }
    for (std::size_t j = 0; j < i; ++j) {
      if (list.hosts[j].id == host.id) {
        return false;
      }
    }
    hubs += host.notes_hub ? 1 : 0;
  }
  return hubs <= 1;
}

}

const HostKeyType* FindHostKeyType(std::string_view name) {
  const auto found =
      std::find_if(kHostKeyTypes.begin(), kHostKeyTypes.end(), [name](const HostKeyType& type) { return type.name == name; });
  return found != kHostKeyTypes.end() ? &*found : nullptr;
}

const HostKeyType* PinnedKeyType(std::string_view pin) {
  const std::size_t space = pin.find(' ');
  if (space == std::string_view::npos || !IsSha256Fingerprint(pin.substr(space + 1))) {
    return nullptr;
  }
  return FindHostKeyType(pin.substr(0, space));
}

std::string HostProblem(const Host& host) {
  if (host.name.size() > kMaxNameBytes || std::any_of(host.name.begin(), host.name.end(), IsControl)) {
    return "The name is longer than 100 bytes or holds a control character";
  }
  if (std::string problem = EndpointProblem(host.target, "The host's"); !problem.empty()) {
    return problem;
  }
  if (host.jump.has_value()) {
    if (std::string problem = EndpointProblem(*host.jump, "The jump host's"); !problem.empty()) {
      return problem;
    }
  }
  return CommandsProblem(host.commands);
}

const Host* FindHost(const HostsList& list, std::string_view id) {
  return FindMutableHost(const_cast<HostsList&>(list), id);
}

std::string PutHost(HostsList& list, Host host) {
  if (!IsHostId(host.id)) {
    return "The host has no valid id";
  }
  Host* existing = FindMutableHost(list, host.id);
  const auto keep_pin = [](HostEndpoint& next, const HostEndpoint* before) {
    next.pinned_key = before != nullptr && SameMachine(next, *before) ? before->pinned_key : std::string();
  };
  keep_pin(host.target, existing != nullptr ? &existing->target : nullptr);
  if (host.jump.has_value()) {
    keep_pin(*host.jump, existing != nullptr && existing->jump.has_value() ? &*existing->jump : nullptr);
  }
  if (std::string problem = HostProblem(host); !problem.empty()) {
    return problem;
  }
  if (existing == nullptr && list.hosts.size() >= kMaxHosts) {
    return "The app keeps at most 256 hosts";
  }
  if (host.notes_hub) {
    for (Host& other : list.hosts) {
      other.notes_hub = false;
    }
  }
  if (existing != nullptr) {
    *existing = std::move(host);
  } else {
    list.hosts.push_back(std::move(host));
  }
  return {};
}

bool RemoveHost(HostsList& list, std::string_view id) {
  return std::erase_if(list.hosts, [id](const Host& host) { return host.id == id; }) != 0;
}

std::string PinHostKey(HostsList& list, std::string_view id, Hop hop, std::string_view pin) {
  Host* host = FindMutableHost(list, id);
  HostEndpoint* endpoint = host != nullptr ? EndpointAt(*host, hop) : nullptr;
  if (endpoint == nullptr) {
    return hop == Hop::Jump && host != nullptr ? "The host has no jump host" : "No such host";
  }
  if (PinnedKeyType(pin) == nullptr) {
    return "Not a host key type and its SHA256 fingerprint";
  }
  if (!endpoint->pinned_key.empty()) {
    return "A key is already pinned; forget it in the host's settings first";
  }
  endpoint->pinned_key = std::string(pin);
  return {};
}

std::string ForgetHostKey(HostsList& list, std::string_view id, Hop hop) {
  Host* host = FindMutableHost(list, id);
  HostEndpoint* endpoint = host != nullptr ? EndpointAt(*host, hop) : nullptr;
  if (endpoint == nullptr) {
    return hop == Hop::Jump && host != nullptr ? "The host has no jump host" : "No such host";
  }
  endpoint->pinned_key.clear();
  return {};
}

bool EncodeHostsRecord(const HostsList& list, std::vector<std::byte>* out) {
  if (out == nullptr) {
    return false;
  }
  out->clear();
  if (!AppendRecord(HostsTag::Schema, out, [](PrimitiveWriter& w) { return w.WriteU32(kHostsSchema); })) {
    return false;
  }
  return std::all_of(list.hosts.begin(), list.hosts.end(), [out](const Host& host) {
    return AppendRecord(HostsTag::Host, out, [&host](PrimitiveWriter& w) { return WriteHost(w, host); });
  });
}

std::optional<HostsList> DecodeHostsRecord(std::span<const std::byte> body) {
  HostsList list;
  bool seen_schema = false;
  std::size_t offset = 0;
  while (offset < body.size()) {
    persistence::TaggedRecordView record;
    if (!persistence::ReadTaggedRecord(body, &offset, &record)) {
      return std::nullopt;
    }
    PrimitiveReader reader(record.payload);
    switch (static_cast<HostsTag>(record.tag)) {
      case HostsTag::Schema: {
        std::uint32_t schema = 0;
        if (seen_schema || !reader.ReadU32(&schema) || schema != kHostsSchema) {
          return std::nullopt;
        }
        seen_schema = true;
        break;
      }
      case HostsTag::Host: {
        Host host;
        if (!seen_schema || list.hosts.size() >= kMaxHosts || !ReadHost(reader, &host)) {
          return std::nullopt;
        }
        list.hosts.push_back(std::move(host));
        break;
      }
      default:
        break;
    }
  }
  if (!seen_schema || !IsConsistent(list)) {
    return std::nullopt;
  }
  return list;
}

}
