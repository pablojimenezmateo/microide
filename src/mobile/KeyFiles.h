#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "mobile/SecretBytes.h"

namespace microide::mobile {

bool IsKeyKind(std::string_view kind);
bool IsKeystoreKeyName(std::string_view name);

std::filesystem::path KeyFile(std::string_view keys_dir, std::string_view kind, std::string_view extension);

struct WrappedKey {
  std::string keystore_key;
  std::string wrapped;
};

std::optional<WrappedKey> ReadKeyFile(std::string_view keys_dir, std::string_view kind);
[[nodiscard]] bool WriteKeyFile(std::string_view keys_dir, std::string_view kind, std::string_view keystore_key,
                                const SecretBytes& wrapped, std::error_code* error);

struct PublicKeys {
  std::string terminal;
  std::string background;
};

[[nodiscard]] bool RemoveKeyFiles(std::string_view keys_dir, std::string_view kind, std::error_code* error);
std::optional<PublicKeys> ReadPublicKeys(std::string_view keys_dir);

}
