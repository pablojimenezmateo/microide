#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "util/JsonValue.h"

namespace microide::mobile {

[[nodiscard]] util::JsonArray RenderNote(std::string_view source, const std::filesystem::path& note,
                                         const std::filesystem::path& root);

[[nodiscard]] std::optional<std::string> WithTaskToggled(std::string_view source, std::uint32_t line,
                                                         std::string_view shown);

}
