#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace microide::mobile {

struct HostEndpoint {
  std::string address;
  std::uint16_t port = 22;
  std::string user;
  std::string pinned_key;

  bool operator==(const HostEndpoint&) const = default;
};

struct Host {
  std::string id;
  std::string name;
  HostEndpoint target;
  std::optional<HostEndpoint> jump;
  bool notes_hub = false;
  std::vector<std::string> commands;

  bool operator==(const Host&) const = default;
};

struct HostsList {
  std::vector<Host> hosts;

  bool operator==(const HostsList&) const = default;
};

enum class Hop : std::uint8_t { Target, Jump };

inline constexpr std::size_t kMaxHosts = 256;
inline constexpr std::size_t kMaxSavedCommands = 32;
inline constexpr std::size_t kMaxSavedCommandBytes = 1024;

std::string HostProblem(const Host& host);
struct HostKeyType {
  std::string_view name;
  std::string_view algorithms;
  std::string_view public_file;
};

const HostKeyType* FindHostKeyType(std::string_view name);
const HostKeyType* PinnedKeyType(std::string_view pin);

const Host* FindHost(const HostsList& list, std::string_view id);
std::string PutHost(HostsList& list, Host host);
bool RemoveHost(HostsList& list, std::string_view id);
std::string PinHostKey(HostsList& list, std::string_view id, Hop hop, std::string_view pin);
std::string ForgetHostKey(HostsList& list, std::string_view id, Hop hop);

bool EncodeHostsRecord(const HostsList& list, std::vector<std::byte>* out);
std::optional<HostsList> DecodeHostsRecord(std::span<const std::byte> body);


}
