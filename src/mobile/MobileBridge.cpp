#include "mobile/MobileBridge.h"

#include <sys/random.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "mobile/AuthorizedKeys.h"
#include "mobile/BridgeText.h"
#include "mobile/HostsRecord.h"
#include "mobile/HostsStore.h"
#include "mobile/KeyCheck.h"
#include "mobile/SecretBytes.h"
#include "mobile/SshKeys.h"
#include "mobile/SshLink.h"
#include "project/remote/RemoteServerCommand.h"
#include "project/remote/RemoteStreamLink.h"
#include "util/JsonValue.h"
#include "util/Sha256.h"
#include "util/TextFileIO.h"
#include "util/WakePipe.h"

struct MiLink {
  MiLink(std::string hosts_path, std::string host_id, microide::mobile::SecretBytes key);

  const std::string hosts_path;
  const std::string host_id;
  const microide::mobile::SecretBytes key;
  microide::util::WakePipe wake;
  std::unique_ptr<microide::project::remote::RemoteStreamLink> link;
};

namespace {

using microide::util::JsonArray;
using microide::util::JsonObject;
using microide::util::JsonValue;
namespace mobile = microide::mobile;

constexpr std::size_t kHostIdBytes = 16;

char* Emit(const JsonValue& value) { return mobile::BridgeText(microide::util::SerializeJson(value)); }

char* Refuse(std::string_view message) {
  return Emit(JsonObject{{"ok", false}, {"error", std::string(message)}});
}

char* Done(JsonObject fields = {}) {
  fields["ok"] = true;
  return Emit(fields);
}

std::string_view Text(const char* text) { return text != nullptr ? std::string_view(text) : std::string_view(); }

std::optional<mobile::Hop> HopNamed(std::string_view name) {
  if (name == "target") {
    return mobile::Hop::Target;
  }
  if (name == "jump") {
    return mobile::Hop::Jump;
  }
  return std::nullopt;
}

std::string_view HopName(mobile::Hop hop) { return hop == mobile::Hop::Jump ? "jump" : "target"; }

JsonValue HostKeyJson(const std::optional<mobile::HostKeyRefusal>& refusal) {
  if (!refusal.has_value()) {
    return nullptr;
  }
  return JsonObject{{"hop", std::string(HopName(refusal->hop))}, {"pinned", refusal->pinned}, {"offered", refusal->offered}};
}

bool IsKeyKind(std::string_view kind) { return kind == "terminal" || kind == "background"; }

std::filesystem::path KeyFile(std::string_view keys_dir, std::string_view kind, std::string_view extension) {
  return std::filesystem::path(std::string(keys_dir)) / (std::string(kind) + std::string(extension));
}

constexpr std::size_t kMaxKeystoreKeyName = 64;

bool IsKeystoreKeyName(std::string_view name) {
  return !name.empty() && name.size() <= kMaxKeystoreKeyName &&
         std::all_of(name.begin(), name.end(), [](char c) {
           return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '.' || c == '_' || c == '-';
         });
}

struct WrappedKey {
  std::string keystore_key;
  std::string wrapped;
};

std::optional<WrappedKey> ReadKeyFile(std::string_view keys_dir, std::string_view kind) {
  std::optional<std::string> text = microide::util::ReadTextFile(KeyFile(keys_dir, kind, ".key"));
  const std::size_t newline = text.has_value() ? text->find('\n') : std::string::npos;
  if (newline == std::string::npos || !IsKeystoreKeyName(std::string_view(*text).substr(0, newline))) {
    return std::nullopt;
  }
  return WrappedKey{.keystore_key = text->substr(0, newline), .wrapped = text->substr(newline + 1)};
}

bool WriteKeyFile(std::string_view keys_dir, std::string_view kind, std::string_view keystore_key,
                  const mobile::SecretBytes& wrapped, std::error_code* error) {
  std::string text;
  text.reserve(keystore_key.size() + 1 + wrapped.view().size());
  text.append(keystore_key).push_back('\n');
  text.append(wrapped.view());
  return microide::util::WriteTextFileAtomically(KeyFile(keys_dir, kind, ".key"), text, error);
}

struct PublicKeys {
  std::string terminal;
  std::string background;
};

std::optional<PublicKeys> ReadPublicKeys(std::string_view keys_dir) {
  std::optional<std::string> terminal = microide::util::ReadTextFile(KeyFile(keys_dir, "terminal", ".pub"));
  std::optional<std::string> background = microide::util::ReadTextFile(KeyFile(keys_dir, "background", ".pub"));
  if (!terminal.has_value() || !background.has_value()) {
    return std::nullopt;
  }
  return PublicKeys{.terminal = std::move(*terminal), .background = std::move(*background)};
}

std::optional<std::string> NewHostId() {
  unsigned char bytes[kHostIdBytes];
  if (::getrandom(bytes, sizeof bytes, 0) != static_cast<ssize_t>(sizeof bytes)) {
    return std::nullopt;
  }
  return microide::util::Sha256Hex(std::string_view(reinterpret_cast<const char*>(bytes), sizeof bytes))
      .substr(0, 2 * kHostIdBytes);
}

JsonValue EndpointJson(const mobile::HostEndpoint& endpoint) {
  return JsonObject{{"address", endpoint.address},
                    {"port", static_cast<std::int64_t>(endpoint.port)},
                    {"user", endpoint.user},
                    {"pinned_key", endpoint.pinned_key}};
}

JsonValue HostJson(const mobile::Host& host) {
  JsonObject object = EndpointJson(host.target).AsObject();
  object["id"] = host.id;
  object["name"] = host.name;
  object["notes_hub"] = host.notes_hub;
  object["jump"] = host.jump.has_value() ? EndpointJson(*host.jump) : JsonValue(nullptr);
  return object;
}

std::optional<mobile::HostEndpoint> EndpointFrom(const JsonValue& json) {
  const std::int64_t port = json["port"].AsInt(22);
  if (!json.IsObject() || port < 1 || port > 65535) {
    return std::nullopt;
  }
  return mobile::HostEndpoint{.address = json["address"].AsString(),
                              .port = static_cast<std::uint16_t>(port),
                              .user = json["user"].AsString(),
                              .pinned_key = {}};
}

char* EditHosts(const char* hosts_path, const auto& edit) {
  std::string error;
  std::optional<mobile::HostsList> list = mobile::LoadHosts(Text(hosts_path), &error);
  if (!list.has_value()) {
    return Refuse(error);
  }
  JsonObject fields;
  if (std::string problem = edit(*list, fields); !problem.empty()) {
    return Refuse(problem);
  }
  if (!mobile::SaveHosts(Text(hosts_path), *list, &error)) {
    return Refuse(error);
  }
  return Done(std::move(fields));
}

std::optional<mobile::SecretBytes> Transform(MiTransform transform, void* context, std::string_view input) {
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
  mobile::SecretBytes result(std::string_view(reinterpret_cast<const char*>(output), output_size));
  mobile::WipeBytes(reinterpret_cast<char*>(output), output_size);
  std::free(output);
  return result;
}

std::optional<mobile::Host> SavedHost(std::string_view hosts_path, std::string_view host_id, std::string* error) {
  const std::optional<mobile::HostsList> list = mobile::LoadHosts(hosts_path, error);
  if (!list.has_value()) {
    return std::nullopt;
  }
  const mobile::Host* host = mobile::FindHost(*list, host_id);
  if (host == nullptr) {
    *error = "No such host";
    return std::nullopt;
  }
  return *host;
}

std::optional<mobile::SecretBytes> UnlockedKey(std::string_view keys_dir, std::string_view kind, MiTransform unwrap,
                                               void* unwrap_context, std::string* error) {
  const std::optional<WrappedKey> saved = ReadKeyFile(keys_dir, kind);
  if (!saved.has_value()) {
    *error = "The key has not been made";
    return std::nullopt;
  }
  std::optional<mobile::SecretBytes> key = Transform(unwrap, unwrap_context, saved->wrapped);
  if (!key.has_value()) {
    *error = "The key is locked";
  }
  return key;
}

microide::project::remote::StreamOpened OpenSavedHostStream(
    const MiLink& link, std::string_view command,
    const std::shared_ptr<microide::project::remote::StreamCancel>& cancel) {
  std::string error;
  const std::optional<mobile::Host> host = SavedHost(link.hosts_path, link.host_id, &error);
  if (!host.has_value()) {
    return microide::project::remote::StreamRefusal{.lasting = true, .message = std::move(error)};
  }
  return mobile::OpenLinkStream(*host, link.key, command, cancel);
}

JsonValue ExitJson(const microide::project::remote::StreamExit& exit) {
  return JsonObject{{"known", exit.known},
                    {"code", exit.code.has_value() ? JsonValue(static_cast<std::int64_t>(*exit.code)) : JsonValue(nullptr)},
                    {"signal", exit.signal},
                    {"stderr", exit.stderr_tail}};
}

}

MiLink::MiLink(std::string hosts_path, std::string host_id, microide::mobile::SecretBytes key)
    : hosts_path(std::move(hosts_path)), host_id(std::move(host_id)), key(std::move(key)) {
  wake.Open();
  link = std::make_unique<microide::project::remote::RemoteStreamLink>(
      microide::project::remote::RemoteStreamLink::Config{
          .opener =
              [this](std::string_view command,
                     const std::shared_ptr<microide::project::remote::StreamCancel>& cancel) {
                return OpenSavedHostStream(*this, command, cancel);
              },
          .hello = microide::project::remote::MobileHello(MICROIDE_VERSION)},
      [this](const microide::project::remote::RemoteStreamLink::Status&) { wake.Wake(); });
}

extern "C" {

char* mi_hosts_list(const char* hosts_path) {
  std::string error;
  const std::optional<mobile::HostsList> list = mobile::LoadHosts(Text(hosts_path), &error);
  if (!list.has_value()) {
    return Refuse(error);
  }
  JsonArray hosts;
  for (const mobile::Host& host : list->hosts) {
    hosts.push_back(HostJson(host));
  }
  return Done(JsonObject{{"hosts", std::move(hosts)}});
}

char* mi_hosts_put(const char* hosts_path, const char* host_json) {
  const std::optional<JsonValue> json = microide::util::ParseJson(Text(host_json));
  if (!json.has_value() || !json->IsObject()) {
    return Refuse("The host is not a JSON object");
  }
  const std::optional<mobile::HostEndpoint> target = EndpointFrom(*json);
  std::optional<mobile::HostEndpoint> jump;
  if (!(*json)["jump"].IsNull() && (*json).HasKey("jump")) {
    jump = EndpointFrom((*json)["jump"]);
    if (!jump.has_value()) {
      return Refuse("The jump host's port must be between 1 and 65535");
    }
  }
  if (!target.has_value()) {
    return Refuse("The port must be between 1 and 65535");
  }
  std::string id = (*json)["id"].AsString();
  if (id.empty()) {
    std::optional<std::string> fresh = NewHostId();
    if (!fresh.has_value()) {
      return Refuse("No random id for the host");
    }
    id = std::move(*fresh);
  }
  mobile::Host host{.id = id,
                    .name = (*json)["name"].AsString(),
                    .target = *target,
                    .jump = std::move(jump),
                    .notes_hub = (*json)["notes_hub"].AsBool()};
  return EditHosts(hosts_path, [&](mobile::HostsList& list, JsonObject& fields) {
    fields["id"] = id;
    return mobile::PutHost(list, std::move(host));
  });
}

char* mi_hosts_remove(const char* hosts_path, const char* host_id) {
  return EditHosts(hosts_path, [&](mobile::HostsList& list, JsonObject&) {
    return mobile::RemoveHost(list, Text(host_id)) ? std::string() : std::string("No such host");
  });
}

char* mi_hosts_pin(const char* hosts_path, const char* host_id, const char* hop, const char* fingerprint) {
  const std::optional<mobile::Hop> which = HopNamed(Text(hop));
  if (!which.has_value()) {
    return Refuse("The hop is target or jump");
  }
  return EditHosts(hosts_path, [&](mobile::HostsList& list, JsonObject&) {
    return mobile::PinHostKey(list, Text(host_id), *which, Text(fingerprint));
  });
}

char* mi_hosts_forget_key(const char* hosts_path, const char* host_id, const char* hop) {
  const std::optional<mobile::Hop> which = HopNamed(Text(hop));
  if (!which.has_value()) {
    return Refuse("The hop is target or jump");
  }
  return EditHosts(hosts_path, [&](mobile::HostsList& list, JsonObject&) {
    return mobile::ForgetHostKey(list, Text(host_id), *which);
  });
}

char* mi_keys_create(const char* keys_dir, const char* kind, const char* keystore_key, MiTransform wrap,
                     void* wrap_context) {
  if (!IsKeyKind(Text(kind)) || !IsKeystoreKeyName(Text(keystore_key))) {
    return Refuse("The key kind is terminal or background, under a named keystore key");
  }
  std::string error;
  std::optional<mobile::GeneratedKey> key = mobile::GenerateEd25519Key(&error);
  if (!key.has_value()) {
    return Refuse(error);
  }
  const std::optional<mobile::SecretBytes> wrapped = Transform(wrap, wrap_context, key->private_key.view());
  if (!wrapped.has_value()) {
    return Refuse("The key could not be locked by the phone's keystore");
  }
  std::error_code write_error;
  std::filesystem::create_directories(std::string(Text(keys_dir)), write_error);
  if (!WriteKeyFile(Text(keys_dir), Text(kind), Text(keystore_key), *wrapped, &write_error) ||
      !microide::util::WriteTextFileAtomically(KeyFile(Text(keys_dir), Text(kind), ".pub"), key->public_key,
                                               &write_error)) {
    return Refuse("The key could not be saved: " + microide::util::DescribeWriteError(write_error));
  }
  return Done(JsonObject{{"public_key", key->public_key}});
}

char* mi_keys_rewrap(const char* keys_dir, const char* kind, MiTransform unwrap, void* unwrap_context,
                     const char* new_keystore_key, MiTransform wrap, void* wrap_context) {
  if (!IsKeyKind(Text(kind)) || !IsKeystoreKeyName(Text(new_keystore_key))) {
    return Refuse("The key kind is terminal or background, under a named keystore key");
  }
  std::string error;
  const std::optional<mobile::SecretBytes> key =
      UnlockedKey(Text(keys_dir), Text(kind), unwrap, unwrap_context, &error);
  if (!key.has_value()) {
    return Refuse(error);
  }
  const std::optional<mobile::SecretBytes> rewrapped = Transform(wrap, wrap_context, key->view());
  if (!rewrapped.has_value()) {
    return Refuse("The key could not be locked by the phone's keystore");
  }
  std::error_code write_error;
  if (!WriteKeyFile(Text(keys_dir), Text(kind), Text(new_keystore_key), *rewrapped, &write_error)) {
    return Refuse("The key could not be saved: " + microide::util::DescribeWriteError(write_error));
  }
  return Done();
}

char* mi_keys_list(const char* keys_dir) {
  JsonObject keys;
  for (const std::string_view kind : {"terminal", "background"}) {
    const std::optional<std::string> line = microide::util::ReadTextFile(KeyFile(Text(keys_dir), kind, ".pub"));
    const std::optional<WrappedKey> saved = ReadKeyFile(Text(keys_dir), kind);
    JsonValue& entry = keys[kind];
    if (line.has_value() && mobile::IsEd25519PublicKey(*line) && saved.has_value()) {
      entry = JsonObject{{"public_key", *line}, {"keystore_key", saved->keystore_key}};
    } else {
      entry = nullptr;
    }
  }
  return Done(std::move(keys));
}

char* mi_authorized_keys(const char* keys_dir, const char* device_name) {
  const std::optional<PublicKeys> keys = ReadPublicKeys(Text(keys_dir));
  if (!keys.has_value()) {
    return Refuse("Both keys must be made first");
  }
  std::string block = mobile::AuthorizedKeysBlock(keys->terminal, keys->background, Text(device_name));
  if (block.empty()) {
    return Refuse("A saved public key is damaged");
  }
  return Done(JsonObject{{"block", std::move(block)}});
}

char* mi_jump_authorized_keys(const char* hosts_path, const char* keys_dir, const char* host_id,
                              const char* device_name) {
  std::string error;
  const std::optional<mobile::HostsList> list = mobile::LoadHosts(Text(hosts_path), &error);
  if (!list.has_value()) {
    return Refuse(error);
  }
  const mobile::Host* host = mobile::FindHost(*list, Text(host_id));
  if (host == nullptr || !host->jump.has_value()) {
    return Refuse("This host has no jump host");
  }
  const std::optional<PublicKeys> keys = ReadPublicKeys(Text(keys_dir));
  if (!keys.has_value()) {
    return Refuse("Both keys must be made first");
  }
  std::string block = mobile::JumpAuthorizedKeysBlock(keys->terminal, keys->background, Text(device_name),
                                                      host->target.address, host->target.port);
  if (block.empty()) {
    return Refuse("A saved public key is damaged");
  }
  return Done(JsonObject{{"block", std::move(block)}});
}

char* mi_key_check(const char* hosts_path, const char* keys_dir, const char* host_id, const char* kind,
                   MiTransform unwrap, void* unwrap_context) {
  if (!IsKeyKind(Text(kind))) {
    return Refuse("The key kind is terminal or background");
  }
  std::string error;
  const std::optional<mobile::Host> host = SavedHost(Text(hosts_path), Text(host_id), &error);
  if (!host.has_value()) {
    return Refuse(error);
  }
  const std::optional<mobile::SecretBytes> key =
      UnlockedKey(Text(keys_dir), Text(kind), unwrap, unwrap_context, &error);
  if (!key.has_value()) {
    return Refuse(error);
  }
  const std::string command =
      microide::project::remote::ServerChainCommand(Text(kind) == "background" ? mobile::kBackgroundAttach : "attach");
  const mobile::KeyCheckResult result = mobile::CheckKey(*host, *key, command, MICROIDE_VERSION);
  JsonObject fields{{"outcome", std::string(mobile::KeyCheckOutcomeName(result.outcome))},
                    {"ready", result.outcome == mobile::KeyCheckOutcome::Ready},
                    {"message", result.message},
                    {"protocol", result.protocol},
                    {"release", result.release},
                    {"exit", ExitJson(result.exit)},
                    {"host_key", HostKeyJson(result.host_key)}};
  return Done(std::move(fields));
}

char* mi_link_open(const char* hosts_path, const char* keys_dir, const char* host_id, MiTransform unwrap,
                   void* unwrap_context, MiLink** link) {
  *link = nullptr;
  std::string error;
  if (!SavedHost(Text(hosts_path), Text(host_id), &error).has_value()) {
    return Refuse(error);
  }
  std::optional<mobile::SecretBytes> key = UnlockedKey(Text(keys_dir), "terminal", unwrap, unwrap_context, &error);
  if (!key.has_value()) {
    return Refuse(error);
  }
  auto opened = std::make_unique<MiLink>(std::string(Text(hosts_path)), std::string(Text(host_id)), std::move(*key));
  if (opened->wake.read_fd() < 0) {
    return Refuse("The link could not make its wake pipe");
  }
  opened->link->Connect();
  *link = opened.release();
  return Done();
}

void mi_link_connect(MiLink* link) { link->link->Connect(); }

void mi_link_stop(MiLink* link) { link->link->Stop(); }

void mi_link_close(MiLink* link) { delete link; }

int mi_link_wake_fd(MiLink* link) { return link->wake.read_fd(); }

char* mi_link_status(MiLink* link) {
  link->wake.Drain();
  const microide::project::remote::RemoteStreamLink::Status status = link->link->status();
  return Done(JsonObject{
      {"state", std::string(microide::project::remote::RemoteStreamLink::StateName(status.state))},
      {"message", status.message},
      {"retry_in_ms", static_cast<std::int64_t>(status.retry_in.count())}});
}

void mi_free(char* text) { std::free(text); }

}
