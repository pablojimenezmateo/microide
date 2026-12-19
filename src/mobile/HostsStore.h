#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "mobile/HostsRecord.h"

namespace microide::mobile {

std::optional<HostsList> LoadHosts(const std::filesystem::path& path, std::string* error);
bool SaveHosts(const std::filesystem::path& path, const HostsList& list, std::string* error);

}
