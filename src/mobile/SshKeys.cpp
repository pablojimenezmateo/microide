#include "mobile/SshKeys.h"

#include <libssh/libssh.h>

#include <memory>

namespace microide::mobile {

namespace {

struct KeyFree {
  void operator()(ssh_key key) const { ssh_key_free(key); }
};
using KeyHandle = std::unique_ptr<std::remove_pointer_t<ssh_key>, KeyFree>;

std::optional<std::string> PublicKeyLine(ssh_key key) {
  char* text = nullptr;
  if (ssh_pki_export_pubkey_base64(key, &text) != SSH_OK || text == nullptr) {
    return std::nullopt;
  }
  std::string line = std::string(ssh_key_type_to_char(ssh_key_type(key))) + " " + text;
  ssh_string_free_char(text);
  return line;
}

}

std::optional<GeneratedKey> GenerateEd25519Key(std::string* error) {
  ssh_key raw = nullptr;
  if (ssh_pki_generate_key(SSH_KEYTYPE_ED25519, nullptr, &raw) != SSH_OK) {
    *error = "The key could not be made";
    return std::nullopt;
  }
  const KeyHandle key(raw);
  char* private_text = nullptr;
  if (ssh_pki_export_privkey_base64(key.get(), nullptr, nullptr, nullptr, &private_text) != SSH_OK ||
      private_text == nullptr) {
    *error = "The key could not be written out";
    return std::nullopt;
  }
  GeneratedKey generated{.private_key = SecretBytes(private_text), .public_key = {}};
  WipeBytes(private_text, std::char_traits<char>::length(private_text));
  ssh_string_free_char(private_text);
  std::optional<std::string> public_key = PublicKeyLine(key.get());
  if (!public_key.has_value()) {
    *error = "The public half of the key could not be written out";
    return std::nullopt;
  }
  generated.public_key = std::move(*public_key);
  return generated;
}

std::optional<std::string> PublicKeyOf(const SecretBytes& private_key) {
  ssh_key raw = nullptr;
  if (ssh_pki_import_privkey_base64(private_key.c_str(), nullptr, nullptr, nullptr, &raw) != SSH_OK) {
    return std::nullopt;
  }
  const KeyHandle key(raw);
  return PublicKeyLine(key.get());
}

}
