#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace microide::mobile {

inline constexpr std::string_view kServerChain =
    "c=\"$HOME/.local/share/microide/server/microide-server\"; "
    "[ -x \"$c\" ] || c=$(command -v microide-server) || exit 127; exec \"$c\"";

std::string ServerAttachCommand(std::string_view arguments);

bool IsEd25519PublicKey(std::string_view line);

std::string AuthorizedKeysBlock(std::string_view terminal_public_key, std::string_view background_public_key,
                                std::string_view device_name);

std::string JumpAuthorizedKeysBlock(std::string_view terminal_public_key, std::string_view background_public_key,
                                    std::string_view device_name, std::string_view host_address,
                                    std::uint16_t host_port);

}
