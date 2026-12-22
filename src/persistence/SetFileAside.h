#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <system_error>

namespace microide::persistence {

std::string AsideStamp();

[[nodiscard]] std::optional<std::filesystem::path> SetDamagedFileAside(const std::filesystem::path& file,
                                                                       std::error_code* error);

[[nodiscard]] bool DamagedCopyIsKept(const std::filesystem::path& file);

}
