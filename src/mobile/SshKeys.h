#pragma once

#include <optional>
#include <string>

#include "mobile/SecretBytes.h"

namespace microide::mobile {

struct GeneratedKey {
  SecretBytes private_key;
  std::string public_key;
};

std::optional<GeneratedKey> GenerateEd25519Key(std::string* error);
std::optional<std::string> PublicKeyOf(const SecretBytes& private_key);

}
