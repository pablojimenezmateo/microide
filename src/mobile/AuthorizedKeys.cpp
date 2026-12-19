#include "mobile/AuthorizedKeys.h"

#include <algorithm>
#include <string>

namespace microide::mobile {

namespace {

constexpr std::string_view kEd25519Prefix = "ssh-ed25519 ";
constexpr std::size_t kEd25519KeyBase64Digits = 68;
constexpr std::size_t kMaxDeviceNameBytes = 40;
constexpr std::string_view kRefusedCommand = "exit 1";

bool IsBase64Digit(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '/' ||
         c == '=';
}

std::string KeyComment(std::string_view role, std::string_view device_name) {
  std::string device;
  for (const char c : device_name.substr(0, kMaxDeviceNameBytes)) {
    const bool kept = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                      c == '_' || c == '-';
    device.push_back(kept ? c : '-');
  }
  return "microide-" + std::string(role) + "@" + (device.empty() ? std::string("phone") : device);
}

std::string QuotedOption(std::string_view value) {
  std::string quoted = "\"";
  for (const char c : value) {
    if (c == '"' || c == '\\') {
      quoted.push_back('\\');
    }
    quoted.push_back(c);
  }
  quoted.push_back('"');
  return quoted;
}

std::string KeyLine(std::string_view options, std::string_view public_key, std::string_view role,
                    std::string_view device_name) {
  std::string line(options);
  if (!line.empty()) {
    line.push_back(' ');
  }
  line.append(public_key);
  line.push_back(' ');
  line.append(KeyComment(role, device_name));
  line.push_back('\n');
  return line;
}

}

std::string ServerAttachCommand(std::string_view arguments) {
  std::string command = "sh -c '";
  command.append(kServerChain);
  command.append(" attach");
  if (!arguments.empty()) {
    command.push_back(' ');
    command.append(arguments);
  }
  command.push_back('\'');
  return command;
}

bool IsEd25519PublicKey(std::string_view line) {
  if (!line.starts_with(kEd25519Prefix)) {
    return false;
  }
  const std::string_view key = line.substr(kEd25519Prefix.size());
  return key.size() == kEd25519KeyBase64Digits && std::all_of(key.begin(), key.end(), IsBase64Digit);
}

std::string AuthorizedKeysBlock(std::string_view terminal_public_key, std::string_view background_public_key,
                                std::string_view device_name) {
  if (!IsEd25519PublicKey(terminal_public_key) || !IsEd25519PublicKey(background_public_key)) {
    return {};
  }
  const std::string background_options = "restrict,command=" + QuotedOption(ServerAttachCommand("--scope background"));
  return KeyLine({}, terminal_public_key, "terminal", device_name) +
         KeyLine(background_options, background_public_key, "background", device_name);
}

std::string JumpAuthorizedKeysBlock(std::string_view terminal_public_key, std::string_view background_public_key,
                                    std::string_view device_name, std::string_view host_address,
                                    std::uint16_t host_port) {
  if (!IsEd25519PublicKey(terminal_public_key) || !IsEd25519PublicKey(background_public_key) ||
      host_address.empty() || host_port == 0) {
    return {};
  }
  const bool bracketed = host_address.find(':') != std::string_view::npos;
  const std::string destination = (bracketed ? "[" + std::string(host_address) + "]" : std::string(host_address)) +
                                  ":" + std::to_string(host_port);
  const std::string options = "restrict,port-forwarding,permitopen=" + QuotedOption(destination) + ",command=" +
                              QuotedOption(kRefusedCommand);
  return KeyLine(options, terminal_public_key, "terminal", device_name) +
         KeyLine(options, background_public_key, "background", device_name);
}

}
