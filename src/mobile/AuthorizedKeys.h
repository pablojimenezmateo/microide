#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace microide::mobile {

inline constexpr std::string_view kBackgroundAttach = "attach --scope background";

bool IsEd25519PublicKey(std::string_view line);

std::string AuthorizedKeysBlock(std::string_view terminal_public_key, std::string_view background_public_key,
                                std::string_view device_name);

std::string JumpAuthorizedKeysBlock(std::string_view terminal_public_key, std::string_view background_public_key,
                                    std::string_view device_name, std::string_view host_address,
                                    std::uint16_t host_port);

}
