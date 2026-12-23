#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "mobile/HostsRecord.h"
#include "mobile/MobileBridge.h"
#include "mobile/SecretBytes.h"
#include "project/remote/RemoteStreamLink.h"
#include "util/JsonValue.h"

namespace microide::mobile {

std::string_view Text(const char* text);
char* Refuse(std::string_view message);
char* Done(util::JsonObject fields = {});

std::optional<SecretBytes> Transform(MiTransform transform, void* context, std::string_view input);
std::optional<SecretBytes> UnlockedKey(std::string_view keys_dir, std::string_view kind, MiTransform unwrap,
                                       void* unwrap_context, std::string* error);

std::optional<Host> SavedHost(std::string_view hosts_path, std::string_view host_id, std::string* error);
project::remote::StreamOpener OpenerForSavedHost(std::string hosts_path, std::string host_id, SecretBytes key);

}
