#include "mobile/KeyFiles.h"

#include <algorithm>
#include <cctype>
#include <cstddef>

#include "util/TextFileIO.h"

namespace microide::mobile {

namespace {

constexpr std::size_t kMaxKeystoreKeyName = 64;

}

bool IsKeyKind(std::string_view kind) { return kind == "terminal" || kind == "background"; }

std::filesystem::path KeyFile(std::string_view keys_dir, std::string_view kind, std::string_view extension) {
  return std::filesystem::path(std::string(keys_dir)) / (std::string(kind) + std::string(extension));
}

bool IsKeystoreKeyName(std::string_view name) {
  return !name.empty() && name.size() <= kMaxKeystoreKeyName &&
         std::all_of(name.begin(), name.end(), [](char c) {
           return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '.' || c == '_' || c == '-';
         });
}

std::optional<WrappedKey> ReadKeyFile(std::string_view keys_dir, std::string_view kind) {
  std::optional<std::string> text = util::ReadTextFile(KeyFile(keys_dir, kind, ".key"));
  const std::size_t newline = text.has_value() ? text->find('\n') : std::string::npos;
  if (newline == std::string::npos || !IsKeystoreKeyName(std::string_view(*text).substr(0, newline))) {
    return std::nullopt;
  }
  return WrappedKey{.keystore_key = text->substr(0, newline), .wrapped = text->substr(newline + 1)};
}

bool WriteKeyFile(std::string_view keys_dir, std::string_view kind, std::string_view keystore_key,
                  const SecretBytes& wrapped, std::error_code* error) {
  std::string text;
  text.reserve(keystore_key.size() + 1 + wrapped.view().size());
  text.append(keystore_key).push_back('\n');
  text.append(wrapped.view());
  return util::WriteTextFileAtomically(KeyFile(keys_dir, kind, ".key"), text, error);
}

bool RemoveKeyFiles(std::string_view keys_dir, std::string_view kind, std::error_code* error) {
  for (const std::string_view extension : {".pub", ".key"}) {
    std::filesystem::remove(KeyFile(keys_dir, kind, extension), *error);
    if (*error) {
      return false;
    }
  }
  return true;
}

std::optional<PublicKeys> ReadPublicKeys(std::string_view keys_dir) {
  std::optional<std::string> terminal = util::ReadTextFile(KeyFile(keys_dir, "terminal", ".pub"));
  std::optional<std::string> background = util::ReadTextFile(KeyFile(keys_dir, "background", ".pub"));
  if (!terminal.has_value() || !background.has_value()) {
    return std::nullopt;
  }
  return PublicKeys{.terminal = std::move(*terminal), .background = std::move(*background)};
}

}
