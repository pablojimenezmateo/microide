#include "mobile/BridgeSupport.h"

#include <cstdlib>
#include <utility>

#include "mobile/BridgeText.h"
#include "mobile/HostsStore.h"
#include "mobile/KeyFiles.h"
#include "mobile/SshLink.h"

namespace microide::mobile {

namespace {

char* Emit(const util::JsonValue& value) { return BridgeText(util::SerializeJson(value)); }

}

char* Refuse(std::string_view message) {
  return Emit(util::JsonObject{{"ok", false}, {"error", std::string(message)}});
}

char* Done(util::JsonObject fields) {
  fields["ok"] = true;
  return Emit(fields);
}

std::string_view Text(MiText text) {
  return text.bytes != nullptr ? std::string_view(text.bytes, text.size) : std::string_view();
}

std::optional<SecretBytes> Transform(MiTransform transform, void* context, std::string_view input) {
  if (transform == nullptr) {
    return std::nullopt;
  }
  unsigned char* output = nullptr;
  std::size_t output_size = 0;
  const int status = transform(context, reinterpret_cast<const unsigned char*>(input.data()), input.size(), &output,
                               &output_size);
  if (status != 0 || output == nullptr) {
    std::free(output);
    return std::nullopt;
  }
  SecretBytes result(std::string_view(reinterpret_cast<const char*>(output), output_size));
  WipeBytes(reinterpret_cast<char*>(output), output_size);
  std::free(output);
  return result;
}

std::optional<Host> SavedHost(std::string_view hosts_path, std::string_view host_id, std::string* error) {
  const std::optional<HostsList> list = LoadHosts(hosts_path, error);
  if (!list.has_value()) {
    return std::nullopt;
  }
  const Host* host = FindHost(*list, host_id);
  if (host == nullptr) {
    *error = "No such host";
    return std::nullopt;
  }
  return *host;
}

std::optional<SecretBytes> UnlockedKey(std::string_view keys_dir, std::string_view kind, MiTransform unwrap,
                                               void* unwrap_context, std::string* error) {
  const std::optional<WrappedKey> saved = ReadKeyFile(keys_dir, kind);
  if (!saved.has_value()) {
    *error = "The key has not been made";
    return std::nullopt;
  }
  std::optional<SecretBytes> key = Transform(unwrap, unwrap_context, saved->wrapped);
  if (!key.has_value()) {
    *error = "The key is locked";
  }
  return key;
}

project::remote::StreamOpener OpenerForSavedHost(std::string hosts_path, std::string host_id, SecretBytes key) {
  return [hosts_path = std::move(hosts_path), host_id = std::move(host_id),
          key = std::make_shared<const SecretBytes>(std::move(key))](
             std::string_view command,
             const std::shared_ptr<project::remote::StreamCancel>& cancel) -> project::remote::StreamOpened {
    std::string error;
    const std::optional<Host> host = SavedHost(hosts_path, host_id, &error);
    if (!host.has_value()) {
      return project::remote::StreamRefusal{.lasting = true, .message = std::move(error)};
    }
    return OpenLinkStream(*host, *key, command, cancel);
  };
}

}
